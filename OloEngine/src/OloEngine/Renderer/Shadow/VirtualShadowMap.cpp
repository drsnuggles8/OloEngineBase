#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/Shadow/VirtualShadowMap.h"
#include "OloEngine/Renderer/Shadow/ShadowInvalidationQueue.h"
#include "OloEngine/Renderer/Shadow/ShadowPassBrackets.h"

#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Debug/GPUReadbackStats.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/Passes/ShadowRenderPass.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Shadow/ShadowCasterTransform.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>

namespace OloEngine
{
    namespace
    {
        // Positive modulo. The frustum origin in page units goes negative as soon
        // as the camera crosses the render origin, and C++'s % would then hand the
        // wrap maths a negative offset — which addresses the page table out of
        // bounds instead of wrapping it.
        [[nodiscard]] constexpr i32 PositiveMod(i32 value, i32 modulus)
        {
            const i32 rem = value % modulus;
            return (rem < 0) ? (rem + modulus) : rem;
        }

        [[nodiscard]] constexpr u32 DivideRoundUp(u32 value, u32 divisor)
        {
            return (value + divisor - 1) / divisor;
        }

        constexpr u32 kFreeListHeaderUints = 4;
        constexpr u32 kRequestHeaderUints = 4;
        constexpr u32 kInvalidationHeaderVec4s = 1;
        constexpr u32 kMaxInvalidations = 1024;

        // The local-light buffer's std430 layout, mirrored from the VSMLocalLights
        // block in include/VirtualShadowResources.glsl. Three uint[kMaxLocalLayers]
        // header arrays, then the unsized LocalLight tail — that order is forced,
        // because std430 allows only the LAST member to be unsized.
        constexpr u32 kLocalRasterMipOffset = 0;
        constexpr u32 kLocalHeadOffset = VSM::kMaxLocalLayers * sizeof(u32);
        constexpr u32 kLocalInvalidateOffset = kLocalHeadOffset + VSM::kMaxLocalLayers * sizeof(u32);
        constexpr u32 kLocalLayersOffset = kLocalInvalidateOffset + VSM::kMaxLocalLayers * sizeof(u32);
        constexpr u32 kLocalBufferBytes = kLocalLayersOffset + VSM::kMaxLocalLayers * sizeof(VSM::LocalLight);
        static_assert(kLocalLayersOffset % 16 == 0,
                      "the LocalLight tail must start 16-byte aligned or std430 pads the header");

        // Face basis for a point light's six layers, in the +X,-X,+Y,-Y,+Z,-Z
        // order vsmCubeFace / atlasCubeFace select by dominant axis. Copied from
        // ShadowMap::BuildPointLightFaceMatrices rather than shared through it,
        // because these are built in RENDER-RELATIVE space — but the axes and the
        // up vectors must stay identical, which VirtualShadowMapLocalTest pins.
        constexpr std::array<glm::vec3, 6> kCubeFaceForward{ {
            { 1.0f, 0.0f, 0.0f },
            { -1.0f, 0.0f, 0.0f },
            { 0.0f, 1.0f, 0.0f },
            { 0.0f, -1.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, -1.0f },
        } };
        constexpr std::array<glm::vec3, 6> kCubeFaceUp{ {
            { 0.0f, -1.0f, 0.0f },
            { 0.0f, -1.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, -1.0f },
            { 0.0f, -1.0f, 0.0f },
            { 0.0f, -1.0f, 0.0f },
        } };

        // The near plane every local face uses. Matches the atlas path's
        // hard-coded 0.1 so the two techniques clip the same geometry, but
        // additionally floored against the range: a 0.5 m range light with a
        // 0.1 m near plane has a depth distribution the bias conversion cannot
        // rescue.
        [[nodiscard]] constexpr f32 LocalNearPlane(f32 range)
        {
            const f32 fromRange = range * 0.01f;
            return (fromRange < 0.1f) ? std::max(fromRange, 1.0e-3f) : 0.1f;
        }
    } // namespace

    VirtualShadowMap::~VirtualShadowMap()
    {
        // Textures and framebuffers are RHI handles, not Ref<>s, so they do not
        // release themselves. Shutdown() is idempotent.
        Shutdown();
    }

    void VirtualShadowMap::Init(const VirtualShadowMapSettings& settings)
    {
        OLO_PROFILE_FUNCTION();

        m_Settings = settings;
        // The inert sampling stubs are created HERE, on the main thread and before
        // the disabled early-return, so that BindForSampling never has to create
        // or upload anything from inside a recorded item. Everything they hold is
        // constant (a disabled globals block, an all-zero pass block, one-entry
        // SSBOs), so they are filled exactly once and only ever bound — no
        // per-frame ResolveRecordingUpload, which asserts for UBO 82 because the
        // sampling pass never prepared it (#1190).
        EnsureInertSamplingBindings();
        if (!m_Settings.Enabled)
            return;

        m_PhysicalResolution = VirtualShadowMap::SanitizeResolution(m_Settings.PhysicalResolution);
        m_PhysicalPageTableResolution = m_PhysicalResolution / VSM::kPageSize;

        if (!LoadShaders())
        {
            OLO_CORE_ERROR("VirtualShadowMap: shader load failed — falling back to CSM");
            DestroyResources();
            m_Settings.Enabled = false;
            return;
        }

        CreateResources();

        m_FullInvalidate = true;
        m_Initialized = true;

        OLO_CORE_INFO("VirtualShadowMap initialized: {} clip levels of {}^2 virtual texels, {}^2 physical pool "
                      "({} pages of {}^2), {:.1f} MB",
                      VSM::kClipLevels, VSM::kVirtualResolution, m_PhysicalResolution,
                      m_PhysicalPageTableResolution * m_PhysicalPageTableResolution, VSM::kPageSize,
                      static_cast<f64>(GetVRAMBytes()) / (1024.0 * 1024.0));
    }

    bool VirtualShadowMap::LoadShaders()
    {
        OLO_PROFILE_FUNCTION();

        m_FreeWrappedShader = ComputeShader::Create("assets/shaders/compute/VSM_FreeWrappedPages.comp");
        m_MarkShader = ComputeShader::Create("assets/shaders/compute/VSM_MarkRequiredPages.comp");
        m_InvalidateShader = ComputeShader::Create("assets/shaders/compute/VSM_InvalidatePages.comp");
        m_FindFreeShader = ComputeShader::Create("assets/shaders/compute/VSM_FindFreePages.comp");
        m_AllocateShader = ComputeShader::Create("assets/shaders/compute/VSM_AllocatePages.comp");
        m_ClearPagesShader = ComputeShader::Create("assets/shaders/compute/VSM_ClearDirtyPages.comp");
        m_BuildHPBShader = ComputeShader::Create("assets/shaders/compute/VSM_BuildHPB.comp");
        m_CullShader = ComputeShader::Create("assets/shaders/compute/VSM_CullCasters.comp");
        m_CullLocalShader = ComputeShader::Create("assets/shaders/compute/VSM_CullLocalCasters.comp");
        m_EndFrameShader = ComputeShader::Create("assets/shaders/compute/VSM_EndFrame.comp");
        m_DepthShader = Shader::Create("assets/shaders/VSM_Depth.glsl");
        m_DepthSkinnedShader = Shader::Create("assets/shaders/VSM_DepthSkinned.glsl");
        m_DepthLocalShader = Shader::Create("assets/shaders/VSM_DepthLocal.glsl");
        m_DepthLocalSkinnedShader = Shader::Create("assets/shaders/VSM_DepthLocalSkinned.glsl");

        const bool computeOk = m_FreeWrappedShader && m_FreeWrappedShader->IsValid() &&
                               m_MarkShader && m_MarkShader->IsValid() &&
                               m_InvalidateShader && m_InvalidateShader->IsValid() &&
                               m_FindFreeShader && m_FindFreeShader->IsValid() &&
                               m_AllocateShader && m_AllocateShader->IsValid() &&
                               m_ClearPagesShader && m_ClearPagesShader->IsValid() &&
                               m_BuildHPBShader && m_BuildHPBShader->IsValid() &&
                               m_CullShader && m_CullShader->IsValid() &&
                               m_CullLocalShader && m_CullLocalShader->IsValid() &&
                               m_EndFrameShader && m_EndFrameShader->IsValid();
        // IsReady(), not just non-null: Shader::Create can return a live object
        // whose compilation FAILED, and VSM staying "active" with a dead depth
        // raster is precisely the unshadowed-frame-with-no-error state this
        // whole function exists to refuse (the caller falls back to CSM).
        //
        // The two LOCAL rasters are in the same conjunction as the directional
        // pair, not treated as optional: a failed local raster would leave the
        // local lights' pages allocated, dirty and never written, which reads as
        // fully-lit local lights rather than as a missing feature. Degrading the
        // whole system to CSM + atlas is the honest failure.
        return computeOk && m_DepthShader && m_DepthShader->IsReady() &&
               m_DepthSkinnedShader && m_DepthSkinnedShader->IsReady() &&
               m_DepthLocalShader && m_DepthLocalShader->IsReady() &&
               m_DepthLocalSkinnedShader && m_DepthLocalSkinnedShader->IsReady();
    }

    void VirtualShadowMap::CreateResources()
    {
        OLO_PROFILE_FUNCTION();

        m_ResourceBackend = static_cast<u32>(Renderer::GetAPI());

        const u32 physicalPageCount = m_PhysicalPageTableResolution * m_PhysicalPageTableResolution;

        // R32UI, not a depth format: the raster resolves visibility with
        // imageAtomicMin (which has no float form) because the page indirection
        // happens in the fragment shader and there is no fixed-function depth test
        // to lean on.
        m_PhysicalPool = RenderCommand::CreateTexture2DHandle(m_PhysicalResolution, m_PhysicalResolution,
                                                              RHI::Format::R32UInt);
        RenderCommand::ClearTextureUInt(m_PhysicalPool, 0, 0xFFFFFFFFu);

        // The raster's render SCOPE. GL needs a complete framebuffer to define the
        // render area, and that area must be the VIRTUAL resolution — the physical
        // pool cannot serve, because it is a different (and configurable) size, and
        // a smaller attachment would clip away three quarters of every clip level
        // without any diagnostic. R8UInt is the cheapest renderable format, draw
        // buffers are set to NONE, and nothing is ever written through it: the pass
        // writes only through the image unit.
        m_RasterScope = RenderCommand::CreateTexture2DHandle(VSM::kVirtualResolution, VSM::kVirtualResolution,
                                                             RHI::Format::R8UInt);
        m_RasterFramebuffer = RenderCommand::CreateFramebufferHandle();
        RenderCommand::AttachFramebufferColorTexture(m_RasterFramebuffer, 0, m_RasterScope, 0);
        RenderCommand::SetFramebufferDrawAttachments(m_RasterFramebuffer, {});
        if (!RenderCommand::IsFramebufferComplete(m_RasterFramebuffer) && !m_LoggedRasterIncomplete)
        {
            OLO_CORE_ERROR("VirtualShadowMap: raster framebuffer incomplete — the depth raster will not run");
            m_LoggedRasterIncomplete = true;
        }

        using SB = StorageBuffer;
        constexpr auto kGPUWritten = StorageBufferUsage::DynamicCopy;

        // glMultiDrawElementsIndirectCount sources its draw count from a GPU
        // buffer. Every VSM batch issues exactly one command, so this holds a
        // constant 1 — the count is fixed but the INSTANCE count inside the
        // command is not, and that is the number the cull writes. It reuses
        // SSBO_VSM_DRAW_COMMANDS' binding number but is only ever consumed as
        // an indirect PARAMETER buffer (never bound by BindWorkingSet), so it is
        // created FIRST: StorageBuffer::Create issues an initial bind at its
        // binding point, and creating it after m_DrawCommands would displace the
        // real working-set buffer until the next BindWorkingSet re-bound it —
        // harmless under the current call order, and exactly the kind of
        // ordering dependency that breaks silently when someone reorders a
        // frame.
        m_DrawCountBuffer = SB::Create(sizeof(u32), ShaderBindingLayout::SSBO_VSM_DRAW_COMMANDS);
        const u32 oneDraw = 1u;
        m_DrawCountBuffer->SetData(&oneDraw, sizeof(u32));

        // The directional clip levels and the local layers share ONE table (and
        // therefore one allocator, one free list and one eviction policy) — the
        // sharing issue #703 asked for. The directional region keeps indices
        // [0, kTotalVirtualPages) so nothing about the clip-level addressing
        // moved.
        m_PageTable = SB::Create(VSM::kTotalPageTableEntries * sizeof(u32),
                                 ShaderBindingLayout::SSBO_VSM_PAGE_TABLE, kGPUWritten);
        m_MetaTable = SB::Create(physicalPageCount * sizeof(u32),
                                 ShaderBindingLayout::SSBO_VSM_META_TABLE, kGPUWritten);
        m_HPB = SB::Create(VSM::kTotalHPBEntries * sizeof(u32),
                           ShaderBindingLayout::SSBO_VSM_HPB, kGPUWritten);
        m_Requests = SB::Create((kRequestHeaderUints + 4 * VSM::kMaxRequests) * sizeof(u32),
                                ShaderBindingLayout::SSBO_VSM_REQUESTS, kGPUWritten);
        m_FreePages = SB::Create((kFreeListHeaderUints + 2 * physicalPageCount) * sizeof(u32),
                                 ShaderBindingLayout::SSBO_VSM_FREE_PAGES, kGPUWritten);
        m_Invalidations = SB::Create((kInvalidationHeaderVec4s + 2 * kMaxInvalidations) * sizeof(glm::vec4),
                                     ShaderBindingLayout::SSBO_VSM_INVALIDATIONS);
        m_CullInstances = SB::Create(VSM::kMaxCasters * sizeof(VSM::CullInstance),
                                     ShaderBindingLayout::SSBO_VSM_CULL_INSTANCES);
        m_DrawInstances = SB::Create(VSM::kMaxDrawInstances * sizeof(VSM::DrawInstance),
                                     ShaderBindingLayout::SSBO_VSM_DRAW_INSTANCES, kGPUWritten);
        m_DrawCommands = SB::Create(VSM::kMaxBatches * sizeof(VSM::DrawCommand),
                                    ShaderBindingLayout::SSBO_VSM_DRAW_COMMANDS, kGPUWritten);
        for (auto& stats : m_StatsBuffers)
            stats = SB::Create(sizeof(VSM::Statistics), ShaderBindingLayout::SSBO_VSM_STATS, kGPUWritten);

        // The one NEW binding issue #703 takes (SSBO 78). It could not ride an
        // existing buffer: the per-layer projections are 40 KB, which is past the
        // GL 4.6 minimum UBO size (16 KB), and every VSM SSBO already holds a
        // structurally different thing. DynamicCopy rather than the CPU default
        // because the header's raster-mip array is GPU-written (atomicMin from
        // the local HPB build) even though the rest of the buffer is uploaded.
        m_LocalLights = SB::Create(kLocalBufferBytes, ShaderBindingLayout::SSBO_VSM_LOCAL_LIGHTS, kGPUWritten);

        m_GlobalsUBO = UniformBuffer::Create(VSM::GlobalsUBO::GetSize(), ShaderBindingLayout::UBO_VIRTUAL_SHADOW);
        m_PassUBO = UniformBuffer::Create(VSM::PassUBO::GetSize(), ShaderBindingLayout::UBO_VIRTUAL_SHADOW_DRAW);

        ResetPageState();
    }

