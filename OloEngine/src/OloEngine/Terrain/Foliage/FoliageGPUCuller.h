#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Debug/StagedBufferReadback.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Renderer/Shadow/FoliageShadowInvalidation.h"
#include "OloEngine/Terrain/Foliage/FoliageInstanceRegistry.h"
#include "OloEngine/Terrain/Foliage/FoliageCullTable.h"

#include <glm/glm.hpp>
#include <array>
#include <cstddef>
#include <span>
#include "OloEngine/Containers/Array.h"

namespace OloEngine
{
    class ComputeShader;
    class StorageBuffer;
    class VertexBuffer;

    // @brief GPU patch + instance culling and compaction for foliage, feeding an
    // indirect draw (issue #1235).
    //
    // ── The reuse decision, written down because the issue asks for it ────────
    //
    // The issue says "reuse existing GPU culling/indirect infrastructure where
    // possible". What is reused here is the indirect submission path
    // (`RendererAPI::DrawBoundElementsIndirect` and the `ComputeShader` /
    // `StorageBuffer` plumbing), the `GPUReadbackStats` counter channel (#721)
    // and the dispatch-local SSBO numbering convention `GPUFrustumCuller`
    // established. What is NOT reused is `GPUFrustumCuller` itself, for three
    // reasons that are all properties of the data rather than of taste:
    //
    //   1. **A different per-instance payload.** GPUFrustumCuller compacts
    //      128-byte `InstanceData` records into SSBO 15, which every mesh vertex
    //      stage reads through `InstanceBlock.glsl`. Foliage's per-instance
    //      record is the 48-byte `FoliageInstanceData` on VAO stream 1 — GL
    //      attributes, Vulkan's binding-63 pull — and it carries height, fade,
    //      tint and alpha cutoff that `InstanceData` has no lanes for. Routing
    //      foliage through the mesh culler would mean rewriting every foliage
    //      vertex stage AND tripling the cull's bandwidth to carry two 4x4
    //      matrices per blade of grass. The engine SSBO namespace is full
    //      (ShaderBindingLayout.h), so minting a third instance channel was not
    //      an option either; keeping foliage on stream 1 is what lets the
    //      compacted buffer be drawn with NO shader change at all.
    //
    //   2. **A per-instance bound, not one shared sphere.** GPUFrustumCuller
    //      takes a single local bounding sphere and one radius expansion for the
    //      whole batch. A foliage layer's plants differ in scale AND height, and
    //      their conservative bound has to include the wind and interaction
    //      displacement the registry already derived per layer (#1236 / #1238).
    //      The bound is therefore rebuilt per instance from the row, as the twin
    //      of `FoliageInstanceBounds()`.
    //
    //   3. **Two levels.** The issue's title is "patch AND instance culling".
    //      `FoliageInstanceRegistry` already buckets plants into 16 m spatial
    //      groups with correct bounds (#1230); testing those first is what makes
    //      the instance pass cheap. GPUFrustumCuller is flat and has no shape
    //      for a group.
    //
    // ── What runs ────────────────────────────────────────────────────────────
    //
    //   1. `FoliageGroupCull.comp`    — one thread per spatial group: frustum +
    //      distance against the group's terrain-local AABB, leaving a visibility
    //      bit.
    //   2. `FoliageInstanceCull.comp` tests each row and scans the card and
    //      mesh marks within its tile. `FoliageCullScanBlocks.comp` scans the
    //      tile totals in input order. `FoliageCullScatter.comp` copies each
    //      accepted row whole into its unique rank and writes indirect counts.
    //   3. The draw binds the compacted buffer as VAO stream 1 and issues
    //      `DrawBoundElementsIndirect` — no CPU round trip, no readback.
    //
    // ── Identity ─────────────────────────────────────────────────────────────
    //
    // Rows are copied bit-for-bit and every per-instance history downstream is
    // keyed on the plant's POSITION rather than its slot, so a plant that leaves
    // and returns cannot inherit another's history. The compacted slot -> source
    // row map is written anyway so that claim is checkable against
    // `FoliageInstanceRegistry::GetIdForBufferRow`.
    class FoliageGPUCuller : public RefCounted
    {
      public:
        // The four cull kernels, one set shared by every culler. Created at
        // renderer init (#1901) so their pipelines compile while a scene loads
        // instead of on the draw thread in the first frame foliage is culled.
        // Returns how many of the kKernelCount are valid (the clip-level
        // variant included); an invalid one is created again on the next call.
        static constexpr u32 kKernelCount = 5;
        static u32 PreloadShaders();
        static void ReleaseSharedShaders();
        // The kernels this culler binds for a view that is not a clip level
        // (group, instance, scan, scatter; null before EnsureInitialised). A
        // cached shadow cascade's static foliage is what they selected, so
        // ShadowRenderPass watches their reload revisions (#2091).
        [[nodiscard]] std::array<const ComputeShader*, 4> GetViewCullPrograms() const;

