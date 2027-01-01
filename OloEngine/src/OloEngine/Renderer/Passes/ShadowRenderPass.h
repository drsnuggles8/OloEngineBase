#pragma once

#include "OloEngine/Renderer/Shadow/CascadeShadowCache.h"
#include "OloEngine/Renderer/Shadow/ShadowProgramRevisions.h"
#include "OloEngine/Renderer/Shadow/ShadowCasterFootprint.h"
#include "OloEngine/Renderer/Shadow/FoliageShadowInvalidation.h"

#include "OloEngine/Containers/Array.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/Commands/RenderCommand.h"
#include "OloEngine/Renderer/Crowd/CrowdShadowCaster.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneDrawLink.h"
#include "OloEngine/Renderer/Instancing/InstanceBuffer.h"
#include "OloEngine/Renderer/RenderGraphNode.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/Shadow/ShadowFamilyCache.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualGeometryShadow.h"

#include <functional>
#include <array>
#include <glm/glm.hpp>
#include <span>
#include <unordered_map>
#include <vector>

namespace OloEngine
{
    namespace Tests
    {
        class CachedShadowCascadeEvidenceTest;
    }

    class FoliageRenderer;
    class GroomRenderPass; // #1323, held by pointer only -- see SetGroomPass
    class StorageBuffer;
    class Shader;

    // Which caster families a shadow region draws (#1533). A region with a
    // groom caster renders in two halves -- its opaque casters, then its grooms
    // -- with the map copied between them into ShadowMap's opaque copy, so a
    // groom can be shadowed by the body it grows on without its own strands
    // counting twice. Everywhere else a region draws everything.
    enum class ShadowCasterFilter : u8
    {
        All,
        NoGrooms,
        GroomsOnly,
    };

    // Which half of a cached cascade a view draws (#2091). A cached cascade's
    // static casters are drawn into its static layer only when it is
    // invalidated (StaticOnly); every frame its moving casters are drawn over a
    // copy of that layer (DynamicOnly). Every other view draws both (All).
    enum class ShadowCacheLayer : u8
    {
        All,
        StaticOnly,
        DynamicOnly,
    };

    // Indicates which shadow target is being rendered in the current invocation
    enum class ShadowPassType : u8
    {
        CSM,  // Directional light cascaded shadow map
        Atlas // Local-light shadow atlas entry (spot tile or point cube-face tile, issue #435)
    };

    // POD shadow caster descriptors — collected during entity traversal, replayed per cascade/face.
    // This replaces the callback pattern: Scene.cpp adds casters during its entity loop,
    // and ShadowRenderPass::Execute() iterates them per light cascade/face with the
    // appropriate depth shader. No duplicate entity traversal, no per-frame lambda allocation.

    struct ShadowMeshCaster
    {
        RHI::ResourceHandle vaoID{};
        u32 indexCount = 0;
        u32 baseIndex = 0; // Offset (in u32 entries) into the IBO — non-zero for submeshes sharing a combined IBO
        glm::mat4 transform = glm::mat4(1.0f);
        RHI::ResourceHandle shadowVaoID{};  // Position-merged shadow IB; invalid = use vaoID
        BoundingBox WorldBounds = NoBounds; // World-space AABB; NoBounds = always include
        // Material is MaterialFlag::TwoSided — rendered into the shadow map with culling DISABLED
        // instead of the default front-face cull, so single-sided planar geometry (a quad, a
        // banner, a foliage sheet) still casts a shadow when lit from the front (issue #650).
        bool twoSided = false;
        // Bitmask of directional CSM cascades this caster participates in (bit i = cascade i).
        // Default 0xFF = all cascades. Checked before frustum culling on CPU so far cascades
        // can skip dense crowd casters (#2086). Ignored by local-light atlas passes.
        u8 cascadeMask = 0xFFu;
        // Its vertex buffer is rewritten in place (a morph target set, #2091):
        // the same VAO, range and transform draw a new silhouette, so the
        // cached cascades keep it in the moving layer, never the static one.
        bool deforming = false;
        // Index only until extraction commits. Keep transform in world space
        // for cache invalidation and casters without an extractable record.
        u32 drawLink = GPUSceneDrawLinkNone;
        // A coarser level that stands in for the closest one in the cascades of
        // its mask (#2196). The local-light atlas ignores masks and draws the
        // closest level's own caster, so it must skip this one.
        bool cascadesOnly = false;
    };

    struct ShadowSkinnedCaster
    {
        RHI::ResourceHandle vaoID{};
        u32 indexCount = 0;
        u32 baseIndex = 0; // Same role as in ShadowMeshCaster
        glm::mat4 transform = glm::mat4(1.0f);
        u32 boneBufferOffset = 0;
        u32 boneCount = 0;
        BoundingBox WorldBounds = NoBounds; // World-space AABB; NoBounds = always include
        u8 cascadeMask = 0xFFu;
        u32 drawLink = GPUSceneDrawLinkNone;
    };

    struct ShadowTerrainCaster
    {
        RHI::ResourceHandle vaoID{};
        u32 indexCount = 0;
        u32 patchVertexCount = 3;
        glm::mat4 transform = glm::mat4(1.0f);
        RHI::ResourceHandle heightmapTextureID{};
        ShaderBindingLayout::TerrainUBO terrainUBO{};
        BoundingBox WorldBounds = NoBounds;
        u64 Revision = 0;
        u64 Key = 0;
        // Set only where rock ledges shape the surface.
        RHI::ResourceHandle splatmapTextureID{};
        RHI::ResourceHandle splatmap1TextureID{};
    };

    struct ShadowVoxelCaster
    {
        RHI::ResourceHandle vaoID{};
        u32 indexCount = 0;
        // Non-zero selects the packed-quad depth shader and an instanced draw
        // (issue #727). Zero is the marching-cubes triangle soup. The shadow
        // silhouette MUST be rebuilt by the same code as the lit one, which is
        // why the two paths carry different depth shaders rather than sharing.
        u32 instanceCount = 0;
        glm::mat4 transform = glm::mat4(1.0f);
        BoundingBox WorldBounds = NoBounds;
        u64 Revision = 0;
        u64 Key = 0;
    };

    struct GroomCasterRun;

