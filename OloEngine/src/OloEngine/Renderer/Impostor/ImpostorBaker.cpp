#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Impostor/ImpostorBaker.h"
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
#include <bit>
#include <cmath>
#include <unordered_map>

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
        constexpr u32 kBudgetAtlasSize = 8192;
        constexpr u32 kBudgetMinTile = 32;

        // Single-threaded by design, same as every other renderer-owned static
        // here (s_WhiteFallback above, the GL context itself): Bake()/Free()/
        // Shutdown() all touch GPU state and are already only ever called from
        // the thread that owns the render context. AtlasAllocator itself has
        // no internal synchronization, so that assumption is load-bearing —
        // it must stay true for every future caller, not just the current
        // ones (FoliageRenderer's ctor/dtor and UpdateImpostorAtlas).
        AtlasAllocator& GetBudgetAllocator()
        {
            static AtlasAllocator s_Budget(kBudgetAtlasSize, kBudgetMinTile);
            return s_Budget;
        }

        // Auxiliary mip-level nodes (m >= 1) reserved alongside each bake's
        // primary base-level BudgetNode so the allocator tracks the full mip
        // chain VRAM footprint rather than mip 0 alone.
        std::unordered_map<u32, TArray<u32>>& GetMipBudgetNodes()
        {
            static std::unordered_map<u32, TArray<u32>> s_MipNodes;
            return s_MipNodes;
        }

        u32 ComputeTileSafeMipLevels(u32 framesPerAxis, u32 tileRes)
        {
            // Every 2x2 downsample stays strictly inside its own tile as long
            // as both the tile grid and tile size are powers of two and we stop
            // before tiles merge (8x8 minimum per tile leaves room for bilinear
            // half-texel clamping without neighbouring views bleeding across).
            if (!std::has_single_bit(framesPerAxis) || !std::has_single_bit(tileRes) || tileRes < 32u)
                return 1u;
            return static_cast<u32>(std::countr_zero(tileRes)) - 2u;
        }

        void ComputeNormalizedBakeLayout(u32 framesPerAxis, u32 atlasResolution,
                                         u32& outFramesPerAxis, u32& outTileRes,
                                         u32& outAtlasSize, u32& outMipLevels)
        {
            outFramesPerAxis = std::clamp(framesPerAxis, 2u, 32u);
            const u32 requestedRes = std::clamp(atlasResolution, outFramesPerAxis * 16u, 4096u);
            outTileRes = std::max(requestedRes / outFramesPerAxis, 16u);
            outAtlasSize = outTileRes * outFramesPerAxis; // exact multiple of N so tiles divide evenly
            outMipLevels = ComputeTileSafeMipLevels(outFramesPerAxis, outTileRes);
        }

        void FillBudgetTileSizes(u32 atlasSize, u32 mipLevels, TArray<u32>& outSizes)
        {
            outSizes.Reset();
            outSizes.Reserve(static_cast<i32>(mipLevels));
            for (u32 mip = 0; mip < mipLevels; ++mip)
            {
                const u32 dim = std::max(1u, atlasSize >> mip);
                const u32 tileSize = std::min(RoundUpToPowerOfTwo(std::max(dim, kBudgetMinTile)), kBudgetAtlasSize);
                outSizes.Add(tileSize);
            }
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
        OLO_CORE_ASSERT(GetBudgetAllocator().LiveAllocationCount() == 0 && GetMipBudgetNodes().empty(),
                        "ImpostorBaker::Shutdown: {} impostor VRAM budget claim(s) still live — "
                        "every ImpostorAtlas must be freed via ImpostorBaker::Free before shutdown",
                        GetBudgetAllocator().LiveAllocationCount());
    }

    void ImpostorBaker::ComputeBudgetTileSizes(u32 framesPerAxis, u32 atlasResolution, TArray<u32>& outTileSizes)
    {
        u32 N = 0;
        u32 tileRes = 0;
        u32 atlasSize = 0;
        u32 mipLevels = 0;
        ComputeNormalizedBakeLayout(framesPerAxis, atlasResolution, N, tileRes, atlasSize, mipLevels);
        FillBudgetTileSizes(atlasSize, mipLevels, outTileSizes);
    }

    f32 ImpostorBaker::GetBudgetOccupancy()
    {
        return GetBudgetAllocator().Occupancy();
    }

    void ImpostorBaker::Free(ImpostorAtlas& atlas)
    {
        if (atlas.BudgetNode != AtlasAllocator::kInvalidNode)
        {
            auto& budget = GetBudgetAllocator();
            auto& mipMap = GetMipBudgetNodes();
            if (const auto it = mipMap.find(atlas.BudgetNode); it != mipMap.end())
            {
                for (const u32 mipNode : it->second)
                    budget.Free(mipNode);
                mipMap.erase(it);
            }
            budget.Free(atlas.BudgetNode);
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
        ComputeNormalizedBakeLayout(framesPerAxis, atlasResolution, N, tileRes, atlasSize, mipLevels);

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
        TArray<u32> budgetSizes;
        FillBudgetTileSizes(atlasSize, mipLevels, budgetSizes);
        auto& budget = GetBudgetAllocator();
        TArray<u32> allocatedNodes;
        allocatedNodes.Reserve(budgetSizes.Num());
        for (const u32 tileSize : budgetSizes)
        {
            const u32 node = budget.Allocate(tileSize);
            if (node == AtlasAllocator::kInvalidNode)
            {
                for (const u32 prior : allocatedNodes)
                    budget.Free(prior);
                OLO_CORE_WARN("ImpostorBaker::Bake: shared impostor VRAM budget exhausted "
                              "(wanted {}x{} with {} mips, {:.0f}% already committed) — skipping this bake",
                              atlasSize, atlasSize, mipLevels, budget.Occupancy() * 100.0f);
                return atlas;
            }
            allocatedNodes.Add(node);
        }
        const u32 primaryBudgetNode = allocatedNodes[0];
        if (allocatedNodes.Num() > 1)
        {
            TArray<u32> extraNodes;
            extraNodes.Reserve(allocatedNodes.Num() - 1);
            for (i32 i = 1; i < allocatedNodes.Num(); ++i)
                extraNodes.Add(allocatedNodes[i]);
            GetMipBudgetNodes().emplace(primaryBudgetNode, std::move(extraNodes));
        }
        atlas.BudgetNode = primaryBudgetNode;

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
        // Depth test + write on so per-tile silhouettes resolve correctly.
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetDepthMask(true);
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
            atlas.Albedo->RegenerateMips();
            atlas.NormalDepth->RegenerateMips();
        }

        atlas.FramesPerAxis = N;
        atlas.Hemi = hemi;
        atlas.Radius = radius;
        atlas.Center = center;

        OLO_CORE_INFO("ImpostorBaker: baked {}x{} octahedral atlas ({} tiles @ {}px, radius {:.2f})",
                      N, N, N * N, tileRes, radius);
        return atlas;
    }
} // namespace OloEngine