    void VirtualShadowMap::ResetPageState()
    {
        if (m_PageTable)
            m_PageTable->ClearData();
        if (m_MetaTable)
            m_MetaTable->ClearData();
        if (m_HPB)
            m_HPB->ClearData();
        if (m_Requests)
            m_Requests->ClearData();
        if (m_FreePages)
            m_FreePages->ClearData();
        if (m_LocalLights)
            m_LocalLights->ClearData();
        for (auto& stats : m_StatsBuffers)
        {
            if (stats)
                stats->ClearData();
        }
        m_Statistics = {};
        m_HasStatistics = false;

        // The layer pool goes with the pages it addresses. Keeping the slot map
        // across a reset would hand a light back a layer whose page-table entries
        // have just been zeroed — the layer would read as cached and never be
        // redrawn, which is a permanently blank shadow for that light.
        m_LocalPool.Clear();
        m_LocalLayers.fill(VSM::LocalLight{});
        m_LocalHeads.Reset();
        m_LocalLayerHighWater = 0;
        m_LocalLightsStarved = 0;
    }

    void VirtualShadowMap::DestroyResources()
    {
        m_ResourceBackend = 0;
        m_RasterItems.Reset();
        // Free the staging buffer HERE, while the context is alive, not from
        // ~StagedBufferReadback. This VirtualShadowMap lives inside
        // Renderer3D::s_Data, a process static destroyed at atexit — by which
        // time RenderCommand::s_RendererAPI is already gone, so deleting a raw
        // handle from the destructor dereferences a dead API. That is an access
        // violation AFTER every test has passed, which is how it first showed
        // up. See docs/agent-rules/lazy-static-release-ownership.md.
        m_StatsReadback.Release();

        if (m_RasterFramebuffer.IsValid())
        {
            RenderCommand::DeleteFramebuffer(m_RasterFramebuffer);
            m_RasterFramebuffer = {};
        }
        if (m_RasterScope.IsValid())
        {
            RenderCommand::DeleteTexture(m_RasterScope);
            m_RasterScope = {};
        }
        if (m_PhysicalPool.IsValid())
        {
            RenderCommand::DeleteTexture(m_PhysicalPool);
            m_PhysicalPool = {};
        }

        m_PageTable.Reset();
        m_MetaTable.Reset();
        m_HPB.Reset();
        m_Requests.Reset();
        m_FreePages.Reset();
        m_Invalidations.Reset();
        m_CullInstances.Reset();
        m_DrawInstances.Reset();
        m_DrawCommands.Reset();
        m_DrawCountBuffer.Reset();
        m_LocalLights.Reset();
        for (auto& stats : m_StatsBuffers)
            stats.Reset();
        m_Statistics = {};
        m_HasStatistics = false;

        m_GlobalsUBO.Reset();
        m_MarkGlobalsUBO.Reset();
        m_PassUBO.Reset();

        m_FreeWrappedShader.Reset();
        m_MarkShader.Reset();
        m_InvalidateShader.Reset();
        m_FindFreeShader.Reset();
        m_AllocateShader.Reset();
        m_ClearPagesShader.Reset();
        m_BuildHPBShader.Reset();
        m_CullShader.Reset();
        m_CullLocalShader.Reset();
        m_EndFrameShader.Reset();
        m_DepthShader.Reset();
        m_DepthSkinnedShader.Reset();
        m_DepthLocalShader.Reset();
        m_DepthLocalSkinnedShader.Reset();

        // The layer pool addresses page-table entries that have just ceased to
        // exist, so it goes with them — the same pairing ResetPageState makes, and
        // for the same reason: a slot that outlives its pages hands the next owner
        // a layer that reads as fully cached and is never redrawn.
        m_LocalPool.Clear();
        m_LocalLayers.fill(VSM::LocalLight{});
        m_LocalHeads.Reset();
        m_LocalLayerHighWater = 0;
        m_LocalLightsStarved = 0;
    }

    std::optional<DrawTargetSignature> VirtualShadowMap::GetRasterDrawTargets() const
    {
        if (!m_RasterFramebuffer.IsValid() || !m_RasterScope.IsValid())
            return std::nullopt;
        // The raster framebuffer is built from raw handles: the scope texture
        // is its colour attachment 0 and it has no depth attachment.
        return DrawTargetSignature::ForColorTexture(m_RasterScope);
    }

    void VirtualShadowMap::DeclareRasterDraws(RGBuilder& builder, const DrawTargetSignature& targets) const
    {
        // Tagged by mesh kind (#1651): a mesh component waits for the VSM
        // caster programs it will be drawn with, as it does for the cascade ones.
        const RGBuilder::DrawOptions forStatic{ .Content = DrawContentKind::StaticMesh };
        const RGBuilder::DrawOptions forSkinned{ .Content = DrawContentKind::SkinnedMesh };
        builder.DeclareDraw(targets, m_DepthShader, forStatic);
        builder.DeclareDraw(targets, m_DepthLocalShader, forStatic);
        builder.DeclareDraw(targets, m_DepthSkinnedShader, forSkinned);
        builder.DeclareDraw(targets, m_DepthLocalSkinnedShader, forSkinned);
    }

    void VirtualShadowMap::Shutdown()
    {
        OLO_PROFILE_FUNCTION();
        DestroyResources();
        // The inert sampling buffers are created lazily by EnsureInertSamplingBindings
        // and gated on m_InertGlobalsUBO alone, so they must go here too: Renderer3D
        // keeps this object across a shutdown/reinitialise, and buffers from the
        // previous RHI lifetime would otherwise be bound as if they were current.
        for (InertSamplingSet& set : m_InertSets)
            set = {};
        m_Initialized = false;
        m_FullInvalidate = true;
    }

    void VirtualShadowMap::SetSettings(const VirtualShadowMapSettings& settings)
    {
        OLO_PROFILE_FUNCTION();

        const bool wasActive = IsActive();
        const bool needsRecreate = settings.Enabled != m_Settings.Enabled ||
                                   VirtualShadowMap::SanitizeResolution(settings.PhysicalResolution) != m_PhysicalResolution;

        // Anything that changes the shape of light space invalidates every cached
        // page: the stored depths and the page-to-world mapping were produced
        // under the old numbers, and a partially-refreshed table would blend the
        // two silently.
        // Epsilon compare, not ==/!= (cpp-coding-quality.md par.2): these arrive
        // from UI sliders and (eventually) serialized settings, and a last-bit
        // round-trip difference must not torch every cached page.
        const auto differs = [](f32 a, f32 b)
        { return std::fabs(a - b) > 1.0e-6f; };
        const bool invalidates = differs(settings.Clip0HalfExtent, m_Settings.Clip0HalfExtent) ||
                                 differs(settings.DepthRange, m_Settings.DepthRange) ||
                                 differs(settings.ClipSelectionBias, m_Settings.ClipSelectionBias) ||
                                 // LocalDetailBias is in the SAME class as
                                 // ClipSelectionBias, not a quality dial: it is an
                                 // input to the mip heuristic BOTH the marker and
                                 // the sampler run, so a cached page produced under
                                 // the old value is addressed by a mip the new one
                                 // no longer picks (page-cache doc §1).
                                 differs(settings.LocalDetailBias, m_Settings.LocalDetailBias) ||
                                 settings.LocalLights != m_Settings.LocalLights;

        m_Settings = settings;

        if (needsRecreate)
        {
            if (wasActive || m_Initialized)
                Shutdown();
            Init(m_Settings);
            return;
        }

        if (invalidates)
            m_FullInvalidate = true;
    }

    u64 VirtualShadowMap::GetVRAMBytes() const
    {
        if (!m_Initialized)
            return 0;

        const u64 physicalPageCount = static_cast<u64>(m_PhysicalPageTableResolution) * m_PhysicalPageTableResolution;
        u64 bytes = 0;
        bytes += static_cast<u64>(m_PhysicalResolution) * m_PhysicalResolution * sizeof(u32); // R32UI pool
        bytes += static_cast<u64>(VSM::kVirtualResolution) * VSM::kVirtualResolution;         // R8UI raster scope
        bytes += static_cast<u64>(VSM::kTotalPageTableEntries) * sizeof(u32);                 // page table
        bytes += physicalPageCount * sizeof(u32);                                             // meta table
        bytes += static_cast<u64>(VSM::kTotalHPBEntries) * sizeof(u32);                       // HPB
        bytes += static_cast<u64>(kRequestHeaderUints + 4 * VSM::kMaxRequests) * sizeof(u32);
        bytes += (kFreeListHeaderUints + 2 * physicalPageCount) * sizeof(u32);
        bytes += static_cast<u64>(VSM::kMaxCasters) * sizeof(VSM::CullInstance);
        bytes += static_cast<u64>(VSM::kMaxDrawInstances) * sizeof(VSM::DrawInstance);
        bytes += kLocalBufferBytes; // local-light layer buffer (issue #703)
        return bytes;
    }

    // -------------------------------------------------------------------------
    // Step 0 — clip projections
    // -------------------------------------------------------------------------

    bool VirtualShadowMap::BoundsReachClipLevel(const glm::mat4& viewProjection,
                                                const glm::vec3& boundsMin,
                                                const glm::vec3& boundsMax)
    {
        glm::vec3 ndcMin(std::numeric_limits<f32>::max());
        glm::vec3 ndcMax(std::numeric_limits<f32>::lowest());
        for (i32 corner = 0; corner < 8; ++corner)
        {
            const glm::vec4 world((corner & 1) != 0 ? boundsMax.x : boundsMin.x,
                                  (corner & 2) != 0 ? boundsMax.y : boundsMin.y,
                                  (corner & 4) != 0 ? boundsMax.z : boundsMin.z, 1.0f);
            const glm::vec4 clipPos = viewProjection * world;
            // Orthographic, so w is a constant 1 — this cannot divide by
            // anything near zero the way a perspective VP could.
            const glm::vec3 ndc(clipPos / clipPos.w);
            ndcMin = glm::min(ndcMin, ndc);
            ndcMax = glm::max(ndcMax, ndc);
        }
        return glm::all(glm::lessThanEqual(ndcMin, glm::vec3(1.0f))) &&
               glm::all(glm::greaterThanEqual(ndcMax, glm::vec3(-1.0f)));
    }

    bool VirtualShadowMap::BoundsReachLocalLayer(const VSM::LocalLight& layer, const glm::vec3& boundsMin,
                                                 const glm::vec3& boundsMax)
    {
        // GLSL twin: the reach half of VSM_CullLocalCasters.comp, test for test.
        if (layer.Params.w < 0.5f)
            return false; // the layer serves no light this frame
        const glm::vec3 lightPos(layer.PositionRange);
        const glm::vec3 delta = glm::clamp(lightPos, boundsMin, boundsMax) - lightPos;
        if (glm::dot(delta, delta) > layer.PositionRange.w * layer.PositionRange.w)
            return false;
        // Perspective, so no divide: a corner behind the light has w < 0 and a
        // divide would fold it back in front. Outcodes on the clip coordinates
        // reject only a box wholly beyond one plane, which every corner agrees on.
        bool outsideLeft = true;
        bool outsideRight = true;
        bool outsideBottom = true;
        bool outsideTop = true;
        bool outsideNear = true;
        bool outsideFar = true;
        for (i32 corner = 0; corner < 8; ++corner)
        {
            const glm::vec4 c = layer.ViewProjection * glm::vec4((corner & 1) != 0 ? boundsMax.x : boundsMin.x,
                                                                 (corner & 2) != 0 ? boundsMax.y : boundsMin.y,
                                                                 (corner & 4) != 0 ? boundsMax.z : boundsMin.z, 1.0f);
            outsideLeft = outsideLeft && c.x < -c.w;
            outsideRight = outsideRight && c.x > c.w;
            outsideBottom = outsideBottom && c.y < -c.w;
            outsideTop = outsideTop && c.y > c.w;
            outsideNear = outsideNear && c.z < -c.w;
            outsideFar = outsideFar && c.z > c.w;
        }
        return !(outsideLeft || outsideRight || outsideBottom || outsideTop || outsideNear || outsideFar);
    }

    u32 VirtualShadowMap::LocalLayerReceiverResolution(const VSM::LocalLight& layer, const glm::vec3& boundsMin,
                                                       const glm::vec3& boundsMax,
                                                       const glm::vec3& cameraPositionRelative, f32 detailBias)
    {
        const glm::vec3 centre = (boundsMin + boundsMax) * 0.5f;
        const i32 mip = SelectLocalMip(glm::length(centre - cameraPositionRelative),
                                       glm::length(centre - glm::vec3(layer.PositionRange)), detailBias);
        return VSM::kLocalVirtualResolution >> static_cast<u32>(mip);
    }

    u32 VirtualShadowMap::SanitizeResolution(u32 requested)
    {
        // A pool that is not a whole number of pages leaves a partial page at the
        // edge, and the allocator has no way to express "half a page" -- it would
        // hand out a physical page whose texels run off the end of the texture.
        constexpr u32 kMin = 1024;
        constexpr u32 kMax = 8192;
        const u32 clamped = std::clamp(requested, kMin, kMax);
        return (clamped / VSM::kPageSize) * VSM::kPageSize;
    }

    i32 VirtualShadowMap::SelectClipLevel(f32 distanceToCamera, f32 clip0HalfExtent, f32 bias)
    {
        // GLSL twin: vsmClipLevelForDistance in include/VirtualShadowCommon.glsl.
        // Level L covers clip0HalfExtent * 2^L, so the level whose texels are about
        // a screen pixel at distance d is ceil(log2(d / clip0HalfExtent)).
        const f32 scaled = std::max(distanceToCamera * std::max(bias, 1e-4f), 1e-4f) /
                           std::max(clip0HalfExtent, 1e-4f);
        const auto level = static_cast<i32>(std::ceil(std::log2(std::max(scaled, 1e-4f))));
        return std::clamp(level, 0, static_cast<i32>(VSM::kClipLevels) - 1);
    }

