#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Impostor/ImpostorBaker.h"
#include "OloEngine/Renderer/Impostor/ImpostorBudget.h"
#include "OloEngine/Renderer/Impostor/OctahedralImpostor.h"

#include "OloEngine/Memory/AlignmentTemplates.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/CaptureStateGuard.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/VertexArray.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>

namespace OloEngine
{
    namespace
    {
        // std140 layout — must match Impostor_Bake.glsl's ImpostorBakeParams.
        struct ImpostorBakeUBO
        {
            glm::mat4 ViewProjection;
            glm::vec4 CenterRadius; // xyz = centre, w = radius
            glm::vec4 DirCutoff;    // xyz = view dir (obj -> camera), w = alpha cutoff
            glm::vec4 Tint;         // rgb = tint, a = unused
        };
        static_assert(sizeof(ImpostorBakeUBO) == 112, "ImpostorBakeUBO must match GLSL std140 (112 bytes)");

        Ref<Texture2D> s_WhiteFallback;
        std::atomic<u32> s_FailNextMipRegenForTesting{ 0u };

        bool ConsumeMipRegenFailureForTesting()
        {
            u32 remaining = s_FailNextMipRegenForTesting.load(std::memory_order_relaxed);
            while (remaining > 0u)
            {
                if (s_FailNextMipRegenForTesting.compare_exchange_weak(
                        remaining, remaining - 1u, std::memory_order_acq_rel, std::memory_order_relaxed))
                {
                    return true;
                }
            }
            return false;
        }

        Ref<Texture2D> GetWhiteFallback()
        {
            Ref<Texture2D>& s_White = s_WhiteFallback;
            if (!s_White)
            {
                TextureSpecification spec;
                spec.Width = 1;
                spec.Height = 1;
                spec.Format = ImageFormat::RGBA8;
                spec.GenerateMips = false;
                s_White = Texture2D::Create(spec);
                u32 whitePixel = 0xFFFFFFFFu;
                s_White->SetData(&whitePixel, sizeof(whitePixel));
            }
            return s_White;
        }

        // Shared VRAM budget for impostor bakes (issue #718). NOT a spatial
        // atlas -- Albedo/NormalDepth stay dedicated per-bake textures (a
        // shared physical atlas would need every runtime card sample in
        // Foliage_Impostor.glsl to carry a UV scale/offset, which is exactly
        // the kind of layout change docs/agent-rules/foliage-impostor-card-
        // rendering.md flags as a repeat offender for "impostors silently go
        // missing"; deferred rather than risked in this retrofit). This is
        // the accounting ceiling instead: every bake must reserve a
        // power-of-two region here before it is allowed to allocate GPU
        // textures, so N foliage layers can no longer demand N unbounded
        // full-resolution atlases with nothing to stop them.
        constexpr u32 kBudgetAtlasSize = ImpostorBudgetPool::kDefaultAtlasSize;
        constexpr u32 kBudgetMinTile = ImpostorBudgetPool::kDefaultMinTile;

        // Single-threaded by design, same as every other renderer-owned static
        // here (s_WhiteFallback above, the GL context itself): Bake()/Free()/
        // Shutdown() all touch GPU state and are already only ever called from
        // the thread that owns the render context. AtlasAllocator itself has
        // no internal synchronization, so that assumption is load-bearing —
        // it must stay true for every future caller, not just the current
        // ones (FoliageRenderer's ctor/dtor and UpdateImpostorAtlas).
        ImpostorBudgetPool& GetBudgetPool()
        {
            static ImpostorBudgetPool s_Budget(kBudgetAtlasSize, kBudgetMinTile);
            return s_Budget;
        }

        Ref<Texture2D> CreateAtlasTexture(u32 size, u32 mipLevels)
        {
            TextureSpecification spec;
            spec.Width = size;
            spec.Height = size;
            spec.Format = ImageFormat::RGBA8;
            spec.GenerateMips = mipLevels > 1u;
            spec.MipLevels = mipLevels;
            spec.SRGB = false;
            return Texture2D::Create(spec);
        }
    } // namespace

    void ImpostorBaker::Shutdown()
    {
        s_FailNextMipRegenForTesting.store(0u, std::memory_order_relaxed);
        s_WhiteFallback.Reset();

        // Deliberately NOT GetBudgetAllocator().Reset(): unlike s_WhiteFallback
        // (a Ref<Texture2D> — any ImpostorAtlas that still points at the old
        // texture keeps it alive safely via refcounting, no aliasing possible),
        // the budget allocator hands out plain node INDICES. Resetting it would
        // make every node allocatable again while live ImpostorAtlas instances
        // (e.g. a FoliageRenderer this Shutdown() didn't tear down) still carry
        // their old BudgetNode values — a later Bake() could then hand out the
        // same index to a new atlas, and the OLD atlas's eventual Free() would
        // silently release the NEW atlas's claim instead of its own. The
        // documented contract is already "call Free() before letting an
        // ImpostorAtlas go" (issue #718) — asserting it held is louder and
        // safer than quietly reassigning still-live claims.
        OLO_CORE_ASSERT(GetBudgetPool().LiveAllocationCount() == 0 && !GetBudgetPool().HasMipNodes(),
                        "ImpostorBaker::Shutdown: {} impostor VRAM budget claim(s) still live — "
                        "every ImpostorAtlas must be freed via ImpostorBaker::Free before shutdown",
                        GetBudgetPool().LiveAllocationCount());
    }

