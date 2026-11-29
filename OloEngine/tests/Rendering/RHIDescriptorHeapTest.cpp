// OLO_TEST_LAYER: plumbing
// =============================================================================
// RHIDescriptorHeapTest.cpp
//
// Contract tests for the view registry + descriptor heap (issue #691,
// ADR 0011 §1.1 / §1.2 / §1.2a).
//
// THE TESTS THAT JUSTIFY THE DESIGN, in the order they matter:
//
//   1. `RecycledSlotWithStaleGenerationIsRejected` — the heap recycles slot
//      indices, so a bare u32 offset cannot tell a live view from a dead one.
//      This is the direct sibling of RHIResourceRegistryTest's test of the same
//      name one level down, and if it is ever weakened the generation on
//      ViewHandle buys nothing.
//   2. `TransientOffsetGoesStaleAtTheFrameBoundary` — ADR 0011 §1.2's
//      "never stored across a use" is a RULE nobody can enforce by review. This
//      makes breaking it detectable.
//   3. `AliasedResourceHoldsTwoOffsetsInOneFrame` — the property the whole
//      per-frame ring exists to produce. Under RenderGraph::WriteNewVersion one
//      physical object legitimately has two offsets; that is correct, and the
//      alternative (persistent transient slots) would need one rewritten
//      mid-frame, which is the stale-read archetype
//      docs/agent-rules/render-graph-transient-aliasing.md is about.
//   4. `OneResourceTwoViewsTwoOffsets` — the one-to-many relationship that
//      makes ViewHandle a separate type from ResourceHandle at all.
//
// These are pure CPU tests. The heap stores opaque u64 descriptors and reaches
// the device only through IDescriptorHeapBackend, so a recording fake lets the
// whole contract run headless with no GL context — which is deliberate: the
// bugs this layer exists to prevent are lifetime bugs, not driver bugs.
// =============================================================================

#include "OloEnginePCH.h"

#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "OloEngine/Renderer/RHI/RHIResourceRegistry.h"

#include <gtest/gtest.h>