    bool VirtualShadowMap::WorldPointToWrappedPage(const VSM::ClipProjection& clip,
                                                   const glm::vec3& worldPosRelative,
                                                   glm::ivec2& outWrappedPage)
    {
        const glm::vec4 clipPos = clip.ViewProjection * glm::vec4(worldPosRelative, 1.0f);
        const glm::vec3 ndc = glm::vec3(clipPos) / clipPos.w;
        const glm::vec2 uv = glm::vec2(ndc) * 0.5f + 0.5f;
        if (uv.x < 0.0f || uv.x >= 1.0f || uv.y < 0.0f || uv.y >= 1.0f || ndc.z < -1.0f || ndc.z > 1.0f)
            return false;

        constexpr i32 kRes = static_cast<i32>(VSM::kPageTableResolution);
        const glm::ivec2 virtualPage = glm::clamp(glm::ivec2(glm::floor(uv * static_cast<f32>(kRes))),
                                                  glm::ivec2(0), glm::ivec2(kRes - 1));
        outWrappedPage = (virtualPage + clip.PageOffset) & glm::ivec2(kRes - 1);
        return true;
    }

    void VirtualShadowMap::BuildClipProjections(const glm::vec3& lightDirection,
                                                const glm::vec3& cameraPositionRelative,
                                                const VirtualShadowMapSettings& settings,
                                                const std::array<glm::ivec2, VSM::kClipLevels>& prevOrigins,
                                                bool fullInvalidate,
                                                std::array<VSM::ClipProjection, VSM::kClipLevels>& outClips,
                                                std::array<glm::ivec2, VSM::kClipLevels>& outOrigins)
    {
        const glm::vec3 forward = glm::normalize(lightDirection);

        // A basis derived deterministically from the light direction ALONE. If it
        // depended on anything per-frame, every cached page would shear under it.
        const glm::vec3 upHint = (std::abs(forward.y) > 0.99f) ? glm::vec3(1.0f, 0.0f, 0.0f)
                                                               : glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::mat4 lightView = glm::lookAt(glm::vec3(0.0f), forward, upHint);
        const glm::vec3 lightRight(lightView[0][0], lightView[1][0], lightView[2][0]);
        const glm::vec3 lightUp(lightView[0][1], lightView[1][1], lightView[2][1]);

        // Light-space XY of the camera. Z is deliberately unused: the depth range
        // is anchored to the render ORIGIN, not to the camera. That is what keeps a
        // cached page's stored depth meaningful after the camera moves along the
        // light axis, and what makes every clip level agree on a world point's
        // depth -- which is what stops a seam forming at a clip-level boundary.
        const f32 cameraLightX = glm::dot(lightRight, cameraPositionRelative);
        const f32 cameraLightY = glm::dot(lightUp, cameraPositionRelative);

        const f32 depthRange = std::max(settings.DepthRange, 1.0f);
        const f32 clip0HalfExtent = std::max(settings.Clip0HalfExtent, 0.01f);
        constexpr i32 kRes = static_cast<i32>(VSM::kPageTableResolution);

        for (u32 level = 0; level < VSM::kClipLevels; ++level)
        {
            const f32 halfExtent = clip0HalfExtent * std::exp2(static_cast<f32>(level));
            const f32 extent = halfExtent * 2.0f;
            // Exactly kPageTableResolution pages span the level, so snapping the
            // frustum's lower-left corner to a page multiple snaps every page
            // boundary with it -- the invariant the whole cache rests on.
            const f32 pageWorldSize = extent / static_cast<f32>(kRes);

            const auto originX = static_cast<i32>(std::floor((cameraLightX - halfExtent) / pageWorldSize));
            const auto originY = static_cast<i32>(std::floor((cameraLightY - halfExtent) / pageWorldSize));

            const f32 minX = static_cast<f32>(originX) * pageWorldSize;
            const f32 minY = static_cast<f32>(originY) * pageWorldSize;

            auto& clip = outClips[level];
            clip.ViewProjection =
                glm::ortho(minX, minX + extent, minY, minY + extent, -depthRange, depthRange) * lightView;
            clip.HalfExtent = halfExtent;
            clip.TexelWorldSize = extent / static_cast<f32>(VSM::kVirtualResolution);

            const glm::ivec2 origin(originX, originY);
            const glm::ivec2 previous = fullInvalidate ? origin : prevOrigins[level];

            clip.PageOffset = glm::ivec2(PositiveMod(originX, kRes), PositiveMod(originY, kRes));
            clip.PrevPageOffset = glm::ivec2(PositiveMod(previous.x, kRes), PositiveMod(previous.y, kRes));
            // Saturated: a move of a whole table or more frees everything anyway,
            // and clamping keeps the shader's per-axis comparison in i32 range.
            clip.PageDelta = glm::clamp(origin - previous, glm::ivec2(-kRes), glm::ivec2(kRes));

            outOrigins[level] = origin;
        }
    }

