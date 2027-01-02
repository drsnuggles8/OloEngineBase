#include "OloEnginePCH.h"
#include "OloEngine/Snow/SnowAccumulationSystem.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/Passes/ShadowRenderPass.h"
#include "OloEngine/Renderer/Shadow/CascadeLayout.h"
#include "OloEngine/Renderer/Shadow/ShadowCasterTransform.h"
#include "OloEngine/Renderer/Shadow/TerrainShadowRevision.h"
#include "OloEngine/Renderer/Shadow/FoliageShadowInvalidation.h"
#include "OloEngine/Renderer/Shadow/VirtualShadowMap.h"
#include "OloEngine/Renderer/Shadow/ShadowPassBrackets.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Instancing/InstanceBuffer.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Texture2DArray.h"
#include "OloEngine/Renderer/Commands/FrameDataBuffer.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualGeometryShadow.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Terrain/Foliage/FoliageInteraction.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Wind/WindSystem.h"
#include "OloEngine/Groom/GroomShadowWidening.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Renderer/Passes/GroomRenderPass.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/VertexArray.h"

#include <algorithm>
#include <atomic>
#include <unordered_set>
#include <optional>
#include <cmath>
#include <ranges>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>

namespace OloEngine
{
    namespace
    {
        // The first foliage sizing id (#1911) of the local-light atlas region:
        // past every cascade the CSM region can record, so a cascade and an
        // atlas face never share a sizing record. The atlas holds as many
        // faces as the VSM's local pool at most, which must still fit.
        constexpr u32 kAtlasSizingViewBase = 64;
        static_assert(kAtlasSizingViewBase + VSM::kMaxLocalLayers <= FoliageGPUCuller::kMaxSizingViewsPerSlot,
                      "an atlas face would share a foliage sizing record and re-estimate every frame");

        // #1340: visible view x caster pairs below which a shadow region
        // records inline. At 256, MaterialLab (218) and IntegratedRenderer
        // (<=176) stay inline and lose no time; the dense scene (>=4096) and
        // Courtyard's largest region (428) fork. Measured in docs/analysis/vulkan-parallel-recording-policy-1340.md;
        // OLO_VK_PARALLEL_SHADOW_MIN_WORK overrides it live ("0" forks every
        // multi-view region, the pre-#1340 behaviour).
        constexpr u32 kShadowRegionMinWorkToFork = 256u;
        // Bound on the pre-fork estimate's frustum tests.
        constexpr u32 kShadowWorkTestCap = 16384u;

        // Every main-view position a foliage shadow depends on: the CULLING
        // eye picks the plants (density fades, mesh/impostor hand-overs), and
        // the depth draw orients cards and blends mesh coverage from the DRAW
        // eye and its previous position (FoliageRenderer::RenderShadows,
        // FoliageDepthVertexStage.glsl). They differ while culling is frozen.
        [[nodiscard]] std::array<glm::vec3, 3> FoliageShadowEyes()
        {
            return { Renderer3D::GetCullViewPosition(), CommandDispatch::GetViewPosition(),
                     Renderer3D::GetPreviousViewPosition() };
        }
    } // namespace

    struct ShadowMeshBatch
    {
        RHI::ResourceHandle drawVao;
        u32 indexCount;
        u32 baseIndex;
        bool twoSided; // rendered with culling disabled instead of front-cull (issue #650)
        TArray64<InstanceData> instances;
    };
    template<>
    struct TIsTriviallyRelocatable<ShadowMeshBatch>
    {
        // Scalar draw identity plus an audited heap-owned instance array.
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(ShadowMeshBatch::drawVao)> &&
                                      TIsTriviallyRelocatable_V<decltype(ShadowMeshBatch::indexCount)> &&
                                      TIsTriviallyRelocatable_V<decltype(ShadowMeshBatch::baseIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(ShadowMeshBatch::twoSided)> &&
                                      TIsTriviallyRelocatable_V<decltype(ShadowMeshBatch::instances)>;
    };

    ShadowRenderPass::ShadowRenderPass()
    {
        OLO_PROFILE_FUNCTION();
        SetName("ShadowRenderPass");
    }

    void ShadowRenderPass::AppendDeclarationInputs(RGDeclarationKey& key) const
    {
        key.Add(m_ShadowMap && m_ShadowMap->IsEnabled());
        // Setup() declares the Virtual Shadow Map's caster programs once its
        // raster target exists (#1669), so the target's existence is an input:
        // switching VSM on creates it after the last compile.
        const auto vsmTargets =
            m_ShadowMap ? m_ShadowMap->GetVirtualShadowMap().GetRasterDrawTargets() : std::nullopt;
        key.Add(vsmTargets.has_value());
        // The cascade array, the local-light atlas and the VSM raster scope are
        // declared BY HANDLE (their formats are ones no framebuffer format
        // names), and each is recreated when its settings change. A declaration
        // made against the old texture then names a dead handle and requests
        // nothing, so the identities are inputs: a recreated texture re-runs
        // Setup(). Without this a shadow-settings change mid-session left the
        // caster programs undeclared until something else rebuilt the graph.
        key.Add(m_ShadowMap ? RHI::HashKey(m_ShadowMap->GetCSMHandle()) : u64{ 0 });
        key.Add(m_ShadowMap ? RHI::HashKey(m_ShadowMap->GetAtlasHandle()) : u64{ 0 });
        key.Add(vsmTargets.has_value() ? RHI::HashKey(vsmTargets->ColorTextures[0]) : u64{ 0 });
        // ...and the virtual-geometry shadow programs are loaded, and so
        // declared, only while a virtual mesh is submitted.
        key.Add(!VirtualMeshRegistry::Get().GetSubmissions().empty());
    }

    void ShadowRenderPass::Setup(RGBuilder& builder, FrameBlackboard& blackboard)
    {
        RenderGraphNode::Setup(builder, blackboard);

        // Skip declaring writes when shadow rendering is off — otherwise the
        // graph records dependency edges that never materialise and consumers
        // may end up reading uncleared shadow maps. Execute() already gates
        // on the same condition.
        if (!m_ShadowMap || !m_ShadowMap->IsEnabled())
            return;

        if (blackboard.Shadows.ShadowMapCSM.IsValid())
        {
            for (u32 cascade = 0; cascade < ShadowMap::MAX_CSM_CASCADES; ++cascade)
            {
                if (const auto cascadeView = blackboard.Shadows.ShadowMapCSMCascades[cascade]; cascadeView.IsValid())
                {
                    builder.Write(cascadeView, RGWriteUsage::DepthStencil);
                }
                else
                {
                    builder.Write(blackboard.Shadows.ShadowMapCSM, RGWriteUsage::DepthStencil, RGSubresourceRange::Layer(cascade));
                }
            }
        }

        // The local-light shadow atlas is one depth target: every prioritised
        // spot / point-face tile renders into sub-rects of it via per-entry
        // viewports, so a single DepthStencil write declaration covers all of
        // them (issue #435).
        if (blackboard.Shadows.ShadowMapAtlas.IsValid())
        {
            builder.Write(blackboard.Shadows.ShadowMapAtlas, RGWriteUsage::DepthStencil);
        }

        // ------------------------------------------------------------------
        // Draw declarations (issue #1669)
        // ------------------------------------------------------------------
        // Every caster family is drawn through one depth-only framebuffer whose
        // depth attachment is re-pointed, per view, at a layer of the cascade
        // array or of the local-light atlas (Framebuffer::
        // AttachDepthTextureArrayLayer). The opaque copies the groom split
        // renders into are textures of the same formats, so these two target
        // descriptions cover them: no colour, the depth format of that texture.
        //
        // Every family is declared, not only the ones with casters this frame:
        // which lists are non-empty is execution state, and Setup() re-runs
        // only when its key moves. The mesh and skinned programs are tagged
        // with the mesh kind they are drawn for, which is what makes a mesh
        // component wait for its shadow pipeline with its body's (#1651).
        const RGBuilder::DrawOptions forStatic{ .Content = DrawContentKind::StaticMesh };
        const RGBuilder::DrawOptions forSkinned{ .Content = DrawContentKind::SkinnedMesh };
        // Terrain_Depth is tessellated; every terrain caster records 3 control points.
        const RGBuilder::DrawOptions terrainPatches{ .PatchControlPoints = 3 };
        auto& shaderLibrary = Renderer3D::GetShaderLibrary();
        Ref<Shader> terrainDepth = shaderLibrary.Get("Terrain_Depth");
        if (!terrainDepth)
            terrainDepth = Renderer3D::GetTerrainDepthShader();
        for (const RHI::ResourceHandle depthTexture : { m_ShadowMap->GetCSMHandle(), m_ShadowMap->GetAtlasHandle() })
        {
            if (!depthTexture.IsValid())
                continue;
            const DrawTargetSignature targets = DrawTargetSignature{}.WithDepthTexture(depthTexture);
            builder.DeclareDraw(targets, shaderLibrary.Get("ShadowDepth"), forStatic);
            builder.DeclareDraw(targets, shaderLibrary.Get("ShadowDepthSkinned"), forSkinned);
            builder.DeclareDraw(targets, Renderer3D::GetVoxelDepthShader());
            builder.DeclareDraw(targets, Renderer3D::GetVoxelGreedyDepthShader());
            builder.DeclareDraw(targets, terrainDepth, terrainPatches);
            builder.DeclareDraw(targets, shaderLibrary.Get("GroomStrandDepth"));
            builder.DeclareDraw(targets, shaderLibrary.Get("GroomStrandDepthCrossFade"));
            // Crowds pass the skinned gate (Scene.cpp), so they wait for
            // their shadow programs too (pso-pass-declarations rules 6-7).
            builder.DeclareDraw(targets, m_CrowdDepthShader, forSkinned);
            // A foliage layer hands its own depth program with its caster
            // (Renderer3D::AddFoliageShadowCaster notes it).
            builder.DeclareContentDraws(targets, DrawContentLane::ShadowCaster);
            VirtualGeometryShadow::DeclareDraws(builder, targets, nullptr);
        }

        // The Virtual Shadow Map route: no depth attachment at all. Its raster
        // framebuffer has the scope texture as its one colour attachment, and
        // the fragment stage writes the page pool itself.
        const VirtualShadowMap& vsm = m_ShadowMap->GetVirtualShadowMap();
        if (const auto vsmTargets = vsm.GetRasterDrawTargets(); vsmTargets.has_value())
        {
            vsm.DeclareRasterDraws(builder, *vsmTargets);
            builder.DeclareDraw(*vsmTargets, m_GroomVsmDepthShader);
            builder.DeclareDraw(*vsmTargets, m_GroomVsmCrossFadeShader);
            builder.DeclareDraw(*vsmTargets, m_FamilyVsmShaders.Terrain, terrainPatches);
            builder.DeclareDraw(*vsmTargets, m_FamilyVsmShaders.Voxel);
            builder.DeclareDraw(*vsmTargets, m_FamilyVsmShaders.VoxelQuad);
            builder.DeclareDraw(*vsmTargets, m_FamilyVsmShaders.Foliage);
            builder.DeclareDraw(*vsmTargets, m_FamilyVsmShaders.FoliageImpostor);
            builder.DeclareDraw(*vsmTargets, m_FamilyVsmShaders.Crowd, forSkinned);
            if (const RHI::ResourceHandle cascades = m_ShadowMap->GetCSMHandle(); cascades.IsValid())
            {
                VirtualGeometryShadow::DeclareDraws(builder, DrawTargetSignature{}.WithDepthTexture(cascades),
                                                    &*vsmTargets);
            }
        }
    }

    ShadowRenderPass::~ShadowRenderPass() = default;

    void ShadowRenderPass::Init(const FramebufferSpecification& spec)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec = spec;

        // Create a depth-only framebuffer. The internal depth texture created by
        // Invalidate() will be replaced per-cascade via AttachDepthTextureArrayLayer.
        FramebufferSpecification shadowSpec;
        shadowSpec.Width = spec.Width;
        shadowSpec.Height = spec.Height;
        shadowSpec.Attachments = { FramebufferTextureFormat::ShadowDepth };
        m_ShadowFramebuffer = Framebuffer::Create(shadowSpec);

        // The groom route into the Virtual Shadow Map (issue #1323). A SECOND
        // shader rather than the cascade one because the VSM has no depth
        // attachment: its fragment stage resolves a page table and does an
        // imageAtomicMin into the physical pool. The vertex maths is shared
        // verbatim through include/GroomShadowWidening.glsl, so the two
        // techniques cannot drift about where a coat's shadow is.
        //
        // ONE params UBO, not one per item, because the VSM raster is a single
        // SEQUENTIAL region -- its clip levels are drawn one after another.
        // The cascade region forks, which is the only reason that one is a
        // per-item pool.
        m_GroomVsmDepthShader = Shader::Create("assets/shaders/VSM_GroomDepth.glsl");
        m_GroomVsmCrossFadeShader = Shader::Create("assets/shaders/VSM_GroomDepthCrossFade.glsl");
        m_FamilyViewUBO = UniformBuffer::Create(sizeof(FamilyViewParams), ShaderBindingLayout::UBO_USER_0, "VSMFamilyView");
        m_FamilyVsmShaders.Terrain = Shader::Create("assets/shaders/VSM_Terrain_Depth.glsl");
        m_FamilyVsmShaders.Voxel = Shader::Create("assets/shaders/VSM_Terrain_VoxelDepth.glsl");
        m_FamilyVsmShaders.VoxelQuad = Shader::Create("assets/shaders/VSM_Terrain_VoxelGreedyDepth.glsl");
        m_FamilyVsmShaders.Foliage = Shader::Create("assets/shaders/VSM_Foliage_Depth.glsl");
        m_FamilyVsmShaders.FoliageImpostor = Shader::Create("assets/shaders/VSM_Foliage_Impostor_Depth.glsl");
        // The crowd caster family (#2085): its cascade/atlas program and its
        // Virtual Shadow Map twin share one vertex stage.
        m_CrowdDepthShader = Shader::Create("assets/shaders/CrowdShadowDepth.glsl");
        m_FamilyVsmShaders.Crowd = Shader::Create("assets/shaders/VSM_CrowdShadowDepth.glsl");
        m_GroomVsmParamsUBO = UniformBuffer::Create(UBOStructures::GroomShadowParamsUBO::GetSize(),
                                                    ShaderBindingLayout::UBO_USER_0, "GroomShadowParams");
    }

    void ShadowRenderPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        (void)context;

        // The cached cascades' frame count (#2091): every Execute, so a frame
        // that did not process a cached cascade leaves a gap the next sees.
        ++m_CsmCacheFrame;
        m_CascadeCacheStats = {};

        // The opaque copies describe THIS frame's split or nothing (#1533): a
        // frame that renders no groom-split region -- no groom caster, VSM
        // owning the sun, no local shadow, shadows off -- must not leave a groom
        // sampling a copy an earlier frame wrote.
        if (m_ShadowMap)
        {
            m_ShadowMap->SetOpaqueCopyWritten(ShadowMap::OpaqueCopy::Cascades, false);
            m_ShadowMap->SetOpaqueCopyWritten(ShadowMap::OpaqueCopy::Atlas, false);
        }

        // Root-cause early-out for issue #522: when no light requested shadows this
        // frame the CSM/spot/point matrices are stale (identity), so rendering any
        // caster against them is pure waste (GPU + ×N cascade/face re-submission).
        // Scene already skips caster submission in this case, but gate here too so a
        // caster leaking through any other path can never paint a stale shadow map.
        const bool shadowsRequested = m_ShadowMap && m_ShadowMap->AnyShadowsRequested();

        // Grooms (issue #1323), gathered HERE rather than submitted by Scene:
        // the buffers a groom caster draws are built from cooked curves by
        // GroomRenderPass's cache, and that pass runs AFTER this one -- which is
        // precisely why a coat cast no shadow in any technique. So this pass
        // borrows the geometry through GroomRenderPass::AcquireShadowCaster.
        //
        // GATED ON SHADOWS BEING ACTIVE so a frame with shadows off does not
        // pay a cache build this pass will not use. GroomRenderPass acquires the
        // same entries moments later either way, and a GPU-deformed coat's
        // frame buffer is uploaded once per frame whichever pass asks first, so
        // nothing is built twice and nothing is built that was not going to be.
        if (shadowsRequested && m_ShadowMap && m_ShadowMap->IsEnabled())
        {
            OLO_PERF_SCOPE_AUTO("ShadowPass::CollectGrooms");
            CollectGroomCasters();
        }

        // A REQUESTED SHADOW MAP IS WRITTEN EVERY FRAME, CASTERS OR NOT.
        //
        // The receivers of a light that requested shadows sample its map this
        // frame whatever this pass does, so "nothing to cast" has to produce a
        // map that says so: cleared to far depth, which reads as lit. This gate
        // used to return when every caster list was empty, and the map kept what
        // it held: the shadow of the caster that had just been deleted, frozen
        // in place; the previous scene's shadows after a scene change; or, in a
        // process that had never drawn a caster, the texture's initial zeroes,
        // under which every receiver of the sun is fully shadowed. It was found
        // as the last of those (issue #1691's evidence scene has no casters and
        // rendered at about a third of its brightness), and the log said only
        // "skipped: no shadow casters submitted", once.
        //
        // What is left to skip is the case nobody samples: shadows off, or no
        // light asking for them this frame (issue #522).
        if (!m_ShadowMap || !m_ShadowMap->IsEnabled() || !shadowsRequested)
        {
            // Nothing samples the cascades, so the cached cascades' private
            // array (up to 64 MiB) goes too, as it does under VSM (#2091).
            if (m_ShadowMap)
                m_ShadowMap->ReleaseCascadeStaticCache();
            // Clear caster lists for next frame
            m_TerrainCastersLastFrame = static_cast<u32>(m_TerrainCasters.Num());
            m_CrowdCastersLastFrame = static_cast<u32>(m_CrowdCasters.Num());
            m_CrowdCasters.Reset();
            m_MeshCasters.Reset();
            m_SkinnedCasters.Reset();
            m_TerrainCasters.Reset();
            m_VoxelCasters.Reset();
            m_FoliageCasters.Reset();
            m_GroomCasters.Reset();
            return;
        }

        if (!m_ShadowFramebuffer)
        {
            OLO_CORE_ERROR("ShadowRenderPass::Execute: Shadow framebuffer not initialized!");
            return;
        }

        const u32 resolution = m_ShadowMap->GetResolution();

        // The crowd programs (#2085): a FAILED one is said once and loudly,
        // because every guest then casts no shadow in that technique.
        if (!m_CrowdCasters.IsEmpty())
        {
            if (m_ShadowMap->IsVirtualShadowMapActive())
                (void)ReadyCrowdProgram(m_FamilyVsmShaders.Crowd, m_WarnedCrowdVsmProgram);
        }

        // The CSM resolution is scene-driven (ShadowMap::SetSettings recreates
        // the textures on load), but nothing resized THIS framebuffer with it —
        // it kept its startup spec. GL forgave the mismatch (an FBO has no
        // intrinsic size; glClear covers the whole attached 4096 layer), but on
        // Vulkan the framebuffer spec IS the rendering scope's render area, so
        // a stale 1024 spec cleared and rendered only the top-left quarter of
        // each 4096 cascade while sampling spanned the full layer — depth 0
        // everywhere else, every fragment fully shadowed, and the whole
        // directional-light term vanished from the frame (#691; found
        // via olo_render_capture_target on ShadowMapCSMCascade0: GL all-white,
        // Vulkan black with one white quarter).
        if (m_ShadowFramebuffer->GetSpecification().Width != resolution ||
            m_ShadowFramebuffer->GetSpecification().Height != resolution)
        {
            m_ShadowFramebuffer->Resize(resolution, resolution);
        }

        // Save current viewport
        const auto prevViewport = RenderCommand::GetViewport();

        // Bind shadow framebuffer and set viewport to shadow resolution
        m_ShadowFramebuffer->Bind();
        RenderCommand::SetViewport(0, 0, resolution, resolution);

        // Render state for shadow rendering: depth test on, depth write on, no color
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetDepthMask(true);
        RenderCommand::SetColorMask(false, false, false, false);

        // Use front-face culling during shadow pass to reduce peter-panning
        RenderCommand::EnableCulling();
        RenderCommand::FrontCull();

        // ── Directional light: Virtual Shadow Maps (issue #702) ──
        //
        // Replaces the four fixed cascades below when enabled. The atlas block
        // after it still runs, but with VSM LocalLights on (the default) the
        // atlas has zero entries (Scene.cpp sets the count to 0) and does
        // nothing; with LocalLights off, a scene can use VSM for the sun and the
        // priority-ranked atlas for its spots and points.
        //
        // The page management runs HERE, at the start of the frame, on the pages
        // VirtualShadowMapMarkPass marked at the end of the last one; only the
        // marking needs the scene depth buffer, which does not exist yet. See the
        // frame-ordering comment in VirtualShadowMap.h.
        const bool useVirtualShadowMap = m_ShadowMap->IsVirtualShadowMapActive();
        // The cached cascades' static layers serve the CSM only (#2091).
        if (useVirtualShadowMap || m_ShadowMap->GetCachedCascadeMask() == 0u)
            m_ShadowMap->ReleaseCascadeStaticCache();
        if (useVirtualShadowMap)
        {
            // Clear the CSM cascades anyway, before doing any VSM work.
            //
            // VSM receivers use the physical pool. Clear unused CSM depth so
            // consumers that explicitly request legacy cascades see defined far
            // depth while VSM owns the directional light.
            //
            // Done here, while m_ShadowFramebuffer is still the bound target: the
            // VSM raster binds a framebuffer of its own.
            if (const auto& csmArray = m_ShadowMap->GetCSMTextureArray(); csmArray)
            {
                RenderCommand::DisableScissorTest();
                for (u32 cascade = 0; cascade < ShadowMap::MAX_CSM_CASCADES; ++cascade)
                {
                    m_ShadowFramebuffer->AttachDepthTextureArrayLayer(csmArray->GetRHIHandle(), cascade);
                    RenderCommand::ClearDepthOnly();
                }
            }

            auto& vsm = m_ShadowMap->GetVirtualShadowMap();

            // ── Virtual geometry into the VSM pages (issue #1149) ──
            //
            // Prepared FIRST, ahead of everything else in this block, because it
            // is what runs VirtualMeshRegistry::PrepareFrame — and the swept
            // bounds the invalidation below needs come out of that frame's
            // instance list. One ViewResources for every clip level: the VSM
            // raster is sequential, so the levels reuse one set.
            const bool virtualPrepared = VirtualGeometryShadow::PrepareViews(
                std::span<VirtualGeometryShadow::ViewResources>(&m_VsmVirtualResources, 1));
            // Collected whether or not anything is left to draw: this also
            // CLEARS the list, and the departure half of the invalidation below
            // has to run on a frame with NO virtual casters at all — which is
            // precisely the frame the last one was deleted on.
            const bool haveVirtualCasters = CollectVirtualCasterBounds();

            // BEFORE UpdatePages, which consumes the invalidations: running it
            // after would allocate and clear this frame's pages first, leaving a
            // mover's old silhouette baked into a page now marked clean.
            {
                const ShadowBrackets::Scope pagesBracket(ShadowBrackets::kVsmPages);
                OLO_PERF_SCOPE_AUTO("ShadowPass::VsmPages");
                vsm.SubmitDynamicInvalidations({ m_MeshCasters.GetData(), static_cast<sizet>(m_MeshCasters.Num()) }, { m_SkinnedCasters.GetData(), static_cast<sizet>(m_SkinnedCasters.Num()) }, Renderer3D::GetRenderOrigin());
                // Unconditional, for the same reason: with both lists empty it does
                // nothing, and with only the PREVIOUS list populated it is the only
                // thing that retires a deleted caster's shadow.
                SubmitVirtualDynamicInvalidations(vsm);
                // Grooms too (#1523), and unconditionally for the same departure
                // reason: m_GroomCasters was collected at the top of Execute.
                SubmitGroomDynamicInvalidations(vsm);
                SubmitFamilyDynamicInvalidations(vsm);
                vsm.UpdatePages();
            }

            const bool vsmVirtualCasters =
                virtualPrepared && haveVirtualCasters &&
                VirtualGeometryShadow::PrepareVirtualShadowMapRoute(m_VsmVirtualResources);

            const auto uploadBones = [](const ShadowSkinnedCaster& caster, UniformBuffer& animUBO) -> bool
            {
                animUBO.Bind();
                if (caster.boneCount == 0)
                    return true; // nothing to upload, not a failure
                const auto count = std::min(caster.boneCount,
                                            static_cast<u32>(ShaderBindingLayout::AnimationUBO::MAX_BONES));
                // Range-checked: this uploads `count` matrices from the returned
                // pointer, and GetBoneMatrixPtr validates only the first one.
                const glm::mat4* boneMatrices = FrameDataBufferManager::Get().GetBoneMatrixRange(caster.boneBufferOffset, count);
                if (!boneMatrices)
                    return false; // GetBoneMatrixRange already logged the range
                animUBO.SetData(boneMatrices, count * sizeof(glm::mat4));
                return true;
            };

            // The clip levels worth a cluster-cull dispatch: those whose ortho
            // frustum any shadow-casting virtual instance actually reaches. A
            // level nothing touches is dropped here rather than dispatched and
            // rejected thread by thread on the GPU — sixteen levels against four
            // cascades is the one place this route could cost more than the one
            // it replaces, and this is what keeps it from doing so.
            bool virtualLevelsToDraw = false;
            if (vsmVirtualCasters)
            {
                BuildVirtualClipViews(vsm);
                virtualLevelsToDraw = !m_VsmClipViews.IsEmpty();
            }

            // ONE external route that runs BOTH families, not two seams.
            // RenderCasters takes a single ExternalCasterRenderer, and the
            // scope it is invoked in -- framebuffer, viewport, page table,
            // dirty-page pyramid -- is what both need; composing here keeps
            // grooms inside that scope without widening the VSM's own API for
            // a second caller (issue #1323).
            const bool groomLevelsToDraw = !m_GroomCasters.IsEmpty() && m_GroomVsmDepthShader &&
                                           m_GroomVsmDepthShader->IsReady() && m_GroomVsmParamsUBO;
            // ...and the lamps the VSM serves from its local-light layers (#1592),
            // through the same program at the layers' own resolution.
            const bool groomLayersToDraw = groomLevelsToDraw && vsm.AreLocalLightsActive() &&
                                           vsm.GetLocalLayerCount() > 0u;
            if (!m_GroomCasters.IsEmpty())
            {
                WarnIfGroomVsmProgramFailed();
            }
            VirtualShadowMap::ExternalCasterRenderer renderVirtualCasters;
            const bool familyViewsToDraw = !m_TerrainCasters.IsEmpty() || !m_VoxelCasters.IsEmpty() || !m_FoliageCasters.IsEmpty() ||
                                           !m_CrowdCasters.IsEmpty();
            if (familyViewsToDraw)
                EnsureItemResources(1, 64);
            if (virtualLevelsToDraw || groomLevelsToDraw || familyViewsToDraw)
            {
                renderVirtualCasters = [this, &vsm, virtualLevelsToDraw, groomLevelsToDraw, familyViewsToDraw]()
                {
                    u32 drawn = 0;
                    if (virtualLevelsToDraw)
                    {
                        const ShadowBrackets::Scope bracket(ShadowBrackets::kVirtualGeometry);
                        drawn += VirtualGeometryShadow::RenderVirtualShadowMapLevels(
                            { m_VsmClipViews.GetData(), static_cast<sizet>(m_VsmClipViews.Num()) }, VSM::kVirtualResolution,
                            [&vsm]()
                            { vsm.BindPhysicalPoolImage(); }, m_VsmVirtualResources);
                    }
                    if (groomLevelsToDraw)
                    {
                        const ShadowBrackets::Scope bracket(ShadowBrackets::kGroomCasters);
                        drawn += RenderGroomVirtualShadowLevels(vsm);
                    }
                    if (familyViewsToDraw)
                        drawn += RenderFamilyVirtualViews(vsm, false);
                    return drawn;
                };
            }

            // The local-light layers' external route: grooms, then the families,
            // the order the clip levels draw them in.
            VirtualShadowMap::ExternalCasterRenderer renderLocalCasters;
            if (groomLayersToDraw || familyViewsToDraw)
            {
                renderLocalCasters = [this, &vsm, groomLayersToDraw, familyViewsToDraw]()
                {
                    u32 drawn = 0;
                    if (groomLayersToDraw)
                    {
                        const ShadowBrackets::Scope bracket(ShadowBrackets::kGroomCasters);
                        drawn += RenderGroomVirtualShadowLocalLayers(vsm);
                    }
                    if (familyViewsToDraw)
                        drawn += RenderFamilyVirtualViews(vsm, true);
                    return drawn;
                };
            }

            OLO_PERF_SCOPE_AUTO("ShadowPass::VsmCasters");
            vsm.RenderCasters({ m_MeshCasters.GetData(), static_cast<sizet>(m_MeshCasters.Num()) }, { m_SkinnedCasters.GetData(), static_cast<sizet>(m_SkinnedCasters.Num()) }, Renderer3D::GetRenderOrigin(), uploadBones,
                              renderVirtualCasters, renderLocalCasters);
            vsm.EndFrame();

            // RenderCasters binds a framebuffer of its own (the virtual-resolution
            // raster scope) and leaves the DEFAULT one bound. Restore this pass's
            // target and viewport, or the local-light atlas block below clears and
            // renders into the back buffer instead of the atlas.
            m_ShadowFramebuffer->Bind();
            RenderCommand::SetViewport(0, 0, resolution, resolution);
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthMask(true);
            RenderCommand::SetColorMask(false, false, false, false);
            RenderCommand::EnableCulling();
            RenderCommand::FrontCull();
        }