    // A groom, rasterised from the light as widened ribbons (issue #1323).
    //
    // THE SIXTH CASTER FAMILY, and the one that needed a different shape from
    // the other five. They submit during Scene's entity traversal because their
    // geometry already exists by then; a groom's does not — it is built from
    // cooked curves into a vertex buffer by GroomRenderPass's own cache, and
    // that pass runs AFTER this one. So these are gathered by ShadowRenderPass
    // itself, at the top of Execute, through GroomRenderPass::AcquireShadowCaster:
    // the geometry stays owned by the groom pass and is built at most once per
    // frame, whichever consumer reaches it first.
    //
    // GATHERED ON THE RENDER THREAD, BEFORE ANY FORK, and that is a hard
    // requirement rather than a convenience: acquiring CREATES vertex and index
    // buffers on a miss and uploads the frame's deformation, and amendment (92)
    // rule 7 refuses resource creation inside a parallel-recording item. The
    // cascade items then only read this list. The issue calls this trap out by
    // name — it is silent on OpenGL and a fault on Vulkan.
    //
    // A BOUND COAT IS DEFORMED IN THE VERTEX STAGE (#1427), so its stream is a
    // rest stream in each root's bind frame and means nothing drawn as final
    // geometry. The deformation lanes below are the ones the strand pass draws
    // with, and the depth shaders include the same GroomStrandDeform.glsl, so
    // the shadow is cast by the coat the camera sees rather than by its bind
    // pose. Mode 0 is a final stream (an unbound groom) and reads neither.
    //
    // TRIVIALLY COPYABLE ON PURPOSE (a raw buffer pointer, not a Ref): the list
    // is a TArray64 that relocates by memcpy. The buffer outlives the frame's
    // list because the groom pass owns it and evicts only at the top of a frame.
    struct ShadowGroomCaster
    {
        RHI::ResourceHandle vaoID{};
        u32 indexCount = 0;
        // The caster order's runs (#1533; GroomRenderPass::ShadowCasterGeometry),
        // owned by the groom pass: each view casts a prefix of each run, decided
        // per run (DecideGroomCasterRun). None = the stream has no caster order
        // and is cast whole. A pointer and a count rather than a span, so this
        // header needs no Groom header for an incomplete type.
        const GroomCasterRun* runs = nullptr;
        u32 runCount = 0;
        glm::mat4 transform = glm::mat4(1.0f);
        BoundingBox WorldBounds = NoBounds; // World-space AABB of the POSED coat; NoBounds = always include
        // The width the coat is DRAWN at — the per-groom authoring scale (the
        // per-role coverage compensation is baked into the stream's radii since
        // #1428) — and the transform's mean axis length, so the caster is
        // exactly as thick as the ribbons the strand pass draws.
        f32 widthScale = 1.0f;
        f32 objectScale = 1.0f;
        // The width floor in TEXELS of whatever target this is rasterised into.
        f32 minWidthTexels = 1.0f;
        // GPU strand deformation (#1427): the per-frame root/guide buffer and
        // the two lane vectors GroomStrandParams carries. Null / mode 0 = a
        // final stream.
        StorageBuffer* deformBuffer = nullptr;
        glm::ivec4 deformModes{ 0 };
        glm::ivec4 deformBases{ 0 };
        // The caster's identity across frames (entity and groom), and whether its
        // silhouette changes every frame without its transform moving — a bound
        // coat follows its body's pose. Both feed the Virtual Shadow Map's page
        // invalidation (SubmitGroomDynamicInvalidations).
        u64 key = 0;
        bool deforming = false;
        // The LOD cross-fade mask (#1612, MakeGroomCrossFadeLane): a fading
        // coat's two tiers cast through the masks they are drawn with. A fading
        // caster changes every frame (the threshold and the hash both move), so
        // its cached VSM pages are invalidated every frame of the window.
        glm::vec4 crossFade{ 1.0f, 0.0f, 0.0f, 0.0f };
        bool crossFading = false;
    };

    // A crowd batch's guests for one camera view (#2085): the crowd's own GPU
    // data, culled per shadow view on the GPU (CrowdShadowCaster) rather than
    // one CPU mesh caster per guest and body part. `WorldBounds` is the union
    // of the members' posed envelopes; `key` names the batch across frames for
    // the Virtual Shadow Map's page invalidation. `cascadeMask` is the crowd's
    // ShadowCascadeMask (#2086): the CSM cascades it draws into (bit i =
    // cascade i); the atlas and the Virtual Shadow Map ignore it.
    struct ShadowCrowdCaster
    {
        Ref<CrowdShadowCaster> caster;
        BoundingBox WorldBounds = NoBounds;
        u64 key = 0;
        u8 cascadeMask = 0xFFu;
    };

    struct ShadowFoliageCaster
    {
        FoliageRenderer* renderer = nullptr;
        Ref<Shader> depthShader;
        f32 time = 0.0f;
    };

    // The texels of one light view that receivers inside `bounds` can sample,
    // as a rect inside its tile (tileX/tileY/tileSize: the whole layer for a
    // cascade, the entry's tile for the atlas), padded for the filter kernels
    // and clamped to the tile. `lightVP` is the GL-convention matrix the CPU
    // keeps; the box is projected through the matrix the SAMPLING uses,
    // RHI::AdjustProjectionForShaderReconstruction(lightVP), because Vulkan
    // stores every shadow map top-down (#691) and so reads a world point at the
    // mirrored row. A rect from the raw matrix is the mirror image of the
    // receivers' texels there, and receivers outside it read whatever an
    // earlier frame copied (#1533). NoBounds, a corner behind a perspective
    // light or a non-finite projection give the whole tile; false when the box
    // misses the tile.
    [[nodiscard]] bool ShadowReceiverTexelRect(const BoundingBox& bounds, const glm::mat4& lightVP, u32 tileX, u32 tileY,
                                               u32 tileSize, u32& x, u32& y, u32& width, u32& height);