        // Drawable parts a layer may emit into one indirect args block: the flat
        // card plus the authored mesh's submeshes (#1233). A layer with more
        // submeshes than this draws its extra parts non-indirectly, loudly —
        // see FoliageRenderer.
        static constexpr u32 kMaxParts = 16;

        static constexpr u32 kInstanceWorkgroupSize = 256;

        // A packed rank per canonical row, then two full-width offsets per tile.
        [[nodiscard]] static constexpr u64 ScratchBytesFor(u32 instanceCount)
        {
            constexpr u64 tileSize = kInstanceWorkgroupSize;
            const u64 tiles = (instanceCount + tileSize - 1u) / tileSize;
            return (instanceCount + 2u * tiles) * sizeof(u32);
        }

        // Stride of one DrawElementsIndirectCommand record. 32 rather than the
        // 20 bytes GL reads, so each part's draw offset is 4-byte aligned on
        // both backends and the std430 struct needs no packing rules of its own.
        static constexpr u32 kDrawArgsStride = 32;

        // Shadow views that get their own cull. FOUR, matching
        // ShaderBindingLayout::MAX_CSM_CASCADES, so the whole cascade set is
        // covered; a local-light atlas region with more entries than this culls
        // the first four and draws the rest uncompacted, loudly.
        //
        // ONE SET OF BUFFERS PER VIEW, and that is not a nicety. Vulkan records
        // the shadow cascades in PARALLEL (ShadowRenderPass::RecordShadowRegion
        // -> RenderCommand::RecordParallel), and an object written by two items
        // of one region is a hard error there -- amendment (92) rule 6, the same
        // rule the per-item InstanceBuffer next to it exists for. A first cut
        // shared one "shadow scratch" set across cascades, on the argument that
        // cascades execute in GPU command order; the Vulkan backend rejected it
        // with "storage buffer written by RecordParallel items 1 and 3 in one
        // region -- the second write is dropped", plus three "VulkanOneShot::
        // Submit from a RecordParallel item" for the CPU-side header uploads.
        // Both are now structurally impossible: every cull runs BEFORE the
        // parallel region, and an item only ever READS its own slot.
        static constexpr u32 kMaxShadowViews = 4;

        // Which cull a set of buffers belongs to. Slot 0 is the main view; slots
        // 1..kMaxShadowViews are shadow views, in the region's item order.
        enum class ViewSlot : u32
        {
            Main = 0,
            // The FIRST shadow view. Later ones are ShadowSlot(i).
            Shadow = 1,
        };
        static constexpr u32 kViewSlotCount = 1u + kMaxShadowViews;

        [[nodiscard]] static constexpr u32 ShadowSlot(u32 shadowViewIndex)
        {
            return 1u + shadowViewIndex;
        }

        // One drawable index range of a layer, as the args kernel needs it.
        struct Part
        {
            u32 IndexCount = 0;
            u32 BaseIndex = 0;
            // This part is the layer's authored MESH (#1533). With a mesh region
            // (see LodInputs::MeshReach) it draws only the survivors the mesh
            // band can reach, from that region of the compacted stream, instead
            // of every survivor: the mesh is ~1,400 vertices a plant and the
            // vertex stage used to place it for every plant out to the view
            // distance, then collapse nine in ten.
            bool MeshRegion = false;
        };

        // The view being culled for. Everything TERRAIN-LOCAL: the instance rows
        // and group bounds live there, so evaluating the test there needs no
        // per-instance transform and keeps the math precise far from the world
        // origin (#429). Build with MakeFoliageCullInputs.
        struct ViewInputs
        {
            Frustum ViewFrustum;
            // The MAIN view's position, never the light's — see the
            // s_DistanceOrigin comment in FoliageCullCommon.glsl.
            glm::vec3 DistanceOrigin{ 0.0f };
            f32 MaxDistance = 0.0f;
            // A virtual-shadow-map clip level (#1580): -1 = not one. When set,
            // the group pass also rejects every group whose footprint in the
            // level covers no page being redrawn this frame, read from the
            // VSM's dirty-page pyramid -- the test VSM_CullCasters asks of a
            // mesh caster. That is what lets a level keep its cached foliage
            // pages (FoliageShadowInvalidation.h) without redrawing them.
            i32 VsmClipLevel = -1;
            glm::ivec2 VsmPageOffset{ 0 };
            // Terrain-local -> the level's clip space (MATH flavour).
            glm::mat4 VsmLocalToClip{ 1.0f };
            RHI::ResourceHandle VsmHPB{};
            // #1580's card cut-over: a layer that casts this clip level through
            // cards (FoliageRenderer decides per layer) gets no mesh region,
            // since its mesh parts draw nothing.
            FoliageShadowInvalidation::CardCutover CardCutover{};
            // Which of the views sharing a cull slot this is, stable from frame
            // to frame (#1911): the slot keeps one sizing record per id, so a
            // view re-estimates only when IT moved. ShadowRenderPass passes the
            // VSM clip level / local layer or the CSM view index. kNoSizingViewId
            // = use the cull's position within the frame instead.
            u32 SizingViewId = ~0u;
        };
        static constexpr u32 kNoSizingViewId = ~0u;
        // How many views sharing one slot keep their own sizing record. Past
        // it every further view shares the last record, which then
        // re-estimates on most culls: slower, never short. Holds
        // VSM::kClipLevels + VSM::kMaxLocalLayers (16 + 256), which
        // ShadowRenderPass static_asserts.
        static constexpr u32 kMaxSizingViewsPerSlot = 512;