    void VirtualShadowMap::BeginFrame(const glm::vec3& lightDirection, const glm::vec3& cameraPositionRelative,
                                      const glm::vec3& renderOrigin, bool directionalEnabled)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsActive())
            return;

        // Normalizing a zero vector yields NaN, and a NaN light direction poisons
        // every clip projection and therefore every page the marker requests.
        // A scene with local lights but NO directional one reaches here now
        // (issue #703 relaxed the caller's gate so the layers still get built),
        // so the degenerate input is a real path rather than a defensive branch.
        const f32 directionLength = glm::length(lightDirection);
        const glm::vec3 forward = (directionLength > 1.0e-6f) ? (lightDirection / directionLength)
                                                              : glm::vec3(0.0f, -1.0f, 0.0f);

        // A change to either re-anchors light space, so every cached page is stale.
        constexpr f32 kDirectionEpsilon = 0.99999f;
        if (glm::dot(forward, m_PrevLightDirection) < kDirectionEpsilon ||
            glm::any(glm::notEqual(renderOrigin, m_PrevRenderOrigin, 0.0f)))
        {
            m_FullInvalidate = true;
        }

        BuildClipProjections(forward, cameraPositionRelative, m_Settings, m_PrevOrigins, m_FullInvalidate,
                             m_Globals.Clips, m_CurrOrigins);

        // The rasterizer flavour of each clip projection (ADR 0011 (59)). Derived
        // HERE and not inside BuildClipProjections deliberately: that function is
        // the one the contract tests drive, and reaching into the backend seam
        // from it would make its output depend on which RHI happens to be up.
        for (auto& clip : m_Globals.Clips)
            clip.ViewProjectionRaster = RHI::AdjustProjectionForBackend(clip.ViewProjection);

        m_Globals.LightDirection = glm::vec4(forward, 0.0f);
        m_Globals.CameraPosition = glm::vec4(cameraPositionRelative, 0.0f);
        // The receiver bias (.z, .w) arrives through SetSamplingParams.
        m_Globals.Params0 = glm::vec4(std::max(m_Settings.Clip0HalfExtent, 0.01f),
                                      std::max(m_Settings.ClipSelectionBias, 0.01f), m_Globals.Params0.z,
                                      m_Globals.Params0.w);
        // Softness / max distance are owned by ShadowSettings and arrive through
        // SetSamplingParams; preserve whatever it last wrote.
        m_Globals.Params1 = glm::vec4(m_Globals.Params1.x, m_Globals.Params1.y,
                                      static_cast<f32>(m_PhysicalResolution),
                                      static_cast<f32>(m_PhysicalPageTableResolution));
        m_Globals.Params2 = glm::ivec4(1, m_Settings.DebugMode, m_FullInvalidate ? 1 : 0,
                                       m_Globals.Params2.w + 1);
        // Local-light counts are published by EndLocalLights (which runs earlier
        // in the frame, during shadow setup); only the two flags and the biases
        // belong to this frame's globals rebuild.
        m_Globals.Params4 = glm::ivec4(AreLocalLightsActive() ? 1 : 0, m_Globals.Params4.y,
                                       m_Globals.Params4.z, directionalEnabled ? 1 : 0);
        // FINITE, then floored: std::max passes a NaN through, and the marker,
        // the sampler and the CPU twin (GetLocalDetailBias) would all select a
        // mip from it. A non-finite setting takes the default.
        const f32 localDetailBias = std::isfinite(m_Settings.LocalDetailBias)
                                        ? std::max(m_Settings.LocalDetailBias, 0.01f)
                                        : VirtualShadowMapSettings{}.LocalDetailBias;
        m_Globals.Params5 = glm::vec4(localDetailBias, m_Globals.Params5.y, 0.0f, 0.0f);

        m_PrevLightDirection = forward;
        m_PrevRenderOrigin = renderOrigin;
    }

    void VirtualShadowMap::SetSamplingParams(f32 softness, f32 maxShadowDistance, f32 depthBiasTexels, f32 normalBias,
                                             f32 localDepthBiasTexels)
    {
        m_Globals.Params1.x = softness;
        m_Globals.Params1.y = maxShadowDistance;
        // Non-finite or negative is no bias, never a negative one: a bias that
        // lost its sign shadows every surface by its own depth.
        const auto bias = [](f32 value)
        { return std::isfinite(value) ? std::max(value, 0.0f) : 0.0f; };
        m_Globals.Params0.z = bias(depthBiasTexels);
        m_Globals.Params0.w = bias(normalBias);
        m_Globals.Params5.y = bias(localDepthBiasTexels);
    }

    // -------------------------------------------------------------------------
    // Local lights — the layer pool (issue #703)
    // -------------------------------------------------------------------------

    i32 VirtualShadowMap::SelectLocalMip(f32 distanceToCamera, f32 distanceToLight, f32 bias)
    {
        // GLSL twin: vsmLocalMipForDistances in include/VirtualShadowCommon.glsl.
        // The derivation is written out there; the short version is that it makes
        // a local face's texel the same world size as a directional texel at the
        // same distance from the camera, so the two techniques' sharpness matches
        // and neither needs to know the screen resolution.
        // The bias MULTIPLIES the numerator, matching SelectClipLevel's direction:
        // > 1 is coarser and cheaper. See the GLSL twin for why that is worth
        // spelling out.
        const f32 ratio = (static_cast<f32>(VSM::kLocalVirtualResolution) *
                           std::max(distanceToCamera, 1.0e-4f) * std::max(bias, 1.0e-4f)) /
                          (static_cast<f32>(VSM::kVirtualResolution) * std::max(distanceToLight, 1.0e-4f));
        const auto mip = static_cast<i32>(std::ceil(std::log2(std::max(ratio, 1.0e-4f))));
        return std::clamp(mip, 0, static_cast<i32>(VSM::kLocalMipCount) - 1);
    }

    u32 VirtualShadowMap::SelectCubeFace(const glm::vec3& direction)
    {
        // Mirrors vsmCubeFace / PBRCommon's atlasCubeFace. All three must agree:
        // the marker picks the face to request, the sampler picks the face to
        // read, and a disagreement puts the sample on a face nobody backed —
        // which reads as an unshadowed quadrant, not as an error.
        const glm::vec3 a = glm::abs(direction);
        if (a.x >= a.y && a.x >= a.z)
            return (direction.x > 0.0f) ? 0u : 1u;
        if (a.y >= a.z)
            return (direction.y > 0.0f) ? 2u : 3u;
        return (direction.z > 0.0f) ? 4u : 5u;
    }

    u32 VirtualShadowMap::LocalMipOffset(u32 mip)
    {
        // GLSL twin: vsmLocalMipOffset. Same loop-free table treatment as the
        // directional HPB offsets, and for the same reason.
        constexpr std::array<u32, VSM::kLocalMipCount> kOffsets{ 0u, 1024u, 1280u, 1344u, 1360u, 1364u };
        return kOffsets[std::min(mip, VSM::kLocalMipCount - 1u)];
    }

    u32 VirtualShadowMap::LocalPageIndex(u32 layer, u32 mip, glm::uvec2 page)
    {
        const u32 clampedMip = std::min(mip, VSM::kLocalMipCount - 1u);
        const u32 mipRes = VSM::kLocalPageTableResolution >> clampedMip;
        return VSM::kTotalVirtualPages + layer * VSM::kLocalPagesPerLayer + LocalMipOffset(clampedMip) +
               page.y * mipRes + page.x;
    }

    void VirtualShadowMap::BuildLocalLightProjections(const LocalLightDesc& desc,
                                                      std::array<glm::mat4, 6>& outViewProjections,
                                                      f32& outNear, f32& outFar)
    {
        const f32 range = std::max(desc.Range, 0.01f);
        const f32 nearPlane = LocalNearPlane(range);
        outNear = nearPlane;
        outFar = range;

        if (desc.IsPoint)
        {
            // 90° cube faces, same axes and same up vectors as
            // ShadowMap::BuildPointLightFaceMatrices — so a light's shadow lands
            // in the same place whichever technique draws it
            // (light-path-photometric-parity.md). Built here in RENDER-RELATIVE
            // space rather than shifted afterwards: the VSM works entirely
            // relative, and a shift applied to a perspective view-projection is
            // not the same operation as building it from a shifted eye.
            const glm::mat4 proj = glm::perspective(glm::radians(90.0f), 1.0f, nearPlane, range);
            for (u32 face = 0; face < 6; ++face)
            {
                outViewProjections[face] =
                    proj * glm::lookAt(desc.PositionRelative, desc.PositionRelative + kCubeFaceForward[face],
                                       kCubeFaceUp[face]);
            }
            return;
        }

        glm::vec3 direction = desc.Direction;
        const f32 length = glm::length(direction);
        direction = (length > 1.0e-6f) ? (direction / length) : glm::vec3(0.0f, 0.0f, -1.0f);

        glm::vec3 up(0.0f, 1.0f, 0.0f);
        if (std::abs(glm::dot(direction, up)) > 0.99f)
            up = glm::vec3(1.0f, 0.0f, 0.0f);

        // Clamped, unlike the atlas builder: a cutoff at or past 90° asks for a
        // >=180° field of view, and glm::perspective answers that with a matrix
        // whose x/y scale is zero or negative. The atlas path produces a garbage
        // tile for the same input; here it would poison a layer's cached pages,
        // so the clamp is worth the one-degree difference at the extreme.
        const f32 fov = glm::radians(std::clamp(desc.OuterCutoffDegrees, 1.0f, 89.0f) * 2.0f);
        outViewProjections[0] = glm::perspective(fov, 1.0f, nearPlane, range) *
                                glm::lookAt(desc.PositionRelative, desc.PositionRelative + direction, up);
        for (u32 face = 1; face < 6; ++face)
            outViewProjections[face] = glm::mat4(1.0f);
    }

    void VirtualShadowMap::LocalLayerPool::BeginFrame()
    {
        ++FrameCounter;
        // Cleared HERE, not at the end of the frame: registration is what sets
        // these, and the GPU consumer (VSM_FreeWrappedPages, via UpdatePages)
        // runs between registration and the next BeginFrame.
        Invalidate.fill(0);
        for (auto& slot : Slots)
            slot.InUse = false;
    }

    void VirtualShadowMap::LocalLayerPool::InvalidateSlot(u32 slotIndex)
    {
        if (slotIndex >= static_cast<sizet>(Slots.Num()))
            return;
        const Slot& slot = Slots[slotIndex];
        for (u32 i = 0; i < slot.Count && (slot.Base + i) < VSM::kMaxLocalLayers; ++i)
            Invalidate[slot.Base + i] = 1u;
    }

    void VirtualShadowMap::LocalLayerPool::Release(u32 slotIndex)
    {
        if (slotIndex >= static_cast<sizet>(Slots.Num()))
            return;

        // Flag the pages BEFORE the layers stop pointing at the slot — the flush
        // is what stops the next owner inheriting a table full of allocated,
        // clean, WRONG pages, which reads as a light whose shadow never updates.
        InvalidateSlot(slotIndex);

        Slot& slot = Slots[slotIndex];
        for (u32 i = 0; i < slot.Count && (slot.Base + i) < VSM::kMaxLocalLayers; ++i)
            Owner[slot.Base + i] = 0;
        if (slot.LightId != 0)
            ByLight.erase(slot.LightId);

        // Not erased from the vector — see the declaration.
        slot = Slot{};
    }

    u32 VirtualShadowMap::LocalLayerPool::Acquire(const LocalLightDesc& desc, bool& outMoved)
    {
        const u32 count = desc.IsPoint ? 6u : 1u;

        u32 slotIndex = kNoLocalSlot;
        if (desc.LightId != 0)
        {
            if (const auto found = ByLight.find(desc.LightId); found != ByLight.end())
            {
                // A light that changed CLASS (spot <-> point) needs a different
                // number of layers, so its run is released and re-taken rather
                // than resized in place — a resized run would overlap whatever
                // sits after it.
                if (Slots[found->second].Count == count)
                    slotIndex = found->second;
                else
                    Release(found->second);
            }
        }

        if (slotIndex == kNoLocalSlot)
        {
            slotIndex = AcquireFreshSlot(desc.LightId, count);
            if (slotIndex == kNoLocalSlot)
            {
                outMoved = false;
                return kNoLocalSlot;
            }
        }

        Slot& slot = Slots[slotIndex];

        // A pose change re-anchors the light's frusta, so every cached page under
        // this slot now means a different world position — the local twin of the
        // directional path's light-direction / render-origin check. Epsilon
        // compares, not ==: these arrive from a transform recomputed every frame,
        // and a last-bit difference must not flush a light's whole cache
        // (cpp-coding-quality.md §2).
        constexpr f32 kPoseEpsilon = 1.0e-4f;
        outMoved = glm::any(glm::greaterThan(glm::abs(slot.Position - desc.PositionRelative),
                                             glm::vec3(kPoseEpsilon))) ||
                   glm::any(glm::greaterThan(glm::abs(slot.Direction - desc.Direction),
                                             glm::vec3(kPoseEpsilon))) ||
                   std::fabs(slot.Range - desc.Range) > kPoseEpsilon ||
                   std::fabs(slot.Cutoff - desc.OuterCutoffDegrees) > kPoseEpsilon ||
                   slot.IsPoint != desc.IsPoint;

        if (outMoved)
        {
            InvalidateSlot(slotIndex);
            slot.Position = desc.PositionRelative;
            slot.Direction = desc.Direction;
            slot.Range = desc.Range;
            slot.Cutoff = desc.OuterCutoffDegrees;
            slot.IsPoint = desc.IsPoint;
        }

        slot.InUse = true;
        slot.LastUsedFrame = FrameCounter;
        return slotIndex;
    }

    u32 VirtualShadowMap::LocalLayerPool::LayerHighWater() const
    {
        u32 highWater = 0;
        for (const auto& slot : Slots)
        {
            if (slot.Count != 0)
                highWater = std::max(highWater, slot.Base + slot.Count);
        }
        return highWater;
    }

    void VirtualShadowMap::LocalLayerPool::Clear()
    {
        Slots.Reset();
        ByLight.clear();
        Owner.fill(0);
        Invalidate.fill(0);
    }

    u32 VirtualShadowMap::LocalLayerPool::AcquireFreshSlot(u64 lightId, u32 count)
    {
        const auto findRun = [this, count]() -> u32
        {
            u32 run = 0;
            for (u32 layer = 0; layer < VSM::kMaxLocalLayers; ++layer)
            {
                run = (Owner[layer] == 0) ? (run + 1) : 0u;
                if (run >= count)
                    return layer + 1 - count;
            }
            return kNoLocalSlot;
        };

        u32 base = findRun();
        if (base == kNoLocalSlot)
        {
            // Evict the least-recently-used slot that is NOT serving a light this
            // frame, then retry once. Only one: evicting a batch would be a
            // bigger hammer than the pressure justifies, and a caller that still
            // cannot fit gets a reportable failure rather than a silently
            // reshuffled pool.
            u32 victim = kNoLocalSlot;
            u64 oldest = ~0ull;
            for (u32 i = 0; i < static_cast<sizet>(Slots.Num()); ++i)
            {
                const Slot& slot = Slots[i];
                if (slot.Count == 0 || slot.InUse)
                    continue;
                if (slot.LastUsedFrame < oldest)
                {
                    oldest = slot.LastUsedFrame;
                    victim = i;
                }
            }
            if (victim == kNoLocalSlot)
                return kNoLocalSlot;
            Release(victim);
            base = findRun();
            if (base == kNoLocalSlot)
                return kNoLocalSlot; // the freed run was too short and not adjacent
        }

        u32 slotIndex = kNoLocalSlot;
        for (u32 i = 0; i < static_cast<sizet>(Slots.Num()); ++i)
        {
            if (Slots[i].Count == 0)
            {
                slotIndex = i;
                break;
            }
        }
        if (slotIndex == kNoLocalSlot)
        {
            slotIndex = static_cast<u32>(Slots.Num());
            Slots.Emplace_GetRef();
        }

        Slot& slot = Slots[slotIndex];
        slot = Slot{};
        slot.LightId = lightId;
        slot.Base = base;
        slot.Count = count;
        // Deliberately NOT the caller's pose: Acquire compares against this to
        // decide whether the light moved, and a FRESH slot must compare as moved
        // so its projections get written and its recycled pages get flushed.
        slot.Range = -1.0f;

        for (u32 i = 0; i < count; ++i)
            Owner[base + i] = static_cast<u16>(slotIndex + 1);
        if (lightId != 0)
            ByLight[lightId] = slotIndex;

        // A recycled run may still hold the previous owner's allocated pages.
        for (u32 i = 0; i < count; ++i)
            Invalidate[base + i] = 1u;

        return slotIndex;
    }

    void VirtualShadowMap::BeginLocalLights()
    {
        if (!IsActive())
            return;

        m_LocalPool.BeginFrame();
        m_LocalHeads.Reset();
        m_LocalLightsStarved = 0;
    }

    i32 VirtualShadowMap::RegisterLocalLight(const LocalLightDesc& desc)
    {
        if (!AreLocalLightsActive() || desc.Range <= 0.0f)
            return -1;

        // A NaN slips through `Range <= 0.0f` — every comparison against NaN is
        // false — and then poisons this light PERMANENTLY, not just for a frame:
        // the projections go non-finite, so every page the layer caches is
        // garbage, and the pose comparison in LocalLayerPool::Acquire can never
        // match again (NaN != NaN), so the slot re-invalidates itself every frame
        // forever. Cheaper to refuse the light (CLAUDE.md -> Conventions: validate
        // any float that can arrive from outside).
        const auto allFinite = [](const glm::vec3& v)
        { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
        if (!std::isfinite(desc.Range) || !std::isfinite(desc.OuterCutoffDegrees) ||
            !allFinite(desc.PositionRelative) || !allFinite(desc.Direction))
        {
            return -1;
        }

        const u32 count = desc.IsPoint ? 6u : 1u;

        bool moved = false;
        const u32 slotIndex = m_LocalPool.Acquire(desc, moved);
        if (slotIndex == kNoLocalSlot)
        {
            ++m_LocalLightsStarved;
            if (!m_LoggedLocalPoolExhausted)
            {
                OLO_CORE_WARN("VirtualShadowMap: local layer pool exhausted ({} layers) — a light this frame "
                              "gets no shadow. Raise VSM::kMaxLocalLayers or reduce shadow-casting local lights",
                              VSM::kMaxLocalLayers);
                m_LoggedLocalPoolExhausted = true;
            }
            return -1;
        }

        const LocalLayerPool::Slot& slot = m_LocalPool.Slots[slotIndex];

        if (moved)
        {
            std::array<glm::mat4, 6> viewProjections{};
            f32 nearPlane = 0.0f;
            f32 farPlane = 0.0f;
            BuildLocalLightProjections(desc, viewProjections, nearPlane, farPlane);

            for (u32 i = 0; i < count; ++i)
            {
                VSM::LocalLight& layer = m_LocalLayers[slot.Base + i];
                layer.ViewProjection = viewProjections[i];
                // Derived here and not inside BuildLocalLightProjections for the
                // same reason the clip projections are: that function is what the
                // contract tests drive, and reaching into the backend seam from it
                // would make its output depend on which RHI happens to be up.
                layer.ViewProjectionRaster = RHI::AdjustProjectionForBackend(viewProjections[i]);
                layer.PositionRange = glm::vec4(desc.PositionRelative, desc.Range);
                layer.Params = glm::vec4(nearPlane, farPlane, static_cast<f32>(i),
                                         desc.IsPoint ? VSM::kLocalKindPoint : VSM::kLocalKindSpot);
            }
        }

        m_LocalHeads.Add((slot.Base << 1) | (desc.IsPoint ? 1u : 0u));
        return static_cast<i32>(slot.Base);
    }

    void VirtualShadowMap::EndLocalLights()
    {
        if (!IsActive())
            return;

        // A light that stopped casting keeps its slot (so it keeps its cached
        // pages if it starts again) but must stop being marked, culled and
        // rasterized. Zeroing the layer's KIND is what takes it out of all three:
        // the marker walks b_LocalLightHead, which no longer names it, and the
        // cull skips a layer whose kind is unused.
        for (const auto& slot : m_LocalPool.Slots)
        {
            if (slot.Count == 0)
                continue;
            const f32 kind = !slot.InUse    ? VSM::kLocalKindUnused
                             : slot.IsPoint ? VSM::kLocalKindPoint
                                            : VSM::kLocalKindSpot;
            for (u32 i = 0; i < slot.Count && (slot.Base + i) < VSM::kMaxLocalLayers; ++i)
                m_LocalLayers[slot.Base + i].Params.w = kind;
        }

        m_LocalLayerHighWater = m_LocalPool.LayerHighWater();
        m_Globals.Params4.y = static_cast<i32>(m_LocalHeads.Num());
        m_Globals.Params4.z = static_cast<i32>(m_LocalLayerHighWater);

        UploadLocalLights();
    }

    void VirtualShadowMap::UploadLocalLights()
    {
        if (!m_LocalLights)
            return;

        // The raster mip is GPU-written (atomicMin from the local HPB build) and
        // must start at "coarser than any real mip" for the min to mean anything.
        // Resetting it here — in the upload that runs during shadow SETUP — is
        // what puts it before UpdatePages' HPB build in the frame, which is the
        // only ordering that works: reset it after and every layer rasterizes at
        // mip 0, reset it never and a layer's raster mip decays to whatever the
        // first frame chose.
        std::array<u32, VSM::kMaxLocalLayers> rasterMip{};
        rasterMip.fill(VSM::kLocalMipCount);
        m_LocalLights->SetData(rasterMip.data(), static_cast<u32>(rasterMip.size() * sizeof(u32)),
                               kLocalRasterMipOffset);

        std::array<u32, VSM::kMaxLocalLayers> heads{};
        const auto headCount = static_cast<u32>(std::min<sizet>(static_cast<sizet>(m_LocalHeads.Num()), VSM::kMaxLocalLayers));
        std::copy_n(m_LocalHeads.begin(), headCount, heads.begin());
        m_LocalLights->SetData(heads.data(), static_cast<u32>(heads.size() * sizeof(u32)), kLocalHeadOffset);

        m_LocalLights->SetData(m_LocalPool.Invalidate.data(),
                               static_cast<u32>(m_LocalPool.Invalidate.size() * sizeof(u32)),
                               kLocalInvalidateOffset);

        m_LocalLights->SetData(m_LocalLayers.data(),
                               static_cast<u32>(m_LocalLayers.size() * sizeof(VSM::LocalLight)),
                               kLocalLayersOffset);
    }

    void VirtualShadowMap::AddDynamicInvalidation(const glm::vec3& boundsMin, const glm::vec3& boundsMax,
                                                  u32 clipLevelMask)
    {
        if (!IsActive())
            return;
        AppendBoundedShadowInvalidation(m_PendingInvalidations, boundsMin, boundsMax, kMaxInvalidations, clipLevelMask);
    }

    RHI::ResourceHandle VirtualShadowMap::GetHPBHandle() const
    {
        return m_HPB ? m_HPB->GetRHIHandle() : RHI::NullResource;
    }

    void VirtualShadowMap::BindHPBForDeclaredReader()
    {
        if (m_HPB && ResourcesBelongToCurrentBackend())
        {
            m_HPB->Bind();
            return;
        }
        // The stand-in is made with the other inert buffers, on the render
        // thread (EnsureInertSamplingBindings, from Init when the feature is
        // off). A caller inside a recording item only binds: an item must not
        // create a buffer.
        InertSamplingSet& inert = InertSetForCurrentBackend();
        if (!inert.HPB && !RenderCommand::IsRecordingParallelItem())
            EnsureInertHPB();
        if (inert.HPB)
            inert.HPB->Bind();
    }

    void VirtualShadowMap::EnsureInertHPB()
    {
        InertSamplingSet& inert = InertSetForCurrentBackend();
        if (inert.HPB)
            return;
        inert.HPB = StorageBuffer::Create(sizeof(u32), ShaderBindingLayout::SSBO_VSM_HPB);
        const u32 clean = 0u;
        inert.HPB->SetData(&clean, sizeof(clean));
    }

    VirtualShadowMap::InertSamplingSet& VirtualShadowMap::InertSetForCurrentBackend()
    {
        const auto backend = static_cast<sizet>(Renderer::GetAPI());
        OLO_CORE_ASSERT(backend < m_InertSets.size(), "VirtualShadowMap: backend {} has no stand-in slot", backend);
        return m_InertSets[backend < m_InertSets.size() ? backend : 0u];
    }

    bool VirtualShadowMap::ResourcesBelongToCurrentBackend() const
    {
        return m_ResourceBackend == static_cast<u32>(Renderer::GetAPI());
    }

    void VirtualShadowMap::ReleaseInertSamplingBindings(const RendererAPI::API backend)
    {
        const auto index = static_cast<sizet>(backend);
        if (index < m_InertSets.size())
            m_InertSets[index] = {};
    }

    void VirtualShadowMap::SubmitDynamicInvalidations(std::span<const ShadowMeshCaster> meshCasters,
                                                      std::span<const ShadowSkinnedCaster> skinnedCasters,
                                                      const glm::vec3& renderOrigin)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsActive())
            return;

        const auto boundsOf = [&renderOrigin](const BoundingBox& worldBounds, glm::vec3& outMin, glm::vec3& outMax)
        {
            if (worldBounds.Min.x >= std::numeric_limits<f32>::max())
                return false;
            outMin = worldBounds.Min - renderOrigin;
            outMax = worldBounds.Max - renderOrigin;
            return true;
        };

        // Skinned casters animate by definition — always invalidate, where they
        // are now AND where they were last frame, so one that stopped casting
        // or jumped does not leave its old silhouette in a clean page.
        m_SkinnedFootprints.SetNum(static_cast<i64>(skinnedCasters.size()), EAllowShrinking::No);
        for (sizet i = 0; i < skinnedCasters.size(); ++i)
        {
            auto& footprint = m_SkinnedFootprints[static_cast<i64>(i)];
            footprint.Valid = boundsOf(skinnedCasters[i].WorldBounds, footprint.Min, footprint.Max);
        }
        ForEachSkinnedCasterInvalidation(
            std::span<const SkinnedShadowFootprint>(m_PrevSkinnedFootprints.GetData(), static_cast<sizet>(m_PrevSkinnedFootprints.Num())),
            std::span<const SkinnedShadowFootprint>(m_SkinnedFootprints.GetData(), static_cast<sizet>(m_SkinnedFootprints.Num())),
            m_SkinnedFootprintScratch, [this](const glm::vec3& boundsMin, const glm::vec3& boundsMax)
            { AddDynamicInvalidation(boundsMin, boundsMax); });
        std::swap(m_PrevSkinnedFootprints, m_SkinnedFootprints);

        // Static casters: a pose that differs from the same index last frame is a
        // mover. The SWEPT bounds (previous UNION current) are what gets
        // invalidated — invalidating only the new position leaves the object's old
        // silhouette baked into a page nobody will redraw, which is the classic
        // "the shadow stayed behind" artefact.
        for (sizet i = 0; i < meshCasters.size(); ++i)
        {
            const auto& caster = meshCasters[i];
            glm::vec3 boundsMin{};
            glm::vec3 boundsMax{};
            const bool hasBounds = boundsOf(caster.WorldBounds, boundsMin, boundsMax);

            const bool isNew = i >= static_cast<sizet>(m_PrevCasterPoses.Num());
            const bool moved = isNew || std::memcmp(&m_PrevCasterPoses[i].Transform, &caster.transform,
                                                    sizeof(glm::mat4)) != 0;
            if (moved && hasBounds)
            {
                glm::vec3 sweptMin = boundsMin;
                glm::vec3 sweptMax = boundsMax;
                if (!isNew && m_PrevCasterPoses[i].HasBounds)
                {
                    sweptMin = glm::min(sweptMin, m_PrevCasterPoses[i].BoundsMin);
                    sweptMax = glm::max(sweptMax, m_PrevCasterPoses[i].BoundsMax);
                }
                AddDynamicInvalidation(sweptMin, sweptMax);
            }
        }

        // A caster that VANISHED still owns pages. The loop above walks the
        // casters that ARE here, so it can never reach one that was deleted or
        // had its shadow casting turned off — and a page cache has no other
        // reason to redraw the region it was rasterized into, so its silhouette
        // sits there until something else happens to evict it.
        //
        // Only the dropped TAIL needs this: the list is compared positionally, so
        // removing a caster from the middle shifts every later one and those
        // already read as moved. Trimming without invalidating is the one case
        // that leaves no trace at all.
        for (sizet i = meshCasters.size(); i < static_cast<sizet>(m_PrevCasterPoses.Num()); ++i)
        {
            const auto& gone = m_PrevCasterPoses[i];
            if (gone.HasBounds)
                AddDynamicInvalidation(gone.BoundsMin, gone.BoundsMax);
        }

        m_PrevCasterPoses.SetNum(static_cast<i64>(meshCasters.size()), EAllowShrinking::No);
        for (sizet i = 0; i < meshCasters.size(); ++i)
        {
            auto& pose = m_PrevCasterPoses[i];
            pose.Transform = meshCasters[i].transform;
            pose.HasBounds = boundsOf(meshCasters[i].WorldBounds, pose.BoundsMin, pose.BoundsMax);
        }
    }

    // -------------------------------------------------------------------------
    // Steps 1-6 — page management
    // -------------------------------------------------------------------------

    void VirtualShadowMap::BindWorkingSet()
    {
        m_GlobalsUBO->SetData(&m_Globals, VSM::GlobalsUBO::GetSize());
        m_GlobalsUBO->Bind();

        m_PageTable->Bind();
        m_MetaTable->Bind();
        m_HPB->Bind();
        m_Requests->Bind();
        m_FreePages->Bind();
        m_Invalidations->Bind();
        m_CullInstances->Bind();
        m_DrawInstances->Bind();
        m_DrawCommands->Bind();
        m_LocalLights->Bind();
        m_StatsBuffers[m_StatsWriteIndex]->Bind();
        // The GPU readback-stats channel (issue #721). Bound HERE rather than at
        // each publishing kernel because this is the one function every VSM
        // dispatch already goes through, and the eleven binds above are exactly
        // the kind of wholesale re-bind that can leave a frame-level bind stale.
        GPUReadbackStats::BindForDispatch();
    }

    void VirtualShadowMap::BindPhysicalPoolImage() const
    {
        // Image unit 0, through the heap seam rather than RenderCommand directly
        // (issue #691 — the RHI boundary ratchet counts raw facade bind
        // sites, and this is the sanctioned spelling).
        //
        // MUST BE CALLED WITH THE CONSUMING SHADER ALREADY BOUND.
        // Bindless raster programs consume a heap image on GL; unconverted
        // programs and other backends consume image unit 0. The shared physical-image include
        // declares the matching route, so this publishes the offset or binds
        // the real image according to that consuming program.
        HeapBinding::BindImageOrOffset(0, m_PhysicalPool, 0, false, 0, RHI::Access::StorageReadWrite,
                                       RHI::Format::R32UInt, RHI::HeapSlotLifetime::Persistent);
        // Mesh/skinned/VG consumers issue raw draws, without CommandDispatch's
        // offset flush. Publish before those draws as well as family draws.
        // Slot-based Vulkan recording must not allocate a heap UBO in a fork.
        if (Shader::IsBoundProgramBindless())
            HeapBinding::FlushOffsets();
    }

    void VirtualShadowMap::DispatchKernel(const Ref<ComputeShader>& shader, u32 threadCount, u32 groupSize) const
    {
        if (!shader || threadCount == 0)
            return;
        shader->Bind();
        RenderCommand::DispatchCompute(DivideRoundUp(threadCount, groupSize), 1, 1);
        // Every VSM kernel feeds the next one through SSBOs, and several also
        // touch the physical pool image, so the barrier is the same everywhere.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::ShaderImageAccess);
    }

    void VirtualShadowMap::UpdatePages()
    {
        OLO_PROFILE_FUNCTION();

        if (!IsActive())
            return;

        // The buffer being READ this frame is the one written last frame, so the
        // readback never waits on work still in flight.
        ReadbackStatistics();
        m_StatsWriteIndex ^= 1u;
        m_StatsBuffers[m_StatsWriteIndex]->ClearData();

        // Dynamic-caster bounds gathered since the last shadow pass.
        const auto invalidationCount =
            static_cast<u32>(std::min<sizet>(static_cast<sizet>(m_PendingInvalidations.Num()) / 2, kMaxInvalidations));
        {
            const glm::uvec4 header(invalidationCount, 0u, 0u, 0u);
            RenderCommand::UploadBufferSubData(m_Invalidations->GetRHIHandle(), 0, sizeof(header), &header);
            if (invalidationCount > 0)
            {
                RenderCommand::UploadBufferSubData(m_Invalidations->GetRHIHandle(), sizeof(glm::vec4),
                                                   invalidationCount * 2 * sizeof(glm::vec4),
                                                   m_PendingInvalidations.GetData());
            }
        }
        m_PendingInvalidations.Reset();

        BindWorkingSet();

        // 1. Release the slots the clip frusta scrolled onto, plus every layer a
        //    light moved out from under. One dispatch over the WHOLE table:
        //    the kernel forks on the index, so local pages cannot be forgotten
        //    here the way a second dispatch could be.
        DispatchKernel(m_FreeWrappedShader, VSM::kTotalPageTableEntries, 64);

        // 2. Re-dirty resident pages a dynamic caster moved through.
        //
        // The pass block is filled EXPLICITLY here, unlike before issue #703.
        // This dispatch runs before the HPB loop, so whatever the block held was
        // left by the PREVIOUS frame's cull or raster — which was harmless while
        // the kernel read nothing from it, and is a garbage domain selector now
        // that it does.
        if (invalidationCount > 0 && m_InvalidateShader)
        {
            VSM::PassUBO pass{};
            pass.Params.y = 0u; // directional domain
            m_PassUBO->SetData(&pass, VSM::PassUBO::GetSize());
            m_PassUBO->Bind();

            m_InvalidateShader->Bind();
            RenderCommand::DispatchCompute(invalidationCount * VSM::kClipLevels, 1, 1);
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);

            // 2b. The same, over the local layers a mover passed through. Without
            //     it a lamp's cached pages keep the object's OLD silhouette and
            //     its shadow trails behind it — the "shadow stayed behind"
            //     artefact, which reads as an animation or transform-sync bug.
            if (AreLocalLightsActive() && m_LocalLayerHighWater > 0)
            {
                pass.Params.y = 1u; // local domain
                pass.Params.z = m_LocalLayerHighWater;
                m_PassUBO->SetData(&pass, VSM::PassUBO::GetSize());
                m_PassUBO->Bind();

                m_InvalidateShader->Bind();
                // TWO DIMENSIONS, not one flattened count. The product is up to
                // kMaxInvalidations x kMaxLocalLayers = 262,144 work groups, and
                // the GL 4.6 / Vulkan guaranteed minimum for a single dimension of
                // GL_MAX_COMPUTE_WORK_GROUP_COUNT is 65,535. Flattened, a
                // conforming implementation at the minimum REJECTS the dispatch —
                // and the failure is silent in the frame: every local invalidation
                // that frame is dropped, so movers trail their shadows again, on
                // that hardware only. This box (NVIDIA, ~2^31 per axis) would
                // never have shown it.
                //
                // Split, each axis is bounded by its own budget (1024 and 256) and
                // both are two orders of magnitude inside the guarantee. The
                // directional twin above needs no such care: it is bounded by
                // kClipLevels = 16.
                RenderCommand::DispatchCompute(invalidationCount, m_LocalLayerHighWater, 1);
                RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);
            }
        }

        const u32 physicalPageCount = m_PhysicalPageTableResolution * m_PhysicalPageTableResolution;

        // 3./4. Build the free lists, then back every pending request.
        DispatchKernel(m_FindFreeShader, physicalPageCount, 64);
        DispatchKernel(m_AllocateShader, VSM::kMaxRequests, 64);

        // 5. Clear only the pages that will be redrawn — one workgroup per page.
        if (m_ClearPagesShader)
        {
            // Shader FIRST, then the image. HeapBinding::BindImageOrOffset forks on
            // the program IN FLIGHT, so binding the image before the shader would
            // ask the question of whichever program happened to be bound last —
            // and if that one were bindless the seam would stage an offset and
            // issue no bind, silently dropping every write. Bound in this order
            // the fork sees a VSM shader, which is slot-declared
            // (`layout(r32ui, binding = 0)`), takes the fallback and really binds.
            m_ClearPagesShader->Bind();
            BindPhysicalPoolImage();
            RenderCommand::DispatchCompute(physicalPageCount, 1, 1);
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::ShaderImageAccess);
        }

        // 6. The dirty-flag pyramid, one dispatch per mip (a cross-workgroup
        //    reduction needs a real barrier between levels).
        for (u32 mip = 0; mip < VSM::kHPBMipCount; ++mip)
        {
            VSM::PassUBO pass{};
            pass.Params.x = mip;
            pass.Params.y = 0u; // directional domain
            m_PassUBO->SetData(&pass, VSM::PassUBO::GetSize());
            m_PassUBO->Bind();

            const u32 mipRes = VSM::kPageTableResolution >> mip;
            DispatchKernel(m_BuildHPBShader, mipRes * mipRes * VSM::kClipLevels, 64);
        }

        // 6b. The same pyramid per local layer (issue #703). Its mip 0 does more
        //     than the directional one — it GATHERS across the layer's six
        //     page-table mips and, in the same pass, atomicMins the layer's raster
        //     mip. Both products come out of the one sweep because both are
        //     answers to "what is dirty in this layer", and computing them apart
        //     would be two reads of the same 1365 entries.
        if (AreLocalLightsActive() && m_LocalLayerHighWater > 0)
        {
            for (u32 mip = 0; mip < VSM::kLocalMipCount; ++mip)
            {
                VSM::PassUBO pass{};
                pass.Params.x = mip;
                pass.Params.y = 1u; // local domain
                pass.Params.z = m_LocalLayerHighWater;
                m_PassUBO->SetData(&pass, VSM::PassUBO::GetSize());
                m_PassUBO->Bind();

                const u32 mipRes = VSM::kLocalPageTableResolution >> mip;
                DispatchKernel(m_BuildHPBShader, mipRes * mipRes * m_LocalLayerHighWater, 64);
            }
        }
    }

    // -------------------------------------------------------------------------
    // Step 7 — cull + raster
    // -------------------------------------------------------------------------

    bool VirtualShadowMap::RenderCasters(std::span<const ShadowMeshCaster> meshCasters,
                                         std::span<const ShadowSkinnedCaster> skinnedCasters,
                                         const glm::vec3& renderOrigin,
                                         const BoneUploader& uploadBones,
                                         const ExternalCasterRenderer& renderExternalCasters,
                                         const ExternalCasterRenderer& renderExternalLocalCasters)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsActive() || !m_RasterFramebuffer.IsValid())
            return false;
        // An external caster route (virtual geometry, issue #1149) is reason
        // enough to open the raster scope on its own. Before it existed a scene
        // whose only shadow casters were virtualized simply returned here, which
        // is the same shape of silent hole ShadowRenderPass's CSM cascade gate
        // had for exactly the same reason.
        const bool haveExternal = static_cast<bool>(renderExternalCasters) || static_cast<bool>(renderExternalLocalCasters);
        if (meshCasters.empty() && skinnedCasters.empty() && !haveExternal)
            return false;

        // ---- Batch the static casters by (VAO, index range, cull mode) --------
        // Same key as ShadowRenderPass's CSM path: casters sharing it read the
        // same submesh, so they collapse into one instanced indirect draw.
        m_Batches.Reset();
        m_CullInput.Reset();
        m_BatchLookup.clear();

        const auto batchKeyOf = [](const ShadowMeshCaster& caster, RHI::ResourceHandle drawVao)
        {
            return BatchKey{ (static_cast<u64>(drawVao.Generation) << 32) | drawVao.Index,
                             caster.indexCount, caster.baseIndex, caster.twoSided };
        };

        // With local lights on, each batch needs TWO indirect commands out of the
        // one kMaxBatches-long command buffer — the directional one at index b
        // and the local one at batchCount + b. Halving the batch cap is what
        // keeps that in bounds without growing the buffer for the far commoner
        // directional-only case.
        const bool localActive = AreLocalLightsActive() && m_LocalLayerHighWater > 0;
        const u32 batchCap = localActive ? (VSM::kMaxBatches / 2) : VSM::kMaxBatches;

        for (const auto& caster : meshCasters)
        {
            const RHI::ResourceHandle drawVao = caster.shadowVaoID.IsValid() ? caster.shadowVaoID : caster.vaoID;
            if (!drawVao.IsValid() || caster.indexCount == 0)
                continue;

            const auto [slot, inserted] =
                m_BatchLookup.try_emplace(batchKeyOf(caster, drawVao), static_cast<u32>(m_Batches.Num()));
            if (inserted)
            {
                if (static_cast<sizet>(m_Batches.Num()) >= batchCap)
                {
                    // Over budget: forget the tentative mapping so the second
                    // pass skips this caster, exactly as the old scan did.
                    m_BatchLookup.erase(slot->first);
                    continue;
                }
                m_Batches.Add({ drawVao, caster.indexCount, caster.baseIndex, caster.twoSided, 0, 0 });
            }
            m_Batches[slot->second].CasterCount += 1;
        }

        if (m_Batches.IsEmpty() && skinnedCasters.empty() && !haveExternal)
            return false;

        // Each batch's compacted run is sized EXACTLY casterCount * clipLevels, so
        // the cull's per-batch counter cannot overflow it — which is why the
        // shader's overflow branch is a tripwire rather than a real path.
        u32 runCursor = 0;
        for (auto& batch : m_Batches)
        {
            batch.RunBase = runCursor;
            runCursor += batch.CasterCount * VSM::kClipLevels;
        }

        // Skinned casters are CPU-scheduled (their bone palette is per-caster, so
        // they cannot share an instanced batch) and take the tail of the same
        // buffer. Reserving from the end keeps the cull's region contiguous.
        u32 skinnedReserve = static_cast<u32>(skinnedCasters.size()) * VSM::kClipLevels;
        bool meshCastersFit = true;
        if (runCursor + skinnedReserve > VSM::kMaxDrawInstances)
        {
            if (!m_LoggedDrawBudgetExhausted)
            {
                OLO_CORE_WARN("VirtualShadowMap: draw-instance budget exhausted ({} needed, {} available) — "
                              "MESH and skinned casters are dropped this frame; raise "
                              "VSM::kMaxDrawInstances or reduce shadow casters",
                              runCursor + skinnedReserve, VSM::kMaxDrawInstances);
                m_LoggedDrawBudgetExhausted = true;
            }
            // The MESH casters are what this budget sizes, so they are what it
            // drops. An external route (virtual geometry, issue #1149) brings its
            // own command stream and its own budget and is not implicated — a
            // bare `return false` here used to take it down too, under a warning
            // that named only mesh casters, which is the shape of "silently
            // dropped work with a misleading explanation" the budgets above
            // exist to avoid.
            if (!haveExternal)
                return false;
            meshCastersFit = false;
        }
        if (!meshCastersFit)
        {
            // Drop the mesh half wholesale rather than half-scheduling it: the
            // cull, the batch rasters and the skinned run all index the same
            // over-subscribed buffer, so anything short of clearing all three
            // leaves one of them reading a run it does not own.
            m_Batches.Reset();
            m_BatchLookup.clear();
            m_CullInput.Reset();
            runCursor = 0;
            skinnedReserve = 0;
        }
        const u32 skinnedBase = runCursor;
        runCursor += skinnedReserve;

        // ---- Local-light runs, after the directional ones ---------------------
        //
        // The two rasters share m_DrawInstances, and the directional half is laid
        // out first because it is the one that must never be dropped: it replaces
        // the CSM outright, whereas dropping the local half costs an unshadowed
        // lamp. When the rest of the buffer cannot hold the local runs the local
        // raster is skipped for the frame and says so — the same "a budget may
        // drop work, but it says so" contract the three budgets above keep.
        bool localFits = localActive;
        if (localActive)
        {
            u32 localCursor = runCursor;
            for (auto& batch : m_Batches)
            {
                batch.LocalRunBase = localCursor;
                batch.LocalRunCapacity = batch.CasterCount * VSM::kLocalLayersPerCaster;
                localCursor += batch.LocalRunCapacity;
            }
            const u32 localSkinnedReserve =
                static_cast<u32>(skinnedCasters.size()) * VSM::kLocalLayersPerCaster;
            if (localCursor + localSkinnedReserve > VSM::kMaxDrawInstances)
            {
                if (!m_LoggedLocalDrawBudgetExhausted)
                {
                    OLO_CORE_WARN("VirtualShadowMap: local draw-instance budget exhausted ({} needed, {} "
                                  "available) — local-light shadows are skipped this frame. Raise "
                                  "VSM::kMaxDrawInstances or lower VSM::kLocalLayersPerCaster",
                                  localCursor + localSkinnedReserve, VSM::kMaxDrawInstances);
                    m_LoggedLocalDrawBudgetExhausted = true;
                }
                localFits = false;
            }
            else
            {
                m_LocalInstanceBase = localCursor;
                m_LocalInstanceCapacity = localSkinnedReserve;
            }
        }
        if (!localFits)
        {
            m_LocalInstanceBase = 0;
            m_LocalInstanceCapacity = 0;
            for (auto& batch : m_Batches)
            {
                batch.LocalRunBase = 0;
                batch.LocalRunCapacity = 0;
            }
        }

        // ---- Cull input + indirect commands ---------------------------------
        //
        // Two commands per batch when local lights are on: [0, batchCount) are
        // the directional draws and [batchCount, 2*batchCount) the local ones.
        // One buffer, disjoint ranges — the cull kernels never write each other's.
        const auto batchCount = static_cast<u32>(m_Batches.Num());
        const u32 commandCount = localFits ? (batchCount * 2u) : batchCount;
        m_CullInput.Reserve(meshCasters.size());
        m_DrawCommandStaging.Reset();
        m_DrawCommandStaging.AddDefaulted(commandCount);
        for (u32 i = 0; i < batchCount; ++i)
        {
            m_DrawCommandStaging[i].IndexCount = m_Batches[i].IndexCount;
            m_DrawCommandStaging[i].InstanceCount = 0; // the cull writes this
            m_DrawCommandStaging[i].FirstIndex = m_Batches[i].BaseIndex;
            m_DrawCommandStaging[i].BaseVertex = 0;
            m_DrawCommandStaging[i].BaseInstance = 0;
            if (localFits)
                m_DrawCommandStaging[batchCount + i] = m_DrawCommandStaging[i];
        }

        for (const auto& caster : meshCasters)
        {
            const RHI::ResourceHandle drawVao = caster.shadowVaoID.IsValid() ? caster.shadowVaoID : caster.vaoID;
            if (!drawVao.IsValid() || caster.indexCount == 0)
                continue;

            const auto found = m_BatchLookup.find(batchKeyOf(caster, drawVao));
            if (found == m_BatchLookup.end())
                continue; // dropped by the batch budget in the first pass

            const u32 batchIndex = found->second;
            const Batch& batch = m_Batches[batchIndex];

            VSM::CullInstance entry{};
            entry.Transform = ShadowModelRelative(caster.transform, renderOrigin, Renderer3D::GetGPUSceneDrawLink(caster.drawLink));
            const bool unbounded = caster.WorldBounds.Min.x >= std::numeric_limits<f32>::max();
            if (!unbounded)
            {
                entry.BoundsMin = glm::vec4(caster.WorldBounds.Min - renderOrigin, 0.0f);
                entry.BoundsMax = glm::vec4(caster.WorldBounds.Max - renderOrigin, 0.0f);
            }
            entry.Batch = glm::uvec4(batchIndex, batch.RunBase, batch.CasterCount * VSM::kClipLevels,
                                     unbounded ? 1u : 0u);
            // The local cull's command index is the batch's, shifted past the
            // directional block — see the two-commands-per-batch note above.
            entry.LocalBatch = glm::uvec4(batchCount + batchIndex, batch.LocalRunBase,
                                          batch.LocalRunCapacity, 0u);
            m_CullInput.Add(entry);
        }

        if (static_cast<sizet>(m_CullInput.Num()) > VSM::kMaxCasters)
        {
            // Same contract as the batch and draw-instance budgets above: a
            // budget may drop work, but it says so. Silent truncation here is a
            // caster whose shadow vanishes with nothing to grep for.
            if (!m_LoggedCasterBudgetExhausted)
            {
                OLO_CORE_WARN("VirtualShadowMap: caster budget exhausted ({} submitted, {} kept) — "
                              "raise VSM::kMaxCasters or reduce shadow casters",
                              static_cast<sizet>(m_CullInput.Num()), VSM::kMaxCasters);
                m_LoggedCasterBudgetExhausted = true;
            }
            m_CullInput.SetNum(static_cast<i64>(VSM::kMaxCasters), EAllowShrinking::No);
        }

        if (!m_CullInput.IsEmpty())
        {
            RenderCommand::UploadBufferSubData(m_CullInstances->GetRHIHandle(), 0,
                                               static_cast<sizet>(m_CullInput.Num()) * sizeof(VSM::CullInstance),
                                               m_CullInput.GetData());
        }
        if (!m_DrawCommandStaging.IsEmpty())
        {
            m_DrawCommands->SetData(m_DrawCommandStaging.GetData(),
                                    static_cast<u32>(static_cast<sizet>(m_DrawCommandStaging.Num()) * sizeof(VSM::DrawCommand)));
        }

        BindWorkingSet();

        // ---- The cull ---------------------------------------------------------
        if (!m_CullInput.IsEmpty() && m_CullShader)
        {
            const ShadowBrackets::Scope bracket(ShadowBrackets::kVsmCull);
            VSM::PassUBO pass{};
            pass.Params.x = static_cast<u32>(m_CullInput.Num());
            m_PassUBO->SetData(&pass, VSM::PassUBO::GetSize());
            m_PassUBO->Bind();

            m_CullShader->Bind();
            RenderCommand::DispatchCompute(
                DivideRoundUp(static_cast<u32>(m_CullInput.Num()) * VSM::kClipLevels, 64), 1, 1);
            // The two culls write disjoint commands and disjoint instance runs,
            // so they only need to be ordered against the DRAWS, not against each
            // other — but they do share b_CullInstances and b_DrawCommands, so
            // the local one is dispatched here rather than after the directional
            // raster, where it would race the draw reading those commands.
            if (localFits && m_CullLocalShader)
            {
                VSM::PassUBO localPass{};
                localPass.Params.x = static_cast<u32>(m_CullInput.Num());
                localPass.Params.z = m_LocalLayerHighWater;
                m_PassUBO->SetData(&localPass, VSM::PassUBO::GetSize());
                m_PassUBO->Bind();

                m_CullLocalShader->Bind();
                RenderCommand::DispatchCompute(
                    DivideRoundUp(static_cast<u32>(m_CullInput.Num()) * m_LocalLayerHighWater, 64), 1, 1);
            }
            // The indirect commands the cull just wrote are consumed by the draw
            // path, so the barrier has to cover Command as well as ShaderStorage —
            // dropping Command is the classic "the draw used last frame's counts"
            // bug, and it looks like flickering geometry, not like a missing barrier.
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command);
        }

        // ---- Raster ----------------------------------------------------------
        const auto previousViewport = RenderCommand::GetViewport();

        RenderCommand::BindFramebuffer(m_RasterFramebuffer);
        RenderCommand::SetViewport(0, 0, VSM::kVirtualResolution, VSM::kVirtualResolution);
        RenderCommand::DisableScissorTest();

        // No depth attachment and no colour writes: visibility is resolved by
        // imageAtomicMin inside the fragment stage (see
        // include/VirtualShadowRasterStage.glsl).
        RenderCommand::SetDepthTest(false);
        RenderCommand::SetDepthMask(false);
        RenderCommand::SetColorMask(false, false, false, false);
        RenderCommand::EnableCulling();
        RenderCommand::FrontCull();

        u32 drawnBatches = 0;
        // The sixteen clip levels' casters (#1590): the mesh classes here, and
        // the external route's classes (virtual geometry, grooms, terrain,
        // foliage) nested in the same region bracket.
        std::optional<ShadowBrackets::Scope> sunBracket;
        sunBracket.emplace(ShadowBrackets::kVsmSun);
        if (meshCastersFit)
        {
            {
                const ShadowBrackets::Scope bracket(ShadowBrackets::kMeshCasters, !m_Batches.IsEmpty());
                drawnBatches += RenderBatches(false);
            }
            const ShadowBrackets::Scope bracket(ShadowBrackets::kSkinnedCasters, !skinnedCasters.empty());
            drawnBatches += RenderSkinnedCasters(skinnedCasters, renderOrigin, skinnedBase, uploadBones);
        }

        // ---- External caster routes (issue #1149) ----------------------------
        //
        // Virtual geometry, drawn here rather than by RenderBatches because it
        // brings its own cull and its own indirect command stream. Everything it
        // needs is live at this point and stays live: the raster scope, the
        // directional viewport, the page table and the dirty-page pyramid
        // (BindWorkingSet), and the front-face cull state.
        //
        // BEFORE the local-light block below, which changes the viewport to the
        // LOCAL virtual resolution — a route that projects into the clip levels
        // must run while the viewport still is the clip levels'.
        if (renderExternalCasters)
            drawnBatches += renderExternalCasters();
        sunBracket.reset();

        // ---- Local-light raster (issue #703) ---------------------------------
        //
        // A second pass over the same casters into the same pool, at the LOCAL
        // virtual resolution. It cannot share the directional draws: a different
        // projection source, a different viewport and a per-instance mip scale.
        std::optional<ShadowBrackets::Scope> localBracket;
        if (localFits || (localActive && renderExternalLocalCasters))
            localBracket.emplace(ShadowBrackets::kVsmLocal);
        if (localFits)
        {
            RenderCommand::SetViewport(0, 0, VSM::kLocalVirtualResolution, VSM::kLocalVirtualResolution);
            // Static and skinned together: one indirect pass schedules both.
            const ShadowBrackets::Scope bracket(ShadowBrackets::kMeshCasters);
            drawnBatches += RenderLocalCasters(skinnedCasters, renderOrigin, m_LocalInstanceBase, uploadBones);
        }
        if (localActive && renderExternalLocalCasters)
        {
            RenderCommand::SetViewport(0, 0, VSM::kLocalVirtualResolution, VSM::kLocalVirtualResolution);
            drawnBatches += renderExternalLocalCasters();
        }
        localBracket.reset();

        // Restore. The physical pool is read by the lit pass as a texture, so the
        // image writes above must be visible to a texture fetch, not just to
        // another image access.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch);

        RenderCommand::SetColorMask(true, true, true, true);
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetDepthMask(true);
        RenderCommand::BackCull();
        RenderCommand::BindDefaultFramebuffer();
        // Restore only a REAL viewport. GetViewport() answers {0,0,0,0} when
        // nothing has set one yet — VSM runs at the very top of the frame, so
        // that is the normal case on the first frame and in any harness that
        // drives it directly. GL shrugs at glViewport(0,0,0,0); Vulkan does not:
        // vkCmdSetViewport with width 0 is VUID-VkViewport-width-01770, one
        // validation error per frame, and in a suite that gates on zero errors
        // it fails whatever else the pass did correctly.
        if (previousViewport.width > 0 && previousViewport.height > 0)
        {
            RenderCommand::SetViewport(previousViewport.x, previousViewport.y,
                                       previousViewport.width, previousViewport.height);
        }

        return drawnBatches > 0;
    }

    void VirtualShadowMap::PrepareRasterItems(u32 count)
    {
        while (static_cast<sizet>(m_RasterItems.Num()) < count)
        {
            auto& item = m_RasterItems.Emplace_GetRef();
            item.Pass = UniformBuffer::Create(VSM::PassUBO::GetSize(), ShaderBindingLayout::UBO_VIRTUAL_SHADOW_DRAW);
            item.Animation = UniformBuffer::Create(ShaderBindingLayout::AnimationUBO::GetSize(), ShaderBindingLayout::UBO_ANIMATION);
            item.Instances = StorageBuffer::Create(
                std::max(VSM::kClipLevels, VSM::kLocalLayersPerCaster) * sizeof(VSM::DrawInstance),
                ShaderBindingLayout::SSBO_VSM_DRAW_INSTANCES);
        }
    }

    u32 VirtualShadowMap::RenderBatches(bool local)
    {
        const auto& shader = local ? m_DepthLocalShader : m_DepthShader;
        if (!shader || m_Batches.IsEmpty())
            return 0;
        const u32 count = std::clamp(static_cast<u32>(static_cast<sizet>(m_Batches.Num()) / 32), 1u, MAX_RENDER_WORKERS);
        PrepareRasterItems(count);
        shader->Bind();
        BindPhysicalPoolImage();
        m_DrawInstances->Bind();
        RenderCommand::EnableCulling();
        RenderCommand::FrontCull();
        std::array<u32, MAX_RENDER_WORKERS> drawn{};
        RenderCommand::RecordParallel(count, [&](u32 itemIndex)
                                      {
            auto& params = m_RasterItems[itemIndex].Pass;
            RenderCommand::EnableCulling();
            RenderCommand::FrontCull();
            bool cullingDisabled = false;
            const sizet end = static_cast<sizet>(m_Batches.Num()) * (itemIndex + 1) / count;
            for (sizet i = static_cast<sizet>(m_Batches.Num()) * itemIndex / count; i < end; ++i)
            {
                const auto& batch = m_Batches[i];
                if (local && batch.LocalRunCapacity == 0)
                    continue;
                if (batch.TwoSided != cullingDisabled)
                {
                    if (batch.TwoSided)
                        RenderCommand::DisableCulling();
                    else
                    {
                        RenderCommand::EnableCulling();
                        RenderCommand::FrontCull();
                    }
                    cullingDisabled = batch.TwoSided;
                }
                VSM::PassUBO pass{};
                pass.Params.x = local ? batch.LocalRunBase : batch.RunBase;
                params->SetData(&pass, VSM::PassUBO::GetSize());
                params->Bind();
                // The cull owns instance counts. The draw-count source remains
                // constant one, with no CPU readback of culling results.
                const sizet command = local ? static_cast<sizet>(m_Batches.Num()) + i : i;
                RenderCommand::MultiDrawElementsIndirectCountRaw(
                    batch.Vao, m_DrawCommands->GetRHIHandle(),
                    static_cast<u32>(command * sizeof(VSM::DrawCommand)),
                    m_DrawCountBuffer->GetRHIHandle(), 0, 1, sizeof(VSM::DrawCommand));
                ++drawn[itemIndex];
            } });
        RenderCommand::EnableCulling();
        RenderCommand::FrontCull();
        u32 total = 0;
        for (u32 i = 0; i < count; ++i)
            total += drawn[i];
        return total;
    }

    u32 VirtualShadowMap::RecordSkinnedDraws(std::span<const ShadowSkinnedCaster> casters,
                                             const BoneUploader& uploadBones)
    {
        if (m_PreparedSkinnedDraws.IsEmpty())
            return 0;
        const u32 count = std::clamp(static_cast<u32>(static_cast<sizet>(m_PreparedSkinnedDraws.Num()) / 32), 1u, MAX_RENDER_WORKERS);
        PrepareRasterItems(count);
        RenderCommand::RecordParallel(count, [&](u32 itemIndex)
                                      {
            auto& item = m_RasterItems[itemIndex];
            const sizet end = static_cast<sizet>(m_PreparedSkinnedDraws.Num()) * (itemIndex + 1) / count;
            for (sizet i = static_cast<sizet>(m_PreparedSkinnedDraws.Num()) * itemIndex / count; i < end; ++i)
            {
                const auto& draw = m_PreparedSkinnedDraws[i];
                const auto& caster = casters[draw.CasterIndex];
                item.Instances->SetData(m_PreparedSkinnedInstances.GetData() + draw.InstanceOffset,
                                        draw.InstanceCount * sizeof(VSM::DrawInstance));
                item.Instances->Bind();
                // Each item reuses a small private instance upload at offset zero.
                VSM::PassUBO pass{};
                item.Pass->SetData(&pass, VSM::PassUBO::GetSize());
                item.Pass->Bind();
                if (uploadBones && !uploadBones(caster, *item.Animation))
                    continue; // no palette: this caster would cast someone else's pose
                RenderCommand::DrawIndexedInstancedRaw(caster.vaoID, caster.indexCount, caster.baseIndex, draw.InstanceCount);
            } });
        return static_cast<u32>(m_PreparedSkinnedDraws.Num());
    }

    u32 VirtualShadowMap::RenderSkinnedCasters(std::span<const ShadowSkinnedCaster> skinnedCasters,
                                               const glm::vec3& renderOrigin, u32 instanceBase,
                                               const BoneUploader& uploadBones)
    {
        if (skinnedCasters.empty() || !m_DepthSkinnedShader)
            return 0;

        // Deliberately no HPB test here — see the header comment on
        // VSM_DepthSkinned.glsl. Correctness is preserved by the fragment stage's
        // not-dirty early-out; what a skinned caster loses is only the chance to
        // skip its vertex work.
        m_DepthSkinnedShader->Bind();
        // Again after the shader bind, and again unconditionally rather than
        // relying on the static path having run: a scene whose only casters are
        // skinned never enters that branch, and an unbound image unit makes every
        // imageAtomicMin here a no-op with no diagnostic.
        BindPhysicalPoolImage();

        m_PreparedSkinnedDraws.Reset();
        m_PreparedSkinnedInstances.Reset();
        u32 cursor = instanceBase;
        m_SkinnedInstanceStaging.Reset();

        for (const auto& caster : skinnedCasters)
        {
            if (!caster.vaoID.IsValid() || caster.indexCount == 0)
                continue;

            const glm::mat4 transform = ShadowModelRelative(caster.transform, renderOrigin, Renderer3D::GetGPUSceneDrawLink(caster.drawLink));
            const bool unbounded = caster.WorldBounds.Min.x >= std::numeric_limits<f32>::max();

            m_SkinnedInstanceStaging.Reset();
            for (u32 level = 0; level < VSM::kClipLevels; ++level)
            {
                if (!unbounded)
                {
                    // Cheap CPU frustum reject against this level's ortho box.
                    const glm::mat4& viewProj = m_Globals.Clips[level].ViewProjection;
                    glm::vec3 ndcMin(std::numeric_limits<f32>::max());
                    glm::vec3 ndcMax(std::numeric_limits<f32>::lowest());
                    const glm::vec3 boundsMin = caster.WorldBounds.Min - renderOrigin;
                    const glm::vec3 boundsMax = caster.WorldBounds.Max - renderOrigin;
                    for (u32 corner = 0; corner < 8; ++corner)
                    {
                        const glm::vec3 point((corner & 1u) != 0u ? boundsMax.x : boundsMin.x,
                                              (corner & 2u) != 0u ? boundsMax.y : boundsMin.y,
                                              (corner & 4u) != 0u ? boundsMax.z : boundsMin.z);
                        const glm::vec4 clipPos = viewProj * glm::vec4(point, 1.0f);
                        const glm::vec3 ndc = glm::vec3(clipPos) / clipPos.w;
                        ndcMin = glm::min(ndcMin, ndc);
                        ndcMax = glm::max(ndcMax, ndc);
                    }
                    if (glm::any(glm::greaterThan(ndcMin, glm::vec3(1.0f))) ||
                        glm::any(glm::lessThan(ndcMax, glm::vec3(-1.0f))))
                    {
                        continue;
                    }
                }

                VSM::DrawInstance record{};
                record.Transform = transform;
                record.ClipLevel = level;
                m_SkinnedInstanceStaging.Add(record);
            }

            if (m_SkinnedInstanceStaging.IsEmpty())
                continue;

            const auto instanceCount = static_cast<u32>(m_SkinnedInstanceStaging.Num());
            if (cursor + instanceCount > VSM::kMaxDrawInstances)
                break;

            m_PreparedSkinnedDraws.Add({ static_cast<u32>(&caster - skinnedCasters.data()),
                                         static_cast<u32>(m_PreparedSkinnedInstances.Num()), instanceCount });
            m_PreparedSkinnedInstances.Append(m_SkinnedInstanceStaging);
            cursor += instanceCount;
        }

        return RecordSkinnedDraws(skinnedCasters, uploadBones);
    }

    u32 VirtualShadowMap::RenderLocalCasters(std::span<const ShadowSkinnedCaster> skinnedCasters,
                                             const glm::vec3& renderOrigin, u32 instanceBase,
                                             const BoneUploader& uploadBones)
    {
        u32 drawn = RenderBatches(true);

        // Skinned casters, CPU-scheduled exactly as in RenderSkinnedCasters: a
        // per-caster bone palette cannot share an instanced batch. The CPU test
        // is a sphere overlap rather than the directional path's eight-corner
        // NDC reject, because a local layer's frustum is a perspective and
        // projecting an AABB corner behind the near plane divides by a negative w
        // — the classic wrong-side-of-the-camera false reject, which here would
        // drop a character's shadow only when it stood close to the lamp.
        if (m_DepthLocalSkinnedShader && !skinnedCasters.empty() && m_LocalInstanceCapacity > 0)
        {
            m_DepthLocalSkinnedShader->Bind();
            BindPhysicalPoolImage();

            m_PreparedSkinnedDraws.Reset();
            m_PreparedSkinnedInstances.Reset();
            u32 cursor = instanceBase;
            for (const auto& caster : skinnedCasters)
            {
                if (!caster.vaoID.IsValid() || caster.indexCount == 0)
                    continue;

                const glm::mat4 transform = ShadowModelRelative(caster.transform, renderOrigin, Renderer3D::GetGPUSceneDrawLink(caster.drawLink));
                const bool unbounded = caster.WorldBounds.Min.x >= std::numeric_limits<f32>::max();
                const glm::vec3 boundsMin = caster.WorldBounds.Min - renderOrigin;
                const glm::vec3 boundsMax = caster.WorldBounds.Max - renderOrigin;

                m_LocalSkinnedStaging.Reset();
                for (u32 layer = 0; layer < m_LocalLayerHighWater; ++layer)
                {
                    const VSM::LocalLight& light = m_LocalLayers[layer];
                    if (light.Params.w < 0.5f)
                        continue; // layer not serving a light this frame

                    if (!unbounded)
                    {
                        // Closest point of the AABB to the light centre, against
                        // the light's range.
                        const glm::vec3 lightPos(light.PositionRange);
                        const glm::vec3 closest = glm::clamp(lightPos, boundsMin, boundsMax);
                        const glm::vec3 delta = closest - lightPos;
                        if (glm::dot(delta, delta) > light.PositionRange.w * light.PositionRange.w)
                            continue;
                    }

                    VSM::DrawInstance record{};
                    record.Transform = transform;
                    record.LocalLayer = layer;
                    m_LocalSkinnedStaging.Add(record);
                    if (static_cast<sizet>(m_LocalSkinnedStaging.Num()) >= VSM::kLocalLayersPerCaster)
                        break;
                }

                if (m_LocalSkinnedStaging.IsEmpty())
                    continue;

                const auto instanceCount = static_cast<u32>(m_LocalSkinnedStaging.Num());
                if (cursor + instanceCount > instanceBase + m_LocalInstanceCapacity)
                    break;

                m_PreparedSkinnedDraws.Add({ static_cast<u32>(&caster - skinnedCasters.data()),
                                             static_cast<u32>(m_PreparedSkinnedInstances.Num()), instanceCount });
                m_PreparedSkinnedInstances.Append(m_LocalSkinnedStaging);
                cursor += instanceCount;
            }
            drawn += RecordSkinnedDraws(skinnedCasters, uploadBones);
        }

        return drawn;
    }

    // -------------------------------------------------------------------------
    // Step 8 — end of the shadow pass
    // -------------------------------------------------------------------------

    void VirtualShadowMap::EndFrame()
    {
        OLO_PROFILE_FUNCTION();

        if (!IsActive())
            return;

        BindWorkingSet();
        DispatchKernel(m_EndFrameShader, VSM::kTotalPageTableEntries, 64);

        // Stage this frame's counters HERE, not at the next UpdatePages(). Both
        // give the CPU a read that never touches the SSBO, but staging at the
        // end of the frame that wrote them keeps the value as young as it can
        // be: staging at the start of the next frame would add a frame, which a
        // fixed-frame-count test can see
        // (VulkanPassSuite.VirtualShadowMapRunsAFullFrameOnVulkan does).
        //
        // The fenced, deferred pair: ReadbackStatistics() takes this copy only
        // once it has run, and takes the copies in order (#1697). A false
        // return means the reader is four frames behind and this frame's
        // counters are the ones not reported.
        if (const auto& stats = m_StatsBuffers[m_StatsWriteIndex])
        {
            (void)m_StatsReadback.StageDeferred(stats->GetRHIHandle(), 0, sizeof(VSM::Statistics));
        }

        m_PrevOrigins = m_CurrOrigins;
        m_FullInvalidate = false;
    }

    // -------------------------------------------------------------------------
    // Step 9 — page marking, from the late graph node
    // -------------------------------------------------------------------------

    void VirtualShadowMap::MarkRequiredPages(RHI::ResourceHandle sceneDepth, u32 depthWidth, u32 depthHeight,
                                             const glm::mat4& inverseViewProjection,
                                             const glm::vec3& cameraPositionRelative)
    {
        auto prepared = PreparePageMarking(sceneDepth, depthWidth, depthHeight, inverseViewProjection, cameraPositionRelative);
        RGCommandContext context;
        if (prepared.Record)
            prepared.Record(context);
        if (prepared.Publish)
            prepared.Publish();
    }

    RGPreparedPass VirtualShadowMap::PreparePageMarking(RHI::ResourceHandle sceneDepth, u32 depthWidth, u32 depthHeight,
                                                        const glm::mat4& inverseViewProjection,
                                                        const glm::vec3& cameraPositionRelative)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsActive() || !m_MarkShader || !sceneDepth.IsValid() || depthWidth == 0 || depthHeight == 0)
            return {};

        // Stride 2: one mark per 2x2 depth quad. A page covers roughly its own
        // size in screen pixels at the level the heuristic picks, so halving the
        // sample rate on each axis still puts hundreds of samples inside every
        // page — it reduces the atomics, not the coverage.
        constexpr i32 kMarkStride = 2;

        auto globals = m_Globals;
        globals.InverseViewProjection = inverseViewProjection;
        globals.CameraPosition = glm::vec4(cameraPositionRelative, 0.0f);
        globals.Params3 = glm::ivec4(static_cast<i32>(depthWidth), static_cast<i32>(depthHeight), kMarkStride, 0);

        if (!m_MarkGlobalsUBO)
            m_MarkGlobalsUBO = UniformBuffer::Create(VSM::GlobalsUBO::GetSize(), ShaderBindingLayout::UBO_VIRTUAL_SHADOW);
        m_MarkGlobalsUBO->SetData(&globals, VSM::GlobalsUBO::GetSize());
        m_MarkGlobalsUBO->PrepareForParallelRead();
        RGPreparedPass prepared;
        prepared.Resources = { { sceneDepth, false }, { m_MarkGlobalsUBO->GetRHIHandle(), false }, { m_LocalLights->GetRHIHandle(), false }, { GPUReadbackStats::GetDispatchBufferHandle(), true } };
        // The marker writes page/request/diagnostic atomics. Other working-set
        // buffers are not referenced by this kernel and need no bind here.
        for (const auto& buffer : { m_PageTable, m_MetaTable, m_Requests, m_StatsBuffers[m_StatsWriteIndex] })
            prepared.Resources.Add({ buffer->GetRHIHandle(), true });
        prepared.Record = [this, sceneDepth, depthWidth, depthHeight](RGCommandContext&)
        {
            m_MarkGlobalsUBO->Bind();
            m_PageTable->Bind();
            m_MetaTable->Bind();
            m_Requests->Bind();
            m_LocalLights->Bind();
            m_StatsBuffers[m_StatsWriteIndex]->Bind();
            GPUReadbackStats::BindForDispatch();

            // Publish-AND-bind, not the forking BindTextureOrOffset: this runs before
            // the mark shader is bound, so the fork would answer for whatever program
            // was last in flight. PublishTextureOffsetAndBind is route-agnostic — it
            // stages the offset AND issues the bind — so the order does not matter and
            // the slot-declared `layout(binding = 19) uniform sampler2D` in
            // VSM_MarkRequiredPages.comp is served either way. Same call, same reason,
            // as BindForSampling's publish of the physical pool.
            // The default SamplerDesc is deliberate here (unlike BindForSampling's
            // explicit one): it means INHERIT the texture object's own state, which is
            // exactly what the plain bind this replaced did, so the depth buffer is
            // still sampled with whatever the G-Buffer gave it.
            HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_POSTPROCESS_DEPTH, sceneDepth,
                                                     RHI::HeapSlotLifetime::FrameTransient);

            m_MarkShader->Bind();
            const u32 groupsX = DivideRoundUp(DivideRoundUp(depthWidth, static_cast<u32>(kMarkStride)), 8u);
            const u32 groupsY = DivideRoundUp(DivideRoundUp(depthHeight, static_cast<u32>(kMarkStride)), 8u);
            RenderCommand::DispatchCompute(groupsX, groupsY, 1);
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);
        };
        prepared.Publish = [this, globals]
        { m_Globals = globals; };
        return prepared;
    }

    // -------------------------------------------------------------------------
    // Binding + diagnostics
    // -------------------------------------------------------------------------

    // Inert stand-ins for the three sampling bindings, for the case where VSM was
    // never initialised at all (Init() returns before CreateResources() when the
    // feature is off). Sized to one entry each: the shader is guaranteed not to
    // index them, because vsmShadowFactor returns on VSM_ENABLED == 0 and the
    // globals block below sets exactly that. The point is that the guarantee now
    // rests on a bound buffer rather than on the RHI's null block happening to
    // read zeros (#1190).
    // Inert stand-ins for the four sampling-side bindings the shared header
    // declares, for the case where VSM was never initialised at all (Init()
    // returns before CreateResources() when the feature is off). One entry each;
    // the shader is guaranteed not to index the two SSBOs because vsmShadowFactor
    // returns on VSM_ENABLED == 0, and the globals block below sets exactly that.
    // The point is that the guarantee rests on bound buffers rather than on the
    // RHI's null block happening to read zeros (#1190).
    //
    // Created once, on the main thread, from Init(); their contents never change,
    // so they are uploaded here and only bound afterwards. That is what lets
    // BindForSampling run inside a parallel-recorded item without a recording
    // seam: ResolveRecordingUpload is for buffers whose data changes mid-frame,
    // and it asserts "Unprepared recording upload binding 82" for the pass block,
    // which only the VSM draw pass ever prepared.
    void VirtualShadowMap::EnsureInertSamplingBindings()
    {
        InertSamplingSet& inert = InertSetForCurrentBackend();
        if (inert.Globals)
            return;

        using SB = StorageBuffer;
        inert.PageTable = SB::Create(sizeof(u32), ShaderBindingLayout::SSBO_VSM_PAGE_TABLE);
        inert.LocalLights = SB::Create(sizeof(glm::vec4), ShaderBindingLayout::SSBO_VSM_LOCAL_LIGHTS);

        VSM::GlobalsUBO disabled{};
        disabled.Params2.x = 0; // VSM_ENABLED
        disabled.Params4.x = 0; // local lights
        inert.Globals = UniformBuffer::Create(VSM::GlobalsUBO::GetSize(), ShaderBindingLayout::UBO_VIRTUAL_SHADOW);
        inert.Globals->SetData(&disabled, VSM::GlobalsUBO::GetSize());

        const VSM::PassUBO inertPass{};
        inert.Pass = UniformBuffer::Create(VSM::PassUBO::GetSize(), ShaderBindingLayout::UBO_VIRTUAL_SHADOW_DRAW);
        inert.Pass->SetData(&inertPass, VSM::PassUBO::GetSize());
        EnsureInertHPB();
    }

    void VirtualShadowMap::PrepareSamplingForCurrentBackend()
    {
        if (!m_Initialized || !ResourcesBelongToCurrentBackend())
            EnsureInertSamplingBindings();
    }

    void VirtualShadowMap::BindInertSampling()
    {
        // A recording item only binds (as BindHPBForDeclaredReader): the set
        // is made on the render thread, by Init for its own backend and by
        // PrepareSamplingForCurrentBackend before a fork for another one.
        if (!RenderCommand::IsRecordingParallelItem())
            EnsureInertSamplingBindings();
        InertSamplingSet& inert = InertSetForCurrentBackend();
        if (!inert.Globals)
        {
            OLO_CORE_ASSERT(false, "VirtualShadowMap: sampling stand-ins for this backend were not prepared before the fork");
            return;
        }
        inert.Globals->Bind();
        inert.Pass->Bind();
        inert.PageTable->Bind();
        inert.LocalLights->Bind();
    }

    void VirtualShadowMap::BindForSampling()
    {
        if (!m_Initialized || !ResourcesBelongToCurrentBackend())
        {
            // Not "nothing to do": the shared header declares SSBO 68 / 78 and
            // UBO 81 / 82 whether or not this system ever ran, so returning here
            // left four bindings with no occupant in every PBR and deferred
            // shader. The stubs were created and filled by Init(); bind them.
            // A VSM whose pages live on another backend (#1655) is off for this
            // one: its buffers cannot be bound here.
            BindInertSampling();
            return;
        }

        // Params2.x is what the shader branches on, so an inactive VSM uploads a
        // disabled block rather than relying on every consumer remembering to ask.
        auto globals = m_Globals;
        globals.Params2.x = IsActive() ? 1 : 0;
        globals.Params4.x = (IsActive() && m_Settings.LocalLights) ? 1 : 0;
        auto samplingUBO = CommandDispatch::ResolveRecordingUpload(ShaderBindingLayout::UBO_VIRTUAL_SHADOW, m_GlobalsUBO);
        samplingUBO->SetData(&globals, VSM::GlobalsUBO::GetSize());
        samplingUBO->Bind();

        m_PageTable->Bind();
        // The lit pass needs the layer projections to sample a local light, so
        // this rides the same publish as the page table. Bound even when local
        // lights are off: Params4.x is what the shader branches on, and a shader
        // that declares the block still needs SOMETHING bound at 78 or the
        // read is undefined rather than merely unused.
        m_LocalLights->Bind();

        // PUBLISH AND BIND, not one or the other. VirtualShadowSampling.glsl is a
        // shared header, so converting its declaration would drag every includer
        // onto the raw-GLSL route (glsl-shaders.md §5e, first row) — but its
        // includers are already MIXED: DeferredLighting takes the bindless route
        // while DeferredLighting_MSAA does not. Staging an offset AND issuing a
        // real bind is what serves both from one declaration, and it is the
        // mechanism BindlessShaderPipelineTest's allowlist entry points at.
        //
        // Persistent, not FrameTransient: the pool is owned by this system for the
        // lifetime of the settings, never by the graph's transient pool, so the
        // memoised offset cannot come to name someone else's target.
        //
        // Nearest + ClampToEdge: the stored value is a float BIT PATTERN, so any
        // filtering at all would interpolate between exponents and produce a depth
        // that is not merely inaccurate but unrelated to either neighbour.
        RHI::SamplerDesc poolSampler{};
        // Explicit, not the default: a default-constructed SamplerDesc is a request
        // to INHERIT the texture object's state, so the fields below would be
        // ignored (issue #691) and the pool could end up sampled with
        // whatever GL's texture default happens to be.
        poolSampler.Source = RHI::SamplerSource::Explicit;
        poolSampler.LinearMipFilter = false;
        poolSampler.MinFilter = RHI::Filter::Nearest;
        poolSampler.MagFilter = RHI::Filter::Nearest;
        poolSampler.AddressU = RHI::AddressMode::ClampToEdge;
        poolSampler.AddressV = RHI::AddressMode::ClampToEdge;
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_VSM_PHYSICAL, m_PhysicalPool,
                                                 RHI::HeapSlotLifetime::Persistent, poolSampler);
    }

    void VirtualShadowMap::ReadbackStatistics()
    {
        // At least one frame stale, never a pipeline stall, never bytes no copy
        // wrote: EndFrame() staged a fenced copy of the counters after each
        // frame's kernels, and this takes the oldest one that has finished. One
        // copy per call, in order, so every frame's counters are reported once
        // even when the GPU runs a frame or two behind the CPU; with frames in
        // flight the value is that much older. Acceptance criterion #2 needs
        // PagesDrawn observable every frame, so this is not gated behind a
        // debug flag.
        //
        // Reading the SSBO directly would be correct and would also migrate it
        // VIDEO -> HOST — and these buffers are atomicAdd targets in every
        // shadow kernel, so that migration is charged to every frame afterwards,
        // not just to this read. Stage() supplies the barriers: the kernels were
        // fenced with ShaderStorage, which orders SHADER reads, and a buffer
        // copy is a buffer-update client that needs its own class.
        VSM::Statistics readback{};
        if (m_StatsReadback.ReadCompleted(&readback, sizeof(VSM::Statistics)))
        {
            m_Statistics = readback;
            m_HasStatistics = true;
        }
    }
} // namespace OloEngine