    // @brief Render pass for shadow map generation.
    //
    // Executes before SceneRenderPass — which is also why a groom caster's
    // geometry is acquired from GroomRenderPass ahead of that pass's own
    // Execute (issue #1323; see GroomRenderPass::AcquireShadowCaster). For each
    // shadow-casting light,
    // renders scene geometry from the light's perspective into the
    // appropriate shadow map texture layer.
    //
    // Data-driven design: Scene.cpp adds shadow casters during its entity
    // traversal loop. Execute() iterates the caster lists per cascade/face,
    // binding the appropriate depth shader for each geometry type.
    // No callbacks, no duplicate entity traversal.
    //
    // Parallel recording (issue #806, ADR 0011 amendment (92)). The CSM
    // cascades and the atlas entries are independent depth targets, so each
    // is one item of a RenderCommand::RecordParallel region: on a backend that
    // forks, item i records on a worker into its own command buffer and the
    // items execute in ascending order at the fork point; everywhere else the
    // items run inline, in order, on the calling thread — the command stream
    // is the same either way. Two consequences shape this class:
    //
    //   * ONE WRITER PER RESOURCE OBJECT PER REGION (rule 6). A UBO or an
    //     instance buffer versions its bytes per object, so two items writing
    //     one object would interleave. The pass therefore owns a camera UBO, an
    //     animation UBO and an instance buffer PER ITEM (ItemResources), created
    //     on the render thread before the fork — never inside an item (rule 7).
    //   * GROOMS (issue #1323) ARE ITEM-SAFE, and they are the sixth family.
    //     The only object one writes is ItemResources::Groom, so they record in
    //     the parallel half. Their GEOMETRY, however, is built by
    //     CollectGroomCasters on the render thread before any region opens —
    //     acquiring from the groom pass can CREATE buffers, and rule 7
    //     refuses that on an item context.
    //   * NOT EVERY CASTER IS ITEM-SAFE. Terrain (HeapBinding's one process-wide
    //     offset table, the shared terrain UBO), foliage (the FoliageRenderer's
    //     own shared buffers) and virtual geometry (compute dispatches, file
    //     statics) write objects the pass does not own per item. They record
    //     AFTER the join, sequentially, per cascade / entry — the
    //     ShadowCasterHalf::SequentialTail of RenderCascadeOrFace. Depth-only
    //     rendering is order-independent, so drawing them after the item-safe
    //     casters paints the same map.
    //
    // RendererProfiler is a plain singleton, so an item never touches it: each
    // item tallies its auto-batched draws (ItemProfilerTally) and the pass
    // replays them into the profiler after the join, in item order.
    class ShadowRenderPass : public RenderGraphNode
    {
      public:
        ShadowRenderPass();
        ~ShadowRenderPass() override;

        void Setup(RGBuilder& builder, FrameBlackboard& blackboard) override;

        // Setup() declares nothing while shadows are off.
        void AppendDeclarationInputs(RGDeclarationKey& key) const override;
        void Init(const FramebufferSpecification& spec) override;
        void Execute(RGCommandContext& context) override;
        [[nodiscard]] Ref<Framebuffer> GetTarget() const override;
        void SetupFramebuffer(u32 width, u32 height) override;
        void ResizeFramebuffer(u32 width, u32 height) override;
        void OnReset() override;

        void SetShadowMap(ShadowMap* shadowMap)
        {
            m_ShadowMap = shadowMap;
        }

        /// The groom pass whose strand geometry the groom caster family draws
        /// (#1323). NOT owned: the render pipeline owns both passes. Null
        /// means no groom casts, which is exactly the pre-#1323 behaviour.
        void SetGroomPass(GroomRenderPass* pass) noexcept
        {
            m_GroomPass = pass;
        }