        // The layer's LOD transition + density parameters (issue #1237),
        // already packed into the two lanes FoliageUBO::LodTransition0/1
        // carries. PER LAYER rather than per view, which is why they ride
        // their own argument instead of ViewInputs: the same layer is culled
        // for the main view and four cascades, and all five must thin the
        // SAME plants or a cascade casts shadows for plants the beauty pass
        // dropped.
        //
        // Not on LayerResources either: that is rebuilt only when the registry
        // generation moves, and these are authored numbers the editor can
        // change on any frame without the plants changing at all.
        struct LodInputs
        {
            glm::vec4 Transition0{ 0.0f, 30.0f, 80.0f, 0.25f };
            glm::vec4 Transition1{ 0.15f, 2.0f, 0.0f, 0.0f };
            // The farthest a plant's pivot can be from the main view and still
            // have mesh coverage (#1533): the hand-over band's end plus half its
            // per-plant spread plus its largest hysteresis shift
            // (FoliageLod::MeshRegionReach). 0 is no mesh region: every part
            // draws every survivor, as before.
            f32 MeshReach = 0.0f;
        };

        // Per-LAYER GPU data: group bounds + the row -> group table + the bounds
        // profile. Rebuilt only when the registry generation moves, which is
        // what makes the per-frame cost two dispatches and no uploads.
        struct LayerResources
        {
            Ref<StorageBuffer> LayerBuffer;
            u32 GroupCount = 0;
            u32 InstanceCount = 0;
            // The union of this layer's group bounds, terrain-local -- the same
            // box FoliageRenderer computes per layer, derived here from the
            // bounds already being walked so the two cannot drift. Cull() uses
            // it to reject a whole layer before dispatching anything.
            BoundingBox LocalBounds;
            // Registry generation + terrain transform the buffer was built from.
            // The transform matters because group bounds are cached in world
            // space by the registry while these are terrain-local — a move does
            // not invalidate them, so only the generation is tracked.
            u64 BuiltGeneration = ~0ull;
            // The registry and the instance buffer disagreed at BuiltGeneration,
            // so this layer is deliberately NOT culled. Latched with the
            // generation rather than recomputed, because the refusal costs a
            // full record scan and an error line, and without the latch both
            // repeat once per layer per view per frame.
            bool RefusedForBuiltGeneration = false;

            [[nodiscard]] bool IsValid() const
            {
                return LayerBuffer != nullptr && GroupCount > 0 && InstanceCount > 0;
            }
        };

        // Per (layer, view slot).
        //
        // SIZED FROM WHAT THE VIEW CAN SURVIVE (#1581), not from the layer. A
        // slot used to hold every plant of the layer, twice for a layer with an
        // authored mesh, in each of the five slots: 320 MB of the traversal
        // scene's 371 MB foliage floor, for a main view that keeps 31-49 k of
        // the meadow grass's 358 k plants. Now the all-survivor list is sized
        // from the groups the view's frustum and draw distance admit
        // (EstimateSurvivors) and the mesh region from the groups within the
        // mesh band's reach, each with StreamCapacityFor's headroom. A view
        // that later sees more overflows the bounded-and-counted way it always
        // could (FoliageCullOutput / FoliageCullDropped), records how much it
        // wanted in the State header's demand pair, and the slot grows to that
        // the first frame the demand has come back (FoliageCullDemandReadback).
        // Every frame until then draws short and is counted: up to the
        // readback ring's depth, and for a shadow slot every view sharing it.
        // A grown shadow slot redraws every virtual-shadow-map level once, so
        // the cache keeps none of those pages. Grow-only; a regeneration keeps
        // the capacity it had.
        struct ViewResources
        {
            // The compacted survivors. A VertexBuffer rather than a
            // StorageBuffer: it is written by compute AND consumed as VAO stream
            // 1 by the draw, and both backends already allow that (GL: a buffer
            // is a buffer; Vulkan: VulkanVertexBuffer carries
            // VK_BUFFER_USAGE_STORAGE_BUFFER_BIT and BindStorageBuffer resolves
            // its device address).
            Ref<VertexBuffer> Compacted;
            Ref<StorageBuffer> State;    // binding 19 — params, counters, tail
            Ref<StorageBuffer> DrawArgs; // binding 17 — kMaxParts commands
            u32 Capacity = 0;            // instances the compacted buffer holds: ListCapacity + MeshCapacity
            u32 ListCapacity = 0;        // the all-survivor list, from slot 0
            u32 MeshCapacity = 0;        // the mesh region (#1533) right after it; 0 = none
            u32 GroupCapacity = 0;       // groups the state tail holds
            u32 ScratchRows = 0;         // one rank per row and two words per tile
            u32 PartCount = 0;           // parts the last cull wrote args for
            bool Dispatched = false;     // false when the layer bound rejected the whole cull