#include <optional>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        // A recording backend. Hands out a distinct, non-zero descriptor per
        // acquire so a test can tell "the heap re-fetched" from "the heap reused
        // a cached value" — the distinction InvalidateResource turns on.
        class FakeHeapBackend final : public RHI::IDescriptorHeapBackend
        {
          public:
            bool Supported = true;
            // Set to make the next acquire fail, so the "backend could not
            // realise this view" path is exercised rather than assumed.
            bool FailNextAcquire = false;

            u64 NextDescriptor = 100u;
            u32 Acquires = 0u;
            u32 Releases = 0u;
            u32 Uploads = 0u;
            u32 Binds = 0u;
            std::vector<u64> LastUpload;
            u32 LastUploadFirstSlot = 0u;

            [[nodiscard]] auto IsBindlessSupported() const -> bool override
            {
                return Supported;
            }

            // Every view the heap asked this backend to realise, in order. Lets a
            // test assert on WHAT was asked for rather than only on how often —
            // which is the only way to catch a storage view that reached the
            // backend describing the wrong mip, layer or format.
            std::vector<RHI::ViewDesc> AcquiredViews;
            u32 StorageAcquires = 0u;
            u32 StorageReleases = 0u;

            [[nodiscard]] auto AcquireDescriptor(RHI::ResourceHandle, const RHI::ViewDesc& view,
                                                 const RHI::SamplerDesc&) -> u64 override
            {
                ++Acquires;
                if (view.Usage == RHI::ViewUsage::Storage)
                {
                    ++StorageAcquires;
                }
                AcquiredViews.push_back(view);
                if (FailNextAcquire)
                {
                    FailNextAcquire = false;
                    return 0u;
                }
                return NextDescriptor++;
            }

            void ReleaseDescriptor(u64 descriptor, RHI::ViewUsage usage) override
            {
                if (descriptor != 0u)
                {
                    ++Releases;
                    if (usage == RHI::ViewUsage::Storage)
                    {
                        ++StorageReleases;
                    }
                }
            }

            void UploadSlots(u32 firstSlot, const u64* descriptors, u32 count) override
            {
                ++Uploads;
                LastUploadFirstSlot = firstSlot;
                LastUpload.assign(descriptors, descriptors + count);
            }

            void BindHeap() override
            {
                ++Binds;
            }

            // Distinctive non-zero values, deliberately. Zero would let a test
            // that meant "the slot holds the null descriptor" pass equally when
            // the slot was simply never written — and the two must DIFFER, or a
            // storage slot poisoned with the sampler null would look correct.
            static constexpr u64 kNull = 0xD15AB1EDu;
            static constexpr u64 kNullImage = 0xDEADFA11u;
            // One sentinel per SAMPLER TYPE, and they differ for the same reason
            // the two above do: a cube slot seeded with the 2D null would look
            // correct to any test that only asks "is this a null", which is
            // precisely the bug the typed nulls exist to remove (issue #691).
            static constexpr u64 kNullCube = 0xC0BEC0BEu;
            static constexpr u64 kNullArray = 0xA55A4A55u;
            static constexpr u64 kNullArrayShadow = 0x5AD05AD0u;
            // A distinct sentinel per storage FORMAT, so a poison that picked the
            // wrong one is visible rather than merely plausible.
            [[nodiscard]] static auto StorageSentinel(RHI::Format format) -> u64
            {
                switch (format)
                {
                    case RHI::Format::RGBA32Float:
                        return 0xF32Fu;
                    case RHI::Format::R8UNorm:
                        return 0xF008u;
                    case RHI::Format::RGBA16Float:
                        return 0xF16Fu;
                    // SRGB shares the RGBA8 null, exactly as
                    // RHI::NullOffsetForStorageFormat folds it. If these two ever
                    // disagree, an SRGB view resolves to one format's OFFSET and
                    // poisons with another format's DESCRIPTOR.
                    case RHI::Format::RGBA8SRGB:
                    case RHI::Format::RGBA8UNorm:
                        return 0xF8A8u;
                    case RHI::Format::R32UInt:
                        return 0xF321u;
                    default:
                        return kNullImage;
                }
            }

            [[nodiscard]] auto NullStorageDescriptor(RHI::Format format) const -> u64 override
            {
                return StorageSentinel(format);
            }

            [[nodiscard]] auto NullDescriptor(RHI::ViewUsage usage, RHI::NullSamplerKind kind) const
                -> u64 override
            {
                if (usage == RHI::ViewUsage::Storage)
                {
                    return kNullImage;
                }
                switch (kind)
                {
                    case RHI::NullSamplerKind::Cube:
                        return kNullCube;
                    case RHI::NullSamplerKind::Texture2DArray:
                        return kNullArray;
                    case RHI::NullSamplerKind::Texture2DArrayShadow:
                        return kNullArrayShadow;
                    case RHI::NullSamplerKind::Texture2D:
                    default:
                        return kNull;
                }
            }
        };

        // Registers a real resource identity so the heap's liveness check has
        // something true to check. Deliberately uses the real registry rather
        // than a fake: the heap's contract is "a view of a dead resource does
        // not produce an offset", and faking the registry would test the fake.
        [[nodiscard]] RHI::ResourceHandle MakeResource(u64 native)
        {
            return RHI::ResourceRegistry::Get().Register(RHI::ResourceKind::Texture, native, RHI::Backend::OpenGL);
        }

        // THIS FIXTURE OWNS PROCESS-WIDE STATE, and must hand it back.
        //
        // `DescriptorHeap::Get()` is a singleton the whole renderer binds through.
        // Standing a fake one up over it is fine; leaving it SHUT DOWN is not, and
        // the damage is invisible here — every test in this file passes either way,
        // because they all drive the heap directly.
        //
        // What breaks is later, elsewhere. A shader's bindless-or-not variant is
        // decided at COMPILE time and cached; the heap being switched off afterwards
        // does not rebuild those programs, it just stops the binding seam publishing
        // the offsets they still read. So every already-compiled bindless program in
        // the rest of the run samples a table nobody updates.
        //
        // That is not hypothetical: with `OLO_RHI_BINDLESS=1`, leaving the heap down
        // here took out six visual-evidence suites (Fog, VolumetricFog, ContactShadow,
        // EASU, SSAO, GTAO) — every one of which runs after this file and passes in
        // isolation. Tests that pass alone and fail in the suite are the signature;
        // the failing SET even moves when test order moves, which is what makes this
        // read as N independent bugs instead of one.
        struct HeapFixture : ::testing::Test
        {
            FakeHeapBackend Backend;

            // The engine's own heap, captured before we displace it.
            RHI::IDescriptorHeapBackend* EngineBackend = nullptr;
            RHI::HeapDesc EngineDesc;
            bool EngineHeapWasEnabled = false;

            void SetUp() override
            {
                EngineBackend = RHI::DescriptorHeap::Get().GetBackend();
                EngineDesc = RHI::DescriptorHeap::Get().GetDesc();
                EngineHeapWasEnabled = RHI::DescriptorHeap::Get().IsEnabled();
            }

            // `persistent` is the count of ALLOCATABLE slots, not the raw capacity.
            //
            // It used to be the capacity, which quietly meant "capacity minus
            // however many slots are reserved" — and that number changed when the
            // typed sampler nulls took reserved slots 2..4 (issue #691).
            // Every test then lost three allocations it thought it had, and the two
            // that allocate six views failed on the fourth with an invalid handle:
            // a real regression signal pointing at the wrong thing entirely. Adding
            // the reserved count here keeps each test's stated intent — "give me
            // eight slots I can allocate" — true across any future reservation.
            void SetUpHeap(u32 persistent = 8u, u32 transient = 4u, bool poison = false, u32 frames = 1u)
            {
                RHI::HeapDesc desc;
                desc.ResourceSlotCapacity = RHI::kFirstAllocatableHeapSlot + persistent;
                desc.SamplerSlotCapacity = 8u;
                desc.FrameTransientRingSlots = transient;
                desc.FrameTransientRingFrames = frames;
                desc.PoisonOnFree = poison;

                RHI::DescriptorHeap::Get().Initialize(desc, &Backend);
                // The environment defaults the toggle OFF (that is what keeps a
                // machine without the extension on the old path), so every test
                // turns it on explicitly. A test that forgot would silently get
                // null handles everywhere and pass its negative assertions.
                RHI::DescriptorHeap::Get().SetEnabled(true);
                ASSERT_TRUE(RHI::DescriptorHeap::Get().IsEnabled())
                    << "The fake backend reports support, so the toggle must take.";
            }

            void TearDown() override
            {
                // Drop the fake FIRST — `Backend` is a member and is about to be
                // destroyed, so the singleton must stop pointing at it either way.
                RHI::DescriptorHeap::Get().Shutdown();
                RestoreProcessHeap();
            }

            // Put the engine's heap back exactly as it was found, so the rest of
            // the run sees the state it would have seen had this file never run.
            //
            // Restores the ENABLED FLAG rather than forcing it on: when the
            // environment did not ask for bindless, the engine's heap is
            // deliberately down, and switching it on here would push unrelated
            // tests onto a path their goldens were never captured against.
            void RestoreProcessHeap()
            {
                if (EngineBackend == nullptr)
                {
                    // No engine heap to restore — a headless run with no GL
                    // context never built one, and Initialize(nullptr) would just
                    // manufacture a broken one.
                    return;
                }

                RHI::DescriptorHeap::Get().Initialize(EngineDesc, EngineBackend);
                RHI::DescriptorHeap::Get().SetEnabled(EngineHeapWasEnabled);
            }
        };
    } // namespace

    // -------------------------------------------------------------------------
    // 1. Generation validation — the reason ViewHandle is not a bare u32.
    // -------------------------------------------------------------------------
    TEST_F(HeapFixture, RecycledSlotWithStaleGenerationIsRejected)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle first = MakeResource(11u);
        const RHI::ViewHandle viewA = heap.CreateView(first, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                      RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(viewA.IsValid());
        const RHI::HeapOffset offsetA = heap.OffsetOf(viewA);
        ASSERT_TRUE(offsetA.IsValid());

        heap.DestroyView(viewA);

        // The freed slot goes back on the freelist, so the very next persistent
        // view takes the SAME index. That is the collision a raw offset cannot
        // see — and the whole point is that it is not merely unlikely here, it
        // is guaranteed by the allocator.
        const RHI::ResourceHandle second = MakeResource(22u);
        const RHI::ViewHandle viewB = heap.CreateView(second, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                      RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(viewB.IsValid());
        EXPECT_EQ(viewB.Index, viewA.Index) << "The allocator must actually recycle, or this test proves nothing.";
        EXPECT_NE(viewB.Generation, viewA.Generation);

        // The stale handle must not resolve, even though its INDEX is now a
        // perfectly valid live slot.
        EXPECT_FALSE(heap.OffsetOf(viewA).IsValid());
        EXPECT_FALSE(heap.IsLive(viewA));
        EXPECT_TRUE(heap.OffsetOf(viewB).IsValid());
    }

    // -------------------------------------------------------------------------
    // 2. The frame-transient rule, made enforceable.
    // -------------------------------------------------------------------------
    TEST_F(HeapFixture, TransientOffsetGoesStaleAtTheFrameBoundary)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(33u);
        const RHI::ViewHandle view = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                     RHI::HeapSlotLifetime::FrameTransient);
        ASSERT_TRUE(view.IsValid());
        ASSERT_TRUE(heap.OffsetOf(view).IsValid());
        EXPECT_EQ(heap.LifetimeOf(view), RHI::HeapSlotLifetime::FrameTransient);

        heap.ResetFrameTransients();

        // ADR 0011 §1.2 says a transient offset "held past the point of write is
        // ALREADY stale — not 'might go stale'". Nothing can enforce that by
        // review; this makes it a detectable, cheap CPU-side failure instead of
        // a sample from whatever inherits the ring slot next frame.
        EXPECT_FALSE(heap.OffsetOf(view).IsValid());
        EXPECT_FALSE(heap.IsLive(view));
    }

    TEST_F(HeapFixture, TransientRingReusesTheSameSlotsEveryFrame)
    {
        SetUpHeap(/*persistent*/ 8u, /*transient*/ 4u);
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(44u);

        const RHI::ViewHandle frame1 = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                       RHI::HeapSlotLifetime::FrameTransient);
        heap.ResetFrameTransients();
        const RHI::ViewHandle frame2 = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                       RHI::HeapSlotLifetime::FrameTransient);

        ASSERT_TRUE(frame1.IsValid());
        ASSERT_TRUE(frame2.IsValid());
        // A ring, not a freelist: the cursor resets, so frame N and frame N+1
        // hand out the same indices in the same order. That determinism is what
        // makes a heap capture comparable between frames.
        EXPECT_EQ(frame1.Index, frame2.Index);
        EXPECT_NE(frame1.Generation, frame2.Generation);
    }

    TEST_F(HeapFixture, TransientRingAlternatesBetweenFramesInFlight)
    {
        // Issue #1198. The heap publishes descriptors in place into one live
        // table, and a frame's transient slots may still be indexed by that
        // frame's GPU work when the CPU starts the next one — on Vulkan two
        // frames are in flight, and the async-compute batch runs behind the
        // graphics queue. Rewriting a slot under a running dispatch (a storage
        // image last frame, a sampled view this frame — or the poison) is a
        // device fault. So with FrameTransientRingFrames == 2 consecutive
        // frames take different sub-rings, a frame's views still go stale
        // immediately, and its poison is published one lap later.
        SetUpHeap(/*persistent*/ 8u, /*transient*/ 4u, /*poison*/ true, /*frames*/ 2u);
        auto& heap = RHI::DescriptorHeap::Get();
        const RHI::ResourceHandle resource = MakeResource(45u);
        const auto publishedAt = [this](const u32 slot) -> std::optional<u64>
        {
            if (slot < Backend.LastUploadFirstSlot || slot - Backend.LastUploadFirstSlot >= Backend.LastUpload.size())
                return std::nullopt;
            return Backend.LastUpload[slot - Backend.LastUploadFirstSlot];
        };

        const RHI::ViewHandle frame1 = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                       RHI::HeapSlotLifetime::FrameTransient);
        ASSERT_TRUE(frame1.IsValid());
        const u32 slot1 = heap.OffsetOf(frame1).Value;
        heap.Flush();
        ASSERT_TRUE(publishedAt(slot1).has_value());
        ASSERT_NE(*publishedAt(slot1), FakeHeapBackend::kNull) << "frame 1's descriptor was published";

        heap.ResetFrameTransients(); // frame 1 ends on the CPU; its GPU work may still run
        EXPECT_FALSE(heap.OffsetOf(frame1).IsValid()) << "stale immediately, exactly as with one ring";
        const u32 uploadsAfterFrame1 = Backend.Uploads;
        heap.Flush();
        EXPECT_EQ(Backend.Uploads, uploadsAfterFrame1)
            << "nothing may be rewritten in frame 1's sub-ring while frame 1 can still be executing — not even poison";

        const RHI::ViewHandle frame2 = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                       RHI::HeapSlotLifetime::FrameTransient);
        ASSERT_TRUE(frame2.IsValid());
        EXPECT_NE(frame2.Index, frame1.Index) << "the next frame allocates from the other sub-ring";

        heap.ResetFrameTransients(); // frame 2 ends; frame 1 has retired by the fence contract
        heap.Flush();
        ASSERT_TRUE(publishedAt(slot1).has_value()) << "the deferred poison must be in the published range";
        EXPECT_EQ(*publishedAt(slot1), FakeHeapBackend::kNull) << "frame 1's poison lands one lap later";
        EXPECT_GE(heap.GetStats().SlotsPoisoned, 1u);

        const RHI::ViewHandle frame3 = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                       RHI::HeapSlotLifetime::FrameTransient);
        ASSERT_TRUE(frame3.IsValid());
        EXPECT_EQ(frame3.Index, frame1.Index) << "a lap later the same slots come around, in the same order";
        EXPECT_NE(frame3.Generation, frame1.Generation);
    }

    // Issue #1352, ADR 0026. One frame of the backend can execute several
    // render graphs, one per scene view, and each asks for a frame reset when
    // it has executed. The ring has one sub-ring per frame IN FLIGHT: advancing
    // it per graph would hand the next frame the sub-ring this frame's first
    // view still indexes. Held, a reset is remembered: the views of the frame
    // stay live and keep their slots, later views allocate after them in the
    // same sub-ring, and releasing the hold performs exactly one reset.
    TEST_F(HeapFixture, AHeldFrameResetKeepsTheFramesViewsAndAdvancesTheRingOnce)
    {
        SetUpHeap(/*persistent*/ 8u, /*transient*/ 4u, /*poison*/ true, /*frames*/ 2u);
        auto& heap = RHI::DescriptorHeap::Get();
        const RHI::ResourceHandle resource = MakeResource(46u);

        // The control: unheld, the second "graph" of a frame takes the OTHER
        // sub-ring and the first one's view is already stale.
        const RHI::ViewHandle unheldFirst = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                            RHI::HeapSlotLifetime::FrameTransient);
        heap.ResetFrameTransients();
        const RHI::ViewHandle unheldSecond = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                             RHI::HeapSlotLifetime::FrameTransient);
        ASSERT_TRUE(unheldFirst.IsValid() && unheldSecond.IsValid());
        EXPECT_FALSE(heap.IsLive(unheldFirst));
        const u32 subRingSlots = 4u;
        EXPECT_NE(unheldFirst.Index / subRingSlots, unheldSecond.Index / subRingSlots)
            << "without a hold each reset advances the ring: the control this test's claim is measured against";
        heap.ResetFrameTransients();

        // One bracketed frame, two views.
        heap.HoldFrameTransientReset(true);
        const RHI::ViewHandle firstView = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                          RHI::HeapSlotLifetime::FrameTransient);
        ASSERT_TRUE(firstView.IsValid());
        heap.ResetFrameTransients(); // the first view's graph has executed
        EXPECT_TRUE(heap.IsLive(firstView)) << "a held reset retired a view the frame's commands still index";
        const RHI::ViewHandle secondView = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                           RHI::HeapSlotLifetime::FrameTransient);
        ASSERT_TRUE(secondView.IsValid());
        EXPECT_NE(secondView.Index, firstView.Index) << "the second view was handed the first view's slot";
        EXPECT_EQ(secondView.Index / subRingSlots, firstView.Index / subRingSlots)
            << "the second view of a frame allocates in the frame's own sub-ring";
        heap.ResetFrameTransients(); // the second view's graph has executed
        EXPECT_TRUE(heap.IsLive(firstView));
        EXPECT_TRUE(heap.IsLive(secondView));

        heap.HoldFrameTransientReset(false); // the frame closes: one reset for both
        EXPECT_FALSE(heap.IsLive(firstView));
        EXPECT_FALSE(heap.IsLive(secondView));
        const RHI::ViewHandle nextFrame = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                          RHI::HeapSlotLifetime::FrameTransient);
        ASSERT_TRUE(nextFrame.IsValid());
        EXPECT_NE(nextFrame.Index / subRingSlots, firstView.Index / subRingSlots)
            << "the ring advanced by one sub-ring for the whole frame, not by two";

        // A hold with no reset asked for performs none when it is released.
        heap.HoldFrameTransientReset(true);
        heap.HoldFrameTransientReset(false);
        EXPECT_TRUE(heap.IsLive(nextFrame)) << "releasing a hold nobody reset under still reset the frame";
    }

    // What the hold costs, and the limit it implies: the graphs of a held frame
    // share one sub-ring, so a frame carries as many transient views as the
    // sub-ring holds, whatever the number of scene views. Running out falls
    // back like any overflow and is counted apart, so a frame that renders too
    // many views is told from a ring that is too small for one.
    TEST_F(HeapFixture, AnOverflowUnderAHoldIsCountedAsTheFramesViewLimit)
    {
        SetUpHeap(/*persistent*/ 8u, /*transient*/ 2u, /*poison*/ true, /*frames*/ 2u);
        auto& heap = RHI::DescriptorHeap::Get();
        const RHI::ResourceHandle resource = MakeResource(47u);

        // The control: one graph per frame overflows the ordinary way.
        EXPECT_TRUE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());
        EXPECT_TRUE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());
        EXPECT_FALSE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());
        EXPECT_EQ(heap.GetStats().TransientOverflows, 1u);
        EXPECT_EQ(heap.GetStats().TransientOverflowsHeld, 0u);
        heap.ResetFrameTransients();

        // Two graphs of one held frame, one view each fits; a third does not.
        heap.HoldFrameTransientReset(true);
        EXPECT_TRUE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());
        heap.ResetFrameTransients();
        EXPECT_TRUE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());
        heap.ResetFrameTransients();
        EXPECT_FALSE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid())
            << "a third graph's view found room in a two-slot sub-ring two graphs already filled";
        EXPECT_EQ(heap.GetStats().TransientOverflows, 2u);
        EXPECT_EQ(heap.GetStats().TransientOverflowsHeld, 1u);
        heap.HoldFrameTransientReset(false);

        // The frame after it has the whole sub-ring again.
        EXPECT_TRUE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());
        EXPECT_TRUE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());
    }

    // A heap with one sub-ring has no ring to advance: a hold defers nothing,
    // each graph's reset is performed when it is asked for, and every graph of
    // the frame has the whole ring. Deferring there would only make the frame's
    // views share its slots.
    TEST_F(HeapFixture, AHoldOnASingleSubRingDefersNothing)
    {
        SetUpHeap(/*persistent*/ 8u, /*transient*/ 2u, /*poison*/ true, /*frames*/ 1u);
        auto& heap = RHI::DescriptorHeap::Get();
        const RHI::ResourceHandle resource = MakeResource(48u);

        heap.HoldFrameTransientReset(true);
        const RHI::ViewHandle firstA = heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient);
        const RHI::ViewHandle firstB = heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient);
        ASSERT_TRUE(firstA.IsValid() && firstB.IsValid());
        heap.ResetFrameTransients(); // the first view's graph has executed
        EXPECT_FALSE(heap.IsLive(firstA)) << "a single-ring heap deferred a reset it has no reason to hold";
        // The second graph of the frame has both slots, not none.
        EXPECT_TRUE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());
        EXPECT_TRUE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());
        EXPECT_EQ(heap.GetStats().TransientOverflows, 0u);
        heap.ResetFrameTransients();
        heap.HoldFrameTransientReset(false);
        EXPECT_EQ(heap.GetStats().TransientOverflowsHeld, 0u);
    }

    // A backend's recorded frame does not end with the renderer's frame: the
    // Vulkan display encode (#1353) draws after it, mints a view and
    // publishes the heap. With the ring advanced by then, that view lands in
    // the sub-ring of the frame submitted just before, which only the NEXT
    // frame's fence wait proves retired, and the publish writes that frame's
    // deferred poison under its running commands. The backend holds the reset
    // across its recording; the renderer's hold releasing inside it performs
    // nothing.
    TEST_F(HeapFixture, ABackendFrameHoldKeepsTheRingUntilTheRecordingEnds)
    {
        SetUpHeap(/*persistent*/ 8u, /*transient*/ 4u, /*poison*/ true, /*frames*/ 2u);
        auto& heap = RHI::DescriptorHeap::Get();
        const RHI::ResourceHandle resource = MakeResource(49u);
        using Holder = RHI::DescriptorHeap::FrameResetHolder;
        const u32 subRingSlots = 4u;
        const auto mint = [&heap, resource]
        { return heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{}, RHI::HeapSlotLifetime::FrameTransient); };

        // The control, without the backend's hold: the frame before published a
        // view, this frame's graph resets when it has executed, and the draw
        // recorded after it is handed the earlier frame's slot and rewrites it.
        const RHI::ViewHandle frameBefore = mint();
        ASSERT_TRUE(frameBefore.IsValid());
        heap.Flush();
        heap.ResetFrameTransients();
        heap.HoldFrameTransientReset(true); // Renderer3D::BeginFrame
        ASSERT_TRUE(mint().IsValid());
        heap.ResetFrameTransients();         // the graph has executed
        heap.HoldFrameTransientReset(false); // Renderer3D::EndFrame
        u32 uploads = Backend.Uploads;
        const RHI::ViewHandle lateUnheld = mint();
        heap.Flush();
        ASSERT_TRUE(lateUnheld.IsValid());
        EXPECT_EQ(lateUnheld.Index, frameBefore.Index)
            << "the control no longer reproduces the fault this test's claim is measured against";
        EXPECT_GT(Backend.Uploads, uploads);
        heap.ResetFrameTransients();

        // The same frame inside a backend recording.
        const RHI::ViewHandle previousFrame = mint();
        ASSERT_TRUE(previousFrame.IsValid());
        heap.Flush();
        heap.ResetFrameTransients();

        heap.HoldFrameTransientReset(true, Holder::BackendFrame); // the recording begins
        heap.HoldFrameTransientReset(true);                       // Renderer3D::BeginFrame
        const RHI::ViewHandle graphView = mint();
        ASSERT_TRUE(graphView.IsValid());
        heap.Flush();
        heap.ResetFrameTransients();         // the graph has executed
        heap.HoldFrameTransientReset(false); // Renderer3D::EndFrame
        EXPECT_TRUE(heap.IsLive(graphView)) << "the renderer's frame closing advanced the ring inside the recording";

        const RHI::ViewHandle encodeView = mint(); // the display encode's input
        ASSERT_TRUE(encodeView.IsValid());
        EXPECT_EQ(encodeView.Index / subRingSlots, graphView.Index / subRingSlots)
            << "a draw recorded after the graph allocates in the frame's own sub-ring";
        EXPECT_NE(encodeView.Index / subRingSlots, previousFrame.Index / subRingSlots)
            << "the draw was handed a slot of the frame that may still be executing";
        heap.Flush();
        const bool rewrotePreviousFrame = previousFrame.Index >= Backend.LastUploadFirstSlot &&
                                          previousFrame.Index - Backend.LastUploadFirstSlot < Backend.LastUpload.size();
        EXPECT_FALSE(rewrotePreviousFrame)
            << "the encode's publish rewrote the previous frame's sub-ring under its running commands";

        heap.HoldFrameTransientReset(false, Holder::BackendFrame); // the recording ends: one reset
        EXPECT_FALSE(heap.IsLive(graphView));
        EXPECT_FALSE(heap.IsLive(encodeView));
        uploads = Backend.Uploads;
        heap.Flush();
        EXPECT_GT(Backend.Uploads, uploads) << "the one reset published nothing";
        ASSERT_GE(previousFrame.Index, Backend.LastUploadFirstSlot);
        ASSERT_LT(previousFrame.Index - Backend.LastUploadFirstSlot, Backend.LastUpload.size());
        EXPECT_EQ(Backend.LastUpload[previousFrame.Index - Backend.LastUploadFirstSlot], FakeHeapBackend::kNull)
            << "the previous frame's poison lands when the recording that followed it ends, a lap later";
        const RHI::ViewHandle nextFrame = mint();
        ASSERT_TRUE(nextFrame.IsValid());
        EXPECT_EQ(nextFrame.Index, previousFrame.Index) << "the ring advanced once for the whole recording";

        // A backend hold nobody reset under performs no reset when released,
        // and the renderer's hold alone still performs its own.
        heap.HoldFrameTransientReset(true, Holder::BackendFrame);
        heap.HoldFrameTransientReset(false, Holder::BackendFrame);
        EXPECT_TRUE(heap.IsLive(nextFrame));
        heap.HoldFrameTransientReset(true);
        heap.ResetFrameTransients();
        EXPECT_TRUE(heap.IsLive(nextFrame));
        heap.HoldFrameTransientReset(false);
        EXPECT_FALSE(heap.IsLive(nextFrame));

        // A backend holds for every frame it records, so an overflow under its
        // hold alone is the ordinary sizing overflow, not the frame's view
        // limit the renderer's bracket reports.
        heap.HoldFrameTransientReset(true, Holder::BackendFrame);
        for (u32 i = 0; i < subRingSlots; ++i)
            ASSERT_TRUE(mint().IsValid());
        const u64 overflowsBefore = heap.GetStats().TransientOverflows;
        EXPECT_FALSE(mint().IsValid());
        EXPECT_EQ(heap.GetStats().TransientOverflows, overflowsBefore + 1u);
        EXPECT_EQ(heap.GetStats().TransientOverflowsHeld, 0u);
        heap.ResetFrameTransients(); // the backend asks for the reset itself
        heap.HoldFrameTransientReset(false, Holder::BackendFrame);
        EXPECT_TRUE(mint().IsValid()) << "releasing the backend's hold did not perform the reset it asked for";
    }

    TEST_F(HeapFixture, FrameResetAfterShutdownDoesNotAccessRetiredSubRings)
    {
        SetUpHeap(8u, 4u, true, 2u);
        auto& heap = RHI::DescriptorHeap::Get();
        heap.Shutdown();

        // A graph can run without an initialized heap after another renderer
        // session shuts it down. Frame advancement must not touch freed slots.
        heap.ResetFrameTransients();
        heap.ResetFrameTransients();
        EXPECT_FALSE(heap.IsEnabled());
        EXPECT_EQ(heap.GetBackend(), nullptr);

        // The singleton must also remain reusable by the next renderer session.
        SetUpHeap(8u, 4u, true, 2u);
        heap.ResetFrameTransients();
        EXPECT_TRUE(heap.IsEnabled());
    }

    TEST_F(HeapFixture, DisabledInitializedHeapStillRetiresTransientViews)
    {
        SetUpHeap(8u, 4u, true, 2u);
        auto& heap = RHI::DescriptorHeap::Get();
        const auto resource = MakeResource(46u);
        const auto view = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                          RHI::HeapSlotLifetime::FrameTransient);
        ASSERT_TRUE(view.IsValid());

        heap.SetEnabled(false);
        heap.ResetFrameTransients();
        heap.SetEnabled(true);
        EXPECT_FALSE(heap.OffsetOf(view).IsValid())
            << "Disabling bindless access does not suspend frame-lifetime bookkeeping";
    }

    // -------------------------------------------------------------------------
    // 3. Aliasing produces two offsets onto one object — by design.
    // -------------------------------------------------------------------------
    TEST_F(HeapFixture, AliasedResourceHoldsTwoOffsetsInOneFrame)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        // One physical object, two logical resources — what TransientPool does
        // when two graph resources have disjoint lifetimes, and what
        // WriteNewVersion does when it renames one physical resource.
        const RHI::ResourceHandle physical = MakeResource(55u);

        const RHI::ViewHandle versionA = heap.CreateView(physical, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                         RHI::HeapSlotLifetime::FrameTransient);
        const RHI::ViewHandle versionB = heap.CreateView(physical, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                         RHI::HeapSlotLifetime::FrameTransient);

        ASSERT_TRUE(versionA.IsValid());
        ASSERT_TRUE(versionB.IsValid());

        const RHI::HeapOffset offsetA = heap.OffsetOf(versionA);
        const RHI::HeapOffset offsetB = heap.OffsetOf(versionB);
        ASSERT_TRUE(offsetA.IsValid());
        ASSERT_TRUE(offsetB.IsValid());

        // NOT a bug. ADR 0011 §1.2: "a version rename gets a second offset
        // pointing at the same physical object. That is not a bug, it is the
        // correct model, and it makes the alias VISIBLE in the heap (two
        // offsets, one object) instead of invisible."
        EXPECT_NE(offsetA.Value, offsetB.Value);
        EXPECT_TRUE(heap.OffsetOf(versionA).IsValid()) << "Both must stay live simultaneously — that is the point.";
        EXPECT_TRUE(heap.OffsetOf(versionB).IsValid());
    }

    // -------------------------------------------------------------------------
    // 4. One resource, many views — why ViewHandle is a separate type.
    // -------------------------------------------------------------------------
    TEST_F(HeapFixture, OneResourceTwoViewsTwoOffsets)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle depthArray = MakeResource(66u);

        // The engine's existing proof of the one-to-many relationship: one depth
        // array read both as a hardware-comparison shadow sampler and as raw
        // depth for the PCSS blocker search. Today that costs a whole second GL
        // texture object (CreateDepthArrayCompareOffViewHandle); under the heap
        // it is two views over one resource.
        RHI::ViewDesc compareOn;
        compareOn.Resource = depthArray;
        compareOn.DepthCompare = true;

        RHI::ViewDesc compareOff;
        compareOff.Resource = depthArray;
        compareOff.DepthCompare = false;

        RHI::SamplerDesc shadowSampler;
        shadowSampler.Compare = RHI::CompareOp::LessOrEqual;

        const RHI::ViewHandle shadowView =
            heap.CreateView(depthArray, compareOn, shadowSampler, RHI::HeapSlotLifetime::Persistent);
        const RHI::ViewHandle rawView =
            heap.CreateView(depthArray, compareOff, shadowSampler, RHI::HeapSlotLifetime::Persistent);

        ASSERT_TRUE(shadowView.IsValid());
        ASSERT_TRUE(rawView.IsValid());
        EXPECT_NE(heap.OffsetOf(shadowView).Value, heap.OffsetOf(rawView).Value);

        // Destroying one must not disturb the other. A resource-owned slot would
        // have made this impossible to express at all.
        heap.DestroyView(shadowView);
        EXPECT_FALSE(heap.OffsetOf(shadowView).IsValid());
        EXPECT_TRUE(heap.OffsetOf(rawView).IsValid());
    }

    // -------------------------------------------------------------------------
    // GetOrCreateView — the entry point a render pass actually calls.
    //
    // Every test above uses CreateView, which always mints. The memoising
    // wrapper carries the behaviour that matters in production: a pass runs
    // every frame, so if the persistent case did not memoise it would drain the
    // heap in seconds AND hand each frame a different offset, destroying the
    // stability ADR 0011 §1.2 calls "the performance argument for bindless".
    // -------------------------------------------------------------------------
    TEST_F(HeapFixture, GetOrCreateViewMemoisesPersistentViewsPerResourceSamplerAndCompareMode)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(201u);

        RHI::SamplerDesc samplerA;
        RHI::SamplerDesc samplerB;
        samplerB.MinFilter = RHI::Filter::Nearest;

        RHI::ViewDesc compareOn;
        RHI::ViewDesc compareOff;
        compareOff.DepthCompare = false;

        const RHI::ViewHandle first =
            heap.GetOrCreateView(resource, compareOn, samplerA, RHI::HeapSlotLifetime::Persistent);
        const RHI::ViewHandle again =
            heap.GetOrCreateView(resource, compareOn, samplerA, RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(first.IsValid());
        EXPECT_EQ(first, again) << "The same (resource, sampler, compare) triple must return the SAME view.";

        const RHI::ViewHandle otherSampler =
            heap.GetOrCreateView(resource, compareOn, samplerB, RHI::HeapSlotLifetime::Persistent);
        EXPECT_NE(first, otherSampler) << "Different sampler state is a different view.";

        const RHI::ViewHandle otherCompare =
            heap.GetOrCreateView(resource, compareOff, samplerA, RHI::HeapSlotLifetime::Persistent);
        EXPECT_NE(first, otherCompare) << "Compare-on and compare-off are different views of one resource.";
    }

    TEST_F(HeapFixture, GetOrCreateViewNeverMemoisesTransients)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(202u);
        const RHI::ViewHandle a = heap.GetOrCreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient);
        const RHI::ViewHandle b = heap.GetOrCreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient);

        ASSERT_TRUE(a.IsValid());
        ASSERT_TRUE(b.IsValid());
        // Two acquisitions of one physical object in one frame MUST get two
        // offsets — that is how WriteNewVersion aliasing becomes visible in the
        // heap instead of needing a mid-frame rewrite.
        EXPECT_NE(a, b);
        EXPECT_NE(heap.OffsetOf(a).Value, heap.OffsetOf(b).Value);
    }

    TEST_F(HeapFixture, GetOrCreateViewDoesNotServeAStaleCacheHitAfterTheViewDies)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(203u);
        const RHI::ViewHandle first = heap.GetOrCreateView(resource, {}, {}, RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(first.IsValid());

        // Nothing tells the cache a view was destroyed, so the entry survives.
        // The lookup must revalidate and fall through to a fresh mint rather
        // than hand back a handle whose slot may now belong to someone else.
        heap.DestroyView(first);

        const RHI::ViewHandle second = heap.GetOrCreateView(resource, {}, {}, RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(second.IsValid());
        EXPECT_NE(first, second);
        EXPECT_FALSE(heap.OffsetOf(first).IsValid());
        EXPECT_TRUE(heap.OffsetOf(second).IsValid());
    }

    TEST_F(HeapFixture, EvictingAStaleCacheEntryIsNotCountedAsAStaleOffsetRejection)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(205u);
        const RHI::ViewHandle first = heap.GetOrCreateView(resource, {}, {}, RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(first.IsValid());
        heap.DestroyView(first);

        // The cache still holds the dead entry; the next lookup must evict it.
        // That eviction is internal housekeeping, NOT a caller presenting a stale
        // handle — and StaleOffsetRejections is documented as the signal for the
        // latter, "the moment a cached offset outlived its view". Folding
        // evictions in would make the number unusable for the one job it has.
        const u64 rejectionsBefore = heap.GetStats().StaleOffsetRejections;
        const RHI::ViewHandle second = heap.GetOrCreateView(resource, {}, {}, RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(second.IsValid());
        EXPECT_EQ(heap.GetStats().StaleOffsetRejections, rejectionsBefore)
            << "A cache eviction must not be charged to the caller-facing rejection counter.";

        // …while a real caller presenting the dead handle still is.
        EXPECT_FALSE(heap.OffsetOf(first).IsValid());
        EXPECT_GT(heap.GetStats().StaleOffsetRejections, rejectionsBefore);
    }

    TEST_F(HeapFixture, RepeatedGetOrCreateViewDoesNotLeakSamplerSlots)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(204u);
        for (int i = 0; i < 32; ++i)
        {
            ASSERT_TRUE(heap.GetOrCreateView(resource, {}, {}, RHI::HeapSlotLifetime::Persistent).IsValid());
        }

        // The lookup acquires a sampler slot just to read its index and must
        // release it again; its own implementation comment warns the balance is
        // leak-prone, so pin it. One distinct SamplerDesc means one slot no
        // matter how many times a pass asks.
        EXPECT_EQ(heap.GetStats().SamplerSlotsLive, 1u);
        EXPECT_EQ(heap.GetStats().PersistentLive, 1u) << "Memoised, so only ONE slot may have been consumed.";
    }

    // -------------------------------------------------------------------------
    // Sampler heap — ADR 0011 §1.2a's dedup, which has no GL counterpart.
    // -------------------------------------------------------------------------
    TEST_F(HeapFixture, IdenticalSamplerStateSharesOneSamplerSlot)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        RHI::SamplerDesc shared;
        shared.MinFilter = RHI::Filter::Linear;
        shared.AddressU = RHI::AddressMode::Repeat;

        RHI::SamplerDesc different = shared;
        different.AddressU = RHI::AddressMode::ClampToEdge;

        const RHI::ViewHandle a = heap.CreateView(MakeResource(71u), RHI::ViewDesc{}, shared,
                                                  RHI::HeapSlotLifetime::Persistent);
        const RHI::ViewHandle b = heap.CreateView(MakeResource(72u), RHI::ViewDesc{}, shared,
                                                  RHI::HeapSlotLifetime::Persistent);
        const RHI::ViewHandle c = heap.CreateView(MakeResource(73u), RHI::ViewDesc{}, different,
                                                  RHI::HeapSlotLifetime::Persistent);

        ASSERT_TRUE(a.IsValid());
        ASSERT_TRUE(b.IsValid());
        ASSERT_TRUE(c.IsValid());

        // The resource-heap offsets are all distinct (one per view)…
        EXPECT_NE(heap.OffsetOf(a).Value, heap.OffsetOf(b).Value);
        // …but the sampler heap is a SECOND heap, deduplicated by value. This is
        // the whole argument in §1.2a: a few configurations serve hundreds of
        // textures, so one slot per texture would size the sampler heap by
        // texture count.
        EXPECT_EQ(heap.SamplerOffsetOf(a).Value, heap.SamplerOffsetOf(b).Value);
        EXPECT_NE(heap.SamplerOffsetOf(a).Value, heap.SamplerOffsetOf(c).Value);

        EXPECT_EQ(heap.GetStats().SamplerSlotsLive, 2u) << "Three views, two distinct sampler configurations.";
    }

    // -------------------------------------------------------------------------
    // Poison — the instrument that makes a use-after-free deterministic.
    // -------------------------------------------------------------------------
    // POISON MUST KEEP THE VIEW'S SAMPLER TYPE, not fall back to the 2D null.
    //
    // The offset outlives the view: a material UBO is cached on the material
    // index, so it can still hold the offset of a slot whose texture has since
    // been retired. If that slot is poisoned with a 2D descriptor while the
    // shader still builds `samplerCube` from it, the read is UNDEFINED — which is
    // exactly the defect the typed nulls were added to remove, one level down
    // from where they were added (issue #691).
    //
    // Checks the sampler-typed cases; a storage view has no sampler type to keep.
    TEST_F(HeapFixture, PoisonKeepsTheViewsSamplerKind)
    {
        SetUpHeap(/*persistent*/ 8u, /*transient*/ 4u, /*poison*/ true);
        auto& heap = RHI::DescriptorHeap::Get();

        const std::array<std::pair<RHI::NullSamplerKind, u64>, 3> kCases{ {
            { RHI::NullSamplerKind::Cube, FakeHeapBackend::kNullCube },
            { RHI::NullSamplerKind::Texture2DArray, FakeHeapBackend::kNullArray },
            { RHI::NullSamplerKind::Texture2DArrayShadow, FakeHeapBackend::kNullArrayShadow },
        } };

        u32 resourceId = 8100u;
        for (const auto& [kind, expected] : kCases)
        {
            const RHI::ResourceHandle resource = MakeResource(resourceId++);
            const RHI::ViewHandle view = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                         RHI::HeapSlotLifetime::Persistent, kind);
            ASSERT_TRUE(view.IsValid());
            const u32 slot = heap.OffsetOf(view).Value;

            heap.RetireResource(resource);
            heap.Flush();

            ASSERT_GE(slot, Backend.LastUploadFirstSlot);
            ASSERT_LT(slot - Backend.LastUploadFirstSlot, Backend.LastUpload.size());
            EXPECT_EQ(Backend.LastUpload[slot - Backend.LastUploadFirstSlot], expected)
                << "a retired view of kind " << static_cast<int>(kind)
                << " was poisoned with the wrong typed null — a shader still holding this"
                   " offset would construct its sampler from a descriptor of another target.";
        }
    }

    // POISON MUST KEEP THE VIEW'S STORAGE FORMAT, for the same reason it must keep
    // a sampler's target — one axis over. glGetImageHandleARB bakes the format into
    // the handle, so loading through a `layout(r32ui)` qualifier from an R32F null
    // is UNDEFINED, not a reinterpretation of the zero bit pattern.
    TEST_F(HeapFixture, PoisonKeepsTheViewsStorageFormat)
    {
        SetUpHeap(/*persistent*/ 8u, /*transient*/ 4u, /*poison*/ true);
        auto& heap = RHI::DescriptorHeap::Get();

        const std::array<RHI::Format, 6> kFormats{ RHI::Format::RGBA32Float, RHI::Format::R8UNorm,
                                                   RHI::Format::RGBA16Float, RHI::Format::RGBA8UNorm,
                                                   RHI::Format::RGBA8SRGB, RHI::Format::R32UInt };
        u32 resourceId = 8300u;
        for (const RHI::Format format : kFormats)
        {
            const RHI::ResourceHandle resource = MakeResource(resourceId++);
            RHI::ViewDesc storage;
            storage.Resource = resource;
            storage.Usage = RHI::ViewUsage::Storage;
            storage.FormatOverride = format;

            const RHI::ViewHandle view =
                heap.CreateView(resource, storage, RHI::SamplerDesc{}, RHI::HeapSlotLifetime::Persistent);
            ASSERT_TRUE(view.IsValid());
            const u32 slot = heap.OffsetOf(view).Value;

            heap.RetireResource(resource);
            heap.Flush();

            ASSERT_GE(slot, Backend.LastUploadFirstSlot);
            ASSERT_LT(slot - Backend.LastUploadFirstSlot, Backend.LastUpload.size());
            EXPECT_EQ(Backend.LastUpload[slot - Backend.LastUploadFirstSlot],
                      FakeHeapBackend::StorageSentinel(format))
                << "a retired storage view was poisoned with the wrong format's null image";
        }
    }

    // The STORAGE half of the failed-reacquisition path. Same reasoning as the
    // sampler case below: when a resource dies under a live view the re-acquire
    // fails, and what gets published must still match the format the shader loads
    // through — a zero or wrongly-formatted image handle is undefined, not black.
    TEST_F(HeapFixture, FailedReacquisitionKeepsTheViewsStorageFormat)
    {
        const std::array<RHI::Format, 6> kFormats{ RHI::Format::RGBA32Float, RHI::Format::R8UNorm,
                                                   RHI::Format::RGBA16Float, RHI::Format::RGBA8UNorm,
                                                   RHI::Format::RGBA8SRGB, RHI::Format::R32UInt };
        u32 resourceId = 8400u;
        for (const RHI::Format format : kFormats)
        {
            SetUpHeap();
            auto& heap = RHI::DescriptorHeap::Get();

            const RHI::ResourceHandle resource = MakeResource(resourceId++);
            RHI::ViewDesc storage;
            storage.Resource = resource;
            storage.Usage = RHI::ViewUsage::Storage;
            storage.FormatOverride = format;

            const RHI::ViewHandle view =
                heap.CreateView(resource, storage, RHI::SamplerDesc{}, RHI::HeapSlotLifetime::Persistent);
            ASSERT_TRUE(view.IsValid());
            const u32 slot = heap.OffsetOf(view).Value;

            Backend.FailNextAcquire = true;
            heap.InvalidateResource(resource);
            heap.Flush();

            ASSERT_GE(slot, Backend.LastUploadFirstSlot);
            ASSERT_LT(slot - Backend.LastUploadFirstSlot, Backend.LastUpload.size());
            EXPECT_EQ(Backend.LastUpload[slot - Backend.LastUploadFirstSlot],
                      FakeHeapBackend::StorageSentinel(format))
                << "a failed storage re-acquisition published the wrong format's null image";
        }
    }

    // The same rule on the OTHER path that writes a null: a re-acquisition that
    // FAILS (the resource died under a live view) also has to publish the typed
    // null, not the 2D one.
    TEST_F(HeapFixture, FailedReacquisitionKeepsTheViewsSamplerKind)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(8200u);
        const RHI::ViewHandle view = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                     RHI::HeapSlotLifetime::Persistent,
                                                     RHI::NullSamplerKind::Cube);
        ASSERT_TRUE(view.IsValid());
        const u32 slot = heap.OffsetOf(view).Value;

        Backend.FailNextAcquire = true;
        heap.InvalidateResource(resource);
        heap.Flush();

        ASSERT_GE(slot, Backend.LastUploadFirstSlot);
        ASSERT_LT(slot - Backend.LastUploadFirstSlot, Backend.LastUpload.size());
        EXPECT_EQ(Backend.LastUpload[slot - Backend.LastUploadFirstSlot], FakeHeapBackend::kNullCube)
            << "a failed re-acquisition of a CUBE view published the 2D null";
    }

    TEST_F(HeapFixture, PoisonOnFreeOverwritesTheSlotInThePublishedTable)
    {
        SetUpHeap(/*persistent*/ 8u, /*transient*/ 4u, /*poison*/ true);
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ViewHandle view = heap.CreateView(MakeResource(81u), RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                     RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(view.IsValid());
        const u32 slot = heap.OffsetOf(view).Value;

        heap.Flush();
        ASSERT_GE(Backend.Uploads, 1u);
        // The live descriptor really was published, so the assertion below is
        // about poison overwriting something rather than about nothing ever
        // having been there.
        ASSERT_GE(slot, Backend.LastUploadFirstSlot);
        ASSERT_LT(slot - Backend.LastUploadFirstSlot, Backend.LastUpload.size())
            << "The published range must actually contain the slot under test.";
        EXPECT_NE(Backend.LastUpload[slot - Backend.LastUploadFirstSlot], FakeHeapBackend::kNull);

        heap.DestroyView(view);
        heap.Flush();

        // Without poison, a use-after-free reads whatever the previous tenant
        // left — which LIFO slot reuse hides in steady state, exactly as the
        // transient POOL hides the same class of bug
        // (docs/agent-rules/render-graph-transient-aliasing.md). With it, the
        // read is deterministically nothing.
        ASSERT_GE(slot, Backend.LastUploadFirstSlot);
        ASSERT_LT(slot - Backend.LastUploadFirstSlot, Backend.LastUpload.size());
        EXPECT_EQ(Backend.LastUpload[slot - Backend.LastUploadFirstSlot], FakeHeapBackend::kNull)
            << "A freed slot must hold the backend's null descriptor, not a zero that could also mean 'never written'.";
        EXPECT_GE(heap.GetStats().SlotsPoisoned, 1u);
    }

    // -------------------------------------------------------------------------
    // Invalidation — the hazard the STABLE resource identity creates.
    // -------------------------------------------------------------------------
    TEST_F(HeapFixture, InvalidateResourceRefetchesEveryViewOfThatResource)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(91u);
        const RHI::ViewHandle viewA = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                      RHI::HeapSlotLifetime::Persistent);
        RHI::SamplerDesc other;
        other.MinFilter = RHI::Filter::Nearest;
        const RHI::ViewHandle viewB = heap.CreateView(resource, RHI::ViewDesc{}, other,
                                                      RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(viewA.IsValid());
        ASSERT_TRUE(viewB.IsValid());

        const u32 acquiresBefore = Backend.Acquires;
        heap.Flush();

        // Read the two SLOTS this test is about, not the raw upload span.
        //
        // The span is not a contract: a flush uploads whatever range is dirty,
        // and Initialize now dirties every reserved null slot
        // (0 .. RHI::kFirstAllocatableHeapSlot - 1) so the
        // first flush is wider than the second. Comparing `LastUpload` wholesale
        // made the test depend on those two flushes happening to cover the same
        // indices — true only while nothing else was ever dirty. What the test
        // means to assert is that THESE TWO VIEWS' descriptors changed.
        const auto descriptorAt = [this](RHI::HeapOffset offset) -> u64
        {
            const u32 slot = offset.Value;
            EXPECT_GE(slot, Backend.LastUploadFirstSlot);
            const sizet index = slot - Backend.LastUploadFirstSlot;
            EXPECT_LT(index, Backend.LastUpload.size()) << "slot " << slot << " was outside the uploaded range";
            return index < Backend.LastUpload.size() ? Backend.LastUpload[index] : 0u;
        };
        const u64 beforeA = descriptorAt(heap.OffsetOf(viewA));
        const u64 beforeB = descriptorAt(heap.OffsetOf(viewB));

        // An in-place reload recreates the storage on the SAME C++ object, so
        // ResourceRegistry deliberately KEEPS the handle valid — that is what
        // makes caching a ResourceHandle safe. The descriptors do not inherit
        // that safety: an ARB_bindless_texture handle names the object that was
        // just deleted, and the view's own generation has not moved, so
        // OffsetOf cannot detect it. Exact mirror of the earlier
        // finding, where stable identity made the bind cache SKIP a needed bind.
        heap.InvalidateResource(resource);

        EXPECT_EQ(Backend.Acquires, acquiresBefore + 2u) << "Both views of the resource must be re-fetched.";
        // Both handles stay valid — invalidation replaces the descriptor, it
        // does not retire the view. A pass holding a persistent offset keeps it.
        EXPECT_TRUE(heap.OffsetOf(viewA).IsValid());
        EXPECT_TRUE(heap.OffsetOf(viewB).IsValid());

        heap.Flush();
        EXPECT_NE(descriptorAt(heap.OffsetOf(viewA)), beforeA)
            << "The published table must carry view A's NEW descriptor.";
        EXPECT_NE(descriptorAt(heap.OffsetOf(viewB)), beforeB)
            << "The published table must carry view B's NEW descriptor.";
    }

    TEST_F(HeapFixture, InvalidateResourceIgnoresViewsOfOtherResources)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle reloaded = MakeResource(101u);
        const RHI::ResourceHandle untouched = MakeResource(102u);
        ASSERT_TRUE(heap.CreateView(reloaded, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                    RHI::HeapSlotLifetime::Persistent)
                        .IsValid());
        ASSERT_TRUE(heap.CreateView(untouched, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                    RHI::HeapSlotLifetime::Persistent)
                        .IsValid());

        const u32 acquiresBefore = Backend.Acquires;
        heap.InvalidateResource(reloaded);
        EXPECT_EQ(Backend.Acquires, acquiresBefore + 1u);
    }

    // -------------------------------------------------------------------------
    // Failure modes: every one of these must degrade to "use the old path",
    // never to a live handle whose offset is wrong.
    // -------------------------------------------------------------------------
    TEST_F(HeapFixture, ViewOfADeadResourceProducesNoHandle)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(111u);
        RHI::ResourceRegistry::Get().Unregister(resource);

        const RHI::ViewHandle view = heap.CreateView(resource, RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                     RHI::HeapSlotLifetime::Persistent);
        EXPECT_FALSE(view.IsValid());
        EXPECT_EQ(Backend.Acquires, 0u) << "The heap must not even ask the backend for a dead resource's descriptor.";
    }

    TEST_F(HeapFixture, ABackendFailureReturnsTheSlotRatherThanPublishingPoison)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        Backend.FailNextAcquire = true;
        const RHI::ViewHandle failed = heap.CreateView(MakeResource(121u), RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                       RHI::HeapSlotLifetime::Persistent);
        EXPECT_FALSE(failed.IsValid())
            << "A live view whose offset reads as black is much harder to diagnose than no view at all.";

        // The slot must come back, or a run of transient failures would leak the
        // persistent region away over a session.
        const RHI::ViewHandle ok = heap.CreateView(MakeResource(122u), RHI::ViewDesc{}, RHI::SamplerDesc{},
                                                   RHI::HeapSlotLifetime::Persistent);
        EXPECT_TRUE(ok.IsValid());
        EXPECT_EQ(heap.GetStats().PersistentLive, 1u);
    }

    TEST_F(HeapFixture, TransientRingOverflowFallsBackInsteadOfGrowing)
    {
        SetUpHeap(/*persistent*/ 8u, /*transient*/ 2u);
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(131u);
        EXPECT_TRUE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());
        EXPECT_TRUE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());

        // Growing the ring would silently reintroduce mid-frame offset
        // rewriting, which is the exact thing the ring exists to prevent. An
        // overflow is a sizing problem, and the honest response is to say so and
        // let the caller bind the old way.
        EXPECT_FALSE(heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::FrameTransient).IsValid());
        EXPECT_EQ(heap.GetStats().TransientOverflows, 1u);
    }

    TEST_F(HeapFixture, DestroyingATransientViewByHandIsRefused)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ViewHandle view = heap.CreateView(MakeResource(141u), {}, {},
                                                     RHI::HeapSlotLifetime::FrameTransient);
        ASSERT_TRUE(view.IsValid());

        // The ring is a cursor, not a freelist, so a hand-destroy would return
        // the index to nobody while retiring a generation the frame boundary is
        // about to retire anyway. Refused and counted rather than silently
        // half-honoured.
        const u64 rejectionsBefore = heap.GetStats().StaleOffsetRejections;
        heap.DestroyView(view);
        EXPECT_TRUE(heap.OffsetOf(view).IsValid()) << "The transient view must survive a refused hand-destroy.";
        EXPECT_GT(heap.GetStats().StaleOffsetRejections, rejectionsBefore)
            << "…and the refusal must be COUNTED, which is what the comment claims makes it non-silent.";
    }

    // -------------------------------------------------------------------------
    // The disabled path — every machine below the feature floor runs in it, and
    // so does every headless test. It must be inert, not broken.
    // -------------------------------------------------------------------------
    TEST_F(HeapFixture, AnUnsupportedBackendLeavesTheHeapPermanentlyDisabled)
    {
        Backend.Supported = false;

        RHI::HeapDesc desc;
        desc.ResourceSlotCapacity = 8u;
        desc.SamplerSlotCapacity = 4u;
        desc.FrameTransientRingSlots = 4u;
        RHI::DescriptorHeap::Get().Initialize(desc, &Backend);

        auto& heap = RHI::DescriptorHeap::Get();
        EXPECT_FALSE(heap.IsEnabled());

        heap.SetEnabled(true);
        EXPECT_FALSE(heap.IsEnabled()) << "The toggle must not be able to override a missing extension.";

        EXPECT_FALSE(heap.CreateView(MakeResource(151u), {}, {}, RHI::HeapSlotLifetime::Persistent).IsValid());
        EXPECT_EQ(Backend.Acquires, 0u);

        // Inert, not crashing: every one of these runs on a machine without the
        // extension, every frame.
        heap.ResetFrameTransients();
        heap.Flush();
        heap.InvalidateResource(MakeResource(152u));
        EXPECT_EQ(Backend.Uploads, 0u);
        EXPECT_EQ(Backend.Binds, 0u);
    }

    TEST_F(HeapFixture, OffsetOfARetiredViewIsInvalidAfterShutdown)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ViewHandle view = heap.CreateView(MakeResource(161u), {}, {},
                                                     RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(view.IsValid());

        heap.Shutdown();

        // A handle held across a device teardown must not resolve into the next
        // device's slots — the same reason ResourceRegistry::Clear advances
        // every generation.
        EXPECT_FALSE(heap.OffsetOf(view).IsValid());
        EXPECT_EQ(Backend.Releases, 1u) << "Shutdown must drop residency, or the texture stays immutable forever.";
    }

    // -------------------------------------------------------------------------
    // The free function as declared. Implementing the DECLARED vocabulary
    // rather than the one the prose describes is the call-site sweep's lesson
    // (`RHI::MemoryResidency` was nearly reinvented as `BufferUsage`), so it is
    // worth a test that the declared spelling is the one that works.
    // -------------------------------------------------------------------------
    TEST_F(HeapFixture, TheDeclaredFreeFunctionAnswersTheSameOffsetAsTheMember)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ViewHandle view = heap.CreateView(MakeResource(171u), {}, {},
                                                     RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(view.IsValid());

        EXPECT_EQ(RHI::OffsetOf(view), heap.OffsetOf(view));
        EXPECT_FALSE(RHI::OffsetOf(RHI::ViewHandle{}).IsValid());
    }

    // -------------------------------------------------------------------------
    // Publication. The binding must be re-established even on a clean frame —
    // an unbound heap does not fail loudly, it hands every shader a valid index
    // into whatever buffer is at that binding point.
    // -------------------------------------------------------------------------
    TEST_F(HeapFixture, FlushBindsEveryFrameButUploadsOnlyWhenDirty)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        ASSERT_TRUE(heap.CreateView(MakeResource(181u), {}, {}, RHI::HeapSlotLifetime::Persistent).IsValid());

        heap.Flush();
        EXPECT_EQ(Backend.Uploads, 1u);
        EXPECT_EQ(Backend.Binds, 1u);

        heap.Flush();
        EXPECT_EQ(Backend.Uploads, 1u) << "Nothing changed, so nothing should be uploaded.";
        EXPECT_EQ(Backend.Binds, 2u) << "…but the binding must be re-established regardless.";
    }

    // =========================================================================
    // STORAGE IMAGES — the second descriptor kind (ADR 0011 amendment (26)).
    //
    // These are the contract tests for the half of the heap that is NOT the
    // sampler path. They matter disproportionately because every failure mode
    // here is a plausible-looking wrong image rather than a missing one: a
    // storage view that reaches the backend describing the wrong mip writes a
    // real pyramid level, just not the one the dispatch meant.
    // =========================================================================

    // The parameters a call site already passes to BindImageTexture must arrive
    // at the backend unchanged. This is the test that pins MakeStorageViewDesc's
    // GL-layered/Vulkan-subresource mapping, which is the one place the two
    // vocabularies have to agree.
    TEST_F(HeapFixture, AStorageViewCarriesItsMipLayerFormatAndAccessToTheBackend)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(900u);
        const RHI::ViewDesc desc = RHI::MakeStorageViewDesc(resource, /*mipLevel*/ 3u, /*layered*/ false,
                                                            /*layer*/ 5u, RHI::Access::StorageWrite,
                                                            RHI::Format::R32Float);

        ASSERT_TRUE(heap.CreateStorageView(resource, desc, RHI::HeapSlotLifetime::Persistent).IsValid());
        ASSERT_EQ(Backend.AcquiredViews.size(), 1u);

        const RHI::ViewDesc& seen = Backend.AcquiredViews.front();
        EXPECT_EQ(seen.Usage, RHI::ViewUsage::Storage);
        EXPECT_EQ(seen.Range.BaseMip, 3u);
        EXPECT_EQ(seen.Range.MipCount, 1u) << "An image binding addresses exactly one level, never a chain.";
        EXPECT_EQ(seen.Range.BaseLayer, 5u);
        EXPECT_EQ(seen.Range.LayerCount, 1u) << "layered == false means exactly one layer.";
        EXPECT_EQ(seen.FormatOverride, RHI::Format::R32Float);
        EXPECT_EQ(seen.StorageAccess, RHI::Access::StorageWrite);
    }

    // The other half of the mapping: `layered == true` means "every layer", which
    // is what a 3D or array storage image binds. Getting this backwards would
    // write only slice 0 of the wind field or the froxel volume — a frame that
    // still renders, with two thirds of the volume stale.
    TEST_F(HeapFixture, ALayeredStorageViewAsksForEveryLayerAndIgnoresTheLayerIndex)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(901u);
        const RHI::ViewDesc desc = RHI::MakeStorageViewDesc(resource, 0u, /*layered*/ true, /*layer*/ 7u,
                                                            RHI::Access::StorageWrite, RHI::Format::RGBA16Float);

        ASSERT_TRUE(heap.CreateStorageView(resource, desc, RHI::HeapSlotLifetime::Persistent).IsValid());
        ASSERT_EQ(Backend.AcquiredViews.size(), 1u);

        EXPECT_EQ(Backend.AcquiredViews.front().Range.BaseLayer, 0u)
            << "A layered binding covers the whole level, so the layer index must not survive into the view.";
        EXPECT_EQ(Backend.AcquiredViews.front().Range.LayerCount, RHI::SubresourceRange::AllRemaining);
    }

    // THE MEMO-CACHE FIX, and the reason it was not optional. Before storage
    // images the persistent cache keyed on (resource, samplerSlot, depthCompare),
    // which was sound only because the GL backend declined every view that was
    // not the whole resource. HZBGenerator asks for four mips of ONE texture in
    // one dispatch; under the old key the second, third and fourth would all have
    // been served the first's view and the whole pyramid would have been written
    // at level 0.
    TEST_F(HeapFixture, TwoMipsOfOneTextureAreTwoDistinctViewsNotOneMemoisedView)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(902u);
        const RHI::ViewHandle mip0 = heap.GetOrCreateStorageView(
            resource, RHI::MakeStorageViewDesc(resource, 0u, false, 0u, RHI::Access::StorageWrite, RHI::Format::R32Float),
            RHI::HeapSlotLifetime::Persistent);
        const RHI::ViewHandle mip3 = heap.GetOrCreateStorageView(
            resource, RHI::MakeStorageViewDesc(resource, 3u, false, 0u, RHI::Access::StorageWrite, RHI::Format::R32Float),
            RHI::HeapSlotLifetime::Persistent);

        ASSERT_TRUE(mip0.IsValid());
        ASSERT_TRUE(mip3.IsValid());
        EXPECT_NE(RHI::OffsetOf(mip0).Value, RHI::OffsetOf(mip3).Value)
            << "Two mip levels of one texture are two views and must occupy two heap slots.";
        EXPECT_EQ(Backend.StorageAcquires, 2u);

        // …and asking again for one of them still memoises, or a pass running
        // every frame would drain the persistent region in seconds.
        const RHI::ViewHandle mip3Again = heap.GetOrCreateStorageView(
            resource, RHI::MakeStorageViewDesc(resource, 3u, false, 0u, RHI::Access::StorageWrite, RHI::Format::R32Float),
            RHI::HeapSlotLifetime::Persistent);
        EXPECT_EQ(RHI::OffsetOf(mip3Again).Value, RHI::OffsetOf(mip3).Value);
        EXPECT_EQ(Backend.StorageAcquires, 2u) << "The repeat must be memoised, not re-acquired.";
    }

    // The same texture read as R32F and as R32UI is two views, not one.
    // SnowAccumulationSystem does exactly this so its feed pass can use
    // imageAtomicCompSwap on the bit pattern. Sharing one view would hand the
    // atomic path a float image and reinterpret every accumulated depth.
    TEST_F(HeapFixture, TwoFormatsOfOneTextureAreTwoDistinctStorageViews)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(903u);
        const RHI::ViewHandle asFloat = heap.GetOrCreateStorageView(
            resource, RHI::MakeStorageViewDesc(resource, 0u, false, 0u, RHI::Access::StorageReadWrite, RHI::Format::R32Float),
            RHI::HeapSlotLifetime::Persistent);
        const RHI::ViewHandle asUint = heap.GetOrCreateStorageView(
            resource, RHI::MakeStorageViewDesc(resource, 0u, false, 0u, RHI::Access::StorageReadWrite, RHI::Format::R32UInt),
            RHI::HeapSlotLifetime::Persistent);

        ASSERT_TRUE(asFloat.IsValid());
        ASSERT_TRUE(asUint.IsValid());
        EXPECT_NE(RHI::OffsetOf(asFloat).Value, RHI::OffsetOf(asUint).Value);
    }

    // A storage view consumes no sampler slot. The sampler heap is a separate,
    // capacity-limited heap (§1.2a) whose exhaustion is only a warning on OpenGL
    // and a hard failure on a split-heap backend — charging image bindings to it
    // would fill it with entries describing nothing.
    TEST_F(HeapFixture, AStorageViewConsumesNoSamplerSlot)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const u32 samplersBefore = heap.GetStats().SamplerSlotsLive;

        const RHI::ResourceHandle resource = MakeResource(904u);
        const RHI::ViewHandle view = heap.CreateStorageView(
            resource, RHI::MakeStorageViewDesc(resource, 0u, false, 0u, RHI::Access::StorageWrite, RHI::Format::RGBA8UNorm),
            RHI::HeapSlotLifetime::Persistent);

        ASSERT_TRUE(view.IsValid());
        EXPECT_EQ(heap.GetStats().SamplerSlotsLive, samplersBefore);
        EXPECT_FALSE(heap.SamplerOffsetOf(view).IsValid())
            << "A storage view has no sampler at all, so its sampler offset must be invalid rather than 0 — "
               "which would name a real, unrelated sampler slot.";
        EXPECT_EQ(heap.UsageOf(view), RHI::ViewUsage::Storage);
    }

    // POISON MUST MATCH THE KIND. Overwriting a released storage slot with the
    // SAMPLER null would put the shader back on undefined behaviour
    // (`image2D(samplerHandle)`) at exactly the moment the instrument is supposed
    // to be reporting a use-after-free.
    TEST_F(HeapFixture, AFreedStorageSlotIsPoisonedWithTheIMAGENullNotTheSamplerNull)
    {
        SetUpHeap(8u, 4u, /*poison*/ true);
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(905u);
        const RHI::ViewHandle view = heap.CreateStorageView(
            resource, RHI::MakeStorageViewDesc(resource, 0u, false, 0u, RHI::Access::StorageWrite, RHI::Format::R32Float),
            RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(view.IsValid());

        const u32 slot = RHI::OffsetOf(view).Value;
        heap.DestroyView(view);
        heap.Flush();

        ASSERT_GE(slot, Backend.LastUploadFirstSlot);
        ASSERT_LT(slot - Backend.LastUploadFirstSlot, Backend.LastUpload.size());
        EXPECT_EQ(Backend.LastUpload[slot - Backend.LastUploadFirstSlot], FakeHeapBackend::kNullImage)
            << "A freed storage slot must hold the IMAGE null descriptor.";
        EXPECT_EQ(Backend.StorageReleases, 1u)
            << "The release must be told the kind — GL has two residency namespaces with two entry points.";
    }

    // ALL FIVE reserved slots exist and hold the right kind each. Nothing else
    // ever writes them (the allocator starts above all of them), so if Initialize
    // does not seed one, that slot holds whatever the backend's buffer prefill
    // left there — the 2D sampler null — and every consumer of that kind gets a
    // descriptor of the wrong type, which is undefined to sample rather than
    // black. Asserting only the first two left the three typed sampler nulls
    // unpinned, which is exactly the gap they were added to close.
    TEST_F(HeapFixture, EveryReservedNullSlotIsPublishedOnTheFirstFlush)
    {
        SetUpHeap();
        RHI::DescriptorHeap::Get().Flush();

        ASSERT_EQ(Backend.LastUploadFirstSlot, RHI::kNullHeapOffset);
        ASSERT_GE(Backend.LastUpload.size(), static_cast<sizet>(RHI::kFirstAllocatableHeapSlot));
        EXPECT_EQ(Backend.LastUpload[RHI::kNullHeapOffset], FakeHeapBackend::kNull);
        EXPECT_EQ(Backend.LastUpload[RHI::kNullStorageHeapOffset], FakeHeapBackend::kNullImage);
        EXPECT_EQ(Backend.LastUpload[RHI::kNullCubeHeapOffset], FakeHeapBackend::kNullCube);
        EXPECT_EQ(Backend.LastUpload[RHI::kNullArrayHeapOffset], FakeHeapBackend::kNullArray);
        EXPECT_EQ(Backend.LastUpload[RHI::kNullArrayShadowHeapOffset], FakeHeapBackend::kNullArrayShadow);
        // And one per storage FORMAT — the format axis of the same rule.
        EXPECT_EQ(Backend.LastUpload[RHI::kNullStorageRGBA32FHeapOffset],
                  FakeHeapBackend::StorageSentinel(RHI::Format::RGBA32Float));
        EXPECT_EQ(Backend.LastUpload[RHI::kNullStorageR8HeapOffset],
                  FakeHeapBackend::StorageSentinel(RHI::Format::R8UNorm));
        EXPECT_EQ(Backend.LastUpload[RHI::kNullStorageRGBA16FHeapOffset],
                  FakeHeapBackend::StorageSentinel(RHI::Format::RGBA16Float));
        EXPECT_EQ(Backend.LastUpload[RHI::kNullStorageRGBA8HeapOffset],
                  FakeHeapBackend::StorageSentinel(RHI::Format::RGBA8UNorm));
        EXPECT_EQ(Backend.LastUpload[RHI::kNullStorageR32UIHeapOffset],
                  FakeHeapBackend::StorageSentinel(RHI::Format::R32UInt));
    }

    // No reserved slot may ever be handed out. A view landing anywhere in
    // 0 .. RHI::kFirstAllocatableHeapSlot - 1 would make "I am not using this
    // input" indistinguishable from a real binding, which is the whole hazard the
    // reservation exists to remove.
    TEST_F(HeapFixture, TheAllocatorNeverHandsOutAReservedNullSlot)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        for (u32 i = 0u; i < 6u; ++i)
        {
            const RHI::ResourceHandle resource = MakeResource(910u + i);
            const RHI::ViewHandle view =
                heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::Persistent);
            ASSERT_TRUE(view.IsValid()) << "view " << i;
            EXPECT_GE(RHI::OffsetOf(view).Value, RHI::kFirstAllocatableHeapSlot)
                << "view " << i << " landed on a reserved null slot.";
        }
    }

    // A storage view with no format is refused rather than guessed. A storage
    // image's format is part of its binding contract — it must match the shader's
    // format layout qualifier — so inheriting the resource's format would produce
    // a handle the shader reads through the wrong interpretation.
    //
    // The refusal is the BACKEND's, so this test asserts the desc reaches it
    // carrying Unknown; OpenGLDescriptorHeapBackend's UnsupportedViews counter is
    // what records the decline on a real device.
    TEST_F(HeapFixture, AStorageViewWithNoFormatStillReachesTheBackendForItToDecline)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(920u);
        RHI::ViewDesc desc = RHI::MakeStorageViewDesc(resource, 0u, false, 0u, RHI::Access::StorageWrite,
                                                      RHI::Format::Unknown);

        (void)heap.CreateStorageView(resource, desc, RHI::HeapSlotLifetime::Persistent);
        ASSERT_EQ(Backend.AcquiredViews.size(), 1u);
        EXPECT_EQ(Backend.AcquiredViews.front().FormatOverride, RHI::Format::Unknown);
        EXPECT_EQ(Backend.AcquiredViews.front().Usage, RHI::ViewUsage::Storage);
    }

    // =========================================================================
    // RETIRE vs INVALIDATE — destruction is not re-creation.
    //
    // These exist because conflating the two silently killed the editor: a
    // framebuffer resize deletes its attachments, InvalidateResource was called,
    // and it RE-ACQUIRES a descriptor — making the bindless handle resident again
    // on a texture about to be destroyed. glDeleteTextures on a texture with a
    // resident handle is undefined, and the process exited with no log at all.
    //
    // Neither a compile, the full suite, nor a screenshot A/B could see it: the
    // symptom is a driver-level fault at teardown, and the visual symptom
    // (flicker) is temporal. It took a person resizing a window. These tests are
    // the cheap standing guard that replaces that.
    // =========================================================================

    TEST_F(HeapFixture, RetireResourceReleasesTheDescriptorAndDoesNotReacquireIt)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(950u);
        const RHI::ViewHandle view = heap.CreateView(resource, {}, {}, RHI::HeapSlotLifetime::Persistent);
        ASSERT_TRUE(view.IsValid());

        const u32 acquiresBefore = Backend.Acquires;
        const u32 releasesBefore = Backend.Releases;

        heap.RetireResource(resource);

        EXPECT_EQ(Backend.Releases, releasesBefore + 1u) << "The descriptor must be released.";
        EXPECT_EQ(Backend.Acquires, acquiresBefore)
            << "RETIRE MUST NOT RE-ACQUIRE. InvalidateResource does, which is right for a reload and "
               "fatal for a delete — it re-makes the handle resident on an object that is about to be "
               "destroyed.";
        EXPECT_FALSE(RHI::OffsetOf(view).IsValid())
            << "A retired view's offset must report stale, not resolve into a slot someone else now owns.";
    }

    // The distinction stated as a contract, so a future refactor that "unifies"
    // the two functions fails here instead of in a driver.
    TEST_F(HeapFixture, InvalidateReacquiresWhereRetireDoesNot)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle reloaded = MakeResource(951u);
        ASSERT_TRUE(heap.CreateView(reloaded, {}, {}, RHI::HeapSlotLifetime::Persistent).IsValid());
        const u32 beforeInvalidate = Backend.Acquires;
        heap.InvalidateResource(reloaded);
        EXPECT_EQ(Backend.Acquires, beforeInvalidate + 1u)
            << "A reload must re-describe the view — the object lives on and its handle stays valid.";

        const RHI::ResourceHandle destroyed = MakeResource(952u);
        ASSERT_TRUE(heap.CreateView(destroyed, {}, {}, RHI::HeapSlotLifetime::Persistent).IsValid());
        const u32 beforeRetire = Backend.Acquires;
        heap.RetireResource(destroyed);
        EXPECT_EQ(Backend.Acquires, beforeRetire)
            << "A destruction must NOT re-describe it.";
    }

    // The retired slot must go back to the free list, or a resize storm leaks the
    // persistent region until the heap reports exhaustion for no visible reason.
    TEST_F(HeapFixture, RetiredPersistentSlotsAreReusable)
    {
        SetUpHeap(/*persistent*/ 8u, /*transient*/ 4u);
        auto& heap = RHI::DescriptorHeap::Get();

        // SetUpHeap's first argument is the ALLOCATABLE count, so this is 8 of
        // them — the reserved nulls sit below RHI::kFirstAllocatableHeapSlot and are
        // not taken out of it. Churn well past that.
        for (u32 round = 0u; round < 5u; ++round)
        {
            std::vector<RHI::ResourceHandle> live;
            for (u32 i = 0u; i < 6u; ++i)
            {
                const RHI::ResourceHandle r = MakeResource(960u + round * 10u + i);
                ASSERT_TRUE(heap.CreateView(r, {}, {}, RHI::HeapSlotLifetime::Persistent).IsValid())
                    << "round " << round << " view " << i << " — slots were not returned by RetireResource";
                live.push_back(r);
            }
            for (const RHI::ResourceHandle r : live)
            {
                heap.RetireResource(r);
            }
        }
        EXPECT_EQ(heap.GetStats().PersistentOverflows, 0u);
    }

    // CreateStorageView forces the kind rather than trusting the caller's desc. A
    // hand-rolled desc that forgot `Usage` would otherwise get a SAMPLER
    // descriptor back from a function named CreateStorageView — silent, and the
    // wrong kind is undefined behaviour in the shader rather than an error.
    TEST_F(HeapFixture, CreateStorageViewForcesTheStorageKindOntoAHandRolledDesc)
    {
        SetUpHeap();
        auto& heap = RHI::DescriptorHeap::Get();

        const RHI::ResourceHandle resource = MakeResource(921u);
        RHI::ViewDesc sloppy; // default-constructed: Usage == Sampled
        sloppy.Resource = resource;
        sloppy.FormatOverride = RHI::Format::R32Float;

        ASSERT_TRUE(heap.CreateStorageView(resource, sloppy, RHI::HeapSlotLifetime::Persistent).IsValid());
        ASSERT_EQ(Backend.AcquiredViews.size(), 1u);
        EXPECT_EQ(Backend.AcquiredViews.front().Usage, RHI::ViewUsage::Storage);
    }
} // namespace OloEngine::Tests