        // Shadow caster submission — called during Scene entity traversal.
        // Pass worldBounds (world-space AABB) when available; it enables per-cascade
        // frustum culling in Execute() so empty cascades skip all GPU work.
        // Leave as NoBounds when no tight bounds are available (foliage, terrain, etc.).
        void AddMeshCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 baseIndex, const glm::mat4& transform,
                           RHI::ResourceHandle shadowVaoID = {}, const BoundingBox& worldBounds = NoBounds,
                           bool twoSided = false, u8 cascadeMask = 0xFFu, bool deforming = false, u32 drawLink = GPUSceneDrawLinkNone,
                           bool cascadesOnly = false);
        void AddSkinnedCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 baseIndex, const glm::mat4& transform,
                              u32 boneBufferOffset, u32 boneCount, const BoundingBox& worldBounds = NoBounds,
                              u8 cascadeMask = 0xFFu, u32 drawLink = GPUSceneDrawLinkNone);
        void AddTerrainCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 patchVertexCount,
                              const glm::mat4& transform, RHI::ResourceHandle heightmapTextureID,
                              const ShaderBindingLayout::TerrainUBO& terrainUBO,
                              const ShadowCasterFootprint& footprint = {},
                              RHI::ResourceHandle splatmapTextureID = {}, RHI::ResourceHandle splatmap1TextureID = {});
        // What the cached cascades did in the last executed frame (#2091).
        [[nodiscard]] const CascadeShadowCache::Stats& GetCascadeCacheStats() const
        {
            return m_CascadeCacheStats;
        }

        // How many terrain casters the last executed frame was handed: one
        // per chunk, or one for a whole tile cast from its tile mesh (issue
        // #1721). The lists are cleared by Execute, so this is the only place
        // a frame's count survives it.
        [[nodiscard]] u32 GetTerrainCasterCountLastFrame() const
        {
            return m_TerrainCastersLastFrame;
        }
        void AddVoxelCaster(RHI::ResourceHandle vaoID, u32 indexCount, const glm::mat4& transform,
                            u32 instanceCount = 0, const ShadowCasterFootprint& footprint = {});
        void AddFoliageCaster(FoliageRenderer* renderer, const Ref<Shader>& depthShader, f32 time);
        // A crowd batch's guests (#2085). Culled on the GPU per shadow view,
        // before a region forks, and drawn with the crowd shadow program.
        void AddCrowdCaster(const Ref<CrowdShadowCaster>& caster, const BoundingBox& worldBounds, u64 key,
                            u8 cascadeMask = 0xFFu);
        // How many crowd casters the last executed frame was handed. The lists
        // are cleared by Execute, so this is where a frame's count survives it.
        [[nodiscard]] u32 GetCrowdCasterCountLastFrame() const
        {
            return m_CrowdCastersLastFrame;
        }

        // Copy this frame's foliage cull-slot overflow demand out (#1581).
        // Called from the frame EPILOGUE (Renderer3D, right after
        // GPUReadbackStats::EndFrame), not at the end of Execute: the copy has
        // to wait for every shader write before it, and issued mid-frame that
        // wait serialised the shadow pass against the passes after it.
        void CaptureFoliageCullDemand();

        // The VSM page cache this pass renders into and the caster sets it
        // diffs against are a world cache (#1665): the scene switch marks every
        // page stale and forgets the previous casters, on the view whose pass
        // this is (Renderer3D::ResetSceneState runs it with that view active).
        void DropWorldCache() override;
        [[nodiscard]] bool HoldsWorldCache() const override;

        // The foliage VSM invalidation rotation runs on m_FoliageVsmFrame
        // (#1580); a sequence restart rewinds it with every other pass's own
        // index (#1348), so two paired arms rotate through the same layers.
        void ResetFrameSequence(u32 sequenceSeed) override
        {
            m_FoliageVsmFrame = static_cast<u64>(sequenceSeed) * kFrameSequenceSeedStride;
            // ...and the cached cascades start over (#2091): their matrices'
            // hysteresis, their static layers (which hold their foliage at
            // the wind time of the frame that drew them) and the caster ages
            // and sets the static/dynamic split is made from would otherwise
            // make the frames after a restart depend on what ran before it.
            if (m_ShadowMap != nullptr)
                m_ShadowMap->ResetCachedCascadeState();
            DropCascadeCache();
            // ...and their frame count, which FarCascadeUpdatePeriod and
            // RefreshPeriodFrames select their frames by.
            m_CsmCacheFrame = static_cast<u64>(sequenceSeed) * kFrameSequenceSeedStride;
        }
        [[nodiscard]] u64 GetFrameSequenceState() const override
        {
            return m_FoliageVsmFrame;
        }

      private:
        // Fills m_GroomCasters from this frame's published groom requests.
        //
        // NOT a Scene-side submit like the other five families: the VAO a groom
        // caster draws does not exist until the strand geometry is built, and
        // GroomRenderPass owns that build. Runs on the render thread at the top
        // of Execute, before any parallel region opens, because acquiring can
        // CREATE buffers.
        void CollectGroomCasters();

        // One texel of the COARSEST CSM cascade, in world metres: the largest
        // the light-space width floor can be for any view a groom caster is
        // tested against, and therefore the right pad for its cull bounds.
        // Zero when no cascade matrix is usable yet.
        [[nodiscard]] f32 WidestShadowTexelMetres() const;

        // Logs, once per failure, that the groom cross-fade caster program is
        // missing or FAILED (#1612): its fading coats then cast both tiers whole.
        // A program still compiling is not reported; it becomes ready.
        void WarnIfGroomCrossFadeCasterFailed(const Shader* program) const;
        // Logs, once per failure, that VSM_GroomDepth is missing or FAILED
        // (#1592): no coat then casts into the VSM, sun or lamp.
        void WarnIfGroomVsmProgramFailed();

        // Draws every groom caster of one view. Shared by the cascade region,
        // the atlas region and (through a different shader and projection
        // source) the Virtual Shadow Map route, so the three techniques cannot
        // drift apart in how a strand is widened.
        // THE CALLER OWNS THE PROGRAM BIND, through `bindProgram(crossFading)`,
        // and the split is load-bearing for the VSM route:
        // VirtualShadowMap::BindPhysicalPoolImage forks on whether the program
        // CURRENTLY IN FLIGHT is bindless, so it has to run between the program
        // bind and the draws, which only the caller can express. This function
        // calls it before the first caster and again whenever the next caster
        // needs the other program -- the cross-fade variant for a fading coat
        // (#1612), the discard-free one, with its early depth test, for every
        // other.
        // `viewProjection` is the view's, RENDER-RELATIVE like the matrix the
        // shader widens with: each caster casts the share of its strands this
        // view's floor allows (GroomCasterViewIndexCount).
        // `resolutionOf(caster)` is the view's texels across for that caster --
        // what its share is decided at -- or 0 when the caster does not reach
        // the view (the cull). Per caster because a local-light layer is mipped
        // and each coat's receivers select their own mip (#1592).
        // `vsmView` is the VSM target, unread by the cascades and the atlas:
        // x = clip level or local layer, y = kGroomVsmClipDomain/LocalDomain.
        // Templates rather than std::functions: the VSM's callables outgrow
        // libstdc++'s small buffer and would allocate per view per frame.
        // Defined in the .cpp, the only translation unit that calls it.
        // Returns the strand segments it cast and what casting every strand
        // would have drawn, for the stats.
        struct GroomSegments
        {
            u64 Cast = 0;
            u64 Whole = 0;
        };
        template<typename ResolutionOf, typename BindProgram>
        GroomSegments RenderGroomCasters(ResolutionOf&& resolutionOf, const glm::mat4& viewProjection,
                                         const glm::vec3& renderOrigin, const glm::ivec2& vsmView,
                                         UniformBuffer& paramsUBO, BindProgram&& bindProgram) const;

        // How many of `caster`'s indices one shadow view draws (#1533): the whole
        // coat, or -- when its stream has a caster order -- the sum over its
        // runs of the prefix DecideGroomCasterRun allows each in this view.
        // `viewProjection` maps (world - origin) to clip.
        // OLO_GROOM_SHADOW_CASTER_FRACTION overrides the rule for every run.
        [[nodiscard]] static u32 GroomCasterViewIndexCount(const ShadowGroomCaster& caster,
                                                           const glm::mat4& viewProjection, const glm::vec3& origin,
                                                           f32 resolutionTexels);

        // The groom half of the Virtual Shadow Map route (#1323), invoked
        // INSIDE the VSM raster scope through the ExternalCasterRenderer seam
        // #1149 opened. Returns the number of level draws it issued.
        //
        // It re-binds the physical pool image after binding its own program,
        // which is not optional: BindPhysicalPoolImage forks on whether the
        // program currently in flight is bindless, so it cannot be hoisted out
        // of a shader switch — the failure is a silently unshadowed frame with
        // no error anywhere (virtual-geometry-into-a-second-shadow-technique.md
        // §2).
        u32 RenderGroomVirtualShadowLevels(VirtualShadowMap& vsm);
        // The same into the VSM's LOCAL-LIGHT LAYERS (#1592): one draw per layer
        // -- a lamp's cube face, or a spot -- that a coat's box reaches
        // (VirtualShadowMap::BoundsReachLocalLayer), each coat casting the share
        // its receivers' mip allows (LocalLayerReceiverResolution). Invoked
        // through the VSM's LOCAL external seam, with the local viewport bound.
        // Returns the number of layer draws.
        u32 RenderGroomVirtualShadowLocalLayers(VirtualShadowMap& vsm);
        // GroomShadowParamsUBO::Modes.z, which page table VSM_GroomDepth.glsl
        // writes: Modes.x is a clip level in the first, a layer in the second.
        static constexpr i32 kGroomVsmClipDomain = 0;
        static constexpr i32 kGroomVsmLocalDomain = 1;
        // The GPU objects one item writes (amendment (92) rule 6): created by
        // EnsureItemResources on the render thread, indexed by item, shared by
        // the CSM region and the atlas region of one Execute (the two regions
        // never overlap, and a write after the join is just the next version).
        struct ItemResources
        {
            Ref<UniformBuffer> Camera;     // ShaderBindingLayout::UBO_CAMERA — this item's light VP
            Ref<UniformBuffer> Animation;  // ShaderBindingLayout::UBO_ANIMATION — bones of the skinned caster in flight
            Ref<InstanceBuffer> Instances; // SSBO_INSTANCE_DATA — the transforms of the batch / caster in flight
            Ref<UniformBuffer> Groom;      // UBO_USER_0 — the groom caster in flight (#1323)
            Ref<UniformBuffer> Crowd;      // UBO_USER_1 — the crowd shadow draw in flight (#2085)
        };
        friend struct TIsTriviallyRelocatable<ItemResources>;

        // One auto-batched shadow draw, as RendererProfiler::RecordInstancedDraw
        // wants it. Not the profiler's own record type: that one carries a
        // std::string label and an entity-id vector the shadow path never fills.
        struct ShadowInstancedDrawRecord
        {
            u32 VertexArrayIndex = 0;
            u32 IndexCount = 0;
            u32 InstanceCount = 0;
        };

        // What one item would have told the profiler. A vector, not a fixed
        // array, because there is one record per distinct submesh in the item.
        struct ItemProfilerTally
        {
            TArray64<ShadowInstancedDrawRecord> InstancedDraws;
            u32 TerrainDraws = 0;
        };
        friend struct TIsTriviallyRelocatable<ItemProfilerTally>;

        // The shaders the parallel-safe half binds, resolved on the render
        // thread before the fork. ShaderLibrary::Get is a non-const map
        // operator[] (it inserts on a miss), so an item must not call it.
        struct ShadowCasterShaders
        {
            Ref<Shader> Mesh;      // "ShadowDepth"
            Ref<Shader> Skinned;   // "ShadowDepthSkinned" — null when there are no skinned casters
            Ref<Shader> Voxel;     // Renderer3D::GetVoxelDepthShader()
            Ref<Shader> VoxelQuad; // Renderer3D::GetVoxelGreedyDepthShader()
            Ref<Shader> Terrain;
            Ref<Shader> Foliage;
            Ref<Shader> FoliageImpostor;
            Ref<Shader> Groom; // "GroomStrandDepth" — null when no groom casts
            // "GroomStrandDepthCrossFade" (#1612) — the caster a fading coat's two
            // tiers draw through; null when no caster is fading or it is not ready.
            Ref<Shader> GroomCrossFade;
            // CrowdShadowDepth.glsl (#2085): null when no crowd casts or it is not ready.
            Ref<Shader> Crowd;
        };

        // One cascade or atlas entry that will actually render this frame —
        // the survivors of the skip logic in Execute — with what its item body
        // needs, so the body reads and never recomputes.
        struct ActiveShadowView
        {
            u32 Index = 0; // cascade index (CSM) or atlas entry index (Atlas)
            glm::mat4 LightVP = glm::mat4(1.0f);
            Frustum CullFrustum;
            // Which casters this view draws (#2091), and whether its item clears
            // the target first (a cached cascade's dynamic half draws over the
            // static copy, uncleared).
            ShadowCacheLayer Layer = ShadowCacheLayer::All;
            bool Clear = true;
            // Matrix used for CPU/GPU culling of this view. Equal to LightVP
            // for StaticOnly rebuilds and atlas tiles; tightened to the
            // camera's visible sub-frustum XY slice for dynamic/uncached CSM
            // views so off-screen casters whose shadow cannot reach the picture
            // are skipped.
            glm::mat4 CullVP = glm::mat4(1.0f);
        };

        // Returns true if caster has valid bounds AND those bounds fail the frustum test.
        // Casters with NoBounds always pass (are included).
        [[nodiscard]] static bool ShouldCull(const BoundingBox& worldBounds, const Frustum& frustum);

        // The same for terrain in a cascade, which is never culled for standing too
        // far toward the light: its depth stage presses that ground onto the
        // cascade's near plane, so a ridge a kilometre away still casts (#2204).
        [[nodiscard]] static bool ShouldCullCascadeTerrain(const BoundingBox& worldBounds, const Frustum& frustum);

        // Does any virtualized-geometry instance submitted this frame cast a shadow?
        //
        // The cascade-skip check treats virtual geometry as an UNBOUNDED caster (like terrain /
        // foliage / voxels): its per-instance bounds never enter the CPU caster lists, because
        // the cluster cull culls on the GPU, per cluster. Without this, a cascade whose only
        // casters were virtual meshes was skipped outright and Nanite geometry cast no shadow.
        [[nodiscard]] static bool AnyVirtualShadowCaster();

        // ---- Virtual geometry into the Virtual Shadow Map (issue #1149) ------
        //
        // Both read this frame's prepared virtual-mesh instances, so both require
        // VirtualGeometryShadow::PrepareViews to have run first.

        // Both read m_VsmVirtualBounds, which CollectVirtualCasterBounds fills
        // once per frame — the list is immutable for the frame and walking the
        // registry twice for it bought nothing.
        [[nodiscard]] bool CollectVirtualCasterBounds();

        // Fills m_VsmClipViews with the clip levels at least one shadow-casting
        // virtual instance reaches. The GPU would reject the rest anyway; doing
        // it here is what stops an untouched level from costing a dispatch per
        // instance.
        void BuildVirtualClipViews(const VirtualShadowMap& vsm);

        // Re-dirties the pages a virtual caster covers when what it draws there
        // changed: it MOVED, it APPEARED, or it DISAPPEARED. Without this a
        // cached page keeps the old silhouette — the page cache's characteristic
        // artefact, and one that looks like a lighting bug rather than a caching
        // one.
        //
        // All three matter and only the first is a transform question. A caster
        // that is deleted, or has CastShadows unticked, simply stops appearing in
        // the frame list; nothing compares against it, so without the departure
        // half its shadow stays on screen forever. An arrival is the mirror case:
        // a freshly spawned instance has Transform == PrevTransform, reads as
        // "did not move", and lands on pages that are already clean.
        void SubmitVirtualDynamicInvalidations(VirtualShadowMap& vsm);

        // The same three cases for the groom caster family (#1523; #1380 never
        // invalidated at all, so with the Virtual Shadow Map on a walking coat
        // left its old silhouette in every cached page it had crossed). A bound
        // coat is a mover every frame — its body's pose moves it without its
        // transform changing — and an unbound one moves when its transform does.
        // BEFORE UpdatePages, for the reason SubmitVirtualDynamicInvalidations
        // states.
        void SubmitGroomDynamicInvalidations(VirtualShadowMap& vsm);

        // Records every caster category of one view using item-owned uploads
        // and cull outputs. All shader lookups and resource growth precede it.
        void RenderCascadeOrFace(const glm::mat4& lightVP, ShadowPassType type, u32 layerOrLight,
                                 const Frustum* cullFrustum,
                                 const ShadowCasterShaders& shaders, ItemResources& resources,
                                 ItemProfilerTally* tally, VirtualGeometryShadow::ViewResources* virtualResources,
                                 // This view's item index in the region, so the foliage draw can pick the
                                 // cull slot RecordShadowRegion filled for it (issue #1235).
                                 u32 shadowViewIndex, VirtualShadowMap* familyVsm = nullptr,
                                 ShadowCacheLayer cacheLayer = ShadowCacheLayer::All) const;

        // ---- The cached cascades (#2091; CascadeShadowCache.h) ---------------
        //
        // Does `cacheLayer` of cascade `cascade` draw a caster whose static flag
        // is `isStatic`? All draws everything.
        [[nodiscard]] static bool CacheLayerDraws(ShadowCacheLayer cacheLayer, bool isStatic)
        {
            return cacheLayer == ShadowCacheLayer::All || ((cacheLayer == ShadowCacheLayer::StaticOnly) == isStatic);
        }
        // Whether foliage caster `index` is static in cascade `cascade` this frame.
        [[nodiscard]] bool FoliageStaticIn(u32 index, u32 cascade) const
        {
            return static_cast<sizet>(index) < static_cast<sizet>(m_FoliageStaticCascades.Num()) &&
                   ((m_FoliageStaticCascades[index] >> cascade) & 1u) != 0u;
        }
        // Classifies this frame's casters static or dynamic per cascade and
        // gathers the static-set changes (m_CsmInvalidations). Render thread,
        // before any region.
        void ClassifyCascadeCasters(u32 cachedMask);
        // Decides every active cached view's Action, records the static layers
        // that must be rebuilt (a region of their own, then a copy into the
        // cache), restores the others' dirty texels from the cache, and leaves
        // m_ActiveViews as the views the main region draws. A rebuild whose
        // layer could not be selected as the target keeps nothing: that
        // cascade draws uncached in the main region and rebuilds next frame.
        // Returns false when no view is cached (the region then runs exactly
        // as before #2091).
        bool PrepareCachedCascades(const ShadowCasterShaders& shaders, bool recordingInstancedDraws, u32 instanceCapacity,
                                   bool keepEmptyViews);
        // Whether a program a static layer draws with was hot-reloaded since
        // the last frame (GetReloadRevision): mesh, voxel, terrain, foliage and
        // its impostors, virtual geometry, and the culls that pick the virtual
        // cut and the plants. Records those of the families casting this frame.
        [[nodiscard]] bool StaticLayerProgramsReloaded(const ShadowCasterShaders& shaders);
        // After the main region: what each cached view's moving casters drew,
        // which the next frame restores from the cache. `lostMask` (bit c):
        // cascade c's moving casters were not all recorded (a target not
        // selected, or a draw or item the backend threw away). Its live layer
        // then holds neither last frame's moving casters, which the restore
        // removed, nor this frame's, so the cascade is invalidated.
        void FinishCachedCascades(u32 lostMask, u32 stillLostMask = 0u);
        // The texel rect of `view`'s cascade this frame's moving casters are
        // drawn into, and nowhere else: RecordShadowRegion scissors the moving
        // half to it, and the next frame restores exactly it. False when none
        // reaches the cascade.
        [[nodiscard]] bool DynamicTexelRect(const ActiveShadowView& view, u32& x, u32& y, u32& width, u32& height) const;
        // Forgets every cached layer (scene switch, reset).
        void DropCascadeCache();
        // The stable caster identity the family caches key terrain and voxel
        // casters by: their own key, or the VAO and transform.
        template<typename Caster>
        [[nodiscard]] static u64 FamilyCasterKey(const Caster& caster);

        void SubmitFamilyDynamicInvalidations(VirtualShadowMap& vsm);
        // Culls every crowd caster against `count` world-space views into view
        // slots 0..count-1 (#2085). Render thread, before a region forks, like
        // the foliage culls.
        // False when a crowd with guests could not be culled: its Draw then
        // casts nothing this region (m_CrowdCullFailed).
        bool CullCrowdViews(std::span<const glm::mat4> worldViewProjections);
        // `program` when it is ready, else null (#2085). Warns once while it
        // FAILED; a program still compiling is not a failure.
        // `warned` is that program's own latch.
        [[nodiscard]] static Ref<Shader> ReadyCrowdProgram(const Ref<Shader>& program, bool& warned);
        u32 RenderFamilyVirtualViews(VirtualShadowMap& vsm, bool local);
        // The card cut-over parameters for a VSM view at clip level `level`
        // (#1580; negative: not a clip level), the FoliageVsmCardLevel lever's
        // override included. Each foliage layer decides from them.
        [[nodiscard]] static FoliageShadowInvalidation::CardCutover FoliageCardCutover(const VirtualShadowMap& vsm, i32 level);
        // Terrain, voxels, foliage and crowds (#2085), in that order.
        std::array<ShadowFamilyCache, 4> m_FamilyCaches;

        // The cached cascades' state across frames (#2091).
        struct TexelRect
        {
            u32 X = 0;
            u32 Y = 0;
            u32 Width = 0;
            u32 Height = 0;
        };
        struct CachedCascade
        {
            glm::mat4 Matrix{ 1.0f }; // the light VP its static layer was drawn with
            u64 LastFrame = 0;        // the last frame it was processed cached
            u64 FoliageSignature = 0; // its static foliage's identity when drawn
            TexelRect Dirty;          // what the last drawn frame's moving casters were scissored to
            TexelRect Next;           // what this frame's are scissored to
            bool Valid = false;
            bool DrawsDynamic = false; // this frame: the main region draws into it
            CascadeShadowCache::Action Action = CascadeShadowCache::Action::Rebuild;
        };
        // The identity of the foliage static in `cascade` this frame: which
        // renderers, their silhouette revisions and slot grows, and the eye
        // their LOD follows. A change redraws the cascade.
        [[nodiscard]] u64 FoliageStaticSignature(u32 cascade) const;
        // Full identity of all foliage casters this frame (including wind time,
        // wind field parameters, pixels-per-metre reach, and eyes). Returns
        // false when live foliage interactions are active.
        [[nodiscard]] bool FoliageStillSignature(u64& outSignature) const;
        // True when any skinned, crowd, groom, or dynamic terrain/voxel caster
        // reaches `view` this frame.
        [[nodiscard]] bool HasMovingFamiliesInCascade(const ActiveShadowView& view) const;
        struct StillCascadeState
        {
            glm::mat4 Matrix{ 1.0f };
            glm::mat4 CullVP{ 1.0f };
            u64 LastFrame = 0;
            u64 MeshSignature = 0;
            u64 FoliageSignature = 0;
            bool Valid = false;
        };
        std::array<StillCascadeState, ShadowMap::MAX_CSM_CASCADES> m_StillCascades{};
        u32 m_StillReusedMask = 0;
        u64 m_AllMeshSignature = 0;
        bool m_AnyDeformingMesh = false;
        u64 m_StillFoliageSignature = 0;
        bool m_StillFoliageAvailable = false;
        TArray64<u64> m_FoliageRevisions; // per foliage caster, this frame
        std::array<CachedCascade, ShadowMap::MAX_CSM_CASCADES> m_CachedCascades{};
        u64 m_CsmCacheFrame = 0;
        u32 m_CsmCacheFirstCascade = 0;
        RHI::ResourceHandle m_CsmCacheLiveHandle{};
        RHI::ResourceHandle m_CsmCacheStaticHandle{};
        glm::vec3 m_CsmCacheOrigin{ 0.0f };
        CascadeShadowCache::StaticProgramRevisions m_CsmCachePrograms;
        TArray<CascadeShadowCache::ProgramRevision> m_CsmCacheProgramScratch;
        // This frame's static/dynamic split: one flag per submitted caster, in
        // list order, and per foliage caster the cascades it is static in.
        TArray64<u8> m_MeshCasterStatic;
        TArray64<u8> m_TerrainCasterStatic;
        TArray64<u8> m_VoxelCasterStatic;
        TArray64<u8> m_FoliageStaticCascades;
        // This frame's static-set changes, world boxes; `All` for an unbounded one.
        TArray64<BoundingBox> m_CsmInvalidations;
        // Terrain's own, which reach a cascade from any distance toward the light
        // (ShouldCullCascadeTerrain).
        TArray64<BoundingBox> m_CsmTerrainInvalidations;
        bool m_CsmInvalidateAll = false;
        CascadeShadowCache::StaticCasterTracker m_StaticMeshTracker;
        // The cached cascades' texel sizes (0: not cached) the last classified
        // casters took their levels from (#2196).
        std::array<f32, ShadowMap::MAX_CSM_CASCADES> m_CsmLevelTexels{};
        // Terrain, voxels and virtual geometry, as the static layers last saw them.
        std::array<ShadowFamilyCache, 3> m_CsmFamilyCaches;
        // The virtual geometry's page uploads and evictions when last seen.
        u64 m_CsmVirtualResidency = 0;
        TArray64<VirtualGeometryShadow::ShadowCasterBounds> m_CsmVirtualBounds;
        TArray64<ActiveShadowView> m_CsmAllViews; // scratch: the region's views before the split
        CascadeShadowCache::Stats m_CascadeCacheStats;
        // Bit c: cascade c's lost work was logged; cleared when it completes a
        // frame, so a failure every frame (a pipeline that never builds) is
        // said once, and each new one again.
        u32 m_CascadeLossWarned = 0;
        // Set by a region whose crowd cull failed (CullCrowdViews); the main
        // CSM region clears it first and loses its cached cascades on it.
        bool m_CrowdCullFailed = false;
        // The foliage renderers this frame's Execute culled for, whose demand
        // the epilogue copies out (CaptureFoliageCullDemand).
        TArray<FoliageRenderer*> m_FoliageDemandCaptures;
        // Foliage's motion-driven VSM invalidation (#1580): the rotation's
        // frame counter and the main eyes it last saw (cull, draw, previous
        // draw: FoliageShadowEyes).
        u64 m_FoliageVsmFrame = 0;
        std::array<glm::vec3, 3> m_FoliageVsmEye{};
        bool m_FoliageVsmEyeValid = false;
        struct FamilyViewParams
        {
            glm::ivec4 View{ 0 }; // domain, level/layer, unbounded
            glm::vec4 BoundsMin{ 0.0f };
            glm::vec4 BoundsMax{ 0.0f };
        };
        Ref<UniformBuffer> m_FamilyViewUBO;
        ShadowCasterShaders m_FamilyVsmShaders;

        // Grow the per-item pool to `count` entries. Render thread, before the
        // fork: rule 7 refuses resource creation on an item context.
        void EnsureItemResources(u32 count, u32 instanceCapacity);
        // One item per active CSM layer or atlas viewport, joined in view order.
        // The texels of one light view the receiving grooms can sample:
        // ShadowReceiverTexelRect over their box, or the whole tile when the
        // box is unknown. False when the box misses the view.
        [[nodiscard]] bool GroomReceiverTexelRect(const glm::mat4& lightVP, u32 tileX, u32 tileY, u32 tileSize, u32& x,
                                                  u32& y, u32& width, u32& height) const;

        void RecordShadowRegion(ShadowPassType type, const ShadowCasterShaders& shaders, bool recordingInstancedDraws,
                                u32 instanceCapacity,
                                const std::function<bool(const ActiveShadowView&)>& selectTarget,
                                bool clearPerItem, ShadowCasterFilter filter = ShadowCasterFilter::All);

        // Hand the items' tallies to RendererProfiler in item order, then clear
        // them. Render thread, after the join.
        void ReplayProfilerTallies(ShadowPassType type, bool recording);
        // Whether every item of the last RecordShadowRegion selected its
        // target. Render thread, after the join.
        [[nodiscard]] bool AllItemTargetsSelected() const;

        ShadowMap* m_ShadowMap = nullptr;
        Ref<Framebuffer> m_ShadowFramebuffer; // Depth-only FBO for shadow rendering

        // Shadow caster lists — cleared after each Execute()
        friend class Tests::CachedShadowCascadeEvidenceTest;
        TArray64<ShadowMeshCaster> m_MeshCasters;
        TArray64<ShadowSkinnedCaster> m_SkinnedCasters;
        TArray64<ShadowTerrainCaster> m_TerrainCasters;
        u32 m_TerrainCastersLastFrame = 0;
        TArray64<ShadowVoxelCaster> m_VoxelCasters;
        TArray64<ShadowFoliageCaster> m_FoliageCasters;
        TArray64<ShadowCrowdCaster> m_CrowdCasters;
        u32 m_CrowdCastersLastFrame = 0;
        // CrowdShadowDepth.glsl, the crowd program of the cascades and atlas
        // tiles (#2085); the Virtual Shadow Map's is m_FamilyVsmShaders.Crowd.
        Ref<Shader> m_CrowdDepthShader;
        bool m_WarnedCrowdProgram = false;
        bool m_WarnedCrowdVsmProgram = false;
        // Rebuilt every frame from the published groom requests (#1323), not
        // submitted into. Reset with the other five at the end of Execute.
        TArray64<ShadowGroomCaster> m_GroomCasters;
        // RenderGroomVirtualShadowLocalLayers' texels per caster for the layer
        // at hand (#1592): kept across frames so the layer loop allocates nothing.
        TArray64<f32> m_GroomLayerTexels;
        // The families the region being recorded draws (#1533). Set on the
        // render thread before a region forks and read-only while its items
        // record; All outside RecordShadowRegion.
        ShadowCasterFilter m_CasterFilter = ShadowCasterFilter::All;
        // The card cut-over of the clip level RenderFamilyVirtualViews is
        // drawing (#1580); read by RenderCascadeOrFace.
        FoliageShadowInvalidation::CardCutover m_FoliageCardCutover{};
        // Where a strand can sample an opaque copy this frame (#1533): the
        // union of the posed boxes of the grooms that RECEIVE the scene's
        // shadow, so a copy need cover no more of a map than that. Unknown
        // (a receiver without bounds) copies whole maps; no receiver at all
        // makes no copy.
        BoundingBox m_GroomReceiverBounds = NoBounds;
        bool m_HasGroomReceivers = false;
        bool m_GroomReceiverBoundsUnknown = false;
        // The groom pass owns the strand geometry (its cache, its GPU
        // deformation buffer); the caster family borrows it through
        // GroomRenderPass::AcquireShadowCaster. Wired by CreateFramePasses.
        GroomRenderPass* m_GroomPass = nullptr;
        // One params UBO for the VSM route, which is SEQUENTIAL and therefore
        // needs only one — the same reason m_VsmVirtualResources is a single
        // object while m_VirtualItemResources is a vector.
        Ref<UniformBuffer> m_GroomVsmParamsUBO;
        Ref<Shader> m_GroomVsmDepthShader;
        // VSM_GroomDepthCrossFade.glsl (#1612): VSM_GroomDepth with the LOD
        // cross-fade's dither mask, bound for a fading caster only.
        Ref<Shader> m_GroomVsmCrossFadeShader;
        // Latched by WarnIfGroomCrossFadeCasterFailed, released when the
        // program is ready again, so each failure is said once and loudly.
        mutable bool m_WarnedGroomCrossFadeCaster = false;

        // Per-item state of the parallel regions (issue #806). Grown lazily to
        // the largest region seen; never resized while a region is open, so
        // item i touches element i and nothing else.
        TArray64<ItemResources> m_ItemResources;
        TArray64<VirtualGeometryShadow::ViewResources> m_VirtualItemResources;
        TArray64<ItemProfilerTally> m_ItemTallies;
        // 1 where the last region's item selected its target, 0 where it
        // recorded nothing (a failed attach). Item i writes element i only.
        TArray64<u8> m_ItemTargetSelected;
        TArray64<ActiveShadowView> m_ActiveViews; // the current region's items, in item order

        // ---- Virtual geometry into the Virtual Shadow Map (issue #1149) ------
        //
        // ONE set of cull outputs, not one per view like m_VirtualItemResources
        // above: the VSM raster is a single sequential region, so its clip levels
        // are drawn one after another and can reuse the same command / args /
        // visible buffers. The cascade region forks, which is the only reason
        // that one is a vector.
        VirtualGeometryShadow::ViewResources m_VsmVirtualResources;
        TArray64<VirtualGeometryShadow::VsmClipView> m_VsmClipViews;
        // Scratch for this frame's virtual shadow casters, kept as a member so
        // the allocation survives across frames (cleared, never read across a
        // frame boundary, render thread only).
        TArray64<VirtualGeometryShadow::ShadowCasterBounds> m_VsmVirtualBounds;
        // Last frame's virtual casters, by stable key, so a caster that vanished
        // can still have its pages invalidated — it is not in this frame's list
        // to be compared against. Keyed rather than indexed because the frame
        // list is rebuilt each frame and its order is not stable.
        struct VirtualCasterFootprint
        {
            glm::vec3 Min{ 0.0f };
            glm::vec3 Max{ 0.0f };
            u32 CutRevision = 0; // ShadowCasterBounds::CutRevision
        };
        std::unordered_map<u64, VirtualCasterFootprint> m_PrevVirtualCasters;
        // Last frame's groom casters, by ShadowGroomCaster::key, for the same
        // departure and sweep reasons (#1523). The transform is kept so an
        // unbound coat that did not move costs no invalidation.
        struct GroomCasterFootprint
        {
            glm::vec3 Min{ 0.0f };
            glm::vec3 Max{ 0.0f };
            glm::mat4 Transform{ 1.0f };
            // Last frame's caster was a fading tier (#1612): its pages hold a
            // dithered silhouette, which the first steady frame must replace.
            bool CrossFading = false;
        };
        std::unordered_map<u64, GroomCasterFootprint> m_PrevGroomCasters;
        // Latched while the VSM groom caster program is unusable (#1592): every
        // coat then casts no VSM shadow, the sun's or a lamp's. Re-armed when it
        // becomes ready.
        bool m_WarnedGroomVsmProgram = false;

        bool m_LoggedOnce = false;
    };
    // Owns only audited pointer-based containers/Refs; no address-relative members.
    template<>
    struct TIsTriviallyRelocatable<ShadowRenderPass::ItemResources>
    {
        using Record = ShadowRenderPass::ItemResources;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Camera)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Animation)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Instances)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Groom)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Crowd)>;
    };
    // Owns only audited pointer-based containers/Refs; no address-relative members.
    template<>
    struct TIsTriviallyRelocatable<ShadowRenderPass::ItemProfilerTally>
    {
        using Record = ShadowRenderPass::ItemProfilerTally;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::InstancedDraws)>;
    };
    // Ref ownership and plain bounds survive byte relocation; no self pointers.
    template<>
    struct TIsTriviallyRelocatable<ShadowCrowdCaster>
    {
        using Record = ShadowCrowdCaster;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::caster)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::WorldBounds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::key)>;
    };
    // External object identities and Ref ownership survive byte relocation; no self pointers.
    template<>
    struct TIsTriviallyRelocatable<ShadowFoliageCaster>
    {
        using Record = ShadowFoliageCaster;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::renderer)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::depthShader)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::time)>;
    };
} // namespace OloEngine