            [[nodiscard]] bool IsValid() const
            {
                return Compacted != nullptr && State != nullptr && DrawArgs != nullptr;
            }
        };

        FoliageGPUCuller() = default;

        // Load the cull kernels. Idempotent, and a failure is latched so a broken
        // shader costs one error line rather than one per frame.
        void EnsureInitialised();

        // False when the kernels could not be loaded. The caller then submits
        // the layer's FULL instance stream — a correct frame, just an uncompacted
        // one — and says so once. Never a silent fallback.
        [[nodiscard]] bool IsAvailable() const
        {
            return m_Initialised;
        }

        [[nodiscard]] bool LoadFailed() const
        {
            return m_LoadFailed;
        }

        // Immutable CPU table, prepared without allocating render resources.
        using PreparedLayer = FFoliageCullTable;

        [[nodiscard]] static PreparedLayer PrepareLayer(const FoliageInstanceRegistry& registry, u32 layerIndex,
                                                        u32 instanceCount, const FoliageBoundsProfile& profile);
        // Fresh backing is private until all chunks and metadata are uploaded.
        static bool BeginLayerUpload(LayerResources& out, const PreparedLayer& prepared);

        // (Re)build `out` from the registry if the generation moved. Returns
        // false when the layer has nothing to cull (no instances, or no groups),
        // which is not an error.
        bool BuildLayer(LayerResources& out, const FoliageInstanceRegistry& registry, u32 layerIndex,
                        u32 instanceCount, const FoliageBoundsProfile& profile);

        // `emitStats` publishes the Generated/Tested/Visible/Submitted counters
        // into the per-frame GPUReadbackStats block. True for the main view
        // only; every other view would sum into the same block.

        // Smallest slot capacity, in instances (48 KB). A view that starts out
        // seeing nothing (a camera facing the sky) still gets a stream that a
        // small turn does not immediately overflow.
        static constexpr u32 kMinStreamCapacity = 1024;

        // The capacity a stream gets for `survivors` expected instances: half
        // as much again (#1581). The estimate it is given is already an upper
        // bound for the view it was taken from (whole groups, whose bounds
        // contain every member's padded bound), so the headroom is for the
        // NEXT views -- a turn or a step toward denser ground -- not for
        // estimator error; overflow and growth catch what it does not cover.
        // Never more than the layer's instance count, which no cull can
        // exceed (every row appends at most once to each region), and never
        // less than kMinStreamCapacity unless the layer itself is smaller.
        [[nodiscard]] static constexpr u32 StreamCapacityFor(u32 survivors, u32 instanceCount)
        {
            if (instanceCount == 0)
                return 0;
            const u64 withHeadroom = static_cast<u64>(survivors) + static_cast<u64>(survivors) / 2u;
            const u64 floored = withHeadroom > kMinStreamCapacity ? withHeadroom : kMinStreamCapacity;
            return static_cast<u32>(floored < instanceCount ? floored : instanceCount);
        }

        // The capacity a slot holding `capacity` must grow to BEFORE a view
        // whose estimate is `survivors` culls into it, or 0 when it already
        // holds that view with a quarter to spare (#1911). The quarter is the
        // drift a view may make before SizingViewMoved asks for a new
        // estimate; the grow itself takes StreamCapacityFor's half, so a slot
        // that grew is not asked to grow again by the next small step.
        [[nodiscard]] static constexpr u32 PreemptiveCapacityFor(u32 survivors, u32 capacity, u32 instanceCount)
        {
            if (instanceCount == 0)
                return 0;
            const u64 withMargin = static_cast<u64>(survivors) + static_cast<u64>(survivors) / 4u;
            const u64 needed = withMargin < instanceCount ? withMargin : instanceCount;
            if (capacity >= needed)
                return 0;
            const u32 target = StreamCapacityFor(survivors, instanceCount);
            return target > capacity ? target : 0;
        }