    void ImpostorBaker::ComputeBudgetTileSizes(u32 framesPerAxis, u32 atlasResolution, TArray<u32>& outTileSizes)
    {
        u32 N = 0;
        u32 tileRes = 0;
        u32 atlasSize = 0;
        u32 mipLevels = 0;
        ImpostorBudgetPool::ComputeNormalizedBakeLayout(framesPerAxis, atlasResolution, N, tileRes, atlasSize, mipLevels);
        ImpostorBudgetPool::FillBudgetTileSizes(atlasSize, mipLevels, kBudgetMinTile, kBudgetAtlasSize, outTileSizes);
    }

    f32 ImpostorBaker::GetBudgetOccupancy()
    {
        return GetBudgetPool().Occupancy();
    }

    namespace ImpostorBakerTestHooks
    {
        void SetFailNextMipGeneration(u32 count)
        {
            s_FailNextMipRegenForTesting.store(count, std::memory_order_relaxed);
        }

        u32 GetPendingFailNextMipGeneration()
        {
            return s_FailNextMipRegenForTesting.load(std::memory_order_relaxed);
        }
    } // namespace ImpostorBakerTestHooks

    void ImpostorBaker::Free(ImpostorAtlas& atlas)
    {
        if (atlas.BudgetNode != AtlasAllocator::kInvalidNode)
        {
            GetBudgetPool().Free(atlas.BudgetNode);
            atlas.BudgetNode = AtlasAllocator::kInvalidNode;
        }
    }

    ImpostorAtlas ImpostorBaker::Bake(
        const Ref<Mesh>& mesh,
        const Ref<Texture2D>& albedoTexture,
        const glm::vec3& tint,
        u32 framesPerAxis,
        u32 atlasResolution,
        bool hemi,
        f32 alphaCutoff)
    {
        OLO_PROFILE_FUNCTION();

        if (!mesh || !mesh->GetVertexArray() || !mesh->GetVertexArray()->GetIndexBuffer())
        {
            OLO_CORE_WARN("ImpostorBaker::Bake: null mesh / vertex array — skipping bake");
            return {};
        }

        // The whole shared index buffer as one part, framed to the whole
        // MeshSource, not just submesh 0: a multi-submesh model's other parts
        // would otherwise be clipped. Measured from the source vertices when
        // there are any: MeshSource::GetBoundingBox() is empty on a warm
        // .omesh load, and a bake framed to it frames nothing.
        BoundingBox bounds = mesh->GetBoundingBox();
        if (const Ref<MeshSource>& source = mesh->GetMeshSource(); source && !source->GetVertices().IsEmpty())
        {
            bounds = BoundingBox{ glm::vec3(std::numeric_limits<f32>::max()),
                                  glm::vec3(std::numeric_limits<f32>::lowest()) };
            for (const Vertex& vertex : source->GetVertices())
            {
                bounds.Min = glm::min(bounds.Min, vertex.Position);
                bounds.Max = glm::max(bounds.Max, vertex.Position);
            }
        }
        const ImpostorBakePart whole{ 0, mesh->GetVertexArray()->GetIndexBuffer()->GetCount(), albedoTexture };
        return Bake(mesh->GetVertexArray(), bounds, std::span<const ImpostorBakePart>(&whole, 1), tint,
                    framesPerAxis, atlasResolution, hemi, alphaCutoff);
    }