        // Each active shadow view records all caster families in one item.
        // Upload objects and cull outputs are prepared before either region.
        const bool recordingInstancedDraws = RendererProfiler::GetInstance().IsRecordingInstancedDraws();

        // The largest upload any item can make: one batch holds at most every
        // static caster, and the per-caster uploads (skinned, voxel) hold one.
        const u32 itemInstanceCapacity = std::max<u32>(64u, static_cast<u32>(m_MeshCasters.Num()));

        // Resolved per region, not once up front, so a frame makes exactly the
        // library lookups it made before (a VSM frame with no atlas entries made
        // none, and the skinned lookup only ever ran with skinned casters present).
        // See ShadowCasterShaders for why an item does not do this itself.
        ShadowCasterShaders casterShaders;
        const auto resolveCasterShaders = [this, &casterShaders]()
        {
            casterShaders.Mesh = Renderer3D::GetShaderLibrary().Get("ShadowDepth");
            if (!m_SkinnedCasters.IsEmpty())
            {
                casterShaders.Skinned = Renderer3D::GetShaderLibrary().Get("ShadowDepthSkinned");
            }
            casterShaders.Voxel = Renderer3D::GetVoxelDepthShader();
            casterShaders.VoxelQuad = Renderer3D::GetVoxelGreedyDepthShader();
            casterShaders.Crowd = m_CrowdCasters.IsEmpty() ? nullptr : ReadyCrowdProgram(m_CrowdDepthShader, m_WarnedCrowdProgram);
            if (!m_TerrainCasters.IsEmpty())
            {
                casterShaders.Terrain = Renderer3D::GetShaderLibrary().Get("Terrain_Depth");
                if (!casterShaders.Terrain)
                    casterShaders.Terrain = Renderer3D::GetTerrainDepthShader();
            }
            if (!m_GroomCasters.IsEmpty())
            {
                casterShaders.Groom = Renderer3D::GetShaderLibrary().Get("GroomStrandDepth");
                // READY, not merely non-null, and dropped here so ONE predicate
                // serves the draw, the tally and the panel. OpenGLShader::Bind()
                // returns WITHOUT issuing glUseProgram on a Failed program, so
                // drawing the groom VAOs after it would replay them through
                // whichever depth program the previous caster family left bound --
                // garbage occluder depth in the cascade rather than simply casting
                // nothing. Nulling it makes the family ABSENT, which is a state
                // the counters report honestly. Same check the VSM route makes.
                if (casterShaders.Groom && !casterShaders.Groom->IsReady())
                {
                    casterShaders.Groom = nullptr;
                }
                // The cross-fade variant (#1612), resolved here for the same
                // reason, and only when a caster needs it.
                if (std::ranges::any_of(m_GroomCasters, [](const ShadowGroomCaster& caster)
                                        { return caster.crossFading; }))
                {
                    casterShaders.GroomCrossFade = Renderer3D::GetShaderLibrary().Get("GroomStrandDepthCrossFade");
                    WarnIfGroomCrossFadeCasterFailed(casterShaders.GroomCrossFade.Raw());
                    if (casterShaders.GroomCrossFade && !casterShaders.GroomCrossFade->IsReady())
                    {
                        casterShaders.GroomCrossFade = nullptr;
                    }
                }
            }
        };

        // THE OPAQUE COPIES (#1533). A groom's strands must be shadowed by the
        // body they grow on, and a map with the fur in it cannot say so: sampled
        // at a strand, it occludes the coat with its own strands, which the
        // density volume already counts -- so grooms used to sample it at the
        // coat's light-exit point, OUTSIDE the body, and the body shadowed none
        // of its fur. So a region with a groom caster renders its opaque
        // casters, copies the map into ShadowMap's opaque copy, and then takes
        // its grooms on top, uncleared. The strands sample the copy where they
        // are; every other receiver samples the whole map.
        const bool splitForGrooms =
            !m_GroomCasters.IsEmpty() && m_HasGroomReceivers && !Levers::FaultGroomShadowAtCoatExit();
        const auto recordRegionForGrooms =
            [&](const ShadowPassType type, const ShadowMap::OpaqueCopy which,
                const std::function<bool(const ActiveShadowView&)>& selectTarget, const bool clearPerItem,
                const std::function<void()>& copyToOpaque)
        {
            if (splitForGrooms && casterShaders.Groom && m_ShadowMap->EnsureOpaqueCopy(which))
            {
                RecordShadowRegion(type, casterShaders, recordingInstancedDraws, itemInstanceCapacity, selectTarget,
                                   clearPerItem, ShadowCasterFilter::NoGrooms);
                // A view whose target was not selected drew no opaque casters:
                // copyToOpaque skips it, and its opaque texels still hold an
                // earlier frame's. One flag covers the whole array, so such a
                // frame publishes no copy and the grooms keep the light-exit
                // receiver, as on the frame the opaque layers are added.
                const bool opaqueComplete = AllItemTargetsSelected();
                copyToOpaque();
                RecordShadowRegion(type, casterShaders, recordingInstancedDraws, itemInstanceCapacity, selectTarget,
                                   /*clearPerItem=*/false, ShadowCasterFilter::GroomsOnly);
                m_ShadowMap->SetOpaqueCopyWritten(which, opaqueComplete);
                return;
            }
            RecordShadowRegion(type, casterShaders, recordingInstancedDraws, itemInstanceCapacity, selectTarget,
                               clearPerItem);
        };

        // Render CSM cascades (skipped entirely when VSM owns the directional light)
        if (const auto& csmArray = m_ShadowMap->GetCSMTextureArray(); csmArray && !useVirtualShadowMap)
        {
            if (!m_LoggedOnce)
            {
                OLO_CORE_INFO("ShadowRenderPass: Rendering {} CSM cascades, resolution={}, FBO={}, textureID={}",
                              ShadowMap::MAX_CSM_CASCADES, resolution, m_ShadowFramebuffer->GetRHIHandle(), csmArray->GetRHIHandle());
                m_LoggedOnce = true;
            }

            // Collect the cascades that will render this frame — the region's
            // items, in cascade order — before any of them records.
            const bool cascadesAreSampled = m_ShadowMap->IsDirectionalShadowRequested();
            const bool savingsEnabled = Levers::ShadowSavings() != Levers::Tristate::Off;
            // Water mirrors and realtime probes sample the cascades at places
            // the camera does not see: their casters must all be there.
            const bool useVisibleCull = savingsEnabled && !Renderer3D::IsCullingCameraFrozen() && !Renderer3D::HasOffscreenShadowReceivers();
            const glm::mat4& camView = Renderer3D::GetViewMatrix();
            const glm::mat4& camProj = Renderer3D::GetProjectionMatrix();
            const glm::vec4 splitDistances = m_ShadowMap->GetCascadePlaneDistances();
            const f32 lightShaftReach = Renderer3D::GetLightShaftReach();
            const ShadowSettings& sampling = m_ShadowMap->GetSettings();
            const auto receiverPad = [&](const u32 cascade)
            {
                return CascadeLayout::ReceiverPadTexels(sampling.SoftShadows, sampling.Softness, sampling.NormalBiasTexels,
                                                        sampling.NormalBias, m_ShadowMap->GetCascadeTexelWorldSize(cascade));
            };
            m_ActiveViews.Reset();
            for (u32 cascade = 0; cascade < ShadowMap::MAX_CSM_CASCADES; ++cascade)
            {
                const glm::mat4& lightVP = m_ShadowMap->GetCSMMatrix(cascade);
                const f32 nearSplit = (cascade == 0u) ? 0.0f
                                                      : splitDistances[static_cast<i32>(cascade - 1u)] * CascadeLayout::kVisibleSliceNear;
                f32 farSplit = splitDistances[static_cast<i32>(cascade)] * CascadeLayout::kVisibleSliceFar;
                // No surface is shadowed beyond the last split, but the fog's light shafts are, as far
                // as the last cascade's map reaches (fogCsmShadowTap in FroxelFogScatter.comp).
                if (cascade + 1u == ShadowMap::MAX_CSM_CASCADES)
                    farSplit = std::max(farSplit, lightShaftReach);
                const glm::mat4 cullVP =
                    useVisibleCull
                        ? CascadeLayout::BuildVisibleCascadeCullVP(lightVP, camView, camProj, nearSplit, farSplit, resolution,
                                                                   receiverPad(cascade))
                        : lightVP;
                const Frustum cascadeFrustum(cullVP);

                // Skip cascade if no bounded casters pass the frustum test and no unbounded
                // casters (terrain, foliage, voxel, VIRTUAL GEOMETRY) exist.
                //
                // Virtual geometry belongs in the UNBOUNDED set, and leaving it out was a silent
                // correctness bug: this early-`continue` skips the cascade entirely, so a scene
                // whose only shadow casters were VirtualMeshComponents cast NO SHADOWS AT ALL —
                // RenderCascadeOrFace (which is what calls VirtualGeometryShadow::RenderCascade)
                // never ran. It only looked like it worked because every test scene happened to
                // contain at least one classic MeshComponent — a ground plane — holding the
                // cascade open for it. Delete the ground and the Nanite shadows vanish with it,
                // which is exactly how this was found.
                //
                // "Unbounded" rather than frustum-tested because the registry's per-instance
                // bounds are not in the CPU-side caster lists at all; the cluster cull does the
                // culling on the GPU, per cluster, against this same cascade frustum. Asking
                // whether ANY virtual instance casts is the cheap, conservative CPU-side answer —
                // and it is precisely the question VirtualGeometryShadow::RenderCascade itself
                // asks before doing any work, so a cascade opened here for virtual geometry that
                // then turns out to be empty costs a framebuffer attach and a depth clear, not a
                // dispatch.
                const bool hasUnbounded = !m_TerrainCasters.IsEmpty() ||
                                          !m_FoliageCasters.IsEmpty() ||
                                          !m_VoxelCasters.IsEmpty() ||
                                          AnyVirtualShadowCaster();
                // ...and that skip applies only to cascades nobody samples. When
                // the directional light requested shadows this frame its
                // receivers read every cascade, so a cascade with no caster in
                // it still has to be cleared: skipped, it kept the depth of the
                // last frame that drew into it, laid out for that frame's
                // matrices, and a caster that walked out of the near cascade
                // left its shadow behind on the ground. An empty cascade costs
                // an attach and a depth clear.
                if (!hasUnbounded && !cascadesAreSampled)
                {
                    const u8 cascadeBit = cascade < 8u ? static_cast<u8>(1u << cascade) : 0u;
                    const bool anyMesh = std::ranges::any_of(m_MeshCasters,
                                                             [&](const ShadowMeshCaster& c)
                                                             { return (c.cascadeMask & cascadeBit) != 0u && !ShouldCull(c.WorldBounds, cascadeFrustum); });
                    const bool anySkinned = !anyMesh && std::ranges::any_of(m_SkinnedCasters,
                                                                            [&](const ShadowSkinnedCaster& c)
                                                                            { return (c.cascadeMask & cascadeBit) != 0u && !ShouldCull(c.WorldBounds, cascadeFrustum); });
                    // GROOMS ARE BOUNDED CASTERS (#1323), so they belong in
                    // this test rather than in the unbounded set above: the
                    // strand build publishes the box the emitted centrelines
                    // actually occupy, in THIS pose. Leaving them out would
                    // skip a cascade whose only caster is a coat -- the exact
                    // hole virtual geometry had from #702 to #1149, one caster
                    // family over.
                    const bool anyGroom = !anyMesh && !anySkinned &&
                                          std::ranges::any_of(m_GroomCasters,
                                                              [&](const ShadowGroomCaster& c)
                                                              { return !ShouldCull(c.WorldBounds, cascadeFrustum); });
                    // Crowds are bounded too (#2085): the union of their guests' envelopes.
                    const bool anyCrowd = !anyMesh && !anySkinned && !anyGroom &&
                                          std::ranges::any_of(m_CrowdCasters,
                                                              [&](const ShadowCrowdCaster& c)
                                                              { return (c.cascadeMask & cascadeBit) != 0u && !ShouldCull(c.WorldBounds, cascadeFrustum); });
                    if (!anyMesh && !anySkinned && !anyGroom && !anyCrowd)
                        continue; // No work for this cascade — skip all GL state changes
                }

                m_ActiveViews.Add({ cascade, lightVP, cascadeFrustum, ShadowCacheLayer::All, true, cullVP });
            }

            if (!m_ActiveViews.IsEmpty())
            {
                resolveCasterShaders();
                // A cascade whose target was not selected in the main region
                // (#2091): FinishCachedCascades invalidates it. The items may
                // record on workers, each with its own cascade bit.
                std::atomic<u32> movingNotSelected{ 0u };
                std::atomic<u32> anyNotSelected{ 0u };
                const auto selectLayer = [&](const ActiveShadowView& view)
                {
                    const bool cached = view.Layer == ShadowCacheLayer::DynamicOnly;
                    // The layer selection and the depth clear are per ITEM,
                    // not per region: on Vulkan the framebuffer's attachment
                    // selection and the pending clear live in the recording
                    // context (amendment (92) rule 2), and one layer per
                    // cascade keeps the items' writes disjoint (rule 5).
                    // Inline, this is the attach / clear / draw sequence the
                    // sequential loop ran per cascade. Classic, terrain,
                    // foliage and virtual geometry share this item's layer.
                    if (!(cached && Levers::FaultCsmMovingTargetLost()) &&
                        m_ShadowFramebuffer->AttachDepthTextureArrayLayer(csmArray->GetRHIHandle(), view.Index))
                    {
                        return true;
                    }
                    anyNotSelected.fetch_or(1u << view.Index, std::memory_order_relaxed);
                    if (cached)
                        movingNotSelected.fetch_or(1u << view.Index, std::memory_order_relaxed);
                    return false;
                };
                // ONLY THE RECEIVERS' TEXELS of each cascade: a strand samples
                // where its own coat projects, so the rest of a layer is never
                // read. At the dog's 4096^2 cascades the whole-layer copy cost
                // ~0.3 ms of GPU; the coat's rect is a few percent of a layer.
                const u32 side = m_ShadowMap->GetResolution();
                const ShadowBrackets::Scope regionBracket(ShadowBrackets::kCsm);
                OLO_PERF_SCOPE_AUTO("ShadowPass::Csm");
                // THE CACHED CASCADES (#2091): their invalidated static layers
                // are redrawn and copied into the cache, the others restored
                // from it, and the region below then draws only their moving
                // casters, uncleared. With no cascade cached it is the region
                // as before.
                bool cachedCascades = false;
                if (const u32 cachedMask = m_ShadowMap->GetCachedCascadeMask(); cachedMask != 0u)
                {
                    ClassifyCascadeCasters(cachedMask);
                    cachedCascades =
                        PrepareCachedCascades(casterShaders, recordingInstancedDraws, itemInstanceCapacity, splitForGrooms);
                }
                // Every cached cascade the main region records into is lost
                // when the backend threw any of its recorded work away: a draw
                // is not attributed to the item that asked for it.
                u32 regionCachedMask = 0u;
                u32 regionDrawnMask = 0u;
                for (const ActiveShadowView& view : m_ActiveViews)
                {
                    regionDrawnMask |= 1u << view.Index;
                    if (view.Layer == ShadowCacheLayer::DynamicOnly)
                        regionCachedMask |= 1u << view.Index;
                }
                const u64 regionFaultsBefore = RenderCommand::GetRecordingFaultCount();
                m_CrowdCullFailed = false;
                if (!m_ActiveViews.IsEmpty())
                {
                    recordRegionForGrooms(ShadowPassType::CSM, ShadowMap::OpaqueCopy::Cascades, selectLayer,
                                          /*clearPerItem=*/true,
                                          [&]()
                                          {
                                              // Into the same array's opaque layers (#1533,
                                              // ShadowMap::OPAQUE_CSM_LAYER_BASE).
                                              for (i64 item = 0; item < m_ActiveViews.Num(); ++item)
                                              {
                                                  const ActiveShadowView& view = m_ActiveViews[item];
                                                  if (m_ItemTargetSelected[item] == 0u)
                                                  {
                                                      continue;
                                                  }
                                                  u32 x = 0;
                                                  u32 y = 0;
                                                  u32 width = 0;
                                                  u32 height = 0;
                                                  if (!GroomReceiverTexelRect(view.LightVP, 0u, 0u, side, x, y, width, height))
                                                  {
                                                      continue;
                                                  }
                                                  const auto layer = static_cast<i32>(view.Index);
                                                  const auto opaqueLayer =
                                                      static_cast<i32>(view.Index + ShadowMap::OPAQUE_CSM_LAYER_BASE);
                                                  RenderCommand::CopyImageSubDataRegion(
                                                      csmArray->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2DArray,
                                                      0, static_cast<i32>(x), static_cast<i32>(y), layer, csmArray->GetRHIHandle(),
                                                      RendererAPI::TextureTargetType::Texture2DArray, 0, static_cast<i32>(x),
                                                      static_cast<i32>(y), opaqueLayer, width, height);
                                              }
                                          });
                }
                if (cachedCascades)
                {
                    u32 lostMask = movingNotSelected.load(std::memory_order_relaxed);
                    u32 stillLostMask = anyNotSelected.load(std::memory_order_relaxed);
                    // A failed crowd cull drew no guest, like a dropped draw.
                    if (RenderCommand::GetRecordingFaultCount() != regionFaultsBefore || m_CrowdCullFailed)
                    {
                        lostMask |= regionCachedMask;
                        stillLostMask |= regionDrawnMask;
                    }
                    FinishCachedCascades(lostMask, stillLostMask);
                }
            }
        }

        // Render the local-light shadow atlas (issue #435): attach the atlas
        // once, clear it whole (glClear ignores the viewport), then render
        // each entry — a spot tile or one point-light cube face — with the
        // viewport set to its packed sub-rect. Rasterisation is clipped by
        // the viewport, so tiles can't bleed into each other.
        if (const auto& atlas = m_ShadowMap->GetAtlasTextureArray();
            atlas && m_ShadowMap->GetAtlasEntryCount() > 0)
        {
            // Not attached: no clear and no tile is drawn (selectTile), so
            // nothing lands in the framebuffer's fallback target.
            bool atlasAttached = m_ShadowFramebuffer->AttachDepthTextureArrayLayer(atlas->GetRHIHandle(), 0);
            // glClear honours the scissor box (not the viewport) — force it
            // off so the whole-atlas clear can't be clipped by leaked state.
            RenderCommand::DisableScissorTest();
            if (atlasAttached)
                RenderCommand::ClearDepthOnly();
            // The attach and the clear stay BEFORE the fork, unlike the CSM
            // region's: every entry is a tile of this one layer, and the fork
            // materialises the pending clear on the primary and pre-transitions
            // the attachment, so the items open their scopes with identity
            // transitions on a shared target — the case amendment (92) rule 5
            // was written for.

            // Collect the entries that will render — the region's items, in
            // entry order. An entry without a tile is skipped, as before.
            m_ActiveViews.Reset();
            const u32 entryCount = m_ShadowMap->GetAtlasEntryCount();
            for (u32 entry = 0; entry < entryCount; ++entry)
            {
                if (m_ShadowMap->GetAtlasEntryRect(entry).Size == 0)
                    continue;

                const glm::mat4& lightVP = m_ShadowMap->GetAtlasEntryMatrix(entry);
                m_ActiveViews.Add({ entry, lightVP, Frustum(lightVP), ShadowCacheLayer::All, true, lightVP });
            }

            // An atlas that could not be attached runs neither half: the groom
            // split would copy an uncleared layer and then draw over it.
            if (atlasAttached && !m_ActiveViews.IsEmpty())
            {
                resolveCasterShaders();
                const auto selectTile = [&](const ActiveShadowView& view)
                {
                    // The viewport is per item: the fork seeds every item with
                    // the full-atlas viewport the prologue set (rule 4) and the
                    // item narrows it to its own tile. Written only between
                    // the regions, on the render thread.
                    if (!atlasAttached)
                        return false;
                    const auto& rect = m_ShadowMap->GetAtlasEntryRect(view.Index);
                    RenderCommand::SetViewport(rect.X, rect.Y, rect.Size, rect.Size);
                    return true;
                };
                // Per entry, the receivers' texels inside its tile. The tile's
                // rect is in the same texel space the sampling reads it in
                // (TileScaleOffset), which is the space the tile was drawn in
                // on every backend whose local shadows work at all. The groom
                // half re-attaches the layer, uncleared, because the copies
                // closed the scope.
                const ShadowBrackets::Scope regionBracket(ShadowBrackets::kAtlas);
                OLO_PERF_SCOPE_AUTO("ShadowPass::Atlas");
                recordRegionForGrooms(ShadowPassType::Atlas, ShadowMap::OpaqueCopy::Atlas, selectTile,
                                      /*clearPerItem=*/false,
                                      [&]()
                                      {
                                          // Into the atlas array's opaque layer (#1533).
                                          for (i64 item = 0; item < m_ActiveViews.Num(); ++item)
                                          {
                                              const ActiveShadowView& view = m_ActiveViews[item];
                                              if (m_ItemTargetSelected[item] == 0u)
                                              {
                                                  continue;
                                              }
                                              const auto& tile = m_ShadowMap->GetAtlasEntryRect(view.Index);
                                              u32 x = 0;
                                              u32 y = 0;
                                              u32 width = 0;
                                              u32 height = 0;
                                              if (!GroomReceiverTexelRect(view.LightVP, tile.X, tile.Y, tile.Size, x, y, width,
                                                                          height))
                                              {
                                                  continue;
                                              }
                                              RenderCommand::CopyImageSubDataRegion(
                                                  atlas->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2DArray, 0,
                                                  static_cast<i32>(x), static_cast<i32>(y), 0, atlas->GetRHIHandle(),
                                                  RendererAPI::TextureTargetType::Texture2DArray, 0, static_cast<i32>(x),
                                                  static_cast<i32>(y), static_cast<i32>(ShadowMap::OPAQUE_ATLAS_LAYER),
                                                  width, height);
                                          }
                                          atlasAttached =
                                              m_ShadowFramebuffer->AttachDepthTextureArrayLayer(atlas->GetRHIHandle(), 0);
                                      });
            }
        }