        // The view a slot's survivor estimate was last taken from (#1911). A
        // slot used to be estimated once, from the first view that culled into
        // it -- in the editor, the camera the scene opened at -- and every later
        // camera cut then overflowed it and drew short until the overflow came
        // back through the readback ring. Now each cull compares its view with
        // the one the slot was estimated for and re-estimates when it moved.
        struct SizingView
        {
            std::array<glm::vec4, 6> Planes{}; // frustum planes, (normal, distance), terrain-local
            glm::vec3 DistanceOrigin{ 0.0f };
            f32 MaxDistance = 0.0f;
            f32 MeshReach = 0.0f;
            bool Valid = false;
        };

        // A view may move this far, or any frustum plane slide this far, before
        // the estimate taken for it is refreshed. In TERRAIN-LOCAL units on
        // purpose, like the groups (a quarter of FoliageInstanceRegistry's 16
        // unit group) and the plant spacing it is compared against: on a scaled
        // terrain both scale together, so the share of the survivors a step can
        // add -- a few per cent, far inside PreemptiveCapacityFor's quarter --
        // does not change with the scale.
        static constexpr f32 kSizingMoveMetres = 4.0f;
        // ...or any frustum plane turn by more than ~3 degrees (cos 3deg).
        static constexpr f32 kSizingTurnCos = 0.99863f;

        [[nodiscard]] static SizingView MakeSizingView(const ViewInputs& inputs, f32 meshReach);
        // True when `now` differs from `then` by more than the two tolerances
        // above, or the layer's draw distance or mesh reach changed, or
        // `then` was never taken, or either holds a non-finite number (a
        // degenerate view is never trusted).
        [[nodiscard]] static bool SizingViewMoved(const SizingView& then, const SizingView& now);

        // What a view can survive, counted from the layer's spatial groups on
        // the CPU: the members of every group whose bounds pass the same
        // frustum and draw-distance test FoliageGroupCull.comp applies, and,
        // for the mesh region, of those whose bounds come within `meshReach`
        // of the distance origin (0 = no mesh region). An upper bound on what
        // the GPU keeps, because the per-instance test only ever removes
        // members of a surviving group. Taken when a slot is first created and
        // again whenever the view culling into it has moved since its last
        // estimate (SizingViewMoved, #1911) -- not every frame.
        struct SurvivorEstimate
        {
            u32 List = 0;
            u32 Mesh = 0;
        };
        [[nodiscard]] static SurvivorEstimate EstimateSurvivors(const FoliageInstanceRegistry& registry, u32 layerIndex,
                                                                const ViewInputs& inputs, f32 meshReach);

        // One layer's groups as the estimate needs them: built once per
        // registry generation, so a re-estimate walks only that layer's groups
        // (#1911) instead of every group of every layer.
        struct SizingGroup
        {
            BoundingBox LocalBounds;
            u32 Members = 0;
        };
        static void CollectSizingGroups(const FoliageInstanceRegistry& registry, u32 layerIndex, TArray<SizingGroup>& out);
        // The same count as the registry overload, from CollectSizingGroups' table.
        [[nodiscard]] static SurvivorEstimate EstimateSurvivors(std::span<const SizingGroup> groups,
                                                                const ViewInputs& inputs, f32 meshReach);

        // Size `view` for at least `listCapacity` all-survivor entries,
        // `meshCapacity` mesh-region entries and `groupCount` groups. Grow-only
        // per region. Returns true when the COMPACTED BUFFER was (re)created,
        // which is the caller's signal to rebuild the vertex arrays that stream
        // it. A recreated buffer also gets a fresh State, so its demand pair
        // starts at zero against the new capacities.
        bool EnsureViewCapacity(ViewResources& view, u32 listCapacity, u32 meshCapacity, u32 groupCount, u32 instanceCount) const;

        // Dispatch the two kernels. `sourceInstances` is the layer's full
        // instance stream. Returns false without dispatching when anything is
        // missing, so the caller can take the uncompacted path.
        bool Cull(const LayerResources& layer, ViewResources& view, RHI::ResourceHandle sourceInstances,
                  std::span<const Part> parts, const ViewInputs& inputs, bool emitStats,
                  // NOT defaulted: `= {}` needs LodInputs's default member
                  // initializers inside the enclosing class body, which Clang
                  // rejects (MSVC accepts it non-conformingly) — the same trap
                  // Renderer3D::DrawFoliageLayer's `impostor` parameter
                  // documents. Callers pass `LodInputs{}` for the identity.
                  const LodInputs& lod);