    ImpostorAtlas ImpostorBaker::Bake(
        const Ref<VertexArray>& vertexArray,
        const BoundingBox& bounds,
        std::span<const ImpostorBakePart> parts,
        const glm::vec3& tint,
        u32 framesPerAxis,
        u32 atlasResolution,
        bool hemi,
        f32 alphaCutoff)
    {
        OLO_PROFILE_FUNCTION();

        ImpostorAtlas atlas;

        if (!vertexArray || parts.empty())
        {
            OLO_CORE_WARN("ImpostorBaker::Bake: no vertex array or no parts — skipping bake");
            return atlas;
        }
        // Inverted, non-finite, or a single point — the default box that
        // MeshSource::GetBoundingBox() returns on a warm .omesh load. Any of
        // them frames the bake around nothing, so refuse loudly instead.
        const glm::vec3 extent = bounds.Max - bounds.Min;
        if (!(extent.x >= 0.0f) || !(extent.y >= 0.0f) || !(extent.z >= 0.0f) ||
            !(glm::length(extent) > 0.0f) || !std::isfinite(glm::length(extent)))
        {
            OLO_CORE_WARN("ImpostorBaker::Bake: empty bounds — skipping bake rather than framing nothing");
            return atlas;
        }

        u32 N = 0;
        u32 tileRes = 0;
        u32 atlasSize = 0;
        u32 mipLevels = 0;
        ImpostorBudgetPool::ComputeNormalizedBakeLayout(framesPerAxis, atlasResolution, N, tileRes, atlasSize, mipLevels);

        auto bakeShader = Renderer3D::GetShaderLibrary().Get("Impostor_Bake");
        if (!bakeShader)
        {
            OLO_CORE_ERROR("ImpostorBaker::Bake: Impostor_Bake shader not available");
            return atlas;
        }

        // Reserve this bake's FULL mip-chain footprint against the shared VRAM
        // budget (issue #718) before creating any GPU resources — as late as
        // possible, rolling back cleanly if any mip reservation fails. Each mip
        // level reserves a power-of-two square region >= its actual texel count
        // so the combined Albedo+NormalDepth RGBA8 mip chains can never exceed
        // the 8192x8192 pair (512 MiB) budget ceiling.
        auto& budget = GetBudgetPool();
        const u32 primaryBudgetNode = budget.Reserve(atlasSize, mipLevels);
        if (primaryBudgetNode == AtlasAllocator::kInvalidNode)
        {
            OLO_CORE_WARN("ImpostorBaker::Bake: shared impostor VRAM budget exhausted "
                          "(wanted {}x{} with {} mips, {:.0f}% already committed) — skipping this bake",
                          atlasSize, atlasSize, mipLevels, budget.Occupancy() * 100.0f);
            return atlas;
        }
        atlas.BudgetNode = primaryBudgetNode;
        struct BudgetRollbackGuard
        {
            ImpostorAtlas& Atlas;
            bool Committed = false;
            ~BudgetRollbackGuard()
            {
                if (!Committed)
                    ImpostorBaker::Free(Atlas);
            }
        } budgetGuard{ atlas };

        const glm::vec3 center = (bounds.Min + bounds.Max) * 0.5f;
        const f32 radius = std::max(glm::length(bounds.Max - center), 1e-3f);

        // Offscreen MRT: RT0 = albedo+coverage, RT1 = normal+depth, + depth buffer.
        FramebufferSpecification fbSpec;
        fbSpec.Width = atlasSize;
        fbSpec.Height = atlasSize;
        fbSpec.Attachments = BakeAttachments();
        auto framebuffer = Framebuffer::Create(fbSpec);

        auto bakeUBO = UniformBuffer::Create(sizeof(ImpostorBakeUBO), ShaderBindingLayout::UBO_IMPOSTOR_BAKE);

        // Preserve stencil state (mirrors IBLPrecompute / SkyCubemapBake).
        const bool wasStencil = RenderCommand::IsStencilTestEnabled();
        if (wasStencil)
            RenderCommand::DisableStencilTest();
        // Restores FBO, cull state, the pre-bake VIEWPORT and the dispatch
        // state cache on every exit. The viewport is the one that bit: this
        // bake left it at the last 1/N tile rect, and on Vulkan nothing
        // between here and ScenePass sets it again (see the guard's header).
        // The bake uses its own UBO binding, so the camera UBO is left alone.
        CaptureStateGuard stateGuard{ framebuffer, /*restoreCameraUBO=*/false };
        // The nearest surface wins each texel, whatever the last pass left set.
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetDepthMask(true);
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        // The second target's alpha is a depth. Blended by it, a normal mixes with
        // what lies behind it and the card is lit from the wrong side.
        RenderCommand::SetBlendState(false);
        // Culling OFF like every face bake — winding caveat in
        // RHIProjectionSeam.h, two-sided leaves in Impostor_Bake.glsl.
        RenderCommand::DisableCulling();

        framebuffer->Bind();

        // Bind the bake program BEFORE clearing so the clear revalidates against
        // the atlas FBO with the matching program bound (gl-clear-program-
        // revalidation.md) — no GLClearProgramGuard needed for this shape.
        bakeShader->Bind();

        RenderCommand::SetViewport(0, 0, atlasSize, atlasSize);
        RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 0.0f });
        RenderCommand::ClearColorAndDepth();

        const RHI::ResourceHandle vao = vertexArray->GetRHIHandle();

        for (u32 fy = 0; fy < N; ++fy)
        {
            for (u32 fx = 0; fx < N; ++fx)
            {
                const glm::ivec2 frame(static_cast<i32>(fx), static_cast<i32>(fy));
                const glm::vec3 dir = Impostor::FrameToDirection(frame, N, hemi); // object -> camera

                const glm::vec3 eye = center + dir * (radius * 2.5f);
                const glm::vec3 up = (std::abs(dir.y) > 0.999f) ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
                const glm::mat4 view = glm::lookAt(eye, center, up);
                const glm::mat4 proj = glm::ortho(-radius, radius, -radius, radius, radius * 0.5f, radius * 5.0f);

                ImpostorBakeUBO ubo{};
                // Capture flavour of the A8 seam (#691): z remap, no y flip —
                // the atlas is direction-addressed; see RHIProjectionSeam.h.
                // Without it Vulkan clipped the whole mesh at negative clip z
                // and the canopy did not exist there (#1264).
                ubo.ViewProjection = RHI::AdjustCaptureProjectionForBackend(proj * view);
                ubo.CenterRadius = glm::vec4(center, radius);
                ubo.DirCutoff = glm::vec4(dir, alphaCutoff);
                ubo.Tint = glm::vec4(tint, 0.0f);
                bakeUBO->SetData(&ubo, sizeof(ImpostorBakeUBO));
                bakeUBO->Bind();

                RenderCommand::SetViewport(fx * tileRes, fy * tileRes, tileRes, tileRes);

                // Each part with its own albedo, through the seam: the bake
                // shader is already bound above, so the fork on
                // IsBoundProgramBindless is answerable (issue #691).
                for (const ImpostorBakePart& part : parts)
                {
                    if (part.IndexCount == 0)
                        continue;
                    const Ref<Texture2D> albedo = part.Albedo ? part.Albedo : GetWhiteFallback();
                    HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_DIFFUSE, albedo->GetRHIHandle(),
                                                     RHI::HeapSlotLifetime::Persistent);
                    HeapBinding::FlushOffsets();
                    RenderCommand::DrawIndexedRaw(vao, part.IndexCount, part.BaseIndex);
                }
            }
        }

        framebuffer->Unbind();

        if (wasStencil)
            RenderCommand::EnableStencilTest();

        // Copy the two color attachments into persistent atlas textures and
        // build tile-safe mip levels (premultiplied in Impostor_Bake.glsl so
        // silhouette edges stay free of dark halos and corrupted normals).
        atlas.Albedo = CreateAtlasTexture(atlasSize, mipLevels);
        atlas.NormalDepth = CreateAtlasTexture(atlasSize, mipLevels);
        if (!atlas.Albedo || !atlas.NormalDepth ||
            !atlas.Albedo->GetRHIHandle().IsValid() || !atlas.NormalDepth->GetRHIHandle().IsValid())
        {
            OLO_CORE_ERROR("ImpostorBaker::Bake: failed to allocate {}x{} atlas textures ({} mips)",
                           atlasSize, atlasSize, mipLevels);
            return {};
        }

        RenderCommand::CopyImageSubDataFull(
            framebuffer->GetColorAttachmentHandle(0), RendererAPI::TextureTargetType::Texture2D, 0, 0,
            atlas.Albedo->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2D, 0, 0,
            atlasSize, atlasSize);
        RenderCommand::CopyImageSubDataFull(
            framebuffer->GetColorAttachmentHandle(1), RendererAPI::TextureTargetType::Texture2D, 0, 0,
            atlas.NormalDepth->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2D, 0, 0,
            atlasSize, atlasSize);

        RenderCommand::SetTextureWrap(atlas.Albedo->GetRHIHandle(), RHI::AddressMode::ClampToEdge);
        RenderCommand::SetTextureWrap(atlas.NormalDepth->GetRHIHandle(), RHI::AddressMode::ClampToEdge);
        if (mipLevels > 1u)
        {
            const bool albedoMipsOk = !ConsumeMipRegenFailureForTesting() && atlas.Albedo->RegenerateMips();
            const bool normalDepthMipsOk =
                albedoMipsOk && !ConsumeMipRegenFailureForTesting() && atlas.NormalDepth->RegenerateMips();
            if (!normalDepthMipsOk)
            {
                OLO_CORE_ERROR("ImpostorBaker::Bake: mip chain generation failed for {}x{} atlas ({} mips) — "
                               "rejecting partial atlas",
                               atlasSize, atlasSize, mipLevels);
                return {};
            }
        }

        atlas.FramesPerAxis = N;
        atlas.Hemi = hemi;
        atlas.Radius = radius;
        atlas.Center = center;
        budgetGuard.Committed = true;

        OLO_CORE_INFO("ImpostorBaker: baked {}x{} octahedral atlas ({} tiles @ {}px, radius {:.2f})",
                      N, N, N * N, tileRes, radius);
        return atlas;
    }
} // namespace OloEngine
