#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Debug/StagedBufferReadback.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Renderer/Shadow/FoliageShadowInvalidation.h"
#include "OloEngine/Terrain/Foliage/FoliageResidentTable.h"
#include "OloEngine/Terrain/Foliage/FoliageTreeTable.h"

#include <glm/glm.hpp>
#include <array>
#include <cstddef>
#include <span>

namespace OloEngine
{
    class ComputeShader;
    class StorageBuffer;
    class VertexBuffer;

    // The three levels a plant is drawn at, in stream order. Not FoliageLod's numbers, which
    // are what a draw tells its shaders.
    enum class EFoliageCullLevel : u32
    {
        Near = 0,
        Middle = 1,
        Picture = 2,
    };

    // The plant refs one (layer, level) draws, in stream order, read back from a cull.
    struct FFoliageCullRun
    {
        u32 Layer = 0;
        EFoliageCullLevel DrawnLevel = EFoliageCullLevel::Picture;
        TArray<u32> Refs;
    };
    template<>
    struct TIsTriviallyRelocatable<FFoliageCullRun>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(FFoliageCullRun::Layer)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FFoliageCullRun::DrawnLevel)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FFoliageCullRun::Refs)>::Value;
    };

    // @brief The GPU cull of a foliage system: one per view over every layer, feeding
    // indirect draws (issues #1235, #2092).
    //
    // ── What runs ────────────────────────────────────────────────────────────
    //
    // Five dispatches, whatever the number of species, kinds and mesh levels:
    //
    //   1. FoliageChunkCull    each chunk of up to 64 plants against the view
    //   2. FoliageChunkList    the visible chunks in table order; sizes 3 and 5
    //   3. FoliagePlantMark    each plant of a visible chunk: frustum, distance, thinning,
    //                          and which levels (near mesh, middle mesh, picture) draw it
    //   4. FoliageStreamScan   each chunk's place in the stream, and the draw commands
    //   5. FoliagePlantScatter 4-byte plant refs into the stream
    //
    // A chunk outside the view costs one box test and none of its plants is read. The stream
    // holds refs into the tree table (FoliageTreeTable.h), so no plant is copied, and one
    // stream serves every layer and level: each draw finds its run through BaseInstance.
    //
    // ── Why not GPUFrustumCuller ─────────────────────────────────────────────
    //
    // That one compacts 128-byte InstanceData into SSBO 15 with one bounding sphere for the
    // batch. Foliage has 16-byte plants with a bound of their own, two levels of culling, and
    // up to three draws a plant. What is shared is the submission path
    // (RendererAPI::DrawBoundElementsIndirect), the counters (GPUReadbackStats) and the
    // dispatch-local binding numbers.
    //
    // ── Order and identity ───────────────────────────────────────────────────
    //
    // Every slot is a prefix sum over the table, so a view that does not change draws the same
    // plants in the same order. A ref names its plant through
    // FFoliageTreeTable::GetLayerRow and FoliageInstanceRegistry::GetIdForBufferRow.
    class FoliageGPUCuller : public RefCounted
    {
      public:
        // The kernels, one set shared by every culler. Created at renderer init (#1901) so their
        // pipelines compile while a scene loads instead of on the draw thread in the
        // first frame foliage is culled. Returns how many of the kKernelCount are valid (the
        // clip-level variant included); an invalid one is created again on the next call.
        static constexpr u32 kKernelCount = 6;
        static u32 PreloadShaders();
        static void ReleaseSharedShaders();
        // The kernels this culler binds for a view that is not a clip level (null before
        // EnsureInitialised). A cached shadow cascade's static foliage is what they selected,
        // so ShadowRenderPass watches their reload revisions (#2091).
        [[nodiscard]] std::array<const ComputeShader*, 5> GetViewCullPrograms() const;

        // Stride of one draw command. 32 rather than the 20 bytes GL reads: the scan kernel keeps
        // what the command draws behind it.
        static constexpr u32 kDrawArgsStride = 32;
        [[nodiscard]] static constexpr u32 DrawArgsOffset(u32 index)
        {
            return index * kDrawArgsStride;
        }

        // Shadow views that get their own cull. FOUR, matching
        // ShaderBindingLayout::MAX_CSM_CASCADES, so the whole cascade set is
        // covered; a region with more views records in batches of this many.
        //
        // ONE SET OF BUFFERS PER VIEW, and that is not a nicety. Vulkan records
        // the shadow cascades in PARALLEL (ShadowRenderPass::RecordShadowRegion
        // -> RenderCommand::RecordParallel), and an object written by two items
        // of one region is a hard error there -- amendment (92) rule 6. Every cull
        // runs BEFORE the parallel region, and an item only READS its own slot.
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

        using Level = EFoliageCullLevel;

        // One draw of one layer: an index range and which run of the stream it draws.
        struct Part
        {
            u32 IndexCount = 0;
            u32 BaseIndex = 0;
            u32 Layer = 0;
            Level DrawnLevel = Level::Picture;
        };

        // How one layer is drawn in one view. GLSL: FoliageLayerView in FoliageCullCommon.glsl.
        // Distances are world metres from the MAIN eye.
        struct LayerView
        {
            f32 MaxDistance = -1.0f; // below 0: not in this view at all
            // A plant goes to the near mesh up to NearTo, to the middle mesh between MiddleFrom
            // and MiddleTo, to the picture from PictureFrom. The bands of the layer widened by
            // everything that can shift them for one plant (FoliageLod::MeshRegionReach and
            // MeshRegionStart), so a level gets every plant it owns a pixel of. A negative
            // upper limit is a level the view does not draw.
            f32 NearTo = -1.0f;
            f32 MiddleFrom = 0.0f;
            f32 MiddleTo = -1.0f;
            f32 PictureFrom = 0.0f;
            // Hold for an eye up to `metres` away from the one the cull measures from.
            void WidenBands(f32 metres)
            {
                if (NearTo >= 0.0f)
                    NearTo += metres;
                MiddleFrom -= metres;
                if (MiddleTo >= 0.0f)
                    MiddleTo += metres;
                PictureFrom -= metres;
            }
            // How far away a plant one metre tall is still drawn (FoliageLod::ScreenReach), 0 = no
            // limit. Not part of what a stream is sized for: it changes with the resolution, and
            // it only ever leaves plants out.
            f32 ScreenReach = 0.0f;
            f32 Pad0 = 0.0f;
            f32 Pad1 = 0.0f;
            // The two lanes FoliageUBO::LodTransition0/1 carry, so the cull thins exactly the
            // plants the draws would draw at alpha zero.
            glm::vec4 Transition0{ 0.0f, 30.0f, 80.0f, 0.25f };
            glm::vec4 Transition1{ 0.15f, 2.0f, 0.0f, 0.0f };
        };
        static_assert(sizeof(LayerView) == 64, "FoliageLayerView is 16 words");

        // The view being culled for. Everything TERRAIN-LOCAL: the plants
        // live there, so evaluating the test there needs no
        // per-plant transform and keeps the math precise far from the world
        // origin (#429). Build with FoliageRenderer::MakeCullInputs.
        struct ViewInputs
        {
            Frustum ViewFrustum;
            // The MAIN view's position, never the light's — see s_Eye in FoliageCullCommon.glsl.
            glm::vec3 DistanceOrigin{ 0.0f };
            // Terrain-local to world without the translation, and the least it stretches any
            // direction. The levels hand over by WORLD distance.
            glm::mat3 ToWorld{ 1.0f };
            f32 MinStretch = 1.0f;
            // A virtual-shadow-map clip level (#1580): -1 = not one. When set,
            // the chunk pass also rejects every chunk whose footprint in the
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
            // cards (FoliageRenderer decides per layer) gives every plant to its picture.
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

        // Per view slot.
        struct ViewResources
        {
            // The plant refs. A VertexBuffer rather than a
            // StorageBuffer: it is written by compute AND consumed as VAO stream
            // 1 by the draw, and both backends already allow that (GL: a buffer
            // is a buffer; Vulkan: VulkanVertexBuffer carries
            // VK_BUFFER_USAGE_STORAGE_BUFFER_BIT and BindStorageBuffer resolves
            // its device address).
            Ref<VertexBuffer> Stream;
            Ref<StorageBuffer> State;    // binding 18: view, counters, layers, chunk lists
            Ref<StorageBuffer> DrawArgs; // binding 17: one command per part
            u32 Capacity = 0;            // refs the stream holds
            u32 LayerCapacity = 0;       // what State's tail was laid out for
            u32 ChunkCapacity = 0;
            u32 PartCapacity = 0;
            u32 PartCount = 0; // parts the last cull wrote commands for

            [[nodiscard]] bool IsValid() const
            {
                return Stream != nullptr && State != nullptr && DrawArgs != nullptr;
            }
            [[nodiscard]] u64 GetGpuBytes() const;
        };

        FoliageGPUCuller() = default;

        // Load the cull kernels. Idempotent, and a failure is latched so a broken
        // shader costs one error line rather than one per frame.
        void EnsureInitialised();

        // False when the kernels could not be loaded, or the device cannot take a first
        // instance from an indirect command. The caller then submits every plant — a correct
        // frame, just an uncompacted one — and says so once. Never a silent fallback.
        [[nodiscard]] bool IsAvailable() const
        {
            return m_Initialised;
        }

        [[nodiscard]] bool LoadFailed() const
        {
            return m_LoadFailed;
        }

        // A buffer of plant refs with the layout every foliage vertex array streams, or null.
        [[nodiscard]] static Ref<VertexBuffer> CreateRefStream(u32 refs, const u32* data = nullptr);

        // Smallest stream, in refs (16 KB). A view that starts out
        // seeing nothing (a camera facing the sky) still gets a stream that a
        // small turn does not immediately overflow.
        static constexpr u32 kMinStreamCapacity = 4096;

        // The refs `plants` plants can need: a plant inside a hand-over is in two levels, and in
        // all three while the bands are widened (LayerView::WidenBands).
        [[nodiscard]] static constexpr u32 MostRefs(u32 plants)
        {
            return plants > ~0u / 3u ? ~0u : 3u * plants;
        }

        // The capacity a stream gets for `refs` expected refs: half
        // as much again (#1581). The estimate it is given is already an upper
        // bound for the view it was taken from, so the headroom is for the
        // NEXT views -- a turn or a step toward denser ground -- not for
        // estimator error; overflow and growth catch what it does not cover.
        // Never more than `most`, which no cull can exceed.
        [[nodiscard]] static constexpr u32 StreamCapacityFor(u32 refs, u32 most)
        {
            if (most == 0)
                return 0;
            const u64 withHeadroom = static_cast<u64>(refs) + static_cast<u64>(refs) / 2u;
            const u64 floored = withHeadroom > kMinStreamCapacity ? withHeadroom : kMinStreamCapacity;
            return static_cast<u32>(floored < most ? floored : most);
        }

        // The capacity a slot holding `capacity` must grow to BEFORE a view
        // whose estimate is `refs` culls into it, or 0 when it already
        // holds that view with a quarter to spare (#1911). The quarter is the
        // drift a view may make before SizingViewMoved asks for a new
        // estimate; the grow itself takes StreamCapacityFor's half, so a slot
        // that grew is not asked to grow again by the next small step.
        [[nodiscard]] static constexpr u32 PreemptiveCapacityFor(u32 refs, u32 capacity, u32 most)
        {
            if (most == 0)
                return 0;
            const u64 withMargin = static_cast<u64>(refs) + static_cast<u64>(refs) / 4u;
            const u64 needed = withMargin < most ? withMargin : most;
            if (capacity >= needed)
                return 0;
            const u32 target = StreamCapacityFor(refs, most);
            return target > capacity ? target : 0;
        }

        // The view a slot's estimate was last taken from (#1911). Each cull compares its view
        // with the one the slot was estimated for and re-estimates when it moved, so a
        // camera cut does not draw short until an overflow has come back through the
        // readback ring.
        struct SizingView
        {
            std::array<glm::vec4, 6> Planes{}; // frustum planes, (normal, distance), terrain-local
            glm::vec3 DistanceOrigin{ 0.0f };
            u64 LayersKey = 0; // the LayerViews' content: any change is another survivor set
            bool Valid = false;
        };

        // A view may move this far, or any frustum plane slide this far, before
        // the estimate taken for it is refreshed. In TERRAIN-LOCAL units on
        // purpose, like the plant spacing it is compared against: on a scaled
        // terrain both scale together, so the share of the survivors a step can
        // add -- a few per cent, far inside PreemptiveCapacityFor's quarter --
        // does not change with the scale.
        static constexpr f32 kSizingMoveMetres = 4.0f;
        // ...or any frustum plane turn by more than ~3 degrees (cos 3deg).
        static constexpr f32 kSizingTurnCos = 0.99863f;

        [[nodiscard]] static SizingView MakeSizingView(const ViewInputs& inputs, std::span<const LayerView> layers);
        // True when `now` differs from `then` by more than the two tolerances
        // above, or a layer's distances changed, or
        // `then` was never taken, or either holds a non-finite number (a
        // degenerate view is never trusted).
        [[nodiscard]] static bool SizingViewMoved(const SizingView& then, const SizingView& now);

        // How many refs a view can need, counted on the CPU from the table's sizing cells: the
        // plants of every cell whose box passes the chunk pass's own test, once more for those
        // within reach of a mesh. An upper bound on what the GPU writes. Taken when a slot is
        // created and whenever a view culling into it has moved since its last estimate.
        [[nodiscard]] static u32 EstimateRefs(const FFoliageTreeTable& table, const ViewInputs& inputs,
                                              std::span<const LayerView> layers);

        // Size `view` for `capacity` refs and this table and part list. The stream is
        // grow-only. Returns true when the STREAM was (re)created, which is the caller's
        // signal to rebuild the vertex arrays that read it. Check IsValid() afterwards.
        bool EnsureViewCapacity(ViewResources& view, u32 capacity, const FFoliageTreeTable& table, u32 partCount) const;

        // Dispatch the five kernels. `layers` is parallel to the table's layers. Returns false
        // without dispatching when anything is missing, so the caller can take the
        // uncompacted path.
        bool Cull(const FFoliageResidentTable& table, ViewResources& view, std::span<const Part> parts,
                  std::span<const LayerView> layers, const ViewInputs& inputs, bool emitStats);

        // Artificially shrink the capacity the stream is cut at, so
        // the overflow path can be exercised for real (issue #1235's fourth
        // criterion), exactly as GPUFrustumCuller::SetDebugOutputCapacity does
        // for the mesh cull. 0 = off, the only value production uses. A real truncation: the
        // draw really renders fewer plants, FoliageCullDropped really
        // counts the ones refused, and FoliageCullOutput reports a condition
        // that really happened.
        void SetDebugOutputCapacity(u32 refs)
        {
            m_DebugOutputCapacity = refs;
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
        struct Readback
        {
            u32 ChunksVisible = 0;
            u32 PlantsVisible = 0; // passed the per-plant test, whatever levels draw them
            u32 Wanted = 0;        // refs before the cut at the capacity
            u32 Demand = 0;        // the largest Wanted that did not fit, since the slot last grew
            // One per (layer, level) a draw names.
            TArray<FFoliageCullRun> Runs;

            [[nodiscard]] const FFoliageCullRun* Find(u32 layer, Level level) const;
            [[nodiscard]] u32 CountOf(u32 layer, Level level) const
            {
                const FFoliageCullRun* run = Find(layer, level);
                return run ? static_cast<u32>(run->Refs.Num()) : 0u;
            }
            // Different plants a layer draws: one inside a hand-over counts once.
            [[nodiscard]] u32 PlantsOf(u32 layer) const;
        };

        [[nodiscard]] bool ReadbackResult(const ViewResources& view, Readback& out) const;

      private:
        // One staged GPU -> CPU read for ReadbackResult (see StagedBufferReadback).
        [[nodiscard]] bool ReadStaged(RHI::ResourceHandle source, u32 offset, u32 size, void* dest) const;

        Ref<ComputeShader> m_ChunkCullShader;
        // The chunk pass for a virtual-shadow-map clip level (#1580). Optional:
        // without it a clip level is culled like any view, and draws every
        // chunk in its frustum, which is correct and slower.
        Ref<ComputeShader> m_ChunkCullVsmShader;
        bool m_WarnedVsmChunkCullUnavailable = false;
        Ref<ComputeShader> m_ChunkListShader;
        Ref<ComputeShader> m_PlantMarkShader;
        Ref<ComputeShader> m_StreamScanShader;
        Ref<ComputeShader> m_PlantScatterShader;
        // Grow-only staging for ReadbackResult. Mutable because the read is a
        // const query of the cull's result; the staging buffer is scratch.
        mutable StagedBufferReadback m_Readback;
        bool m_Initialised = false;
        bool m_LoadFailed = false;
        u32 m_DebugOutputCapacity = 0;
    };

    // The head of the state buffer. GLSL twin: FoliageCullState in FoliageCullCommon.glsl,
    // a std430 header followed by a `uint` tail, so member ORDER is the contract;
    // FoliageGPUCullEvidenceTest runs the real dispatch and would fail on any drift.
    struct FoliageCullStateHeader
    {
        glm::vec4 Planes[6]{};
        glm::vec4 Eye{ 0.0f }; // xyz = main eye, w = MinStretch
        glm::vec4 ToWorld[3]{};
        u32 ChunkCount = 0;
        u32 LayerCount = 0;
        u32 ArgCount = 0;
        u32 StreamCapacity = 0;
        // 1 on the main view only -- see the s_EmitStats comment.
        u32 EmitStats = 0;
        u32 LayerViewOffset = 0;
        u32 FlagOffset = 0;
        u32 ListOffset = 0;
        u32 MarkOffset = 0;
        u32 VisibleChunks = 0;
        u32 VisiblePlants = 0;
        u32 StreamWanted = 0;
        glm::uvec4 PlantDispatch{ 0u };
        // THE DEMAND (#1581): the largest StreamWanted that did not fit, as a running maximum over
        // every cull into this State buffer since it was created. 0 = never overflowed. The
        // kernel writes it only on overflow and the CPU never seeds it: Cull() uploads the
        // header only up to here (kFoliageCullSeededHeaderBytes), so a later cull into
        // the same slot -- the shadow regions reuse slots within a frame --
        // cannot erase an earlier view's overflow before it is read back.
        u32 StreamDemand = 0;
        u32 Pad0 = 0;
        u32 Pad1 = 0;
        u32 Pad2 = 0;
        // Read by FoliageChunkCullVsm.comp only -- see ViewInputs::VsmClipLevel. Uploaded for a
        // clip level only (kFoliageCullVsmHeaderOffset).
        glm::mat4 VsmLocalToClip{ 1.0f };
        glm::ivec4 VsmLevel{ 0 };
    };
    static_assert(sizeof(FoliageCullStateHeader) == 320, "FoliageCullStateHeader must match the std430 block");
    inline constexpr u32 kFoliageCullDispatchOffset = static_cast<u32>(offsetof(FoliageCullStateHeader, PlantDispatch));
    static_assert(kFoliageCullDispatchOffset == 208, "std430 puts the dispatch size at 208, a multiple of 16");
    // The part of the header the CPU writes for every cull: everything before the demand.
    inline constexpr u32 kFoliageCullSeededHeaderBytes = static_cast<u32>(offsetof(FoliageCullStateHeader, StreamDemand));
    static_assert(kFoliageCullSeededHeaderBytes == 224, "the demand must follow the dispatch size");
    inline constexpr u32 kFoliageCullVsmHeaderOffset = static_cast<u32>(offsetof(FoliageCullStateHeader, VsmLocalToClip));
    static_assert(kFoliageCullVsmHeaderOffset == 240, "std430 puts the mat4 right after the demand's row");

    // Raises a slot's pending grow to a read-back demand its current capacity
    // cannot hold (#1581). True when the pending grow rose: a new overflow,
    // whose frames drew the slot short. A capture taken before a grow carries
    // the old buffer's demand, which the grown slot already holds, and a
    // demand already pending (it is a running maximum, read back again
    // every poll) raises nothing.
    [[nodiscard]] inline bool RaisePendingGrow(u32& grow, const u32 demand, const u32 capacity)
    {
        if (demand <= capacity || demand <= grow)
            return false;
        grow = demand;
        return true;
    }

    // The non-stalling way a slot learns it overflowed (#1581).
    //
    // A fenced ring of tiny GPU -> CPU copies, the same shape as
    // GPUReadbackStats: Capture() copies each slot's demand out of its
    // State buffer into the next free DeviceToHost buffer and fences it; Poll()
    // reads only slots whose fence has ALREADY signalled -- a poll, never a
    // wait. GPUReadbackStats itself cannot carry it: its FoliageCullOutput flag
    // says that SOME cull overflowed, not which slot, and growing every slot on
    // it would undo what the sizing saves.
    //
    // Nothing is lost when the ring is full or a capture is skipped: the
    // demand is a running maximum that stays in the State buffer until the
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

        // Entry i comes from states[i]'s demand; an invalid handle leaves
        // entry i out. False, copying nothing, when every ring slot is still in
        // flight (or there is nothing to copy).
        bool Capture(std::span<const RHI::ResourceHandle> states);

        // Retire every ring slot whose fence has signalled. `out` is resized to
        // the largest retired capture and holds, per entry, the maximum over
        // the retired slots (zero where none of them had the entry). False
        // when nothing retired.
        bool Poll(TArray<u32>& out);

        [[nodiscard]] u32 GetSlotsInFlight() const;

        // Captures still in flight describe plants the owner no longer has: Poll retires them
        // without returning their demand, which would otherwise grow a slot for a forest
        // that is gone. Nothing is lost: a slot that still overflows writes its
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

    // One DrawElementsIndirectCommand as the scan kernel and both backends read it.
    struct FoliageCullDrawArgs
    {
        u32 Count = 0;
        u32 InstanceCount = 0;
        u32 FirstIndex = 0;
        u32 BaseVertex = 0;
        u32 BaseInstance = 0;
        // Past the command, so the draw never reads them: which run of the stream it is.
        u32 Layer = 0;
        u32 Level = 0;
        u32 Pad0 = 0;
    };
    static_assert(sizeof(FoliageCullDrawArgs) == FoliageGPUCuller::kDrawArgsStride,
                  "the draw-args stride and the record must agree, or part N draws part N-1's range");
} // namespace OloEngine