        // Artificially shrink the capacity the append bound-checks against, so
        // the overflow path can be exercised for real (issue #1235's fourth
        // criterion), exactly as GPUFrustumCuller::SetDebugOutputCapacity does
        // for the mesh cull. 0 = off, the only value production uses.
        //
        // It has to be a real truncation rather than a "pretend the flag fired"
        // switch: the criterion is that an overflowed buffer is BOUNDED and
        // EXPLICIT, and a faked flag would test the wiring between a bool and
        // the overlay instead of the thing that actually goes wrong. With this
        // knob the draw really renders fewer plants, FoliageCullDropped really
        // counts the ones refused, and FoliageCullOutput reports a condition
        // that really happened.
        void SetDebugOutputCapacity(u32 entries)
        {
            m_DebugOutputCapacity = entries;
        }

        [[nodiscard]] u32 GetDebugOutputCapacity() const
        {
            return m_DebugOutputCapacity;
        }

        // What one cull produced, read back to the CPU.
        //
        // A GPU -> CPU read, so it STALLS: this is for tests, the MCP inspector
        // and a one-off diagnostic, never for a per-frame consumer. The
        // per-frame numbers go through the GPUReadbackStats channel instead,
        // which is fenced and never blocks (Renderer/Debug/GPUReadbackStats.h).
        //
        // SourceRows is the half that makes identity checkable: entry i is the
        // instance-buffer ROW that landed in compacted slot i, and
        // FoliageInstanceRegistry::GetIdForBufferRow turns that into the
        // canonical FoliageInstanceId.
        struct Readback
        {
            u32 GroupsVisible = 0;
            u32 Visible = 0;   // passed the per-instance test
            u32 Reserved = 0;  // total card slots requested before the capacity cut
            u32 Submitted = 0; // what the indirect draw draws
            u32 MeshSubmitted = 0;
            // Lasting overflow evidence, including a mesh-only truncation
            // that leaves the all-survivor count unchanged.
            u32 ListDemand = 0;
            u32 MeshDemand = 0;
            TArray<u32> SourceRows;
            TArray<u32> MeshSourceRows;
            TArray<FoliageInstanceData> Compacted;
        };

        [[nodiscard]] bool ReadbackResult(const LayerResources& layer, const ViewResources& view,
                                          Readback& out) const;

        // Byte offset of part `index`'s command inside a ViewResources::DrawArgs
        // buffer, for DrawBoundElementsIndirect.
        [[nodiscard]] static constexpr u32 DrawArgsOffset(u32 index)
        {
            return index * kDrawArgsStride;
        }

      private:
        // One staged GPU -> CPU read for ReadbackResult (see StagedBufferReadback).
        [[nodiscard]] bool ReadStaged(RHI::ResourceHandle source, u32 offset, u32 size, void* dest) const;

        Ref<ComputeShader> m_GroupCullShader;
        // The group pass for a virtual-shadow-map clip level (#1580). Optional:
        // without it a clip level is culled like any view, and draws every
        // group in its frustum, which is correct and slower.
        Ref<ComputeShader> m_GroupCullVsmShader;
        bool m_WarnedVsmGroupCullUnavailable = false;
        Ref<ComputeShader> m_InstanceCullShader;
        Ref<ComputeShader> m_ScanCullBlocksShader;
        Ref<ComputeShader> m_ScatterCullShader;
        // Grow-only staging for ReadbackResult. Mutable because the read is a
        // const query of the cull's result; the staging buffer is scratch.
        mutable StagedBufferReadback m_Readback;
        bool m_Initialised = false;
        bool m_LoadFailed = false;
        u32 m_DebugOutputCapacity = 0;
    };

    // ── The two GPU-side headers, mirrored ────────────────────────────────────
    //
    // GLSL twin: OloEditor/assets/shaders/include/FoliageCullCommon.glsl. These
    // are std430 headers followed by a `uint` tail, so member ORDER is the
    // contract; FoliageGPUCullParityTest runs the real dispatch and would fail
    // on any drift, but the static_asserts below catch the cheap half at build
    // time.

    struct FoliageCullLayerHeader
    {
        u32 GroupCount = 0;
        u32 InstanceCount = 0;
        u32 RowGroupOffset = 0; // in uints, into the tail
        u32 Pad0 = 0;
        // FoliageBoundsProfile, field for field.
        f32 HalfExtentXZ = 0.5f;
        f32 HalfExtentXZHeightScaled = 0.0f;
        f32 MinY = 0.0f;
        f32 MaxY = 1.0f;
        f32 WindDisplacement = 0.0f;
        f32 InteractionDisplacement = 0.0f;
        f32 Pad1 = 0.0f;
        f32 Pad2 = 0.0f;
    };
    static_assert(sizeof(FoliageCullLayerHeader) == 48, "FoliageCullLayerHeader must match the std430 block");