        // Restore state
        RenderCommand::SetColorMask(true, true, true, true);
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetDepthMask(true);
        RenderCommand::BackCull();
        m_ShadowFramebuffer->Unbind();
        RenderCommand::SetViewport(prevViewport.x, prevViewport.y, prevViewport.width, prevViewport.height);

        // Every foliage cull of the frame is behind us. Their slots' overflow
        // demand is copied out in the frame epilogue (CaptureFoliageCullDemand),
        // not here: a copy here waits for every shader write before it and so
        // serialised this pass against the passes after it (#1581).
        m_FoliageDemandCaptures.Reset();
        for (const auto& caster : m_FoliageCasters)
        {
            if (caster.renderer && !m_FoliageDemandCaptures.Contains(caster.renderer))
                m_FoliageDemandCaptures.Add(caster.renderer);
        }

        // Clear caster lists for next frame (vectors keep their allocation)
        m_TerrainCastersLastFrame = static_cast<u32>(m_TerrainCasters.Num());
        m_CrowdCastersLastFrame = static_cast<u32>(m_CrowdCasters.Num());
        m_CrowdCasters.Reset();
        m_MeshCasters.Reset();
        m_SkinnedCasters.Reset();
        m_TerrainCasters.Reset();
        m_VoxelCasters.Reset();
        m_FoliageCasters.Reset();
        m_GroomCasters.Reset();
    }

    void ShadowRenderPass::RecordShadowRegion(const ShadowPassType type, const ShadowCasterShaders& shaders,
                                              const bool recordingInstancedDraws,
                                              const u32 instanceCapacity,
                                              const std::function<bool(const ActiveShadowView&)>& selectTarget,
                                              const bool clearPerItem,
                                              const ShadowCasterFilter filter)
    {
        const auto activeCount = static_cast<u32>(m_ActiveViews.Num());
        m_CasterFilter = filter;
        EnsureItemResources(activeCount, instanceCapacity);
        // Sized and zeroed before the fork; each item writes only its own.
        m_ItemTargetSelected.SetNum(static_cast<i64>(activeCount), EAllowShrinking::No);
        for (u8& selected : m_ItemTargetSelected)
            selected = 0u;
        // Every terrain view samples the same snow image. Its first use (and
        // a compute update) may leave a non-sampled layout, so transition on
        // the primary before the workers inherit their frozen layout state.
        if (filter != ShadowCasterFilter::GroomsOnly && !m_TerrainCasters.IsEmpty())
        {
            const auto snowDepth = SnowAccumulationSystem::GetSnowDepthTextureHandle();
            if (snowDepth.IsValid())
            {
                const RHI::Barrier snowRead{ .Resource = snowDepth,
                                             .Before = RHI::Access::StorageReadWrite,
                                             .After = RHI::Access::ShaderSampleRead };
                RenderCommand::IssueBarrierBatch(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch,
                                                 std::span<const RHI::Barrier>(&snowRead, 1));
            }
        }
        if (static_cast<sizet>(m_VirtualItemResources.Num()) < activeCount)
            m_VirtualItemResources.SetNum(static_cast<i64>(activeCount), EAllowShrinking::No);
        // The groom half of a split region draws no virtual geometry (#1533),
        // so it prepares none: the registry's frame and residency work ran for
        // the opaque half already.
        const bool virtualCasters =
            filter != ShadowCasterFilter::GroomsOnly &&
            VirtualGeometryShadow::PrepareViews(
                std::span<VirtualGeometryShadow::ViewResources>(m_VirtualItemResources.GetData(), activeCount));

        // Foliage GPU culling for a batch of this region's views (issue #1235),
        // run HERE and not inside recordItem. The region records in parallel
        // on Vulkan, and a cull dispatched from an item would upload its header
        // through a one-shot submit and write a buffer a sibling item also
        // writes -- both hard errors under amendment (92) rule 6, and both
        // observed before this moved out. Each item's draws then only READ the
        // slot this cull filled for it: view `first + slot` into slot `slot`.
        //
        // Its own GPU bracket (#1391), beside FoliageCasters: a batch's culls
        // are dispatched before any of its views draws, so the casters'
        // bracket cannot contain them.
        const bool cullsFoliage = filter != ShadowCasterFilter::GroomsOnly && !m_FoliageCasters.IsEmpty();
        const auto cullFoliageViews = [&](const u32 first, const u32 count)
        {
            const ShadowBrackets::Scope cullBracket(ShadowBrackets::kFoliageCull, cullsFoliage);
            for (sizet foliageIndex = 0; foliageIndex < static_cast<sizet>(m_FoliageCasters.Num()); ++foliageIndex)
            {
                auto& caster = m_FoliageCasters[static_cast<i64>(foliageIndex)];
                if (!caster.renderer || !cullsFoliage)
                    continue;
                caster.renderer->ResetShadowViewCulling();
                for (u32 slot = 0; slot < count; ++slot)
                {
                    // A cached cascade's half that does not draw this foliage
                    // (#2091) culls none of it: RenderCascadeOrFace skips it there.
                    const ActiveShadowView& slotView = m_ActiveViews[first + slot];
                    if (slotView.Layer != ShadowCacheLayer::All &&
                        !CacheLayerDraws(slotView.Layer, FoliageStaticIn(static_cast<u32>(foliageIndex), slotView.Index)))
                    {
                        continue;
                    }
                    // lightVP is world-space, which is what MakeCullInputs converts
                    // from. The DISTANCE half of the test still uses the main view's
                    // position: the plants a cascade must draw are the ones the
                    // beauty pass draws, and those are chosen by distance from the
                    // VIEWER, not from the light.
                    // The CULLING camera's position, not the render camera's — the
                    // same source Scene.cpp's main-view cull uses. With the observer
                    // frozen (#726) the beauty pass draws the frozen survivor set,
                    // and a cascade measuring distance from the LIVE camera would
                    // cull away the casters of everything the frozen view still
                    // draws: the plants would keep their pixels and lose their
                    // shadows, which reads as a lighting bug rather than as the
                    // debug tool doing something.
                    FoliageGPUCuller::ViewInputs inputs = caster.renderer->MakeCullInputs(
                        slotView.CullVP, Renderer3D::GetCullViewPosition());
                    // A batch reuses the four slots, so the view's own index
                    // keys its sizing record, not the slot (#1911); the atlas
                    // region's views after the cascades', so the two regions'
                    // first views do not share one.
                    // A cascade is keyed by its own index (#2091): a cached
                    // cascade's static and moving halves cull in different
                    // regions, at different positions, and must keep one record.
                    inputs.SizingViewId = type == ShadowPassType::Atlas ? kAtlasSizingViewBase + first + slot : slotView.Index;
                    caster.renderer->DispatchShadowViewCulling(slot, inputs);
                }
            }
        };
        // THE REGION IN BATCHES OF THE FOLIAGE CULL'S SHADOW SLOTS (#1590). The
        // cull has FoliageGPUCuller::kMaxShadowViews of them, and a view past
        // the last drew every generated plant on the island, uncompacted: a
        // point light's fifth and sixth cube faces, and every face of the
        // lights after it, which is what put 0.1-0.9 s of GPU into the
        // acceptance scene's atlas. So a region with more views than slots
        // culls a batch, records it, and lets the next batch's culls reuse the
        // slots only after its draws (the barrier VSM's sequential views take).
        // Without foliage the region stays one batch, as it always was.
        // Levers::FaultShadowFoliageCullCap restores the single batch.
        // The crowd casters' culls (#2085) have CrowdShadowCaster::kMaxViews
        // view slots, so a region with crowds is batched by those too.
        // Crowd guests are moving casters: a cached cascade's static rebuild
        // (#2091), a region of StaticOnly views, draws none, so it culls none.
        const bool cullsCrowds = filter != ShadowCasterFilter::GroomsOnly && !m_CrowdCasters.IsEmpty() &&
                                 std::ranges::any_of(m_ActiveViews, [](const ActiveShadowView& view)
                                                     { return view.Layer != ShadowCacheLayer::StaticOnly; });
        u32 batchSize = (cullsFoliage && !Levers::FaultShadowFoliageCullCap())
                            ? FoliageGPUCuller::kMaxShadowViews
                            : std::max(activeCount, 1u);
        if (cullsCrowds)
            batchSize = std::min(batchSize, CrowdShadowCaster::kMaxViews);
        // The fork policy (#1340). A batch's work is the caster draws its
        // items will record: view x caster pairs that survive the same CPU
        // frustum test the items run (mesh and skinned casters), plus every
        // other caster kind once per view. Submitted-caster counts do not
        // predict it — MaterialLab's 464 view x caster pairs lose when forked
        // (most are culled per cascade) while Courtyard's 428 win. Counting
        // stops as soon as the threshold is reached (the decision is then
        // made, so WorkUnits saturates there) or after kShadowWorkTestCap
        // tests (then the default forks: the items' culling is itself the
        // work; an explicit override gets the pairs counted). It runs
        // only where a fork is possible at all: on a backend or in a state
        // that cannot fork, the result would be thrown away.
        const u32 minWorkToFork = Levers::VulkanParallelShadowMinWork()
                                      ? static_cast<u32>(std::min<i64>(*Levers::VulkanParallelShadowMinWork(), UINT32_MAX))
                                      : kShadowRegionMinWorkToFork;
        const auto estimateBatchWork = [&](const u32 firstView, const u32 viewCount) -> u32
        {
            const u32 cap = minWorkToFork;
            const bool opaque = filter != ShadowCasterFilter::GroomsOnly;
            const bool grooms = filter != ShadowCasterFilter::NoGrooms;
            const u64 unculled =
                (static_cast<u64>(opaque ? m_TerrainCasters.Num() + m_VoxelCasters.Num() + m_FoliageCasters.Num() +
                                               (cullsCrowds ? m_CrowdCasters.Num() : 0)
                                         : 0) +
                 static_cast<u64>(grooms ? m_GroomCasters.Num() : 0)) *
                viewCount;
            u64 work = unculled;
            u32 tests = 0;
            const auto countVisible = [&](const auto& casters, const TArray64<u8>* staticFlags) -> bool
            {
                for (u32 v = firstView; v < firstView + viewCount; ++v)
                {
                    const ActiveShadowView& view = m_ActiveViews[v];
                    const Frustum& frustum = view.CullFrustum;
                    const u8 cascadeBit = (type == ShadowPassType::CSM && view.Index < 8u)
                                              ? static_cast<u8>(1u << view.Index)
                                              : 0u;
                    for (sizet i = 0; i < static_cast<sizet>(casters.Num()); ++i)
                    {
                        const auto& caster = casters[static_cast<i64>(i)];
                        if (work >= cap || tests >= kShadowWorkTestCap)
                            return false;
                        if (type == ShadowPassType::CSM && (caster.cascadeMask & cascadeBit) == 0u)
                            continue;
                        if (view.Layer != ShadowCacheLayer::All)
                        {
                            const bool isStatic = staticFlags != nullptr &&
                                                  static_cast<i64>(i) < staticFlags->Num() &&
                                                  (*staticFlags)[static_cast<i64>(i)] != 0u;
                            if (!CacheLayerDraws(view.Layer, isStatic))
                                continue;
                        }
                        if constexpr (requires { caster.cascadesOnly; })
                        {
                            if (type != ShadowPassType::CSM && caster.cascadesOnly)
                                continue;
                        }
                        ++tests;
                        if (!ShouldCull(caster.WorldBounds, frustum))
                            ++work;
                    }
                }
                return true;
            };
            if (opaque && countVisible(m_MeshCasters, &m_MeshCasterStatic))
                (void)countVisible(m_SkinnedCasters, nullptr);
            // A region whose culling alone exhausts the budget is large work
            // for its items whatever survives, so the default forks it. An
            // explicit override is taken literally: the pairs counted so far.
            if (tests >= kShadowWorkTestCap && !Levers::VulkanParallelShadowMinWork())
                return std::max(cap, static_cast<u32>(std::min<u64>(work, UINT32_MAX)));
            return static_cast<u32>(std::min<u64>(work, UINT32_MAX));
        };
        for (u32 first = 0; first < activeCount; first += batchSize)
        {
            const u32 count = std::min(batchSize, activeCount - first);
            if (first > 0)
            {
                // The previous batch's draws read the compacted streams and draw
                // args this batch's culls rewrite.
                RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command |
                                             MemoryBarrierFlags::VertexAttribArray);
            }
            cullFoliageViews(first, count);
            if (cullsCrowds)
            {
                std::array<glm::mat4, CrowdShadowCaster::kMaxViews> views{};
                for (u32 slot = 0; slot < count; ++slot)
                    views[slot] = m_ActiveViews[first + slot].CullVP;
                if (!CullCrowdViews(std::span<const glm::mat4>(views.data(), count)))
                    m_CrowdCullFailed = true;
            }
            const auto recordItem = [&](const u32 slot)
            {
                const u32 item = first + slot;
                const ActiveShadowView& view = m_ActiveViews[item];
                // Reset before the selection can fail: a reused item keeps an
                // earlier region's tally, which ReplayProfilerTallies would
                // report for an item that drew nothing.
                if (recordingInstancedDraws)
                {
                    m_ItemTallies[item].InstancedDraws.Reset();
                    m_ItemTallies[item].TerrainDraws = 0;
                }
                // A target that could not be selected records nothing: its
                // clear and draws would land in whatever the framebuffer falls
                // back to (Vulkan: its own depth image, shared by every item
                // that failed), not in the view's layer.
                const bool selected = selectTarget(view);
                m_ItemTargetSelected[item] = selected ? 1u : 0u;
                if (!selected)
                    return;
                if (clearPerItem && view.Clear)
                    RenderCommand::ClearDepthOnly();
                // A cached cascade's moving casters write only the texels the
                // next frame restores, whatever their bounds say and whether
                // or not the GPU could cull them: what hangs over that rect is
                // outside the picture, and would stay behind in the layer.
                const bool scissored = view.Layer == ShadowCacheLayer::DynamicOnly;
                if (scissored)
                {
                    const CachedCascade& cascade = m_CachedCascades[view.Index];
                    const TexelRect rect = cascade.DrawsDynamic ? cascade.Next : TexelRect{};
                    RenderCommand::EnableScissorTest();
                    RenderCommand::SetScissorBox(static_cast<i32>(rect.X), static_cast<i32>(rect.Y), rect.Width, rect.Height);
                }
                RenderCascadeOrFace(view.LightVP, type, view.Index, &view.CullFrustum, shaders, m_ItemResources[item],
                                    recordingInstancedDraws ? &m_ItemTallies[item] : nullptr,
                                    virtualCasters ? &m_VirtualItemResources[item] : nullptr, slot, nullptr, view.Layer);
                if (scissored)
                    RenderCommand::DisableScissorTest();
            };
            const bool estimate = count >= 2u && minWorkToFork > 0u && RenderCommand::SupportsParallelRecording();
            const u32 work = estimate ? estimateBatchWork(first, count) : 0u;
            const bool belowThreshold = estimate && work < minWorkToFork;
            const ParallelRegionHint hint{ .Family = "shadowViews",
                                           .WorkUnits = work,
                                           .MinWorkUnitsToFork = minWorkToFork,
                                           .PolicyDecision = belowThreshold ? ParallelRegionDecision::InlineBelowThreshold
                                                                            : ParallelRegionDecision::Parallel };
            // A below-threshold hint keeps the region on the backend's one
            // inline path: the same items, ascending, on the render thread.
            RenderCommand::RecordParallelRegion(count, recordItem, instanceCapacity, hint);
        }

        // THE GROOM DRAW TALLY, counted HERE, after the join, and not inside
        // recordItem: the region forks, so an item incrementing a shared
        // counter would race its siblings. An item whose target was not
        // selected drew nothing and counts nothing. The same cull test the items will run, on the render
        // thread, over a handful of casters -- so the number is exact rather
        // than an upper bound, which matters because a ZERO next to a non-zero
        // GroomsCasting is what detects a family that never reached this
        // technique (virtual-geometry-into-a-second-shadow-technique.md).
        // GATED ON THE SHADER, because RenderCascadeOrFace is. A tally that
        // counted draws the recording will not issue would make the INFO line,
        // the panel and the "this technique drew none of it" detector all
        // report a wired family when the shader failed to resolve -- which is
        // the single thing these three counters exist to detect.
        if (m_GroomPass != nullptr && !m_GroomCasters.IsEmpty() && shaders.Groom && filter != ShadowCasterFilter::NoGrooms)
        {
            u32 groomDraws = 0;
            u64 segmentsCast = 0;
            u64 segmentsWhole = 0;
            const ShadowMap& groomShadowMap = Renderer3D::GetShadowMap();
            for (u32 item = 0; item < activeCount; ++item)
            {
                if (m_ItemTargetSelected[item] == 0u)
                    continue;
                const ActiveShadowView& view = m_ActiveViews[item];
                // The resolution RenderCascadeOrFace hands the widening.
                const f32 resolution = static_cast<f32>(type == ShadowPassType::CSM
                                                            ? groomShadowMap.GetResolution()
                                                            : groomShadowMap.GetAtlasEntryRect(view.Index).Size);
                for (const auto& caster : m_GroomCasters)
                {
                    if (caster.vaoID.IsValid() && caster.indexCount > 0u &&
                        !ShouldCull(caster.WorldBounds, view.CullFrustum))
                    {
                        ++groomDraws;
                        // Six indices a segment. The world-space matrix with a
                        // zero origin is the same map the draw makes with the
                        // render-relative one.
                        segmentsCast += GroomCasterViewIndexCount(caster, view.LightVP, glm::vec3(0.0f), resolution) / 6u;
                        segmentsWhole += caster.indexCount / 6u;
                    }
                }
            }
            GroomShadowCasterStats& groomStats = m_GroomPass->MutableSceneShadowStats();
            groomStats.SegmentsCast += segmentsCast;
            groomStats.SegmentsWhole += segmentsWhole;
            if (type == ShadowPassType::CSM)
            {
                groomStats.CascadeDraws += groomDraws;
            }
            else
            {
                groomStats.AtlasDraws += groomDraws;
            }
        }

        ReplayProfilerTallies(type, recordingInstancedDraws);
        m_CasterFilter = ShadowCasterFilter::All;
    }

    void ShadowRenderPass::EnsureItemResources(u32 count, u32 instanceCapacity)
    {
        OLO_PROFILE_FUNCTION();

        // Same sizes and binding points as the UBOs ShadowMap::Init creates for
        // the (now VSM-only) shared pair; the instance buffer takes its default
        // capacity and grows on the first oversized batch like the engine-wide one.
        while (static_cast<sizet>(m_ItemResources.Num()) < count)
        {
            ItemResources resources;
            resources.Camera = UniformBuffer::Create(
                ShaderBindingLayout::CameraUBO::GetSize(),
                ShaderBindingLayout::UBO_CAMERA, "CameraMatrices", "Camera");
            resources.Animation = UniformBuffer::Create(
                ShaderBindingLayout::AnimationUBO::GetSize(),
                ShaderBindingLayout::UBO_ANIMATION);
            // The groom caster in flight (#1323). PER ITEM for the reason the
            // other two are: a UBO versions its bytes per object, so two items
            // writing one object would interleave (amendment (92) rule 6). It
            // is created here, on the render thread, because rule 7 refuses
            // resource creation on an item context.
            resources.Groom = UniformBuffer::Create(
                UBOStructures::GroomShadowParamsUBO::GetSize(),
                ShaderBindingLayout::UBO_USER_0, "GroomShadowParams");
            // The crowd shadow draw in flight (#2085), per item for the same reason.
            resources.Crowd = UniformBuffer::Create(sizeof(CrowdShadowCaster::DrawParams),
                                                    CrowdShadowCaster::kDrawParamsBinding, "CrowdShadowDraw");
            // Sized HERE, on the render thread: an item may not grow its buffer
            // (StorageBuffer::Resize creates and reclaims GPU memory — amendment
            // (92) rule 7), so the capacity covers the largest batch any item can
            // upload this frame.
            resources.Instances = Ref<InstanceBuffer>::Create(instanceCapacity);
            m_ItemResources.Add(std::move(resources));
        }
        for (u32 item = 0; item < count; ++item)
        {
            // Grown on the render thread when this frame's casters outnumber
            // an earlier frame's (the buffer keeps its capacity across frames).
            m_ItemResources[item].Instances->EnsureCapacity(instanceCapacity);
        }
        if (static_cast<sizet>(m_ItemTallies.Num()) < static_cast<sizet>(m_ItemResources.Num()))
        {
            m_ItemTallies.SetNum(static_cast<i64>(m_ItemResources.Num()), EAllowShrinking::No);
        }
    }

    bool ShadowRenderPass::AllItemTargetsSelected() const
    {
        return std::ranges::all_of(m_ItemTargetSelected, [](const u8 selected)
                                   { return selected != 0u; });
    }

    void ShadowRenderPass::ReplayProfilerTallies(ShadowPassType type, bool recording)
    {
        if (!recording)
            return;

        OLO_PROFILE_FUNCTION();

        auto& profiler = RendererProfiler::GetInstance();
        // The source label tags every shadow batch with the cascade / entry index
        // so the profiler's "Instanced Draws" tab can show e.g. "Shadow CSM
        // cascade 1" — making it obvious which shadow target a batched draw is
        // filling in.
        const char* kind = (type == ShadowPassType::CSM) ? "CSM cascade" : "Atlas entry";
        const auto itemCount = static_cast<sizet>(m_ActiveViews.Num());
        for (sizet item = 0; item < itemCount; ++item)
        {
            auto& tally = m_ItemTallies[item];
            if (type == ShadowPassType::CSM)
                profiler.RecordCascadeTerrainDraws(m_ActiveViews[item].Index, tally.TerrainDraws);
            if (tally.InstancedDraws.IsEmpty())
                continue;

            char sourceLabel[64];
            std::snprintf(sourceLabel, sizeof(sourceLabel), "Shadow %s %u", kind, m_ActiveViews[item].Index);
            for (const auto& draw : tally.InstancedDraws)
            {
                // EntityIDs intentionally null — shadow casters carry raw VAOs +
                // transforms, not entity refs, so per-instance picking isn't
                // meaningful here.
                profiler.RecordInstancedDraw(
                    /*meshHandle=*/0,
                    draw.VertexArrayIndex,
                    draw.IndexCount,
                    draw.InstanceCount,
                    /*entityIDs=*/nullptr,
                    /*fromAutoBatching=*/true,
                    sourceLabel);
            }
            tally.InstancedDraws.Reset();
        }
    }

    void ShadowRenderPass::RenderCascadeOrFace(const glm::mat4& lightVP, ShadowPassType type, u32 layerOrLight,
                                               const Frustum* cullFrustum,
                                               const ShadowCasterShaders& shaders, ItemResources& resources,
                                               ItemProfilerTally* tally, VirtualGeometryShadow::ViewResources* virtualResources,
                                               u32 shadowViewIndex, VirtualShadowMap* familyVsm,
                                               const ShadowCacheLayer cacheLayer) const
    {
        OLO_PROFILE_FUNCTION();

        // Camera-relative (issue #429): render the shadow map in the same
        // render-relative space as the main pass. lightVP is world-space; shift
        // it to map (worldPos - origin) -> light clip (matching the sampling
        // matrices ShadowMap::UploadUBO shifts by the same origin), and shift
        // the casters below by the same origin. No-op near origin.
        const glm::vec3 renderOrigin = Renderer3D::GetRenderOrigin();
        const glm::mat4 lightVPRel = MakeViewProjectionRelative(lightVP, renderOrigin);

        // Shadow shaders read transforms from an InstanceBuffer at
        // SSBO_INSTANCE_DATA = 15 (no more shadow-specific UBO at binding 3).
        // It is THIS ITEM's buffer, not Renderer3D::GetModelInstanceBuffer():
        // the engine-wide one is a single object, and an object has one writer
        // per region (amendment (92) rule 6). Static mesh casters use the
        // auto-batched path below; the helper lambda covers the skinned /
        // terrain / voxel paths where per-caster state (bones, heightmap,
        // terrain UBO) blocks batching.
        Ref<InstanceBuffer>& instanceBuffer = resources.Instances;
        auto uploadShadowModelUBO = [&instanceBuffer](const glm::mat4& relative)
        {
            if (!instanceBuffer)
                return;
            InstanceData inst;
            inst.Transform = relative;
            const std::span<const InstanceData> oneInstance(&inst, 1);
            instanceBuffer->Upload(oneInstance);
            instanceBuffer->Bind();
        };

        if (tally)
        {
            tally->InstancedDraws.Reset();
            tally->TerrainDraws = 0;
        }

        // Upload light VP to this item's shadow camera UBO (binding 0).
        // A8 seam, rasterizer flavour: caster vertex stages feed this to
        // gl_Position, so the shadow map renders y-flipped/z-[0,1] on Vulkan —
        // its depth CONTENTS stay GL-identical (the z half's whole point).
        // The SAMPLING matrices (ShadowMap::UploadUBO) are the shader-
        // reconstruction side of the same contract and carry the row flip that
        // matches what this pass stores — both halves must move together.
        auto cameraUBOData = ShaderBindingLayout::CameraUBO{};
        cameraUBOData.ViewProjection = RHI::AdjustProjectionForBackend(lightVPRel);
        cameraUBOData.View = glm::mat4(1.0f);
        cameraUBOData.Projection = RHI::AdjustProjectionForBackend(lightVPRel);
        // Caster shaders that reconstruct an absolute world position from the
        // relative one (terrain snow-height displacement in Terrain_Depth.glsl:
        // worldP = (u_Model*pos).xyz + u_RenderOrigin) need the real origin here;
        // left at its 0 default the snow clip-region UV falls outside the map far
        // from origin and the displaced caster geometry no longer matches the lit
        // surface, detaching the shadow. No-op near origin (issue #429).
        cameraUBOData.RenderOrigin = renderOrigin;
        // Every target — CSM cascades and atlas entries alike — renders
        // standard projective depth now (the old linear-distance point-cubemap
        // path died with the shadow atlas, issue #435), so no light position /
        // far plane needs to ride the camera UBO.
        cameraUBOData.Position = glm::vec3(0.0f);
        cameraUBOData.Pad0 = 0.0f;
        // Reconstruction flavour of the same matrix (#691) — no known
        // caster shader reads it under this camera, but the member must never
        // be a zero/identity mismatch with Projection on any writer.
        cameraUBOData.ProjectionForReconstruction = RHI::AdjustProjectionForShaderReconstruction(lightVPRel);

        Ref<UniformBuffer>& cameraUBO = resources.Camera;
        cameraUBO->SetData(&cameraUBOData, ShaderBindingLayout::CameraUBO::GetSize());
        cameraUBO->Bind();

        // The two halves of a groom-split cascade (#1533): its opaque casters,
        // then -- after ShadowRenderPass copies the layer -- its grooms.
        const bool drawOpaque = m_CasterFilter != ShadowCasterFilter::GroomsOnly;
        const bool drawGrooms = m_CasterFilter != ShadowCasterFilter::NoGrooms;
        // A cached cascade's halves (#2091): the static layer takes the casters
        // classified static this frame, the moving half every other one.
        // Skinned casters and grooms move by definition; virtual geometry is
        // static, its changes invalidating the layer (ClassifyCascadeCasters).
        const bool drawMoving = CacheLayerDraws(cacheLayer, false);
        const bool drawStill = CacheLayerDraws(cacheLayer, true);
        const auto drawsCaster = [cacheLayer](const TArray64<u8>& flags, const sizet index)
        {
            return cacheLayer == ShadowCacheLayer::All ||
                   CacheLayerDraws(cacheLayer, index < static_cast<sizet>(flags.Num()) && flags[static_cast<i64>(index)] != 0u);
        };

        const bool csmMainCascade =
            type == ShadowPassType::CSM && !familyVsm && cacheLayer != ShadowCacheLayer::StaticOnly &&
            layerOrLight < ShadowMap::MAX_CSM_CASCADES;
        const char* cascadeBracketName = ShadowBrackets::CsmCascadeName(layerOrLight);

        // ── Static meshes (auto-batched by shared VAO + index range) ──
        {
            const ShadowBrackets::Scope bracket(ShadowBrackets::kMeshCasters,
                                                drawOpaque && shaders.Mesh && !m_MeshCasters.IsEmpty());
            const ShadowBrackets::Scope cascadeBracket(cascadeBracketName,
                                                       csmMainCascade && drawOpaque && shaders.Mesh && !m_MeshCasters.IsEmpty());
            const Ref<Shader>& shadowShader = shaders.Mesh;
            if (drawOpaque && shadowShader && !m_MeshCasters.IsEmpty())
            {
                // Casters sharing (drawVao, indexCount, baseIndex) all read the
                // same submesh range, so they can collapse into a single
                // glDrawElementsInstanced. The shadow VS reads
                // instances[gl_InstanceIndex].Transform from the SSBO.
                // thread_local, which is what makes it per ITEM when the region
                // forks: a worker owns its own list, and inline there is one thread.
                thread_local TArray64<ShadowMeshBatch> batches;
                auto buildBatches = ScopedHeadlessProfiler::Zone("Shadow::BuildMeshBatches");
                batches.Reset();

                const u8 cascadeBit = (type == ShadowPassType::CSM && layerOrLight < 8u)
                                          ? static_cast<u8>(1u << layerOrLight)
                                          : 0u;
                for (sizet casterIndex = 0; casterIndex < static_cast<sizet>(m_MeshCasters.Num()); ++casterIndex)
                {
                    const ShadowMeshCaster& caster = m_MeshCasters[static_cast<i64>(casterIndex)];
                    if (type == ShadowPassType::CSM ? (caster.cascadeMask & cascadeBit) == 0u : caster.cascadesOnly)
                        continue;
                    if (!drawsCaster(m_MeshCasterStatic, casterIndex))
                        continue;
                    if (cullFrustum && ShouldCull(caster.WorldBounds, *cullFrustum))
                        continue;

                    RHI::ResourceHandle const drawVao = caster.shadowVaoID.IsValid() ? caster.shadowVaoID : caster.vaoID;
                    InstanceData inst;
                    inst.Transform = ShadowCasterRelative(caster, renderOrigin);

                    // twoSided is part of the batch key: single- and two-sided casters need
                    // different cull state at draw time, so they must not share an instanced draw.
                    auto it = std::ranges::find_if(batches,
                                                   [&](const ShadowMeshBatch& b)
                                                   { return b.drawVao == drawVao && b.indexCount == caster.indexCount &&
                                                            b.baseIndex == caster.baseIndex && b.twoSided == caster.twoSided; });
                    if (it == batches.end())
                    {
                        batches.Add({ drawVao, caster.indexCount, caster.baseIndex, caster.twoSided, { inst } });
                    }
                    else
                    {
                        it->instances.Add(inst);
                    }
                }

                buildBatches.reset();
                if (!batches.IsEmpty())
                {
                    const auto drawBatches = ScopedHeadlessProfiler::Zone("Shadow::SubmitMeshBatches");
                    shadowShader->Bind();
                    // Profiler records are TALLIED here and handed to
                    // RendererProfiler after the join (ReplayProfilerTallies),
                    // which also builds the per-target source label. A null
                    // tally means the profiler is not recording, the same
                    // "cheap when off" gate the direct call had.
                    bool cullingDisabled = false; // track so we only touch GL state on a change
                    for (const auto& batch : batches)
                    {
                        // Two-sided casters render with culling DISABLED so a single-sided planar
                        // mesh lit from the front still casts (issue #650); single-sided casters
                        // keep the pass's front-face cull (peter-panning). Every item starts from
                        // the FrontCull the pass set once up front — the fork seeds each item
                        // with the render thread's recorded state as of the fork (amendment (92)
                        // rule 4), and inline the state simply carries over — so restore it
                        // whenever we leave a two-sided batch.
                        if (batch.twoSided && !cullingDisabled)
                        {
                            RenderCommand::DisableCulling();
                            cullingDisabled = true;
                        }
                        else if (!batch.twoSided && cullingDisabled)
                        {
                            RenderCommand::EnableCulling();
                            RenderCommand::FrontCull();
                            cullingDisabled = false;
                        }

                        if (instanceBuffer)
                        {
                            instanceBuffer->Upload(std::span<const InstanceData>(batch.instances.GetData(),
                                                                                 static_cast<sizet>(batch.instances.Num())));
                            instanceBuffer->Bind();
                        }
                        // Single-instance groups still go through the instanced
                        // call — gl_InstanceIndex is 0 either way and the
                        // driver handles count==1 cheaply.
                        RenderCommand::DrawIndexedInstancedRaw(batch.drawVao, batch.indexCount, batch.baseIndex,
                                                               static_cast<u32>(batch.instances.Num()));
                        if (tally)
                        {
                            tally->InstancedDraws.Add({ batch.drawVao.Index,
                                                        batch.indexCount,
                                                        static_cast<u32>(batch.instances.Num()) });
                        }
                    }

                    // Restore the pass's front-face cull if a two-sided batch left culling
                    // disabled — the skinned / voxel casters below in this item rely on the
                    // FrontCull state the pass set once at the top. Each view's
                    // terrain/foliage/virtual-geometry work follows inside this item.
                    if (cullingDisabled)
                    {
                        RenderCommand::EnableCulling();
                        RenderCommand::FrontCull();
                    }
                }
            }
        }

        // ── Skinned meshes ──
        if (drawOpaque && drawMoving && !m_SkinnedCasters.IsEmpty())
        {
            const ShadowBrackets::Scope bracket(ShadowBrackets::kSkinnedCasters, shaders.Skinned != nullptr);
            const ShadowBrackets::Scope cascadeBracket(cascadeBracketName, csmMainCascade && shaders.Skinned != nullptr);
            const Ref<Shader>& skinnedShadowShader = shaders.Skinned;
            if (skinnedShadowShader)
            {
                skinnedShadowShader->Bind();
                // This item's animation UBO, for the same reason as the instance
                // buffer: the bones of every skinned caster of this target go
                // through one object, and that object must be this item's alone.
                Ref<UniformBuffer>& animUBO = resources.Animation;
                animUBO->Bind();

                const u8 cascadeBit = (type == ShadowPassType::CSM && layerOrLight < 8u)
                                          ? static_cast<u8>(1u << layerOrLight)
                                          : 0u;
                for (const auto& caster : m_SkinnedCasters)
                {
                    if (type == ShadowPassType::CSM && (caster.cascadeMask & cascadeBit) == 0u)
                        continue;
                    if (cullFrustum && ShouldCull(caster.WorldBounds, *cullFrustum))
                        continue;
                    uploadShadowModelUBO(ShadowCasterRelative(caster, renderOrigin));

                    if (caster.boneCount > 0)
                    {
                        // A read of the frame's bone array, filled before the graph
                        // executes; nothing writes it while a region is open.
                        auto count = std::min(caster.boneCount, static_cast<u32>(ShaderBindingLayout::AnimationUBO::MAX_BONES));
                        const glm::mat4* boneMatrices = FrameDataBufferManager::Get().GetBoneMatrixRange(caster.boneBufferOffset, count);
                        if (!boneMatrices)
                        {
                            // The UBO still holds the previous caster's pose, so
                            // drawing would cast the wrong silhouette rather than
                            // none. GetBoneMatrixRange already logged the range.
                            continue;
                        }
                        animUBO->SetData(boneMatrices, count * sizeof(glm::mat4));
                    }

                    RenderCommand::DrawIndexedRaw(caster.vaoID, caster.indexCount, caster.baseIndex);
                }
            }
        }

        // ── Crowds (#2085) ──
        // The guests of each crowd batch, from the rows the region's cull
        // wrote into this view's slot. Binds and draws only, so it records in
        // the parallel half. The program bind comes first and the VSM pool
        // image after it (BindPhysicalPoolImage forks on the bound program).
        // Guests are moving casters: a cached cascade's static layer (#2091)
        // never holds them, and its moving half draws them every frame.
        if (drawOpaque && drawMoving && !m_CrowdCasters.IsEmpty())
        {
            const Ref<Shader>& crowdShader = shaders.Crowd;
            const bool drawCrowds = crowdShader && crowdShader->IsReady() && resources.Crowd;
            const ShadowBrackets::Scope bracket(ShadowBrackets::kCrowdCasters, drawCrowds);
            const ShadowBrackets::Scope cascadeBracket(cascadeBracketName, csmMainCascade && drawCrowds);
            if (drawCrowds)
            {
                crowdShader->Bind();
                if (familyVsm)
                    familyVsm->BindPhysicalPoolImage();
                // A crowd's ShadowCascadeMask (#2086) leaves out CSM cascades;
                // its cull still fills the slot, which nothing then reads. The
                // VSM family route also draws as CSM, with a clip level (0-15)
                // for layerOrLight: the mask does not apply there.
                const bool csmCascade = type == ShadowPassType::CSM && !familyVsm;
                const u8 cascadeBit = (csmCascade && layerOrLight < 8u) ? static_cast<u8>(1u << layerOrLight) : 0u;
                for (const auto& caster : m_CrowdCasters)
                {
                    if (!caster.caster || (cullFrustum && ShouldCull(caster.WorldBounds, *cullFrustum)))
                        continue;
                    if (csmCascade && (caster.cascadeMask & cascadeBit) == 0u)
                        continue;
                    (void)caster.caster->Draw(shadowViewIndex, *resources.Crowd);
                }
            }
        }

        // ── Voxel meshes ──
        // Two depth shaders: the marching-cubes triangle soup and the packed-
        // quad instanced path (issue #727). Casters are interleaved in one list,
        // so bind lazily and only when the shader actually changes.
        if (drawOpaque && !m_VoxelCasters.IsEmpty())
        {
            const ShadowBrackets::Scope bracket(ShadowBrackets::kVoxelCasters);
            const ShadowBrackets::Scope cascadeBracket(cascadeBracketName, csmMainCascade);
            const Ref<Shader>& voxelDepthShader = shaders.Voxel;
            const Ref<Shader>& voxelQuadDepthShader = shaders.VoxelQuad;
            const Shader* boundDepthShader = nullptr;

            for (sizet casterIndex = 0; casterIndex < static_cast<sizet>(m_VoxelCasters.Num()); ++casterIndex)
            {
                const ShadowVoxelCaster& caster = m_VoxelCasters[static_cast<i64>(casterIndex)];
                if (!drawsCaster(m_VoxelCasterStatic, casterIndex))
                    continue;
                if (cullFrustum && ShouldCull(caster.WorldBounds, *cullFrustum))
                    continue;
                const Ref<Shader>& depthShader = (caster.instanceCount > 0) ? voxelQuadDepthShader : voxelDepthShader;
                if (!depthShader)
                {
                    continue;
                }
                if (depthShader.get() != boundDepthShader)
                {
                    depthShader->Bind();
                    if (familyVsm)
                        familyVsm->BindPhysicalPoolImage();
                    boundDepthShader = depthShader.get();
                }

                uploadShadowModelUBO(MakeModelRelative(caster.transform, renderOrigin));
                if (caster.instanceCount > 0)
                {
                    RenderCommand::DrawIndexedInstancedRaw(caster.vaoID, caster.indexCount, 0, caster.instanceCount);
                }
                else
                {
                    RenderCommand::DrawIndexedRaw(caster.vaoID, caster.indexCount);
                }
            }
        }

        // ── Grooms (issue #1323) ──
        //
        // ITEM-SAFE, unlike terrain / foliage / virtual geometry: the only
        // object a groom draw writes is this item's own params UBO, created by
        // EnsureItemResources on the render thread. So it records inside the
        // parallel half rather than in the sequential tail, and the Vulkan
        // cascade fork stays legal -- no resource is created inside an item,
        // which is the trap the issue calls out by name.
        //
        // The resolution the widening is measured in is THIS view's: a cascade
        // texel and an atlas tile texel are different sizes, and a floor
        // expressed in texels has to know which.
        if (drawGrooms && drawMoving && shaders.Groom && resources.Groom && !m_GroomCasters.IsEmpty())
        {
            auto& groomShadowMap = Renderer3D::GetShadowMap();
            const u32 groomViewResolution = (type == ShadowPassType::CSM)
                                                ? groomShadowMap.GetResolution()
                                                : groomShadowMap.GetAtlasEntryRect(layerOrLight).Size;
            // Bound per caster by RenderGroomCasters: the cross-fade variant for
            // a fading coat (#1612), this program for every other.
            const auto bindGroomProgram = [&shaders](bool crossFading)
            {
                if (crossFading && shaders.GroomCrossFade)
                {
                    shaders.GroomCrossFade->Bind();
                }
                else
                {
                    shaders.Groom->Bind();
                }
            };
            // Its own GPU bracket (#1533 E4): a coat's share of the shadow
            // pass is the scene-shadow cost of fur, and it is otherwise folded
            // into every other caster's.
            const ShadowBrackets::Scope bracket(ShadowBrackets::kGroomCasters);
            const auto viewTexels = static_cast<f32>(groomViewResolution);
            (void)RenderGroomCasters([cullFrustum, viewTexels](const ShadowGroomCaster& caster)
                                     { return cullFrustum != nullptr && ShouldCull(caster.WorldBounds, *cullFrustum) ? 0.0f : viewTexels; },
                                     lightVPRel, renderOrigin, glm::ivec2(0), *resources.Groom, bindGroomProgram);
        }

        // ── Terrain patches ──
        if (drawOpaque && !m_TerrainCasters.IsEmpty())
        {
            const auto& terrainDepthShader = shaders.Terrain;
            if (terrainDepthShader)
            {
                const ShadowBrackets::Scope bracket(ShadowBrackets::kTerrainCasters);
                const ShadowBrackets::Scope cascadeBracket(cascadeBracketName, csmMainCascade);
                terrainDepthShader->Bind();
                // A heightfield is an open surface: front-face culling removes
                // its entire upper side under an overhead light.
                RenderCommand::DisableCulling();
                if (familyVsm)
                    familyVsm->BindPhysicalPoolImage();
                auto terrainUBO = Renderer3D::GetTerrainUBO();

                // The chunks of one terrain tile arrive together and share
                // their transform, height map and (for all but the CPU LOD
                // path) their uniform block. Uploading those again for every
                // chunk was most of this pass: a 1024 px terrain is 256 chunks,
                // and each one re-sent the 2.3 KB terrain block, the instance
                // record and the heap offsets it already had (issue #1721). So
                // the state is sent when it CHANGES. "Changed" is byte
                // identity, which is exactly "the upload would differ".
                const ShadowTerrainCaster* stateOwner = nullptr;
                for (sizet casterIndex = 0; casterIndex < static_cast<sizet>(m_TerrainCasters.Num()); ++casterIndex)
                {
                    const ShadowTerrainCaster& caster = m_TerrainCasters[static_cast<i64>(casterIndex)];
                    if (!drawsCaster(m_TerrainCasterStatic, casterIndex))
                        continue;
                    // The virtual shadow map's own depth stage presses nothing.
                    const bool cascade = type == ShadowPassType::CSM && familyVsm == nullptr;
                    if (cullFrustum && (cascade ? ShouldCullCascadeTerrain(caster.WorldBounds, *cullFrustum)
                                                : ShouldCull(caster.WorldBounds, *cullFrustum)))
                        continue;

                    const bool sameState =
                        stateOwner != nullptr && stateOwner->heightmapTextureID == caster.heightmapTextureID &&
                        stateOwner->splatmapTextureID == caster.splatmapTextureID && stateOwner->splatmap1TextureID == caster.splatmap1TextureID &&
                        std::memcmp(&stateOwner->transform, &caster.transform, sizeof(caster.transform)) == 0 &&
                        std::memcmp(&stateOwner->terrainUBO, &caster.terrainUBO, sizeof(caster.terrainUBO)) == 0;
                    if (!sameState)
                    {
                        uploadShadowModelUBO(MakeModelRelative(caster.transform, renderOrigin));

                        if (caster.heightmapTextureID.IsValid())
                        {
                            // Persistent: a terrain heightmap is an asset-owned texture,
                            // not a graph-pooled target. The shader was bound once above
                            // the loop, so the seam's program fork is already correct
                            // (issue #691).
                            HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_TERRAIN_HEIGHTMAP,
                                                             caster.heightmapTextureID,
                                                             RHI::HeapSlotLifetime::Persistent);
                        }

                        if (caster.splatmapTextureID.IsValid())
                        {
                            HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_TERRAIN_SPLATMAP, caster.splatmapTextureID,
                                                             RHI::HeapSlotLifetime::Persistent);
                        }
                        if (caster.splatmap1TextureID.IsValid())
                        {
                            HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_TERRAIN_SPLATMAP_1, caster.splatmap1TextureID,
                                                             RHI::HeapSlotLifetime::Persistent);
                        }

                        if (terrainUBO)
                        {
                            terrainUBO->SetData(&caster.terrainUBO, ShaderBindingLayout::TerrainUBO::GetSize());
                            terrainUBO->Bind();
                        }

                        HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_SNOW_DEPTH,
                                                         SnowAccumulationSystem::GetSnowDepthTextureHandle(),
                                                         RHI::HeapSlotLifetime::Persistent);

                        // A FLUSH PER STATE, not per pass: a different terrain
                        // rebinds the heightmap slot to ITS texture, so a flush
                        // hoisted out of this loop would publish only the last
                        // terrain's offset and every earlier patch would
                        // displace against it.
                        HeapBinding::FlushOffsets();
                        stateOwner = &caster;
                    }
                    RenderCommand::DrawIndexedPatchesRaw(caster.vaoID, caster.indexCount, caster.patchVertexCount);
                    if (tally)
                        ++tally->TerrainDraws;
                }
                RenderCommand::EnableCulling();
                RenderCommand::FrontCull();
            }
        }

        // ── Foliage ──
        // Its own GPU bracket, like the grooms' (#1533 E4): a lawn's share of
        // the shadow pass is otherwise folded into every other caster's.
        std::optional<ShadowBrackets::Scope> foliageBracket;
        std::optional<ShadowBrackets::Scope> foliageCascadeBracket;
        foliageBracket.emplace(ShadowBrackets::kFoliageCasters, drawOpaque && !m_FoliageCasters.IsEmpty());
        foliageCascadeBracket.emplace(cascadeBracketName, csmMainCascade && drawOpaque && !m_FoliageCasters.IsEmpty());
        if (drawOpaque && !m_FoliageCasters.IsEmpty())
            RenderCommand::DisableCulling();
        for (sizet foliageIndex = 0; foliageIndex < static_cast<sizet>(m_FoliageCasters.Num()); ++foliageIndex)
        {
            const ShadowFoliageCaster& caster = m_FoliageCasters[static_cast<i64>(foliageIndex)];
            // The cull for this view ran only where it draws (RecordShadowRegion
            // asks the same question), so the two must agree.
            const bool foliageHere =
                cacheLayer == ShadowCacheLayer::All ||
                CacheLayerDraws(cacheLayer, FoliageStaticIn(static_cast<u32>(foliageIndex), layerOrLight));
            if (drawOpaque && foliageHere && caster.renderer && caster.depthShader)
            {
                const auto& foliageShader = shaders.Foliage ? shaders.Foliage : caster.depthShader;
                foliageShader->Bind();
                // Draws from the slot RecordShadowRegion culled for THIS item.
                // Read-only — see FoliageRenderer::RenderShadows.
                caster.renderer->RenderShadows(foliageShader, caster.time, shadowViewIndex, shaders.FoliageImpostor,
                                               familyVsm ? std::function<void()>([familyVsm]()
                                                                                 { familyVsm->BindPhysicalPoolImage(); })
                                                         : std::function<void()>{},
                                               m_FoliageCardCutover);
            }
        }
        foliageCascadeBracket.reset();
        foliageBracket.reset();
        if (drawOpaque && !m_FoliageCasters.IsEmpty())
        {
            RenderCommand::EnableCulling();
            RenderCommand::FrontCull();
        }

        // ── Virtualized geometry (#629): GPU-driven cluster casters ──
        // CSM cascades AND local-light atlas entries (spot tiles / point-light
        // cube faces). Runs its own cluster cull against this view's light VP,
        // then replays the compacted segments with the depth-only virtual-mesh
        // shader into the current target + viewport (the caller already set the
        // atlas tile viewport). Reads the shadow camera UBO bound above. The
        // ortho-style error scale is only approximate for the atlas' perspective
        // VPs, but the DAG cut is watertight at any threshold, so shadows stay
        // crack-free; a distance-accurate perspective error scale is a refinement.
        auto& shadowMap = Renderer3D::GetShadowMap();
        if (drawOpaque && drawStill && virtualResources)
        {
            const ShadowBrackets::Scope bracket(ShadowBrackets::kVirtualGeometry);
            const ShadowBrackets::Scope cascadeBracket(cascadeBracketName, csmMainCascade);
            u32 const shadowViewResolution = (type == ShadowPassType::CSM)
                                                 ? shadowMap.GetResolution()
                                                 : shadowMap.GetAtlasEntryRect(layerOrLight).Size;
            VirtualGeometryShadow::RenderCascade(lightVPRel, shadowViewResolution, *virtualResources);
        }
    }

    f32 ShadowRenderPass::WidestShadowTexelMetres() const
    {
        if (m_ShadowMap == nullptr)
        {
            return 0.0f;
        }
        const f32 resolution = static_cast<f32>(std::max(1u, m_ShadowMap->GetResolution()));
        f32 widest = 0.0f;
        for (u32 cascade = 0; cascade < ShadowMap::MAX_CSM_CASCADES; ++cascade)
        {
            const glm::mat4& lightVP = m_ShadowMap->GetCSMMatrix(cascade);
            // Row 0 read as a row vector over world xyz. For an orthographic
            // cascade this is 1/halfExtent, so a half width of
            // `texels / resolution` in NDC is `texels / (resolution * lenRow0)`
            // world metres -- the same derivation PBRCommon.glsl spells out for
            // the depth bias. A degenerate or identity matrix (no light has
            // requested shadows yet) gives a tiny length, which the guard drops
            // rather than turning into an enormous pad.
            const f32 lenRow0 = glm::length(glm::vec3(lightVP[0][0], lightVP[1][0], lightVP[2][0]));
            if (!(lenRow0 > 1.0e-6f) || !std::isfinite(lenRow0))
            {
                continue;
            }
            widest = std::max(widest, 1.0f / (resolution * lenRow0));
        }
        return widest;
    }

    bool ShadowRenderPass::GroomReceiverTexelRect(const glm::mat4& lightVP, const u32 tileX, const u32 tileY,
                                                  const u32 tileSize, u32& x, u32& y, u32& width, u32& height) const
    {
        return ShadowReceiverTexelRect(m_GroomReceiverBoundsUnknown ? NoBounds : m_GroomReceiverBounds, lightVP, tileX,
                                       tileY, tileSize, x, y, width, height);
    }

    bool ShadowReceiverTexelRect(const BoundingBox& bounds, const glm::mat4& lightVP, const u32 tileX, const u32 tileY,
                                 const u32 tileSize, u32& x, u32& y, u32& width, u32& height)
    {
        const auto whole = [&]()
        {
            x = tileX;
            y = tileY;
            width = tileSize;
            height = tileSize;
            return tileSize > 0u;
        };
        if (bounds.Min.x == NoBounds.Min.x)
        {
            return whole();
        }
        // The matrix the receivers sample through (ShadowMap uploads the
        // cascade and atlas matrices through the same seam): identity on GL,
        // the row flip on Vulkan, where the map's memory row 0 is the light
        // view's TOP row. The copy addresses memory rows, so the rect must be
        // in the sampled rows, not the GL-convention ones.
        const glm::mat4 sampled = RHI::AdjustProjectionForShaderReconstruction(lightVP);
        glm::vec2 lo(std::numeric_limits<f32>::max());
        glm::vec2 hi(std::numeric_limits<f32>::lowest());
        for (u32 corner = 0; corner < 8u; ++corner)
        {
            const glm::vec3 p((corner & 1u) ? bounds.Max.x : bounds.Min.x, (corner & 2u) ? bounds.Max.y : bounds.Min.y,
                              (corner & 4u) ? bounds.Max.z : bounds.Min.z);
            const glm::vec4 clip = sampled * glm::vec4(p, 1.0f);
            // A corner behind a perspective light has no texel: the whole tile.
            if (!(clip.w > 1.0e-6f))
            {
                return whole();
            }
            // The sampling's own mapping (projCoords * 0.5 + 0.5).
            const glm::vec2 uv = (glm::vec2(clip) / clip.w) * 0.5f + 0.5f;
            lo = glm::min(lo, uv);
            hi = glm::max(hi, uv);
        }
        if (!std::isfinite(lo.x) || !std::isfinite(lo.y) || !std::isfinite(hi.x) || !std::isfinite(hi.y))
        {
            return whole();
        }
        // The filter kernels read past the coat's own texels -- PCF a few, the
        // PCSS blocker search further -- so the rect is padded generously.
        constexpr f32 kPadTexels = 96.0f;
        const auto size = static_cast<f32>(tileSize);
        const f32 x0 = std::clamp(std::floor(lo.x * size) - kPadTexels, 0.0f, size);
        const f32 x1 = std::clamp(std::ceil(hi.x * size) + kPadTexels, 0.0f, size);
        const f32 y0 = std::clamp(std::floor(lo.y * size) - kPadTexels, 0.0f, size);
        const f32 y1 = std::clamp(std::ceil(hi.y * size) + kPadTexels, 0.0f, size);
        if (!(x1 > x0) || !(y1 > y0))
        {
            return false;
        }
        x = tileX + static_cast<u32>(x0);
        y = tileY + static_cast<u32>(y0);
        width = static_cast<u32>(x1 - x0);
        height = static_cast<u32>(y1 - y0);
        return true;
    }

    void ShadowRenderPass::CollectGroomCasters()
    {
        OLO_PROFILE_FUNCTION();

        m_GroomCasters.Reset();
        m_GroomReceiverBounds = NoBounds;
        m_HasGroomReceivers = false;
        m_GroomReceiverBoundsUnknown = false;
        if (m_GroomPass == nullptr)
        {
            return;
        }

        GroomShadowCasterStats& stats = m_GroomPass->MutableSceneShadowStats();
        stats.VirtualShadowMapActive = m_ShadowMap != nullptr && m_ShadowMap->IsVirtualShadowMapActive();
        stats.VirtualShadowLocalLights =
            stats.VirtualShadowMapActive ? m_ShadowMap->GetVirtualShadowMap().GetLocalLightCount() : 0u;

        // THE SAME REQUEST LIST GroomRenderPass DRAWS FROM, read from
        // Renderer3D rather than handed in: the two passes must agree about
        // which grooms exist this frame, and a second SetRequests call would be
        // a second copy to keep in step. Scene publishes it once per frame,
        // before the graph executes.
        // PER COAT, not per request (#1612): a fading coat is two requests, one
        // per tier, and it casts if EITHER tier produced a caster -- its
        // incoming tier may still be streaming in while its outgoing one draws.
        // Keyed like the VSM caster key, before the outgoing tier's mix.
        const auto coatKey = [](const GroomStrandRequest& request)
        {
            return (static_cast<u64>(request.Handle) * 0x9E3779B97F4A7C15ull) ^
                   static_cast<u64>(static_cast<u32>(request.EntityID));
        };
        std::unordered_set<u64> castingCoats;
        std::unordered_set<u64> coatsWithoutGeometry;
        for (const auto& request : Renderer3D::GetGroomStrandRequests())
        {
            if (!request.Groom || (!request.CastsSceneShadow && !request.ReceivesSceneShadow))
            {
                continue;
            }
            // Per groom: a fading coat's outgoing copy (#1612) is the same coat.
            if (request.CastsSceneShadow && !request.IsCrossFadeSecondary())
            {
                ++stats.GroomsAskedToCast;
            }

            // ACQUIRING CAN BUILD, which is why this is on the render thread
            // and outside every parallel region (amendment (92) rule 7). A
            // receiver is acquired too, for its box; the strand pass acquires
            // the same cache entry right after, so nothing is built twice.
            GroomRenderPass::ShadowCasterGeometry geometry;
            const bool acquired = m_GroomPass->AcquireShadowCaster(request, geometry) && geometry.Vao.IsValid() &&
                                  geometry.IndexCount > 0u;

            // THE RECEIVERS' BOX (#1533): the opaque copies need cover no more.
            if (request.ReceivesSceneShadow)
            {
                m_HasGroomReceivers = true;
                if (acquired && geometry.BoundsValid)
                {
                    const BoundingBox world =
                        BoundingBox{ geometry.BoundsMin, geometry.BoundsMax }.Transform(request.Transform);
                    const bool first = m_GroomReceiverBounds.Min.x == NoBounds.Min.x;
                    m_GroomReceiverBounds.Min = first ? world.Min : glm::min(m_GroomReceiverBounds.Min, world.Min);
                    m_GroomReceiverBounds.Max = first ? world.Max : glm::max(m_GroomReceiverBounds.Max, world.Max);
                }
                else
                {
                    m_GroomReceiverBoundsUnknown = true;
                }
            }
            if (!request.CastsSceneShadow)
            {
                continue;
            }
            if (!acquired)
            {
                // A coat that renders and casts nothing is a different fault
                // from a family that was never wired into a technique, and the
                // panel has to be able to tell them apart.
                coatsWithoutGeometry.insert(coatKey(request));
                continue;
            }

            ShadowGroomCaster caster;
            caster.vaoID = geometry.Vao;
            caster.indexCount = geometry.IndexCount;
            caster.runs = geometry.CasterRuns.data();
            caster.runCount = static_cast<u32>(geometry.CasterRuns.size());
            caster.transform = request.Transform;
            // THE WIDTH THE COAT IS DRAWN AT. Since #1428 the per-role coverage
            // compensation is baked into the stream's radii, so the only lever
            // left is the per-groom authoring scale the strand draw applies too.
            caster.widthScale = request.WidthScale;
            const f32 axisX = glm::length(glm::vec3(request.Transform[0]));
            const f32 axisY = glm::length(glm::vec3(request.Transform[1]));
            const f32 axisZ = glm::length(glm::vec3(request.Transform[2]));
            // The mean axis length, matching GroomRenderPass and
            // GroomCoverage::ProjectGroom. One scalar cannot describe an
            // anisotropically scaled strand, and the places that scale a width
            // must at least be wrong the same way.
            caster.objectScale = (axisX + axisY + axisZ) / 3.0f;
            // Sanitised, not trusted: this comes from a component and reaches
            // a divisor in the widening. A non-finite or negative floor would
            // make the half width NaN and the whole coat vanish from the map.
            caster.minWidthTexels = std::isfinite(request.ShadowWidthTexels)
                                        ? std::clamp(request.ShadowWidthTexels, 0.0f, 16.0f)
                                        : 1.0f;
            caster.deformBuffer = geometry.DeformBuffer;
            caster.deformModes = geometry.DeformModes;
            caster.deformBases = geometry.DeformBases;
            // Identity across frames for the VSM page invalidation: the entity
            // and the groom it wears, mixed so two coats on one entity differ.
            caster.key = coatKey(request);
            // A fading coat's outgoing tier (#1612) is a second caster of the
            // same entity and groom: its own key, so the VSM invalidation keeps
            // both footprints and sees the outgoing one depart when the window
            // closes. The primary keeps the key it has outside a fade.
            if (request.IsCrossFadeSecondary())
            {
                caster.key ^= 0xC2B2AE3D27D4EB4Full;
            }
            caster.deforming = GroomRenderPass::IsDeformed(request);
            caster.crossFade = MakeGroomCrossFadeLane(request);
            caster.crossFading = request.CrossFadeRole != GroomCrossFadeRole::None;

            // THE COAT IN THIS POSE, not the asset's bind-pose bounds and not a
            // GPU-deformed stream's bind-local ones: the posed roots padded by
            // the longest strand's reach (see GroomRenderPass::PosedObjectBounds).
            // It already includes each strand's own radius, so the only thing
            // left to pad for is the light-space WIDTH FLOOR, which is a property
            // of the shadow map rather than of the groom and is applied in clip
            // space after this test runs: one texel of the coarsest cascade, in
            // world metres, scaled by the configured floor -- the largest the
            // widening can be for any view this caster is tested against.
            if (geometry.BoundsValid)
            {
                const BoundingBox objectBounds{ geometry.BoundsMin, geometry.BoundsMax };
                BoundingBox world = objectBounds.Transform(request.Transform);
                const f32 pad = WidestShadowTexelMetres() * caster.minWidthTexels;
                if (std::isfinite(pad) && pad > 0.0f)
                {
                    world.Min -= glm::vec3(pad);
                    world.Max += glm::vec3(pad);
                }
                caster.WorldBounds = world;
            }

            m_GroomCasters.Add(caster);
            castingCoats.insert(coatKey(request));
        }
        stats.GroomsCasting += static_cast<u32>(castingCoats.size());
        stats.GroomsWithoutGeometry += static_cast<u32>(std::ranges::count_if(
            coatsWithoutGeometry, [&castingCoats](u64 key)
            { return !castingCoats.contains(key); }));
    }

    void ShadowRenderPass::WarnIfGroomVsmProgramFailed()
    {
        const Shader* program = m_GroomVsmDepthShader.Raw();
        const bool failed = program == nullptr || program->GetCompilationStatus() == ShaderCompilationStatus::Failed;
        if (!failed)
        {
            // Still compiling is not a failure; ready again re-arms the warning
            // for the next one (a hot reload that breaks it).
            if (program->IsReady())
            {
                m_WarnedGroomVsmProgram = false;
            }
            return;
        }
        if (m_WarnedGroomVsmProgram)
        {
            return;
        }
        // A WARNING, once per failure: every coat then casts no Virtual Shadow
        // Map shadow at all, the sun's or a lamp's, and a lamp whose shadow
        // silently omits the coat reads as a lighting bug two subsystems away.
        m_WarnedGroomVsmProgram = true;
        OLO_CORE_WARN("ShadowRenderPass: the Virtual Shadow Map's groom caster program is not ready, so no coat casts "
                      "a VSM shadow -- not the sun's clip levels, not a lamp's local-light layers. Check the shader "
                      "log for VSM_GroomDepth.");
    }

    namespace
    {
        // The index ranges one shadow view draws of a groom caster (#1533), in
        // order, to `emit(firstIndex, count)`: a prefix of each run, as
        // DecideGroomCasterRun allows it here, with a run cast WHOLE merged into
        // the range of the run after it -- they are contiguous in the order --
        // so a coat whose runs are mostly whole costs few draws. Returns the
        // index total. The stats and the draw both go through this, so the
        // count a panel reports is the count drawn.
        template<typename Emit>
        u32 VisitGroomCasterRanges(const ShadowGroomCaster& caster, const glm::mat4& viewProjection,
                                   const glm::vec3& origin, f32 resolutionTexels, Emit&& emit)
        {
            if (caster.runs == nullptr || caster.runCount == 0u)
            {
                emit(0u, caster.indexCount);
                return caster.indexCount;
            }
            const std::optional<f32> forced = Levers::GroomShadowCasterFraction();
            GroomCasterPlacement placement;
            placement.Transform = caster.transform;
            placement.ObjectScale = caster.objectScale;
            placement.WidthScale = caster.widthScale;
            placement.MinWidthTexels = caster.minWidthTexels;
            placement.CullMin = caster.WorldBounds.Min;
            placement.CullMax = caster.WorldBounds.Max;
            const GroomCasterView view{ viewProjection, origin, resolutionTexels };

            u32 total = 0;
            u32 rangeFirst = 0;
            u32 rangeCount = 0;
            for (const GroomCasterRun& run : std::span<const GroomCasterRun>(caster.runs, caster.runCount))
            {
                const u32 count = forced ? GroomCasterIndexCount(run.Prefix, *forced)
                                         : DecideGroomCasterRun(run, placement, view).IndexCount;
                if (count == 0u)
                {
                    continue;
                }
                if (rangeCount > 0u && rangeFirst + rangeCount == run.FirstIndex)
                {
                    rangeCount += count;
                }
                else
                {
                    if (rangeCount > 0u)
                    {
                        emit(rangeFirst, rangeCount);
                    }
                    rangeFirst = run.FirstIndex;
                    rangeCount = count;
                }
                total += count;
            }
            if (rangeCount > 0u)
            {
                emit(rangeFirst, rangeCount);
            }
            return total;
        }
    } // namespace

    u32 ShadowRenderPass::GroomCasterViewIndexCount(const ShadowGroomCaster& caster, const glm::mat4& viewProjection,
                                                    const glm::vec3& origin, f32 resolutionTexels)
    {
        return VisitGroomCasterRanges(caster, viewProjection, origin, resolutionTexels, [](u32, u32) {});
    }

    void ShadowRenderPass::WarnIfGroomCrossFadeCasterFailed(const Shader* program) const
    {
        const bool failed =
            program == nullptr || program->GetCompilationStatus() == ShaderCompilationStatus::Failed;
        if (!failed)
        {
            // Still compiling is not a failure; ready again re-arms the warning
            // for the next one (a hot reload that breaks it).
            if (program->IsReady())
            {
                m_WarnedGroomCrossFadeCaster = false;
            }
            return;
        }
        if (m_WarnedGroomCrossFadeCaster)
        {
            return;
        }
        m_WarnedGroomCrossFadeCaster = true;
        OLO_CORE_WARN("ShadowRenderPass: the groom cross-fade caster program is not ready, so a coat fading between "
                      "two LOD tiers casts both of them whole for its window (#1612). Check the shader log for "
                      "GroomStrandDepthCrossFade / VSM_GroomDepthCrossFade.");
    }

    template<typename ResolutionOf, typename BindProgram>
    ShadowRenderPass::GroomSegments ShadowRenderPass::RenderGroomCasters(ResolutionOf&& resolutionOf,
                                                                         const glm::mat4& viewProjection,
                                                                         const glm::vec3& renderOrigin,
                                                                         const glm::ivec2& vsmView,
                                                                         UniformBuffer& paramsUBO,
                                                                         BindProgram&& bindProgram) const
    {
        GroomSegments segments;
        if (m_GroomCasters.IsEmpty())
        {
            return segments;
        }

        OLO_PROFILE_FUNCTION();

        // Ribbons are two-sided by construction: a widened quad has no
        // meaningful winding, and the pass's front-face cull would drop half of
        // every coat. Restored below, because the caster families after this one
        // rely on the FrontCull the pass set once up front.
        RenderCommand::DisableCulling();

        // The program the last caster drew with (#1612); empty until the first.
        std::optional<bool> boundCrossFading;
        for (const auto& caster : m_GroomCasters)
        {
            if (!caster.vaoID.IsValid() || caster.indexCount == 0u)
            {
                continue;
            }
            // Zero (or NaN) is a caster this view does not reach.
            const f32 resolutionTexels = resolutionOf(caster);
            if (!(resolutionTexels > 0.0f))
            {
                continue;
            }

            if (!boundCrossFading.has_value() || *boundCrossFading != caster.crossFading)
            {
                bindProgram(caster.crossFading);
                boundCrossFading = caster.crossFading;
            }

            UBOStructures::GroomShadowParamsUBO params;
            params.Model = MakeModelRelative(caster.transform, renderOrigin);
            params.Width = glm::vec4(caster.widthScale, caster.objectScale, resolutionTexels, caster.minWidthTexels);
            // x/z: the VSM view, a clip level or a local-light layer (#1592).
            // y: the frame the cross-fade hash is taken at (#1612) -- the strand
            // pass's own frame index, so a fading coat's shadow dither moves with
            // its colour's.
            params.Modes = glm::ivec4(vsmView.x, static_cast<i32>(Renderer3D::GetStochasticFrameIndex()), vsmView.y, 0);
            params.CrossFade = caster.crossFade;
            // GPU strand deformation (#1427): the SAME lanes and the same buffer
            // the strand draw uses, so a bound coat casts from the pose the
            // camera sees. BOUND BEFORE EVERY DRAW, never trusted to survive:
            // the binding is shared with the terrain VT under a rebound-per-use
            // rule (ShaderBindingLayout.h, SSBO_GROOM_DEFORMATION), and the
            // groom pass guarantees a buffer here -- the zeroed placeholder at
            // mode 0 -- so the declared block always has an occupant.
            params.DeformModes = caster.deformModes;
            params.DeformBases = caster.deformBases;
            if (caster.deformBuffer != nullptr)
            {
                caster.deformBuffer->Bind();
            }
            // UPLOAD, THEN BIND -- in that order, every draw. The Vulkan
            // backend's UBOs are arena-versioned: SetData mints a NEW
            // allocation (ADR 0011 section 4), so binding first publishes the
            // address of the PREVIOUS one and every ribbon is widened by
            // another caster's numbers. Same order, same reason, as
            // GroomRenderPass's own params upload.
            paramsUBO.SetData(&params, UBOStructures::GroomShadowParamsUBO::GetSize());
            paramsUBO.Bind();

            // The share of each run this view needs (#1533): a prefix of each
            // run of the caster order, a uniform random share of that run's
            // strands, in as few draws as the runs cast whole allow.
            segments.Cast += VisitGroomCasterRanges(caster, viewProjection, renderOrigin, resolutionTexels,
                                                    [&](u32 firstIndex, u32 count)
                                                    { RenderCommand::DrawIndexedRaw(caster.vaoID, count, firstIndex); }) /
                             6u;
            segments.Whole += caster.indexCount / 6u;
        }

        RenderCommand::EnableCulling();
        RenderCommand::FrontCull();
        return segments;
    }

    u32 ShadowRenderPass::RenderGroomVirtualShadowLevels(VirtualShadowMap& vsm)
    {
        if (m_GroomCasters.IsEmpty() || !m_GroomVsmDepthShader || !m_GroomVsmParamsUBO)
        {
            return 0;
        }

        OLO_PROFILE_FUNCTION();

        const glm::vec3 renderOrigin = Renderer3D::GetRenderOrigin();
        const auto& clips = vsm.GetClipProjections();

        u32 levelDraws = 0;
        u64 segmentsCast = 0;
        u64 segmentsWhole = 0;
        for (u32 level = 0; level < VSM::kClipLevels; ++level)
        {
            // Only the levels a coat actually reaches. A level nothing touches
            // is dropped here rather than rasterised and discarded page by page
            // on the GPU -- sixteen clip levels against four cascades is the one
            // place this route could cost more than the one it replaces.
            //
            // The clip projections are RENDER-RELATIVE, so the caster's world
            // box is shifted by the same origin before the test. Getting that
            // backwards is invisible near the world origin, which is where every
            // test scene sits, and wrong everywhere else (issue #429).
            const bool reached = std::ranges::any_of(
                m_GroomCasters,
                [&](const ShadowGroomCaster& caster)
                {
                    if (caster.WorldBounds.Min.x >= std::numeric_limits<f32>::max())
                    {
                        return true; // no bounds -- include in every level
                    }
                    return VirtualShadowMap::BoundsReachClipLevel(clips[level].ViewProjection,
                                                                  caster.WorldBounds.Min - renderOrigin,
                                                                  caster.WorldBounds.Max - renderOrigin);
                });
            if (!reached)
            {
                continue;
            }

            // THE POOL IMAGE IS RE-BOUND AFTER OUR PROGRAM, EVERY LEVEL.
            // BindPhysicalPoolImage forks on whether the program currently in
            // flight is bindless, so it cannot be hoisted out of the shader
            // switch -- and it is not enough that the mesh raster bound it a
            // moment ago, because in a scene whose only casters are grooms the
            // mesh raster returns before binding anything. The failure is every
            // imageAtomicMin being discarded: a silently unshadowed frame with
            // no error anywhere (virtual-geometry-into-a-second-shadow-technique.md
            // section 2).
            // ...and therefore inside the program switch RenderGroomCasters makes
            // between a steady caster and a cross-fading one (#1612).
            const bool crossFadeReady = m_GroomVsmCrossFadeShader && m_GroomVsmCrossFadeShader->IsReady();
            if (std::ranges::any_of(m_GroomCasters, [](const ShadowGroomCaster& caster)
                                    { return caster.crossFading; }))
            {
                WarnIfGroomCrossFadeCasterFailed(m_GroomVsmCrossFadeShader.Raw());
            }
            const auto bindGroomProgram = [this, &vsm, crossFadeReady](bool crossFading)
            {
                (crossFading && crossFadeReady ? m_GroomVsmCrossFadeShader : m_GroomVsmDepthShader)->Bind();
                vsm.BindPhysicalPoolImage();
            };

            // NO FRUSTUM here, deliberately: the level was already chosen
            // by the reach test above, and the fragment stage discards any
            // page that is not allocated and dirty anyway. A second CPU cull
            // would only remove draws the raster already throws away.
            // One sequential region, so the tally is kept as it draws.
            const GroomSegments drawn = RenderGroomCasters(
                [](const ShadowGroomCaster&)
                { return static_cast<f32>(VSM::kVirtualResolution); },
                clips[level].ViewProjection, renderOrigin, glm::ivec2(static_cast<i32>(level), kGroomVsmClipDomain),
                *m_GroomVsmParamsUBO, bindGroomProgram);
            ++levelDraws;
            segmentsCast += drawn.Cast;
            segmentsWhole += drawn.Whole;
        }

        if (levelDraws > 0 && m_GroomPass != nullptr)
        {
            GroomShadowCasterStats& stats = m_GroomPass->MutableSceneShadowStats();
            stats.VirtualShadowLevelDraws += levelDraws;
            stats.SegmentsCast += segmentsCast;
            stats.SegmentsWhole += segmentsWhole;
        }
        return levelDraws;
    }

    u32 ShadowRenderPass::RenderGroomVirtualShadowLocalLayers(VirtualShadowMap& vsm)
    {
        // The negative control's fault re-creates the gap #1592 closed.
        if (m_GroomCasters.IsEmpty() || !m_GroomVsmDepthShader || !m_GroomVsmParamsUBO ||
            Levers::FaultSkipGroomVsmLocalLayers())
        {
            return 0;
        }

        OLO_PROFILE_FUNCTION();

        const glm::vec3 renderOrigin = Renderer3D::GetRenderOrigin();
        const glm::vec3 camera = vsm.GetCameraPositionRelative();
        // The bias the marker and the sampler read, not the raw setting: the
        // share is decided for the mip they select.
        const f32 detailBias = vsm.GetLocalDetailBias();
        const auto hasBounds = [](const ShadowGroomCaster& caster)
        { return caster.WorldBounds.Min.x < std::numeric_limits<f32>::max(); };

        // The program, then the pool image, on every switch -- see
        // RenderGroomVirtualShadowLevels for why neither can be hoisted.
        const bool crossFadeReady = m_GroomVsmCrossFadeShader && m_GroomVsmCrossFadeShader->IsReady();
        if (std::ranges::any_of(m_GroomCasters, [](const ShadowGroomCaster& caster)
                                { return caster.crossFading; }))
        {
            WarnIfGroomCrossFadeCasterFailed(m_GroomVsmCrossFadeShader.Raw());
        }
        const auto bindGroomProgram = [this, &vsm, crossFadeReady](bool crossFading)
        {
            (crossFading && crossFadeReady ? m_GroomVsmCrossFadeShader : m_GroomVsmDepthShader)->Bind();
            vsm.BindPhysicalPoolImage();
        };

        u32 layerDraws = 0;
        u64 segmentsCast = 0;
        u64 segmentsWhole = 0;
        m_GroomLayerTexels.SetNum(m_GroomCasters.Num());
        const ShadowGroomCaster* const firstCaster = m_GroomCasters.GetData();
        for (u32 layer = 0; layer < vsm.GetLocalLayerCount(); ++layer)
        {
            const VSM::LocalLight& light = vsm.GetLocalLayer(layer);
            // Each coat's texels in THIS layer, or 0 where its box does not
            // reach it -- decided once per (coat, layer), since the reach test
            // is eight projections, and read back by index as the coat draws.
            // The layers are RENDER-RELATIVE, so the box is shifted first (issue
            // #429). A coat with no box reaches every layer that serves a light,
            // at the layer's finest mip.
            bool anyReached = false;
            for (i64 i = 0; i < m_GroomCasters.Num(); ++i)
            {
                const ShadowGroomCaster& caster = m_GroomCasters[i];
                f32 texels = (light.Params.w < 0.5f) ? 0.0f : static_cast<f32>(VSM::kLocalVirtualResolution);
                if (hasBounds(caster))
                {
                    const glm::vec3 boundsMin = caster.WorldBounds.Min - renderOrigin;
                    const glm::vec3 boundsMax = caster.WorldBounds.Max - renderOrigin;
                    texels = VirtualShadowMap::BoundsReachLocalLayer(light, boundsMin, boundsMax)
                                 ? static_cast<f32>(VirtualShadowMap::LocalLayerReceiverResolution(
                                       light, boundsMin, boundsMax, camera, detailBias))
                                 : 0.0f;
                }
                m_GroomLayerTexels[i] = texels;
                anyReached = anyReached || texels > 0.0f;
            }
            if (!anyReached)
            {
                continue;
            }

            // The layer's dirty pages are the GPU's to know (b_LocalRasterMip):
            // a layer whose pages are all cached collapses every vertex, and the
            // fragment stage writes dirty pages only, as for a mesh.
            const GroomSegments drawn = RenderGroomCasters(
                [this, firstCaster](const ShadowGroomCaster& caster)
                { return m_GroomLayerTexels[&caster - firstCaster]; },
                light.ViewProjection, renderOrigin, glm::ivec2(static_cast<i32>(layer), kGroomVsmLocalDomain),
                *m_GroomVsmParamsUBO, bindGroomProgram);
            // Counted only when a coat drew: a reached box with no geometry this
            // frame casts nothing, and a non-zero count would hide that.
            layerDraws += drawn.Whole > 0u ? 1u : 0u;
            segmentsCast += drawn.Cast;
            segmentsWhole += drawn.Whole;
        }

        if (layerDraws > 0 && m_GroomPass != nullptr)
        {
            GroomShadowCasterStats& stats = m_GroomPass->MutableSceneShadowStats();
            stats.VirtualShadowLocalLayerDraws += layerDraws;
            stats.SegmentsCast += segmentsCast;
            stats.SegmentsWhole += segmentsWhole;
        }
        return layerDraws;
    }

    bool ShadowRenderPass::CollectVirtualCasterBounds()
    {
        OLO_PROFILE_FUNCTION();
        m_VsmVirtualBounds.Reset();
        return VirtualGeometryShadow::CollectShadowCasterBounds(m_VsmVirtualBounds);
    }

    void ShadowRenderPass::BuildVirtualClipViews(const VirtualShadowMap& vsm)
    {
        OLO_PROFILE_FUNCTION();
        m_VsmClipViews.Reset();
        if (m_VsmVirtualBounds.IsEmpty())
            return;

        // The same eight-corner NDC test VSM_CullCasters.comp runs per caster,
        // asked once per level over the virtual instances. The SWEPT bounds, so
        // a level a mover is leaving still gets the dispatch that redraws the
        // pages it is vacating.
        const auto reachesLevel = [this](const glm::mat4& viewProjection)
        {
            for (const auto& caster : m_VsmVirtualBounds)
            {
                const glm::vec3 sweptMin = glm::min(caster.Min, caster.PrevMin);
                const glm::vec3 sweptMax = glm::max(caster.Max, caster.PrevMax);
                if (VirtualShadowMap::BoundsReachClipLevel(viewProjection, sweptMin, sweptMax))
                    return true;
            }
            return false;
        };

        const auto& clips = vsm.GetClipProjections();
        for (u32 level = 0; level < VSM::kClipLevels; ++level)
        {
            if (!reachesLevel(clips[level].ViewProjection))
                continue;
            VirtualGeometryShadow::VsmClipView view;
            view.ViewProjection = clips[level].ViewProjection;
            view.PageOffset = clips[level].PageOffset;
            view.ClipLevel = level;
            m_VsmClipViews.Add(view);
        }
    }

    void ShadowRenderPass::SubmitVirtualDynamicInvalidations(VirtualShadowMap& vsm)
    {
        OLO_PROFILE_FUNCTION();

        // ---- Movers and arrivals --------------------------------------------
        for (const auto& caster : m_VsmVirtualBounds)
        {
            const auto previous = m_PrevVirtualCasters.find(caster.Key);
            const bool isNew = previous == m_PrevVirtualCasters.end();

            // ShadowCasterBounds::Moved compares the TRANSFORMS, not these boxes:
            // a rotation about the centre of a symmetric caster leaves the world
            // AABB bit-identical while changing the silhouette the shadow map
            // holds, and comparing the boxes would freeze such a caster's shadow
            // at its first angle.
            // A new LOD error threshold is a new cut, so a new silhouette.
            if (!isNew && !caster.Moved && previous->second.CutRevision == caster.CutRevision)
                continue;

            // The SWEPT volume, not the poses separately: a caster that moved
            // further than its own size in one frame leaves pages dirty between
            // the two, and those are exactly the ones holding its old silhouette.
            // Last frame's footprint joins the sweep as well, because a caster
            // can be re-enabled somewhere else entirely.
            glm::vec3 sweptMin = glm::min(caster.Min, caster.PrevMin);
            glm::vec3 sweptMax = glm::max(caster.Max, caster.PrevMax);
            if (!isNew)
            {
                sweptMin = glm::min(sweptMin, previous->second.Min);
                sweptMax = glm::max(sweptMax, previous->second.Max);
            }
            vsm.AddDynamicInvalidation(sweptMin, sweptMax);
        }

        // ---- Departures ------------------------------------------------------
        //
        // A caster that was deleted, or had CastShadows unticked, is simply GONE
        // from this frame's list — there is nothing to compare it against, so the
        // loop above can never reach it and its silhouette would sit in a cached
        // page until something else happened to evict it. Its LAST known
        // footprint is the only record of where that silhouette is.
        for (const auto& [key, footprint] : m_PrevVirtualCasters)
        {
            const bool stillPresent = std::ranges::any_of(m_VsmVirtualBounds,
                                                          [key](const auto& caster)
                                                          { return caster.Key == key; });
            if (!stillPresent)
                vsm.AddDynamicInvalidation(footprint.Min, footprint.Max);
        }

        m_PrevVirtualCasters.clear();
        for (const auto& caster : m_VsmVirtualBounds)
            m_PrevVirtualCasters.emplace(caster.Key, VirtualCasterFootprint{ caster.Min, caster.Max, caster.CutRevision });
    }

    void ShadowRenderPass::SubmitGroomDynamicInvalidations(VirtualShadowMap& vsm)
    {
        OLO_PROFILE_FUNCTION();

        // AddDynamicInvalidation takes RENDER-RELATIVE bounds; a caster's world
        // box is absolute (issue #429). Invisible near the origin, where every
        // test scene sits, and a stale shadow everywhere else.
        const glm::vec3 renderOrigin = Renderer3D::GetRenderOrigin();
        const auto hasBounds = [](const BoundingBox& box)
        { return box.Min.x < std::numeric_limits<f32>::max(); };
        u32 invalidations = 0;
        // The negative control's fault: track the footprints, submit nothing.
        const bool submit = !Levers::FaultSkipGroomVsmInvalidation();

        // ---- Movers and arrivals --------------------------------------------
        for (const auto& caster : m_GroomCasters)
        {
            if (!hasBounds(caster.WorldBounds))
            {
                continue; // no box to invalidate; CollectGroomCasters found no bounds
            }
            const auto previous = m_PrevGroomCasters.find(caster.key);
            const bool isNew = previous == m_PrevGroomCasters.end();
            // A BOUND coat moves with its body's pose every frame, so it is always
            // a mover; an unbound one moves when its transform does. Compared
            // bit-exactly, like ShadowCasterBounds::Moved: a rotation about the
            // centre of a symmetric coat leaves the box identical and the
            // silhouette not. A fading tier (#1612) redraws its dithered
            // silhouette every frame, and the frame after its window closes
            // replaces the last one with the whole coat.
            const bool fadeEnded = !isNew && previous->second.CrossFading;
            const bool moved = caster.deforming || caster.crossFading || fadeEnded || isNew ||
                               !Math::BitwiseEqual(previous->second.Transform, caster.transform);
            if (!moved)
            {
                continue;
            }
            // The SWEPT volume: last frame's footprint joins this frame's, because
            // the old silhouette is exactly what sits in the cached pages.
            glm::vec3 sweptMin = caster.WorldBounds.Min;
            glm::vec3 sweptMax = caster.WorldBounds.Max;
            if (!isNew)
            {
                sweptMin = glm::min(sweptMin, previous->second.Min);
                sweptMax = glm::max(sweptMax, previous->second.Max);
            }
            if (submit)
            {
                vsm.AddDynamicInvalidation(sweptMin - renderOrigin, sweptMax - renderOrigin);
                ++invalidations;
            }
        }

        // ---- Departures ------------------------------------------------------
        //
        // A coat whose component was removed, whose CastShadows was unticked or
        // whose entity was deleted is simply GONE from this frame's list; its
        // last footprint is the only record of where its silhouette is.
        for (const auto& [key, footprint] : m_PrevGroomCasters)
        {
            const bool stillPresent = std::ranges::any_of(m_GroomCasters,
                                                          [key](const ShadowGroomCaster& caster)
                                                          { return caster.key == key; });
            if (!stillPresent && submit)
            {
                vsm.AddDynamicInvalidation(footprint.Min - renderOrigin, footprint.Max - renderOrigin);
                ++invalidations;
            }
        }

        m_PrevGroomCasters.clear();
        for (const auto& caster : m_GroomCasters)
        {
            if (hasBounds(caster.WorldBounds))
            {
                m_PrevGroomCasters.emplace(caster.key,
                                           GroomCasterFootprint{ caster.WorldBounds.Min, caster.WorldBounds.Max,
                                                                 caster.transform, caster.crossFading });
            }
        }

        if (invalidations > 0u && m_GroomPass != nullptr)
        {
            m_GroomPass->MutableSceneShadowStats().VirtualShadowInvalidations += invalidations;
        }
    }

    bool ShadowRenderPass::AnyVirtualShadowCaster()
    {
        // Read SUBMISSIONS, not frame instances.
        //
        // GetFrameInstances() is the wrong list and reading it here is a chicken-and-egg: it is
        // populated by VirtualMeshRegistry::PrepareFrame(), which runs INSIDE
        // VirtualGeometryShadow::RenderCascade — i.e. after this gate has already decided
        // whether to run at all. Gating on it means the gate is always closed, the cascade never
        // renders, PrepareFrame never runs, and the list stays empty forever. (The first version
        // of this fix did exactly that and changed nothing.)
        //
        // GetSubmissions() is filled by Scene::OnUpdateRender via Renderer3D::SubmitVirtualMesh,
        // which happens BEFORE the render graph executes — so it is the only list that is
        // actually populated at gate time, and it already carries the per-entity CastShadows flag.
        //
        // Deliberately does NOT call PrepareFrame() itself: this is only the cheap "is it worth
        // opening the shadow pass at all" question, and RenderCascade does the real preparation
        // when a cascade actually renders.
        const auto& submissions = VirtualMeshRegistry::Get().GetSubmissions();
        return std::ranges::any_of(submissions,
                                   [](const VirtualMeshSubmission& s)
                                   { return s.CastShadows; });
    }

    // Returns true when the caster has valid world bounds AND those bounds lie
    // entirely outside the frustum, meaning it can safely be skipped.
    // Casters with NoBounds (Min.x == FLT_MAX) are never culled.
    bool ShadowRenderPass::ShouldCull(const BoundingBox& worldBounds, const Frustum& frustum)
    {
        if (worldBounds.Min.x >= std::numeric_limits<f32>::max())
            return false; // No bounds provided — always include
        return !frustum.IsBoxVisible(worldBounds.Min, worldBounds.Max);
    }

    bool ShadowRenderPass::ShouldCullCascadeTerrain(const BoundingBox& worldBounds, const Frustum& frustum)
    {
        if (worldBounds.Min.x >= std::numeric_limits<f32>::max())
            return false; // No bounds provided — always include
        return !frustum.IsBoxVisibleFromAnyDistance(worldBounds.Min, worldBounds.Max);
    }

    // Shadow caster submission methods
    void ShadowRenderPass::AddMeshCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 baseIndex, const glm::mat4& transform,
                                         RHI::ResourceHandle shadowVaoID, const BoundingBox& worldBounds, bool twoSided,
                                         u8 cascadeMask, bool deforming, u32 drawLink, bool cascadesOnly)
    {
        m_MeshCasters.Add({ vaoID, indexCount, baseIndex, transform, shadowVaoID, worldBounds, twoSided, cascadeMask, deforming, drawLink,
                            cascadesOnly });
    }

    void ShadowRenderPass::AddSkinnedCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 baseIndex, const glm::mat4& transform,
                                            u32 boneBufferOffset, u32 boneCount, const BoundingBox& worldBounds,
                                            u8 cascadeMask, u32 drawLink)
    {
        m_SkinnedCasters.Add({ vaoID, indexCount, baseIndex, transform, boneBufferOffset, boneCount, worldBounds, cascadeMask, drawLink });
    }

    template<typename Caster>
    u64 ShadowRenderPass::FamilyCasterKey(const Caster& caster)
    {
        if (caster.Key != 0)
            return caster.Key;
        u64 value = (static_cast<u64>(caster.vaoID.Generation) << 32) | caster.vaoID.Index;
        const auto* bytes = reinterpret_cast<const u8*>(&caster.transform);
        for (sizet i = 0; i < sizeof(caster.transform); ++i)
            value = (value ^ bytes[i]) * 1099511628211ull;
        return value;
    }

    void ShadowRenderPass::SubmitFamilyDynamicInvalidations(VirtualShadowMap& vsm)
    {
        const auto key = [](const auto& caster)
        { return FamilyCasterKey(caster); };
        const auto invalidate = [&vsm](const BoundingBox& bounds)
        {
            const glm::vec3 origin = Renderer3D::GetRenderOrigin();
            if (bounds.Min.x < std::numeric_limits<f32>::max())
                vsm.AddDynamicInvalidation(bounds.Min - origin, bounds.Max - origin);
            else
                // Legacy external submissions can omit a box. Include every
                // page conservatively rather than retain an unknown silhouette.
                vsm.AddDynamicInvalidation(glm::vec3(-1e20f), glm::vec3(1e20f));
        };
        TArray64<ShadowFamilyFootprint> footprints;
        for (const auto& caster : m_TerrainCasters)
        {
            // Tessellation/morph and authored height-content revisions both
            // change the silhouette without moving the model matrix.
            u64 revision = caster.Revision ^ (static_cast<u64>(caster.heightmapTextureID.Generation) << 32) ^ caster.heightmapTextureID.Index;
            revision = TerrainShadowRevision(revision, caster.terrainUBO);
            footprints.Add({ key(caster), caster.WorldBounds, caster.transform, revision,
                             Renderer3D::GetSnowAccumulationSettings().Enabled || caster.WorldBounds.Min.x >= std::numeric_limits<f32>::max() });
        }
        m_FamilyCaches[0].Update({ footprints.GetData(), static_cast<sizet>(footprints.Num()) }, invalidate);
        footprints.Reset();
        for (const auto& caster : m_VoxelCasters)
        {
            footprints.Add({ key(caster), caster.WorldBounds, caster.transform, caster.Revision ^ caster.indexCount,
                             (caster.instanceCount > 0 && caster.Revision == 0) || caster.WorldBounds.Min.x >= std::numeric_limits<f32>::max() });
        }
        m_FamilyCaches[1].Update({ footprints.GetData(), static_cast<sizet>(footprints.Num()) }, invalidate);
        footprints.Reset();
        // FOLIAGE (#1580). What changes its silhouette without motion -- new or
        // removed plants, an edited layer, a moved terrain -- goes through the
        // cache like every other family and invalidates every level. Its
        // MOTION (wind, interaction, a moved eye) no longer marks the whole
        // footprint deforming in all sixteen levels: each renderer names the
        // levels its declared displacement can be resolved in, and where
        // (FoliageShadowInvalidation.h has the policy and its error bound).
        namespace FSI = FoliageShadowInvalidation;
        const FSI::Mode foliageMode = FSI::GetMode();
        const FoliageShadowInvalidation::CardCutover cutoverSettings = FoliageCardCutover(vsm, -1);
        for (const auto& caster : m_FoliageCasters)
        {
            if (!caster.renderer)
                continue;
            const auto bounds = caster.renderer->GetShadowBounds();
            if (bounds.Min.x >= std::numeric_limits<f32>::max())
                continue;
            // The card cut-over level is part of the silhouette (#1580): a level
            // that changed representation must not keep the other one's pages.
            const u64 revision = caster.renderer->GetShadowRevision() ^ caster.renderer->UpdateVsmCardCutover(cutoverSettings);
            footprints.Add({ static_cast<u64>(reinterpret_cast<uintptr_t>(caster.renderer)), bounds, glm::mat4(1.0f),
                             revision, foliageMode == FSI::Mode::EveryFrame });
        }
        m_FamilyCaches[2].Update({ footprints.GetData(), static_cast<sizet>(footprints.Num()) }, invalidate);
        footprints.Reset();
        // CROWDS (#2085): every guest animates, and most walk, so a batch's
        // footprint (the union of its guests' envelopes) is re-rendered every
        // frame, and the footprint it left is retired when it moves or goes.
        for (const auto& caster : m_CrowdCasters)
        {
            if (caster.caster)
                footprints.Add({ caster.key, caster.WorldBounds, glm::mat4(1.0f), 0u, true });
        }
        m_FamilyCaches[3].Update({ footprints.GetData(), static_cast<sizet>(footprints.Num()) }, invalidate);

        const std::array<glm::vec3, 3> eye = FoliageShadowEyes();
        const bool eyeMoved = !m_FoliageVsmEyeValid || std::memcmp(eye.data(), m_FoliageVsmEye.data(), sizeof(eye)) != 0;
        m_FoliageVsmEye = eye;
        m_FoliageVsmEyeValid = true;
        const u64 frame = m_FoliageVsmFrame++;
        if (foliageMode != FSI::Mode::Policy)
            return;
        std::array<f32, VSM::kClipLevels> texels{};
        for (u32 level = 0; level < VSM::kClipLevels; ++level)
            texels[level] = vsm.GetClipProjections()[level].TexelWorldSize;
        FoliageRenderer::VsmInvalidationInputs inputs;
        inputs.TexelWorldSizes = texels;
        inputs.Clip0HalfExtent = vsm.GetSettings().Clip0HalfExtent;
        inputs.ClipSelectionBias = vsm.GetSettings().ClipSelectionBias;
        inputs.Frame = frame;
        inputs.EyeMoved = eyeMoved;
        const glm::vec3 origin = Renderer3D::GetRenderOrigin();
        TArray<FoliageRenderer::VsmInvalidation> entries;
        for (const auto& caster : m_FoliageCasters)
        {
            if (!caster.renderer)
                continue;
            caster.renderer->CollectVsmInvalidations(inputs, entries);
            for (const auto& entry : entries)
                vsm.AddDynamicInvalidation(entry.WorldBounds.Min - origin, entry.WorldBounds.Max - origin,
                                           entry.ClipLevelMask);
        }
    }

    FoliageShadowInvalidation::CardCutover ShadowRenderPass::FoliageCardCutover(const VirtualShadowMap& vsm, i32 level)
    {
        FoliageShadowInvalidation::CardCutover cutover;
        cutover.Level = level;
        cutover.Clip0HalfExtent = vsm.GetSettings().Clip0HalfExtent;
        cutover.ClipSelectionBias = vsm.GetSettings().ClipSelectionBias;
        if (const std::optional<i64> lever = Levers::FoliageVsmCardLevel())
            cutover.OverrideLevel = static_cast<i32>(std::min<i64>(*lever, VSM::kClipLevels));
        return cutover;
    }

    u32 ShadowRenderPass::RenderFamilyVirtualViews(VirtualShadowMap& vsm, bool local)
    {
        const glm::vec3 origin = Renderer3D::GetRenderOrigin();
        const glm::mat4 toWorld = glm::translate(glm::mat4(1.0f), -origin);
        const u32 count = local ? vsm.GetLocalLayerCount() : VSM::kClipLevels;
        BoundingBox bounds = NoBounds;
        bool unbounded = false;
        const auto include = [&](const BoundingBox& box)
        {
            if (box.Min.x >= std::numeric_limits<f32>::max())
                unbounded = true;
            else
                bounds = bounds.Min.x >= std::numeric_limits<f32>::max() ? box : bounds.Union(box);
        };
        for (const auto& caster : m_TerrainCasters)
            include(caster.WorldBounds);
        for (const auto& caster : m_VoxelCasters)
            include(caster.WorldBounds);
        for (const auto& caster : m_FoliageCasters)
        {
            if (caster.renderer)
            {
                const auto foliageBounds = caster.renderer->GetShadowBounds();
                if (foliageBounds.Min.x < std::numeric_limits<f32>::max())
                    include(foliageBounds);
            }
        }
        for (const auto& caster : m_CrowdCasters)
            include(caster.WorldBounds);
        if (!unbounded && bounds.Min.x >= std::numeric_limits<f32>::max())
            return 0;
        u32 drawn = 0;
        for (u32 view = 0; view < count; ++view)
        {
            // THE CARD CUT-OVER (#1580), decided per layer from this level. A
            // local layer is not a clip level and keeps every mesh.
            const FoliageShadowInvalidation::CardCutover cutover = FoliageCardCutover(vsm, local ? -1 : static_cast<i32>(view));
            glm::mat4 vp;
            if (local)
            {
                const auto& layer = vsm.GetLocalLayer(view);
                if (layer.Params.w < 0.5f)
                    continue;
                vp = layer.ViewProjection;
            }
            else
                vp = vsm.GetClipProjections()[view].ViewProjection;
            const glm::mat4 worldVP = vp * toWorld;
            const Frustum frustum(worldVP);
            if (!unbounded && ShouldCull(bounds, frustum))
                continue;
            FamilyViewParams params;
            params.View = glm::ivec4(local ? 1 : 0, static_cast<i32>(view), unbounded ? 1 : 0, 0);
            params.BoundsMin = glm::vec4(bounds.Min - origin, 0.0f);
            params.BoundsMax = glm::vec4(bounds.Max - origin, 0.0f);
            m_FamilyViewUBO->SetData(&params, sizeof(params));
            m_FamilyViewUBO->Bind();
            // The same bracket the CSM region gives its culls (#1391); here
            // each view culls just before it draws.
            {
                const ShadowBrackets::Scope cullBracket(ShadowBrackets::kFoliageCull, !m_FoliageCasters.IsEmpty());
                for (const auto& caster : m_FoliageCasters)
                {
                    if (!caster.renderer)
                        continue;
                    caster.renderer->ResetShadowViewCulling();
                    // A clip level culls against the dirty pages too (#1580), so a
                    // level holding cached foliage pages draws none of it.
                    FoliageGPUCuller::ViewInputs inputs =
                        local ? caster.renderer->MakeCullInputs(worldVP, Renderer3D::GetCullViewPosition())
                              : caster.renderer->MakeVsmClipCullInputs(worldVP, Renderer3D::GetCullViewPosition(), view,
                                                                       vsm.GetClipProjections()[view].PageOffset,
                                                                       vsm.GetHPBHandle());
                    inputs.CardCutover = cutover;
                    // Every clip level and local layer shares slot 0; each keeps
                    // its own sizing record, by a stable id (#1911).
                    static_assert(VSM::kClipLevels + VSM::kMaxLocalLayers <= FoliageGPUCuller::kMaxSizingViewsPerSlot,
                                  "a VSM view would share a foliage sizing record and re-estimate every frame");
                    inputs.SizingViewId = local ? VSM::kClipLevels + view : view;
                    caster.renderer->DispatchShadowViewCulling(0, inputs);
                }
            }
            // The crowds cull this view into slot 0, as foliage does (#2085).
            if (!m_CrowdCasters.IsEmpty())
                (void)CullCrowdViews(std::span<const glm::mat4>(&worldVP, 1));
            m_FoliageCardCutover = cutover;
            RenderCascadeOrFace(worldVP, local ? ShadowPassType::Atlas : ShadowPassType::CSM, view, &frustum,
                                m_FamilyVsmShaders, m_ItemResources[0], nullptr, nullptr, 0, &vsm);
            m_FoliageCardCutover = {};
            // The next view rewrites the foliage compacted streams and draw
            // args the previous draw reads. Views are sequential, with explicit
            // GPU ordering as well as command-ordered UBO uploads.
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command |
                                         MemoryBarrierFlags::VertexAttribArray);
            ++drawn;
        }
        return drawn;
    }

    void ShadowRenderPass::AddTerrainCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 patchVertexCount,
                                            const glm::mat4& transform, RHI::ResourceHandle heightmapTextureID,
                                            const ShaderBindingLayout::TerrainUBO& terrainUBO,
                                            const ShadowCasterFootprint& footprint,
                                            RHI::ResourceHandle splatmapTextureID, RHI::ResourceHandle splatmap1TextureID)
    {
        m_TerrainCasters.Add({ vaoID, indexCount, patchVertexCount, transform, heightmapTextureID, terrainUBO, footprint.Bounds, footprint.Revision, footprint.Key, splatmapTextureID, splatmap1TextureID });
    }

    void ShadowRenderPass::AddVoxelCaster(RHI::ResourceHandle vaoID, u32 indexCount, const glm::mat4& transform,
                                          u32 instanceCount, const ShadowCasterFootprint& footprint)
    {
        m_VoxelCasters.Add({ vaoID, indexCount, instanceCount, transform, footprint.Bounds, footprint.Revision, footprint.Key });
    }

    void ShadowRenderPass::AddCrowdCaster(const Ref<CrowdShadowCaster>& caster, const BoundingBox& worldBounds, u64 key,
                                          u8 cascadeMask)
    {
        if (caster && caster->HasParts() && cascadeMask != 0u)
            m_CrowdCasters.Add({ caster, worldBounds, key, cascadeMask });
    }

    bool ShadowRenderPass::CullCrowdViews(std::span<const glm::mat4> worldViewProjections)
    {
        const ShadowBrackets::Scope cullBracket(ShadowBrackets::kCrowdCull, !m_CrowdCasters.IsEmpty());
        OLO_PERF_SCOPE_AUTO("ShadowPass::CrowdCull");
        const glm::vec3 origin = Renderer3D::GetRenderOrigin();
        bool allCulled = true;
        for (auto& caster : m_CrowdCasters)
        {
            // A crowd with no parts or guests culls nothing and has nothing
            // to cast; one with guests whose cull failed (Fail logs why)
            // casts nothing this region.
            if (caster.caster && !caster.caster->Cull(worldViewProjections, origin) && caster.caster->HasParts() &&
                caster.caster->MemberCount() > 0u)
            {
                allCulled = false;
            }
        }
        return allCulled;
    }

    Ref<Shader> ShadowRenderPass::ReadyCrowdProgram(const Ref<Shader>& program, bool& warned)
    {
        const bool failed = !program || program->GetCompilationStatus() == ShaderCompilationStatus::Failed;
        if (!failed)
        {
            if (!program->IsReady())
                return nullptr; // still compiling: the guests cast once it is ready
            warned = false;
            return program;
        }
        if (!warned)
        {
            // Once per failure: no guest casts a shadow in this technique, and
            // the frame shows no other sign of why.
            warned = true;
            OLO_CORE_WARN("ShadowRenderPass: the crowd shadow caster program '{}' failed to build, so no crowd guest casts a "
                          "shadow; see the shader log above",
                          program ? program->GetName() : std::string("CrowdShadowDepth"));
        }
        return nullptr;
    }

    void ShadowRenderPass::AddFoliageCaster(FoliageRenderer* renderer, const Ref<Shader>& depthShader, f32 time)
    {
        m_FoliageCasters.Add({ renderer, depthShader, time });
    }

    void ShadowRenderPass::DropWorldCache()
    {
        DropCascadeCache();
        for (ShadowFamilyCache& cache : m_FamilyCaches)
            cache.Clear();
        m_PrevVirtualCasters.clear();
        m_PrevGroomCasters.clear();
        m_FoliageVsmEyeValid = false;
        Renderer3D::GetShadowMap().GetVirtualShadowMap().InvalidateAllPages();
    }

    bool ShadowRenderPass::HoldsWorldCache() const
    {
        for (const ShadowFamilyCache& cache : m_FamilyCaches)
        {
            if (!cache.IsEmpty())
                return true;
        }
        if (!m_PrevVirtualCasters.empty() || !m_PrevGroomCasters.empty())
            return true;
        // The cached cascades' static layers and the caster sets they diff (#2091).
        if (!m_StaticMeshTracker.IsEmpty() ||
            std::ranges::any_of(m_CsmFamilyCaches, [](const ShadowFamilyCache& cache)
                                { return !cache.IsEmpty(); }) ||
            std::ranges::any_of(m_CachedCascades, [](const CachedCascade& cascade)
                                { return cascade.Valid; }))
        {
            return true;
        }
        return Renderer3D::GetShadowMap().GetVirtualShadowMap().HoldsCachedPages();
    }

    void ShadowRenderPass::CaptureFoliageCullDemand()
    {
        for (FoliageRenderer* renderer : m_FoliageDemandCaptures)
            renderer->CaptureCullDemand();
        m_FoliageDemandCaptures.Reset();
    }

    Ref<Framebuffer> ShadowRenderPass::GetTarget() const
    {
        OLO_PROFILE_FUNCTION();
        return m_ShadowFramebuffer;
    }

    void ShadowRenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        // Shadow pass resolution is managed by ShadowMap::m_Settings, not the framebuffer spec
        ResizeFramebuffer(width, height);
    }

    void ShadowRenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void ShadowRenderPass::OnReset()
    {
        OLO_PROFILE_FUNCTION();
        m_LoggedOnce = false;
        // The per-item pool is GPU resources of the same generation as the
        // framebuffer being rebuilt below; drop it with the framebuffer and let
        // the next Execute recreate what it needs (render thread, before the fork).
        m_ItemResources.Reset();
        m_ItemTallies.Reset();
        m_ItemTargetSelected.Reset();
        m_ActiveViews.Reset();
        // The groom caster list points at VAOs and deformation buffers owned by
        // GroomRenderPass, which resets on the same pipeline reset.
        m_GroomCasters.Reset();
        m_PrevGroomCasters.clear();
        m_FoliageDemandCaptures.Reset();
        m_CrowdCasters.Reset();
        // The static layers live in the view's ShadowMap; what they hold is
        // only trusted again after a rebuild (#2091).
        DropCascadeCache();
        if (m_FramebufferSpec.Width > 0 && m_FramebufferSpec.Height > 0)
        {
            Init(m_FramebufferSpec);
        }
    }

    // =========================================================================
    // The cached cascades (#2091). CascadeShadowCache.h holds the scheme and
    // docs/guides/cached-shadow-cascades.md the whole story.
    // =========================================================================

    void ShadowRenderPass::ClassifyCascadeCasters(const u32 cachedMask)
    {
        OLO_PROFILE_FUNCTION();
        OLO_PERF_SCOPE_AUTO("ShadowPass::CsmCacheClassify");
        const CascadeCacheSettings& settings = m_ShadowMap->GetSettings().CascadeCache;
        const u32 staticAfter = settings.StaticAfterFrames;
        m_CsmInvalidations.Reset();
        m_CsmTerrainInvalidations.Reset();
        m_CsmInvalidateAll = false;
        const auto invalidate = [this](const BoundingBox& bounds)
        {
            // NoBounds is unknown coverage: every cascade.
            if (bounds.Min.x >= std::numeric_limits<f32>::max())
                m_CsmInvalidateAll = true;
            else
                m_CsmInvalidations.Add(bounds);
        };
        const auto invalidateTerrain = [this, &invalidate](const BoundingBox& bounds)
        {
            if (bounds.Min.x >= std::numeric_limits<f32>::max())
                invalidate(bounds);
            else
                m_CsmTerrainInvalidations.Add(bounds);
        };
        const auto unbounded = [](const BoundingBox& bounds)
        { return bounds.Min.x >= std::numeric_limits<f32>::max(); };

        // MESH CASTERS: static once their exact draw has been submitted
        // StaticAfterFrames frames running. A moved caster is a new identity,
        // so it draws with the moving casters, and its old static self leaves.
        // A changed StaticAfterFrames reclassifies casters without any of
        // them entering or leaving: the tracker starts over, and every cached
        // layer is redrawn without them until they age in again.
        // A cached cascade that changed size gives casters other levels
        // (#2196); it is redrawn this frame anyway, so they stay static.
        std::array<f32, ShadowMap::MAX_CSM_CASCADES> levelTexels{};
        for (u32 cascade = 0; cascade < ShadowMap::MAX_CSM_CASCADES; ++cascade)
        {
            if ((cachedMask & (1u << cascade)) != 0u)
                levelTexels[cascade] = m_ShadowMap->GetCascadeTexelWorldSize(cascade);
        }
        const bool levelsMayChange = !std::ranges::equal(levelTexels, m_CsmLevelTexels, [](const f32 a, const f32 b)
                                                         { return Math::BitwiseEqual(a, b); });
        m_CsmLevelTexels = levelTexels;
        if (m_StaticMeshTracker.BeginFrame(staticAfter, levelsMayChange))
            m_CsmInvalidateAll = true;
        m_MeshCasterStatic.SetNum(m_MeshCasters.Num(), EAllowShrinking::No);
        u32 staticMeshes = 0;
        u64 allMeshHash = 1469598103934665603ull;
        bool anyDeformingMesh = false;
        for (i64 i = 0; i < m_MeshCasters.Num(); ++i)
        {
            const ShadowMeshCaster& caster = m_MeshCasters[i];
            const RHI::ResourceHandle drawVao = caster.shadowVaoID.IsValid() ? caster.shadowVaoID : caster.vaoID;
            const u64 geometry = (static_cast<u64>(drawVao.Generation) << 32) | drawVao.Index;
            if (caster.deforming)
            {
                anyDeformingMesh = true;
            }
            else
            {
                const u64 fullId = CascadeShadowCache::MeshCasterIdentity(
                    geometry, caster.indexCount, caster.baseIndex, caster.twoSided, caster.transform, caster.cascadeMask);
                allMeshHash = (allMeshHash ^ fullId) * 1099511628211ull;
            }
            bool entered = false;
            // A deforming mesh's identity does not see its vertices change, so
            // it never ages into the static set. A caster no cached cascade
            // draws is in no static layer either: tracked, its arrival or its
            // change of level (#2196) would redraw layers it is not in. For the
            // same reason only the cached cascades of its mask identify it.
            const auto cachedCascades = static_cast<u8>(caster.cascadeMask & cachedMask);
            const bool isStatic = !caster.deforming && cachedCascades != 0u &&
                                  m_StaticMeshTracker.Observe(
                                      CascadeShadowCache::MeshCasterIdentity(geometry, caster.indexCount, caster.baseIndex,
                                                                             caster.twoSided, caster.transform,
                                                                             cachedCascades),
                                      caster.WorldBounds, staticAfter, entered);
            if (entered)
                invalidate(caster.WorldBounds);
            m_MeshCasterStatic[i] = static_cast<u8>(isStatic ? 1u : 0u);
            staticMeshes += isStatic ? 1u : 0u;
        }
        m_StaticMeshTracker.EndFrame(staticAfter, invalidate);
        m_AllMeshSignature = allMeshHash;
        m_AnyDeformingMesh = anyDeformingMesh;
        m_CascadeCacheStats.StaticMeshCasters = staticMeshes;
        m_CascadeCacheStats.DynamicMeshCasters = static_cast<u32>(m_MeshCasters.Num()) - staticMeshes;

        // TERRAIN AND VOXELS: static unless the VSM's family rule calls them
        // deforming (snow reshapes terrain every frame; an unversioned
        // instanced voxel mesh may change under the same key). A revision or
        // bounds change, an arrival, a departure, or a switch between the two
        // halves is a static-set change.
        TArray64<ShadowFamilyFootprint> footprints;
        const bool snow = Renderer3D::GetSnowAccumulationSettings().Enabled;
        m_TerrainCasterStatic.SetNum(m_TerrainCasters.Num(), EAllowShrinking::No);
        for (i64 i = 0; i < m_TerrainCasters.Num(); ++i)
        {
            const ShadowTerrainCaster& caster = m_TerrainCasters[i];
            const bool moving = snow || unbounded(caster.WorldBounds);
            m_TerrainCasterStatic[i] = static_cast<u8>(moving ? 0u : 1u);
            if (moving)
                continue;
            u64 revision = caster.Revision ^ (static_cast<u64>(caster.heightmapTextureID.Generation) << 32) ^
                           caster.heightmapTextureID.Index;
            revision = TerrainShadowRevision(revision, caster.terrainUBO);
            // What the draw reads, too: a chunk keeps its key across a LOD
            // switch, and its new patches are a new silhouette.
            revision ^= CascadeShadowCache::MeshCasterIdentity(
                (static_cast<u64>(caster.vaoID.Generation) << 32) | caster.vaoID.Index, caster.indexCount,
                caster.patchVertexCount, false, glm::mat4(1.0f));
            footprints.Add({ FamilyCasterKey(caster), caster.WorldBounds, caster.transform, revision, false });
        }
        m_CsmFamilyCaches[0].Update({ footprints.GetData(), static_cast<sizet>(footprints.Num()) }, invalidateTerrain);
        footprints.Reset();
        m_VoxelCasterStatic.SetNum(m_VoxelCasters.Num(), EAllowShrinking::No);
        for (i64 i = 0; i < m_VoxelCasters.Num(); ++i)
        {
            const ShadowVoxelCaster& caster = m_VoxelCasters[i];
            const bool moving = (caster.instanceCount > 0 && caster.Revision == 0) || unbounded(caster.WorldBounds);
            m_VoxelCasterStatic[i] = static_cast<u8>(moving ? 0u : 1u);
            // The VAO and the counts the draw reads are part of the silhouette,
            // so a mesher that changes them without bumping its revision still
            // redraws the static layer. (The marching-cubes path submits
            // revision 0; the greedy path's revision already bumps per upload.)
            const u64 drawn = CascadeShadowCache::MeshCasterIdentity(
                (static_cast<u64>(caster.vaoID.Generation) << 32) | caster.vaoID.Index, caster.indexCount,
                caster.instanceCount, false, glm::mat4(1.0f));
            if (!moving)
                footprints.Add({ FamilyCasterKey(caster), caster.WorldBounds, caster.transform, caster.Revision ^ drawn, false });
        }
        m_CsmFamilyCaches[1].Update({ footprints.GetData(), static_cast<sizet>(footprints.Num()) }, invalidate);

        // VIRTUAL GEOMETRY: always in the static layer (its cull draws every
        // instance in one pass), so a moved, new or departed instance is a
        // static-set change, swept over its old and new boxes.
        footprints.Reset();
        m_CsmVirtualBounds.Reset();
        if (AnyVirtualShadowCaster())
        {
            if (m_VirtualItemResources.IsEmpty())
                m_VirtualItemResources.SetNum(1, EAllowShrinking::No);
            if (VirtualGeometryShadow::PrepareViews(
                    std::span<VirtualGeometryShadow::ViewResources>(m_VirtualItemResources.GetData(), 1)))
            {
                (void)VirtualGeometryShadow::CollectShadowCasterBounds(m_CsmVirtualBounds);
            }
        }
        const glm::vec3 origin = Renderer3D::GetRenderOrigin();
        // Pages stream in and out without an instance moving, and the cut a
        // static layer drew is the one resident then: a residency change is a
        // silhouette change for every virtual caster.
        const VirtualResidencyStats& residency = VirtualMeshRegistry::Get().GetResidencyStats();
        const u64 residencySignature = (residency.PageUploads * 0x9e3779b97f4a7c15ull) ^ residency.PageEvictions;
        const bool residencyChanged = residencySignature != m_CsmVirtualResidency;
        m_CsmVirtualResidency = residencySignature;
        for (const auto& caster : m_CsmVirtualBounds)
        {
            const BoundingBox world(glm::min(caster.Min, caster.PrevMin) + origin, glm::max(caster.Max, caster.PrevMax) + origin);
            // The cut revision: an error-threshold edit picks another cut
            // for an instance that did not move.
            footprints.Add({ caster.Key, world, glm::mat4(1.0f), caster.CutRevision, caster.Moved });
            if (residencyChanged)
                invalidate(world);
        }
        m_CsmFamilyCaches[2].Update({ footprints.GetData(), static_cast<sizet>(footprints.Num()) }, invalidate);

        // FOLIAGE: static in a cascade whose texel is at least the plants'
        // declared displacement -- the VSM's #1580 bound, per cascade -- and
        // drawn with the moving casters in the finer ones. Its static-set
        // changes are FoliageStaticSignature's.
        m_FoliageStaticCascades.SetNum(m_FoliageCasters.Num(), EAllowShrinking::No);
        m_FoliageRevisions.SetNum(m_FoliageCasters.Num(), EAllowShrinking::No);
        for (i64 i = 0; i < m_FoliageCasters.Num(); ++i)
        {
            const ShadowFoliageCaster& caster = m_FoliageCasters[i];
            u8 mask = 0;
            u64 revision = 0;
            if (caster.renderer != nullptr)
            {
                const f32 displacement = caster.renderer->GetShadowMaximumDisplacement();
                for (u32 cascade = 0; cascade < ShadowMap::MAX_CSM_CASCADES; ++cascade)
                {
                    const f32 texel = m_ShadowMap->GetCascadeTexelWorldSize(cascade);
                    if ((cachedMask & (1u << cascade)) != 0u && texel > 0.0f && texel >= displacement)
                        mask |= static_cast<u8>(1u << cascade);
                }
                // Each shadow-slot overflow the readback reports, also one in
                // another slot while an earlier grow still waits: the redraw
                // it forces is the shadow cull that applies the grow, so one
                // rebuild per overflow.
                revision = caster.renderer->GetShadowRevision() ^
                           (caster.renderer->GetShadowSlotOverflows() * 0x9e3779b97f4a7c15ull);
            }
            m_FoliageStaticCascades[i] = mask;
            m_FoliageRevisions[i] = revision;
        }
    }

    u64 ShadowRenderPass::FoliageStaticSignature(const u32 cascade) const
    {
        u64 hash = 1469598103934665603ull;
        const auto mix = [&hash](const void* bytes, const sizet size)
        {
            const auto* p = static_cast<const u8*>(bytes);
            for (sizet i = 0; i < size; ++i)
                hash = (hash ^ p[i]) * 1099511628211ull;
        };
        bool any = false;
        for (i64 i = 0; i < m_FoliageCasters.Num(); ++i)
        {
            if (!FoliageStaticIn(static_cast<u32>(i), cascade))
                continue;
            const ShadowFoliageCaster& caster = m_FoliageCasters[i];
            const auto renderer = reinterpret_cast<uintptr_t>(caster.renderer);
            const RHI::ResourceHandle shader = caster.depthShader ? caster.depthShader->GetRHIHandle() : RHI::ResourceHandle{};
            mix(&renderer, sizeof(renderer));
            mix(&shader, sizeof(shader));
            mix(&m_FoliageRevisions[i], sizeof(u64));
            any = true;
        }
        // The plants a cascade draws and the shape each casts follow the
        // main view's eyes (FoliageShadowEyes), so a moved eye changes the
        // static foliage's silhouette.
        if (any)
        {
            const std::array<glm::vec3, 3> eyes = FoliageShadowEyes();
            mix(eyes.data(), sizeof(eyes));
        }
        return hash;
    }

    bool ShadowRenderPass::FoliageStillSignature(u64& outSignature) const
    {
        if (FoliageInteractionField::GetActiveCount() > 0u)
            return false;
        u64 hash = 1469598103934665603ull;
        const auto mix = [&hash](const void* bytes, const sizet size)
        {
            const auto* p = static_cast<const u8*>(bytes);
            for (sizet i = 0; i < size; ++i)
                hash = (hash ^ p[i]) * 1099511628211ull;
        };
        for (i64 i = 0; i < m_FoliageCasters.Num(); ++i)
        {
            const ShadowFoliageCaster& caster = m_FoliageCasters[i];
            const auto renderer = reinterpret_cast<uintptr_t>(caster.renderer);
            const RHI::ResourceHandle shader = caster.depthShader ? caster.depthShader->GetRHIHandle() : RHI::ResourceHandle{};
            mix(&renderer, sizeof(renderer));
            mix(&shader, sizeof(shader));
            mix(&m_FoliageRevisions[i], sizeof(u64));
            mix(&caster.time, sizeof(caster.time));
            if (caster.renderer != nullptr)
            {
                const f32 time = caster.renderer->GetTime();
                const f32 prevTime = caster.renderer->GetPreviousTime();
                mix(&time, sizeof(time));
                mix(&prevTime, sizeof(prevTime));
            }
        }
        if (!m_FoliageCasters.IsEmpty())
        {
            const std::array<glm::vec3, 3> eyes = FoliageShadowEyes();
            mix(eyes.data(), sizeof(eyes));
            const auto wind = WindSystem::GetGPUData();
            mix(&wind.DirectionAndSpeed, sizeof(wind.DirectionAndSpeed));
            mix(&wind.GustAndTurbulence, sizeof(wind.GustAndTurbulence));
            mix(&wind.TimeAndFlags.y, sizeof(wind.TimeAndFlags.y));
            const f32 ppm = Renderer3D::GetViewPixelsPerMetre();
            const f32 prevPpm = Renderer3D::GetPreviousViewPixelsPerMetre();
            mix(&ppm, sizeof(ppm));
            mix(&prevPpm, sizeof(prevPpm));
        }
        outSignature = hash;
        return true;
    }

    bool ShadowRenderPass::HasMovingFamiliesInCascade(const ActiveShadowView& view) const
    {
        const u8 cascadeBit = view.Index < 8u ? static_cast<u8>(1u << view.Index) : 0u;
        for (const auto& caster : m_SkinnedCasters)
        {
            if ((caster.cascadeMask & cascadeBit) != 0u && !ShouldCull(caster.WorldBounds, view.CullFrustum))
                return true;
        }
        for (const auto& caster : m_CrowdCasters)
        {
            if (caster.caster && (caster.cascadeMask & cascadeBit) != 0u && !ShouldCull(caster.WorldBounds, view.CullFrustum))
                return true;
        }
        for (const auto& caster : m_GroomCasters)
        {
            if (!ShouldCull(caster.WorldBounds, view.CullFrustum))
                return true;
        }
        for (i64 i = 0; i < m_TerrainCasters.Num(); ++i)
        {
            if (m_TerrainCasterStatic[i] == 0u && !ShouldCullCascadeTerrain(m_TerrainCasters[i].WorldBounds, view.CullFrustum))
                return true;
        }
        for (i64 i = 0; i < m_VoxelCasters.Num(); ++i)
        {
            if (m_VoxelCasterStatic[i] == 0u && !ShouldCull(m_VoxelCasters[i].WorldBounds, view.CullFrustum))
                return true;
        }
        return false;
    }

    bool ShadowRenderPass::DynamicTexelRect(const ActiveShadowView& view, u32& x, u32& y, u32& width, u32& height) const
    {
        // `box`: casters the CPU culls one by one. Each is drawn whole.
        // `field`: plants and guests, which the GPU culls one by one. They
        // stand all around the camera, so they are cut to the visible slice:
        // no receiver in the picture samples beyond it.
        // The moving half is scissored to the result, so a box too small here
        // cuts a shadow off and never leaves one behind.
        BoundingBox box = NoBounds;
        BoundingBox field = NoBounds;
        bool any = false;
        bool anyField = false;
        bool whole = false;
        bool wholeField = false;
        const auto addField = [&](const BoundingBox& bounds)
        {
            if (bounds.Min.x >= std::numeric_limits<f32>::max())
            {
                wholeField = true;
                anyField = true;
                return;
            }
            if (ShouldCull(bounds, view.CullFrustum))
                return;
            field = anyField && !wholeField ? field.Union(bounds) : bounds;
            anyField = true;
        };
        const auto add = [&](const BoundingBox& bounds, const bool terrain = false)
        {
            if (bounds.Min.x >= std::numeric_limits<f32>::max())
            {
                any = true;
                whole = true;
                return;
            }
            if (terrain ? ShouldCullCascadeTerrain(bounds, view.CullFrustum) : ShouldCull(bounds, view.CullFrustum))
                return;
            box = any && box.Min.x < std::numeric_limits<f32>::max() ? box.Union(bounds) : bounds;
            any = true;
        };
        // The draw's own cascade-mask test: a caster this cascade never draws
        // dirties none of it, unbounded or not.
        const u8 cascadeBit = view.Index < 8u ? static_cast<u8>(1u << view.Index) : 0u;
        for (i64 i = 0; i < m_MeshCasters.Num() && !whole; ++i)
        {
            if (m_MeshCasterStatic[i] == 0u && (m_MeshCasters[i].cascadeMask & cascadeBit) != 0u)
                add(m_MeshCasters[i].WorldBounds);
        }
        for (const auto& caster : m_SkinnedCasters)
        {
            if ((caster.cascadeMask & cascadeBit) != 0u)
                add(caster.WorldBounds);
        }
        for (i64 i = 0; i < m_TerrainCasters.Num(); ++i)
        {
            if (m_TerrainCasterStatic[i] == 0u)
                add(m_TerrainCasters[i].WorldBounds, true);
        }
        for (i64 i = 0; i < m_VoxelCasters.Num(); ++i)
        {
            if (m_VoxelCasterStatic[i] == 0u)
                add(m_VoxelCasters[i].WorldBounds);
        }
        for (i64 i = 0; i < m_FoliageCasters.Num(); ++i)
        {
            const auto* renderer = m_FoliageCasters[i].renderer;
            if (renderer == nullptr || FoliageStaticIn(static_cast<u32>(i), view.Index))
                continue;
            // The layers' boxes hold the plants at rest.
            BoundingBox bounds = renderer->GetShadowBounds();
            if (bounds.Min.x < std::numeric_limits<f32>::max())
            {
                const glm::vec3 sway(renderer->GetShadowMaximumDisplacement());
                bounds = { bounds.Min - sway, bounds.Max + sway };
            }
            addField(bounds);
        }
        for (const auto& caster : m_GroomCasters)
            add(caster.WorldBounds);
        // Crowd guests (#2085) are always moving: the union of their
        // envelopes, under the crowd's own cascade mask as the draw tests it.
        for (const auto& caster : m_CrowdCasters)
        {
            if (caster.caster && (caster.cascadeMask & cascadeBit) != 0u)
                addField(caster.WorldBounds);
        }
        if (!any && !anyField)
            return false;
        const u32 side = m_ShadowMap->GetResolution();
        // The casters drawn whole.
        u32 bx = 0;
        u32 by = 0;
        u32 bw = side;
        u32 bh = side;
        const bool boxed = any && (whole || ShadowReceiverTexelRect(box, view.LightVP, 0u, 0u, side, bx, by, bw, bh));
        u32 rx = 0;
        u32 ry = 0;
        u32 rw = side;
        u32 rh = side;
        bool fielded = anyField && (wholeField || ShadowReceiverTexelRect(field, view.LightVP, 0u, 0u, side, rx, ry, rw, rh));
        if (fielded && !Math::BitwiseEqual(view.CullVP, view.LightVP))
        {
            const glm::mat4 invCull = glm::inverse(view.CullVP);
            const glm::mat4 sampleVP = RHI::AdjustProjectionForShaderReconstruction(view.LightVP);
            f32 uMin = 1.0f;
            f32 uMax = 0.0f;
            f32 vMin = 1.0f;
            f32 vMax = 0.0f;
            bool ok = true;
            for (const f32 sx : { -1.0f, 1.0f })
            {
                for (const f32 sy : { -1.0f, 1.0f })
                {
                    const glm::vec4 world = invCull * glm::vec4(sx, sy, 0.0f, 1.0f);
                    if (!std::isfinite(world.w) || std::abs(world.w) < 1e-6f)
                    {
                        ok = false;
                        break;
                    }
                    const glm::vec4 clip = sampleVP * (world / world.w);
                    if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.w) ||
                        std::abs(clip.w) < 1e-6f)
                    {
                        ok = false;
                        break;
                    }
                    const f32 u = (clip.x / clip.w) * 0.5f + 0.5f;
                    const f32 v = (clip.y / clip.w) * 0.5f + 0.5f;
                    uMin = std::min(uMin, u);
                    uMax = std::max(uMax, u);
                    vMin = std::min(vMin, v);
                    vMax = std::max(vMax, v);
                }
            }
            if (ok && uMax > uMin && vMax > vMin)
            {
                const auto fSide = static_cast<f32>(side);
                // The slice already holds the filter's reach (ReceiverPadTexels).
                constexpr f32 pad = 2.0f;
                const u32 vx0 = static_cast<u32>(std::clamp(std::floor(uMin * fSide) - pad, 0.0f, fSide));
                const u32 vy0 = static_cast<u32>(std::clamp(std::floor(vMin * fSide) - pad, 0.0f, fSide));
                const u32 vx1 = static_cast<u32>(std::clamp(std::ceil(uMax * fSide) + pad, 0.0f, fSide));
                const u32 vy1 = static_cast<u32>(std::clamp(std::ceil(vMax * fSide) + pad, 0.0f, fSide));
                const u32 ix0 = std::max(rx, vx0);
                const u32 iy0 = std::max(ry, vy0);
                const u32 ix1 = std::min(rx + rw, vx1);
                const u32 iy1 = std::min(ry + rh, vy1);
                fielded = ix1 > ix0 && iy1 > iy0;
                if (fielded)
                {
                    rx = ix0;
                    ry = iy0;
                    rw = ix1 - ix0;
                    rh = iy1 - iy0;
                }
            }
        }
        if (!boxed && !fielded)
            return false;
        if (!boxed)
        {
            bx = rx;
            by = ry;
            bw = rw;
            bh = rh;
        }
        else if (fielded)
        {
            const u32 right = std::max(bx + bw, rx + rw);
            const u32 bottom = std::max(by + bh, ry + rh);
            bx = std::min(bx, rx);
            by = std::min(by, ry);
            bw = right - bx;
            bh = bottom - by;
        }
        x = bx;
        y = by;
        width = bw;
        height = bh;
        return true;
    }

    bool ShadowRenderPass::PrepareCachedCascades(const ShadowCasterShaders& shaders, const bool recordingInstancedDraws,
                                                 const u32 instanceCapacity, const bool keepEmptyViews)
    {
        OLO_PROFILE_FUNCTION();
        namespace CSC = CascadeShadowCache;
        const u32 cachedMask = m_ShadowMap->GetCachedCascadeMask();
        const CascadeCacheSettings& settings = m_ShadowMap->GetSettings().CascadeCache;
        const u32 firstCached = std::min(settings.FirstCachedCascade, ShadowMap::MAX_CSM_CASCADES);
        const Ref<Texture2DArray>& cache = m_ShadowMap->EnsureCascadeStaticCache(firstCached);
        const Ref<Texture2DArray>& live = m_ShadowMap->GetCSMTextureArray();
        // No GPU image behind either array (EnsureCascadeStaticCache drops a
        // failed allocation and retries next frame): every cascade clears and
        // draws everything this frame, as uncached.
        if (cachedMask == 0u || !cache || !live || !cache->GetRHIHandle().IsValid() || !live->GetRHIHandle().IsValid())
            return false;

        const u64 frame = m_CsmCacheFrame;
        // A recreated texture holds nothing this cache wrote.
        const bool resourcesChanged = cache->GetRHIHandle() != m_CsmCacheStaticHandle ||
                                      live->GetRHIHandle() != m_CsmCacheLiveHandle || firstCached != m_CsmCacheFirstCascade;
        m_CsmCacheStaticHandle = cache->GetRHIHandle();
        m_CsmCacheLiveHandle = live->GetRHIHandle();
        m_CsmCacheFirstCascade = firstCached;
        // The casters are drawn render-relative (#429): a moved origin moves
        // every depth by a rounding.
        const glm::vec3 origin = Renderer3D::GetRenderOrigin();
        const bool originChanged = !Math::BitwiseEqual(origin, m_CsmCacheOrigin);
        m_CsmCacheOrigin = origin;
        // A hot reload keeps the shader's identity, so nothing above changes:
        // the static layers would keep the old program's depth.
        const bool programsReloaded = StaticLayerProgramsReloaded(shaders);
        const bool ignoreEdits = Levers::FaultCsmStaticCacheNoInvalidation();
        const bool rebuildAll = Levers::CsmStaticCacheRebuildEveryFrame();
        const bool savings = Levers::ShadowSavings() != Levers::Tristate::Off;
        const i32 refresh = CSC::RefreshCascade(cachedMask, frame, settings.RefreshPeriodFrames);
        const bool holdFar = CSC::HoldsFarCascade(frame, settings.FarCascadeUpdatePeriod);

        m_StillReusedMask = 0u;
        m_StillFoliageSignature = 0u;
        m_StillFoliageAvailable = FoliageStillSignature(m_StillFoliageSignature);

        m_CsmAllViews = m_ActiveViews;
        bool anyCached = false;
        for (ActiveShadowView& view : m_CsmAllViews)
        {
            // Static layers hold the FULL cascade sphere (the camera may turn),
            // so static edits are tested against the untightened LightVP frustum.
            const Frustum fullCascadeFrustum(view.LightVP);
            const auto staticEdit = [&]()
            {
                if (m_CsmInvalidateAll)
                    return true;
                return std::ranges::any_of(m_CsmInvalidations, [&](const BoundingBox& box)
                                           { return !ShouldCull(box, fullCascadeFrustum); }) ||
                       std::ranges::any_of(m_CsmTerrainInvalidations, [&](const BoundingBox& box)
                                           { return !ShouldCullCascadeTerrain(box, fullCascadeFrustum); });
            };
            StillCascadeState& stillState = m_StillCascades[view.Index];
            const bool canReuseStill =
                savings &&
                CSC::CanReuseStillCascade({
                    .PreviouslyValid = stillState.Valid,
                    .ConsecutiveFrame = stillState.LastFrame + 1u == frame,
                    .ResourcesUnchanged = !resourcesChanged,
                    .MatrixUnchanged = Math::BitwiseEqual(stillState.Matrix, view.LightVP) &&
                                       Math::BitwiseEqual(stillState.CullVP, view.CullVP),
                    .OriginUnchanged = !originChanged,
                    .ProgramsUnchanged = !programsReloaded,
                    .NoStaticEdits = ignoreEdits || !staticEdit(),
                    .MeshesUnchanged = ignoreEdits || (!m_AnyDeformingMesh && m_AllMeshSignature == stillState.MeshSignature),
                    .NoMovingFamilies = !HasMovingFamiliesInCascade(view),
                    .FoliageUnchanged = ignoreEdits || (m_StillFoliageAvailable && m_StillFoliageSignature == stillState.FoliageSignature),
                    .NotForced = !rebuildAll && !keepEmptyViews && refresh != static_cast<i32>(view.Index),
                });

            if (((cachedMask >> view.Index) & 1u) == 0u)
            {
                if (canReuseStill)
                {
                    m_StillReusedMask |= 1u << view.Index;
                    stillState.LastFrame = frame;
                }
                continue;
            }
            anyCached = true;
            CachedCascade& cascade = m_CachedCascades[view.Index];
            const u64 foliage = FoliageStaticSignature(view.Index);
            const char* reason = nullptr;
            if (!cascade.Valid)
                reason = "first frame";
            else if (cascade.LastFrame + 1u != frame)
                reason = "not drawn cached last frame";
            else if (resourcesChanged)
                reason = "textures recreated";
            else if (!Math::BitwiseEqual(cascade.Matrix, view.LightVP))
                reason = "cascade moved (sun, camera cell or settings)";
            else if (originChanged)
                reason = "render origin moved";
            else if (programsReloaded)
                reason = "depth program reloaded";
            else if (!ignoreEdits && staticEdit())
                reason = "static caster changed";
            else if (!ignoreEdits && foliage != cascade.FoliageSignature)
                reason = "static foliage changed";
            else if (rebuildAll)
                reason = "rebuild every frame (lever)";
            else if (refresh == static_cast<i32>(view.Index))
                reason = "periodic refresh";
            // Never held while the groom split runs (keepEmptyViews): the
            // split copies each drawn cascade's opaque texels and then marks
            // the whole array's opaque copy written, so a held cascade would
            // hand a groom texels nobody copied this frame.
            cascade.Action = CSC::Decide({ .Invalid = reason != nullptr,
                                           .LiveDirty = cascade.Dirty.Width > 0u && cascade.Dirty.Height > 0u,
                                           .HoldThisFrame = view.Index + 1u == ShadowMap::MAX_CSM_CASCADES && holdFar &&
                                                            !keepEmptyViews,
                                           .Still = canReuseStill });
            cascade.LastFrame = frame;
            if (cascade.Action == CSC::Action::Rebuild)
            {
                cascade.Matrix = view.LightVP;
                cascade.FoliageSignature = foliage;
                cascade.Valid = true;
                m_CascadeCacheStats.RebuiltMask |= 1u << view.Index;
                m_CascadeCacheStats.RebuildReason[view.Index] = reason;
            }
            view.Layer = ShadowCacheLayer::DynamicOnly;
            view.Clear = false;
            cascade.Next = {};
            if (reason == nullptr && canReuseStill)
            {
                m_StillReusedMask |= 1u << view.Index;
                stillState.LastFrame = frame;
                cascade.DrawsDynamic = false;
            }
            else
            {
                cascade.DrawsDynamic = cascade.Action != CSC::Action::Hold &&
                                       DynamicTexelRect(view, cascade.Next.X, cascade.Next.Y, cascade.Next.Width, cascade.Next.Height);
            }
            ++m_CascadeCacheStats.CachedCascades;
        }
        m_CascadeCacheStats.StillReusedMask = m_StillReusedMask;
        if (!anyCached)
            return false;

        // THE STATIC LAYERS that must be redrawn: a region of their own, the
        // static casters only, then each is copied whole into the cache.
        // Static layers MUST use the full untightened LightVP frustum because
        // the camera may turn while the static layer is reused.
        m_ActiveViews.Reset();
        for (const ActiveShadowView& view : m_CsmAllViews)
        {
            if (view.Layer == ShadowCacheLayer::DynamicOnly && m_CachedCascades[view.Index].Action == CSC::Action::Rebuild)
            {
                ActiveShadowView rebuild = view;
                rebuild.Layer = ShadowCacheLayer::StaticOnly;
                rebuild.Clear = true;
                rebuild.CullVP = rebuild.LightVP;
                rebuild.CullFrustum = Frustum(rebuild.LightVP);
                m_ActiveViews.Add(rebuild);
            }
        }
        if (!m_ActiveViews.IsEmpty())
        {
            const ShadowBrackets::Scope bracket(ShadowBrackets::kCsmStaticRebuild);
            OLO_PERF_SCOPE_AUTO("ShadowPass::CsmStaticRebuild");
            // A layer the attach could not select (a failed Vulkan view, an
            // incomplete GL framebuffer) was never drawn: copying it would
            // keep unwritten depth until the next invalidation. The items may
            // record on workers, each with its own cascade bit.
            std::atomic<u32> notSelected{ 0u };
            // Selection is necessary, not sufficient: a draw the backend
            // dropped (a failed pipeline) or an item whose command buffer it
            // lost leaves the layer short of a caster too, and is not
            // attributed to an item, so it loses every rebuild of the region.
            const u64 faultsBefore = RenderCommand::GetRecordingFaultCount();
            if (Levers::FaultCsmStaticRebuildTargetLost())
            {
                for (const ActiveShadowView& view : m_ActiveViews)
                    notSelected.fetch_or(1u << view.Index, std::memory_order_relaxed);
            }
            else
            {
                const auto selectStaticLayer = [&](const ActiveShadowView& view)
                {
                    if (m_ShadowFramebuffer->AttachDepthTextureArrayLayer(live->GetRHIHandle(), view.Index))
                        return true;
                    notSelected.fetch_or(1u << view.Index, std::memory_order_relaxed);
                    return false;
                };
                RecordShadowRegion(ShadowPassType::CSM, shaders, recordingInstancedDraws, instanceCapacity,
                                   selectStaticLayer, /*clearPerItem=*/true, ShadowCasterFilter::NoGrooms);
            }
            const bool faulted = RenderCommand::GetRecordingFaultCount() != faultsBefore;
            if (faulted)
            {
                for (const ActiveShadowView& view : m_ActiveViews)
                    notSelected.fetch_or(1u << view.Index, std::memory_order_relaxed);
            }
            // Such a cascade draws every caster into its live layer, cleared,
            // in the main region (as uncached), and is invalid, so the next
            // frame's first-frame rebuild retries the attach.
            const u32 lost = notSelected.load(std::memory_order_relaxed);
            for (ActiveShadowView& view : m_CsmAllViews)
            {
                if (((lost >> view.Index) & 1u) == 0u)
                    continue;
                CachedCascade& cascade = m_CachedCascades[view.Index];
                cascade = CachedCascade{};
                view.Layer = ShadowCacheLayer::All;
                view.Clear = true;
                m_CascadeCacheStats.RebuiltMask &= ~(1u << view.Index);
                m_CascadeCacheStats.RebuildFailedMask |= 1u << view.Index;
                if (((m_CascadeLossWarned >> view.Index) & 1u) == 0u)
                {
                    m_CascadeLossWarned |= 1u << view.Index;
                    OLO_CORE_WARN("ShadowRenderPass: cached cascade {}'s static layer {}; drawn uncached this frame, "
                                  "rebuilt next frame",
                                  view.Index,
                                  faulted ? "lost recorded work (a dropped draw or item)"
                                          : "could not be selected as the target");
                }
            }
        }

        // THE COPIES: a rebuilt layer into the cache; a reused one back over
        // the texels last frame's moving casters drew.
        {
            const ShadowBrackets::Scope bracket(ShadowBrackets::kCsmCacheCopy);
            const u32 side = m_ShadowMap->GetResolution();
            for (const ActiveShadowView& view : m_CsmAllViews)
            {
                if (view.Layer != ShadowCacheLayer::DynamicOnly)
                    continue;
                CachedCascade& cascade = m_CachedCascades[view.Index];
                const auto cacheLayer = static_cast<i32>(view.Index - firstCached);
                const auto liveLayer = static_cast<i32>(view.Index);
                switch (cascade.Action)
                {
                    case CSC::Action::Rebuild:
                        RenderCommand::CopyImageSubDataRegion(live->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2DArray, 0,
                                                              0, 0, liveLayer, cache->GetRHIHandle(),
                                                              RendererAPI::TextureTargetType::Texture2DArray, 0, 0, 0, cacheLayer,
                                                              side, side);
                        m_CascadeCacheStats.TexelsStored += static_cast<u64>(side) * side;
                        ++m_CascadeCacheStats.Rebuilt;
                        break;
                    case CSC::Action::Restore:
                    {
                        const TexelRect& rect = cascade.Dirty;
                        RenderCommand::CopyImageSubDataRegion(cache->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2DArray,
                                                              0, static_cast<i32>(rect.X), static_cast<i32>(rect.Y), cacheLayer,
                                                              live->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2DArray,
                                                              0, static_cast<i32>(rect.X), static_cast<i32>(rect.Y), liveLayer,
                                                              rect.Width, rect.Height);
                        m_CascadeCacheStats.TexelsRestored += static_cast<u64>(rect.Width) * rect.Height;
                        ++m_CascadeCacheStats.Restored;
                        break;
                    }
                    case CSC::Action::Reuse:
                        ++m_CascadeCacheStats.Reused;
                        break;
                    case CSC::Action::Hold:
                        ++m_CascadeCacheStats.Held;
                        break;
                }
            }
        }

        // THE MAIN REGION draws the moving casters over each cached cascade's
        // static copy, and everything into the uncached ones, as before. A
        // held cascade keeps its last frame; a cached one nothing moves in
        // has nothing to draw (unless the groom split copies it).
        m_ActiveViews.Reset();
        for (const ActiveShadowView& view : m_CsmAllViews)
        {
            if (view.Layer != ShadowCacheLayer::DynamicOnly)
            {
                if (((m_StillReusedMask >> view.Index) & 1u) == 0u || keepEmptyViews)
                    m_ActiveViews.Add(view);
                continue;
            }
            const CachedCascade& cascade = m_CachedCascades[view.Index];
            if (cascade.Action == CSC::Action::Hold)
                continue;
            if (cascade.DrawsDynamic || keepEmptyViews)
                m_ActiveViews.Add(view);
        }
        return true;
    }

    void ShadowRenderPass::FinishCachedCascades(const u32 lostMask, const u32 stillLostMask)
    {
        const u64 frame = m_CsmCacheFrame;
        // What the moving casters drew this frame is what the next one
        // restores. A held or still-reused cascade drew nothing and keeps its
        // old rect so unpausing restores under the last active frame's movers.
        for (const ActiveShadowView& view : m_CsmAllViews)
        {
            const bool stillReused = ((m_StillReusedMask >> view.Index) & 1u) != 0u;
            const bool stillLost = ((stillLostMask >> view.Index) & 1u) != 0u ||
                                   ((m_CascadeCacheStats.RebuildFailedMask >> view.Index) & 1u) != 0u ||
                                   !m_StillFoliageAvailable ||
                                   // It holds a guest, an animal or a deforming mesh: should
                                   // they be gone next frame, no signature would say that it
                                   // must be redrawn.
                                   m_AnyDeformingMesh || HasMovingFamiliesInCascade(view);
            if (view.Layer != ShadowCacheLayer::DynamicOnly)
            {
                if (!stillReused)
                {
                    m_StillCascades[view.Index] =
                        stillLost
                            ? StillCascadeState{}
                            : StillCascadeState{ view.LightVP, view.CullVP, frame, m_AllMeshSignature, m_StillFoliageSignature, true };
                }
                continue;
            }
            CachedCascade& cascade = m_CachedCascades[view.Index];
            if (cascade.Action == CascadeShadowCache::Action::Hold)
                continue;
            if (stillReused)
                continue;
            if (((lostMask >> view.Index) & 1u) != 0u)
            {
                // The restore already removed last frame's moving casters and
                // this frame's were not all drawn: neither rect describes the
                // live layer. Invalid, the next frame rebuilds it, hold or not.
                cascade = CachedCascade{};
                m_StillCascades[view.Index] = StillCascadeState{};
                m_CascadeCacheStats.MovingLostMask |= 1u << view.Index;
                if (((m_CascadeLossWarned >> view.Index) & 1u) == 0u)
                {
                    m_CascadeLossWarned |= 1u << view.Index;
                    OLO_CORE_WARN("ShadowRenderPass: cached cascade {}'s moving casters were not all recorded; rebuilt "
                                  "next frame",
                                  view.Index);
                }
                continue;
            }
            cascade.Dirty = cascade.DrawsDynamic ? cascade.Next : TexelRect{};
            m_StillCascades[view.Index] =
                stillLost
                    ? StillCascadeState{}
                    : StillCascadeState{ view.LightVP, view.CullVP, frame, m_AllMeshSignature, m_StillFoliageSignature, true };
            m_CascadeLossWarned &= ~(1u << view.Index);
        }
        m_CsmAllViews.Reset();
    }

    bool ShadowRenderPass::StaticLayerProgramsReloaded(const ShadowCasterShaders& shaders)
    {
        // Empty, not Reset: Reset frees the storage, and this runs every frame.
        m_CsmCacheProgramScratch.Empty();
        const auto add = [this](const auto* program)
        {
            if (program != nullptr)
                m_CsmCacheProgramScratch.Add({ .Program = static_cast<u64>(reinterpret_cast<std::uintptr_t>(program)),
                                               .Revision = program->GetReloadRevision() });
        };
        // Only the families that cast this frame: a reload of a program nothing
        // drew with redraws nothing. One absent now keeps its last revision
        // (StaticProgramRevisions), so a reload while it was away still
        // counts when it casts again.
        if (!m_MeshCasters.IsEmpty())
            add(shaders.Mesh.Raw());
        if (!m_VoxelCasters.IsEmpty())
        {
            add(shaders.Voxel.Raw());
            add(shaders.VoxelQuad.Raw());
        }
        if (!m_TerrainCasters.IsEmpty())
            add(shaders.Terrain.Raw());
        if (AnyVirtualShadowCaster())
        {
            add(VirtualGeometryShadow::CascadeDepthProgram());
            // A compute reload changes what is drawn, not how: the cluster
            // cull picks the virtual cut, the foliage cull the plants.
            add(VirtualGeometryShadow::CascadeCullProgram());
        }
        // The programs RenderCascadeOrFace's foliage block and
        // FoliageRenderer::RenderShadows bind for a cascade, and the cull
        // RecordShadowRegion dispatched for it.
        for (const ShadowFoliageCaster& caster : m_FoliageCasters)
        {
            add(shaders.Foliage ? shaders.Foliage.Raw() : caster.depthShader.Raw());
            if (shaders.FoliageImpostor)
                add(shaders.FoliageImpostor.Raw());
            else if (caster.renderer != nullptr)
                add(caster.renderer->GetImpostorDepthShader().Raw());
            if (caster.renderer != nullptr)
                for (const ComputeShader* cull : caster.renderer->GetShadowCullPrograms())
                    add(cull);
        }
        return m_CsmCachePrograms.Observe(std::span<const CascadeShadowCache::ProgramRevision>(
            m_CsmCacheProgramScratch.GetData(), static_cast<sizet>(m_CsmCacheProgramScratch.Num())));
    }

    void ShadowRenderPass::DropCascadeCache()
    {
        for (CachedCascade& cascade : m_CachedCascades)
            cascade = CachedCascade{};
        m_StillCascades = {};
        m_StillReusedMask = 0u;
        m_StaticMeshTracker.Clear();
        m_CsmCachePrograms.Clear();
        for (ShadowFamilyCache& cache : m_CsmFamilyCaches)
            cache.Clear();
        m_CsmInvalidations.Reset();
        m_CsmTerrainInvalidations.Reset();
        m_CsmInvalidateAll = false;
        m_CascadeLossWarned = 0;
    }
} // namespace OloEngine