    struct FoliageCullStateHeader
    {
        glm::vec4 Planes[6]{};
        glm::vec4 DistanceOrigin{ 0.0f }; // xyz = main view position, w = max distance
        u32 InstanceCount = 0;
        u32 GroupCount = 0;
        u32 OutputCapacity = 0;
        u32 PartCount = 0;
        u32 VisibleCount = 0;
        u32 ReserveCursor = 0;
        u32 GroupsVisible = 0;
        u32 SourceRowOffset = 0; // in uints, into the tail
        // 1 on the main view only -- see the s_EmitStats comment in
        // FoliageCullCommon.glsl for why the ratio counters cannot be summed
        // over the frame's five culls.
        u32 EmitStats = 0;
        // The mesh region (#1533): where in the compacted stream it starts (0 =
        // none; it is the view's list capacity when present, past every slot
        // the all-survivor list can use) and the pivot distance it admits up to.
        u32 MeshRegionBase = 0;
        f32 MeshReach = 0.0f;
        u32 ScratchOffset = 0; // packed row ranks and tile offsets in the state tail
        // Coverage-preserving density LOD (issue #1237), in exactly the two
        // lanes FoliageUBO::LodTransition0/1 carry and with the same packing —
        // FoliageLod::PackFlags for the first component. The cull drops a row
        // precisely when FoliageLod::EvaluateDensity says its alpha is 0, so a
        // plant the cull removed is one the draw would have drawn fully
        // transparent, never one that was still on screen. Both default to the
        // identity, so a layer with the feature off culls exactly as it did.
        glm::vec4 LodTransition0{ 0.0f, 30.0f, 80.0f, 0.25f };
        glm::vec4 LodTransition1{ 0.15f, 2.0f, 0.0f, 0.0f };
        // The mesh region's own size (#1581). It used to be the layer's
        // instance count by construction; it is now sized from the plants
        // within the mesh band's reach.
        u32 MeshCapacity = 0;
        // THE DEMAND PAIR (#1581): one more than the largest append index that
        // found the all-survivor list (or the mesh region) full, kept as a
        // running maximum over every cull into this State buffer since it was
        // created. 0 = never overflowed. The kernel writes it only on overflow
        // (atomicMax) and the CPU never seeds it: Cull() uploads the header
        // only up to here (kFoliageCullSeededHeaderBytes), so a later cull into
        // the same slot -- the shadow regions reuse slots within a frame --
        // cannot erase an earlier view's overflow before it is read back.
        u32 ListDemand = 0;
        u32 MeshDemand = 0;
        u32 Pad3 = 0;
        // A virtual-shadow-map clip level being culled for (#1580): its
        // math-flavour projection composed with the terrain transform, and
        // x = level + 1 (0 = not a clip level), yz = its page offset. Read by
        // FoliageGroupCullVsm.comp only -- see ViewInputs::VsmClipLevel. After
        // the demand pair, so #1581's part of the layout is untouched; Cull()
        // uploads this range separately (kFoliageCullVsmHeaderOffset).
        glm::mat4 VsmLocalToClip{ 1.0f };
        glm::ivec4 VsmLevel{ 0 };
    };
    static_assert(sizeof(FoliageCullStateHeader) == 288, "FoliageCullStateHeader must match the std430 block");
    // The part of the header the CPU writes for every cull: everything before
    // the demand pair.
    inline constexpr u32 kFoliageCullSeededHeaderBytes = static_cast<u32>(offsetof(FoliageCullStateHeader, ListDemand));
    static_assert(kFoliageCullSeededHeaderBytes == 196, "the demand pair must follow MeshCapacity");
    // The clip-level lanes (#1580), written after the demand pair for a
    // virtual-shadow-map clip level only.
    inline constexpr u32 kFoliageCullVsmHeaderOffset = static_cast<u32>(offsetof(FoliageCullStateHeader, VsmLocalToClip));
    static_assert(kFoliageCullVsmHeaderOffset == 208, "std430 puts the mat4 at 208, right after the demand pair");

    // One view slot's demand pair, as FoliageCullDemandReadback hands it back.
    struct FoliageCullDemand
    {
        u32 List = 0;
        u32 Mesh = 0;
    };
    static_assert(sizeof(FoliageCullDemand) == 8, "a demand pair is copied as two packed uints");

    // Raises a slot's pending grow to a read-back demand its current capacity
    // cannot hold (#1581). True when the pending grow rose: a new overflow,
    // whose frames drew the slot short. A capture taken before a grow carries
    // the old buffer's demand, which the grown slot already holds, and a
    // demand already pending (the pair is a running maximum, read back again
    // every poll) raises nothing.
    [[nodiscard]] inline bool RaisePendingGrow(u32& growList, u32& growMesh, const FoliageCullDemand& demand,
                                               const u32 listCapacity, const u32 meshCapacity)
    {
        bool raised = false;
        if (demand.List > listCapacity && demand.List > growList)
        {
            growList = demand.List;
            raised = true;
        }
        if (demand.Mesh > meshCapacity && demand.Mesh > growMesh)
        {
            growMesh = demand.Mesh;
            raised = true;
        }
        return raised;
    }

    // The non-stalling way a slot learns it overflowed (#1581).
    //
    // A fenced ring of tiny GPU -> CPU copies, the same shape as
    // GPUReadbackStats: Capture() copies each slot's demand pair out of its
    // State buffer into the next free DeviceToHost buffer and fences it; Poll()
    // reads only slots whose fence has ALREADY signalled -- a poll, never a
    // wait. GPUReadbackStats itself cannot carry it: its FoliageCullOutput flag
    // says that SOME cull overflowed, not which slot, and growing every slot on
    // it would undo what the sizing saves.
    //
    // Nothing is lost when the ring is full or a capture is skipped: the
    // demand pair is a running maximum that stays in the State buffer until the
    // slot grows, so the next capture still sees it.
    class FoliageCullDemandReadback
    {
      public:
        static constexpr u32 kRingSlots = 3;

        FoliageCullDemandReadback() = default;
        ~FoliageCullDemandReadback();
        FoliageCullDemandReadback(const FoliageCullDemandReadback&) = delete;
        FoliageCullDemandReadback& operator=(const FoliageCullDemandReadback&) = delete;
        FoliageCullDemandReadback(FoliageCullDemandReadback&&) = delete;
        FoliageCullDemandReadback& operator=(FoliageCullDemandReadback&&) = delete;

        // Entry i comes from states[i]'s demand pair; an invalid handle leaves
        // entry i out. False, copying nothing, when every ring slot is still in
        // flight (or there is nothing to copy).
        bool Capture(std::span<const RHI::ResourceHandle> states);

        // Retire every ring slot whose fence has signalled. `out` is resized to
        // the largest retired capture and holds, per entry, the maximum over
        // the retired slots (zero where none of them had the entry). False
        // when nothing retired.
        bool Poll(TArray<FoliageCullDemand>& out);

        [[nodiscard]] u32 GetSlotsInFlight() const;

        // Captures still in flight describe a layout the owner no longer has
        // (its layers were rebuilt): Poll retires them without returning their
        // pairs, which would otherwise grow whatever slot now sits at their
        // index. Nothing is lost: a slot that still overflows writes its
        // demand again.
        void DiscardInFlight();

        // Drop the staging buffers and fences. Call from the owner's teardown
        // as well as relying on the destructor -- see StagedBufferReadback::Release.
        void Release();

      private:
        struct Slot
        {
            RHI::ResourceHandle Buffer = RHI::NullResource;
            u64 Bytes = 0;
            u64 Fence = 0;
            TArray<u8> Valid;
            bool Pending = false;
            bool Discarded = false;
        };
        std::array<Slot, kRingSlots> m_Slots{};
        u32 m_Next = 0;
    };

    // One DrawElementsIndirectCommand as the kernels and both backends read it.
    struct FoliageCullDrawArgs
    {
        u32 Count = 0;
        u32 InstanceCount = 0;
        u32 FirstIndex = 0;
        u32 BaseVertex = 0;
        u32 BaseInstance = 0;
        // Past the command, so the draw never reads it: 1 when this part draws
        // the mesh region (#1533), the flag the instance kernel counts by.
        u32 MeshRegion = 0;
        u32 Pad1 = 0;
        u32 Pad2 = 0;
    };
    static_assert(sizeof(FoliageCullDrawArgs) == FoliageGPUCuller::kDrawArgsStride,
                  "the draw-args stride and the record must agree, or part N draws part N-1's range");
    // GPU resources are intrusive handles; scalar bounds and capacities have no self-address dependencies.
    template<>
    struct TIsTriviallyRelocatable<FoliageGPUCuller::LayerResources>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(FoliageGPUCuller::LayerResources::LayerBuffer)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::LayerResources::GroupCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::LayerResources::InstanceCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::LayerResources::LocalBounds)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::LayerResources::BuiltGeneration)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::LayerResources::RefusedForBuiltGeneration)>::Value;
    };

    template<>
    struct TIsTriviallyRelocatable<FoliageGPUCuller::ViewResources>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(FoliageGPUCuller::ViewResources::Compacted)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::ViewResources::State)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::ViewResources::DrawArgs)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::ViewResources::Capacity)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::ViewResources::ListCapacity)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::ViewResources::MeshCapacity)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::ViewResources::GroupCapacity)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::ViewResources::ScratchRows)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::ViewResources::PartCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageGPUCuller::ViewResources::Dispatched)>::Value;
    };
} // namespace OloEngine
