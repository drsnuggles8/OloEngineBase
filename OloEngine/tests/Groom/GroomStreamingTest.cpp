// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"

#include "GroomStrandFixture.h"
#include "GroomBindingFixture.h"
#include "../TestAsyncLoadHooks.h"
#include "../Rendering/PropertyTests/ScopedWarningCapture.h"
#include "OloEngine/Groom/GroomLodBuilder.h"
#include "OloEngine/Groom/GroomBindingBuilder.h"
#include "OloEngine/Groom/GroomStreaming.h"
#include "OloEngine/Groom/GroomPreparedCaster.h"
#include "OloEngine/Renderer/Passes/GroomRenderPass.h"
#include "OloEngine/Renderer/RGCommandContext.h"

#include <gtest/gtest.h>
#include <chrono>
#include <cstring>
#include <thread>
#include <limits>

using namespace OloEngine; // NOLINT(google-build-using-namespace)

namespace
{
    GroomStrandRequest Request()
    {
        GroomStrandRequest request;
        request.Groom = Tests::GroomStrandFixture::MakePelt(384, 4).Groom;
        request.Handle = 1257;
        request.EntityID = 73;
        request.Build.MaxStrands = 384;
        request.Coat.Enabled = true;
        request.Coat.LengthJitter = 0.3f;
        request.Coat.ShadeJitter = 0.2f;
        request.Build.CoatDigest = GroomCoatDigest(request.Coat);
        return request;
    }

    // Opens a start gate when it goes out of scope, on a failed assertion too.
    struct OpensOnExit
    {
        Tasks::FTaskEvent& Gate;
        ~OpensOnExit()
        {
            Gate.Trigger();
        }
    };

    class GroomStreamingTest : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            Tests::EnsureTaskSchedulerStarted();
            RepresentationStreaming::Get().Reset();
            RepresentationStreaming::Get().SetStagingBudget(16u * 1024u * 1024u);
        }
        void TearDown() override
        {
            EXPECT_EQ(RepresentationStreaming::Get().GetStats().StagingCpuBytes, 0u);
            RepresentationStreaming::Get().Reset();
            RepresentationStreaming::Get().SetStagingBudget(0);
        }
    };
} // namespace

TEST_F(GroomStreamingTest, UncookedFloorPreservesSourceIdentityAndBoundsWork)
{
    auto request = Request();
    ASSERT_TRUE(request.Groom);
    const auto groom = request.Groom;
    const auto original = request.Coat.Seed;
    ApplyGroomStreamingFloor(request, 24);
    EXPECT_TRUE(request.StreamingFloor);
    EXPECT_EQ(request.Groom, groom);
    EXPECT_EQ(request.Handle, AssetHandle(1257));
    EXPECT_EQ(request.EntityID, 73);
    EXPECT_EQ(request.Coat.Seed, original);
    EXPECT_EQ(request.Lod.Representation, GroomRepresentation::Strand);
    EXPECT_EQ(request.Build.MaxStrands, 24u);
    EXPECT_LE(request.Build.MaxSegments, 24u * 64u);
    auto first = PrepareGroomGeometry(groom, nullptr, nullptr, request.Build, request.Coat);
    auto reloaded = PrepareGroomGeometry(groom, nullptr, nullptr, request.Build, request.Coat);
    ASSERT_TRUE(first);
    ASSERT_TRUE(reloaded);
    EXPECT_GT(first->Stats.StrandsSelected, 0u);
    EXPECT_LE(first->Stats.StrandsSelected, 24u);
    ASSERT_EQ(first->Vertices.Num(), reloaded->Vertices.Num());
    EXPECT_EQ(std::memcmp(first->Vertices.GetData(), reloaded->Vertices.GetData(),
                          static_cast<sizet>(first->Vertices.Num()) * sizeof(GroomStrandVertex)),
              0);
    EXPECT_LE(first->GetCpuBytes(), DescribeGroomGeometry(request).CpuBytes.GetBytes().value());
}

TEST_F(GroomStreamingTest, CookedCardFloorRetainsTheCompleteTierAndBaseCurveMap)
{
    auto request = Request();
    // Card clump addressing requires a bounded root chart. The strand-only
    // pelt fixture deliberately has unwrapped UVs; use the bound coat here.
    request.Groom = GroomBindingTest::MakeCoat(384, 4);
    ASSERT_TRUE(request.Groom);
    GroomLodLevel cards;
    GroomCardSettings settings;
    settings.CellSize = 0.2f;
    std::string reason;
    ASSERT_TRUE(GroomCooker::Canonicalize(*request.Groom, reason)) << reason;
    ASSERT_TRUE(GroomLodBuilder::BuildCardLevel(*request.Groom, settings, cards, reason)) << reason;
    std::vector<GroomLodLevel> levels;
    levels.push_back(std::move(cards));
    ASSERT_TRUE(GroomLodBuilder::AttachLodLevels(*request.Groom, std::move(levels), reason)) << reason;
    const auto* level = request.Groom->FindLodLevel(GroomRepresentation::Card);
    ASSERT_NE(level, nullptr);
    const auto sourceMap = level->SourceCurves;
    ApplyGroomStreamingFloor(request, 1);
    EXPECT_EQ(request.Lod.Representation, GroomRepresentation::Card);
    EXPECT_EQ(request.LodLevel, level);
    EXPECT_EQ(request.Build.MaxStrands, level->GetCurveCount());
    EXPECT_EQ(request.BuildSource().BaseCurveCount, request.Groom->GetCurveCount());
    EXPECT_EQ(level->SourceCurves, sourceMap);
}

TEST_F(GroomStreamingTest, DisabledResidencyLeavesTheAuthoredRequestUntouched)
{
    GroomRenderPass pass;
    auto request = Request();
    const auto build = request.Build;
    pass.BeginStreamingFrame(1, false, 1);
    pass.ResolveStreamingRequest(request);
    EXPECT_EQ(request.Build, build);
    EXPECT_FALSE(request.StreamingEnabled);
    EXPECT_FALSE(request.StreamingFloor);
    EXPECT_EQ(pass.GetStreamingStats().Requested, 0u);
}

TEST_F(GroomStreamingTest, ALodChangeIsNotAResidencyChangeAndOnlyADemotionIs)
{
    // Scene resets a streamed coat's temporal history (its deformation history
    // and the frame's TAA and ray-traced shadow history) when its RESIDENCY
    // changes. The geometry key changes with every LOD tier and every budget
    // halving, so comparing on it read each hand-over of a streamed coat as a
    // residency change and flickered the whole frame. The token is compared
    // now, and it moves only when residency demotes the coat or restores it.
    auto strands = Request();
    strands.StreamingEnabled = true;
    strands.StreamingKey = 0x1111u;
    auto halved = strands;
    halved.Build.MaxStrands = strands.Build.MaxStrands / 2u;
    halved.StreamingKey = 0x2222u;
    auto cards = strands;
    cards.Lod.Representation = GroomRepresentation::Card;
    cards.StreamingKey = 0x3333u;
    EXPECT_EQ(GroomStreamingResidencyToken(strands), GroomStreamingResidencyToken(halved));
    EXPECT_EQ(GroomStreamingResidencyToken(strands), GroomStreamingResidencyToken(cards));

    // The resolve takes the FLOOR branch when the LOD's own request already is
    // the floor (cards at the cooked card count). Nothing was demoted: the
    // hand-over from strands to that tier is still a tier change.
    auto ownFloor = Request();
    ApplyGroomStreamingFloor(ownFloor, 24);
    ownFloor.StreamingKey = 0x4444u;
    ASSERT_TRUE(ownFloor.StreamingFloor);
    ASSERT_EQ(ownFloor.StreamingFallback, EGroomStreamingFallback::None);
    EXPECT_EQ(GroomStreamingResidencyToken(ownFloor), GroomStreamingResidencyToken(strands));

    // A demotion is a residency change, whatever the floor's key -- and the
    // floor's key moving with the budget while demoted is not.
    auto demoted = ownFloor;
    demoted.StreamingFallback = EGroomStreamingFallback::ResidentBudget;
    EXPECT_NE(GroomStreamingResidencyToken(demoted), GroomStreamingResidencyToken(strands))
        << "a swap from the detail to the floor must still reset the history";
    auto demotedHalved = demoted;
    demotedHalved.StreamingKey = 0x5555u;
    demotedHalved.StreamingFallback = EGroomStreamingFallback::Pending;
    EXPECT_EQ(GroomStreamingResidencyToken(demoted), GroomStreamingResidencyToken(demotedHalved));
}

TEST_F(GroomStreamingTest, QueuedPreparationDrawsFloorAndReadmitsTheSameIdentity)
{
    Tasks::FTaskEvent gate("GroomStreamingPending");
    auto& budget = RepresentationStreaming::Get();
    budget.BeginFrame(1, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
    GroomRenderPass pass;
    pass.SetStreamingStartGate(gate);
    pass.BeginStreamingFrame(1, true, 24);
    auto pending = Request();
    const auto groom = pending.Groom;
    pass.ResolveStreamingRequest(pending);
    EXPECT_TRUE(pending.StreamingPending);
    EXPECT_TRUE(pending.StreamingFloor);
    EXPECT_EQ(pending.StreamingFallback, EGroomStreamingFallback::Pending);
    EXPECT_GT(budget.GetStats().StagingCpuBytes, 0u);
    gate.Trigger();
    pass.SetStreamingStartGate(std::nullopt);
    const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
    bool admitted = false;
    u64 frame = 2;
    while (!admitted && std::chrono::steady_clock::now() < deadline)
    {
        budget.BeginFrame(frame, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
        pass.BeginStreamingFrame(frame++, true, 24);
        auto request = Request();
        request.Groom = groom;
        pass.ResolveStreamingRequest(request);
        admitted = !request.StreamingFloor;
        EXPECT_EQ(request.EntityID, pending.EntityID);
        EXPECT_EQ(request.Handle, pending.Handle);
        EXPECT_EQ(request.Coat.Seed, pending.Coat.Seed);
        std::this_thread::yield();
    }
    EXPECT_TRUE(admitted);
    EXPECT_GT(budget.GetStats().OptionalResidentGpuBytes, 0u);
    // Ready CPU geometry stays charged until real GPU integration or teardown.
    EXPECT_GT(budget.GetStats().StagingCpuBytes, 0u);
}

TEST_F(GroomStreamingTest, MemoryPressureKeepsMandatoryFloorWhileDetailIsReady)
{
    auto& budget = RepresentationStreaming::Get();
    budget.BeginFrame(1, 1, 8u * 1024u * 1024u);
    GroomRenderPass pass;
    pass.BeginStreamingFrame(1, true, 24);
    auto request = Request();
    const auto groom = request.Groom;
    pass.ResolveStreamingRequest(request);
    const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
    u64 frame = 2;
    do
    {
        budget.BeginFrame(frame, 1, 8u * 1024u * 1024u);
        pass.BeginStreamingFrame(frame++, true, 24);
        request = Request();
        request.Groom = groom;
        pass.ResolveStreamingRequest(request);
        std::this_thread::yield();
    } while (request.StreamingPending && std::chrono::steady_clock::now() < deadline);
    EXPECT_FALSE(request.StreamingPending);
    EXPECT_TRUE(request.StreamingFloor);
    EXPECT_EQ(request.StreamingFallback, EGroomStreamingFallback::ResidentBudget);
    EXPECT_EQ(budget.GetStats().OptionalResidentGpuBytes, 0u);
    EXPECT_GT(budget.GetStats().PinnedResidentGpuBytes, 0u);
}

TEST_F(GroomStreamingTest, LastGroomDepartureCancelsPreparationWithoutARenderTarget)
{
    Tasks::FTaskEvent gate("GroomStreamingDeparture");
    auto& budget = RepresentationStreaming::Get();
    budget.BeginFrame(1, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
    GroomRenderPass pass;
    pass.SetStreamingStartGate(gate);
    pass.BeginStreamingFrame(1, true, 24);
    auto request = Request();
    pass.ResolveStreamingRequest(request);
    ASSERT_TRUE(request.StreamingPending);
    pass.BeginStreamingFrame(2, true, 24);
    RGCommandContext context;
    pass.Execute(context); // the real empty-pass boundary owns retirement
    EXPECT_EQ(pass.GetStreamingStats().Cancelled, 1u);
    EXPECT_EQ(budget.GetStats().PinnedResidentGpuBytes, 0u);
    EXPECT_EQ(budget.GetStats().OptionalResidentGpuBytes, 0u);
    EXPECT_EQ(budget.GetStats().StagingCpuBytes, 0u);
    gate.Trigger();
}

TEST_F(GroomStreamingTest, SharedBoundGeometryChargesEntityStateAndRefusesUnbudgetedUploads)
{
    const auto surface = GroomBindingTest::MakeGrid(8);
    auto original = Request();
    original.Groom = GroomBindingTest::MakeCoat(384);
    GroomBindingBuildStats bindingStats;
    std::string reason;
    ASSERT_TRUE(GroomBindingBuilder::Build(*original.Groom, surface.View(), "StreamingBody",
                                           GroomBindingBuildSettings{}, original.Binding, bindingStats, reason))
        << reason;
    original.StreamingGuideSlots = 2;
    original.StreamingDisplacementPoints = 8;
    auto& budget = RepresentationStreaming::Get();
    GroomRenderPass pass;
    pass.SetGpuDeformationEnabled(true);
    budget.BeginFrame(1, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
    pass.BeginStreamingFrame(1, true, 24);
    auto request = original;
    pass.ResolveStreamingRequest(request);
    ASSERT_TRUE(request.StreamingFloor);
    const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
    u64 frame = 2;
    do
    {
        budget.BeginFrame(frame, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
        pass.BeginStreamingFrame(frame++, true, 24);
        request = original;
        pass.ResolveStreamingRequest(request);
        std::this_thread::yield();
    } while (request.StreamingFloor && std::chrono::steady_clock::now() < deadline);
    ASSERT_FALSE(request.StreamingFloor);
    ASSERT_NE(request.StreamingEntityKey, 0u);
    const auto first = budget.GetStats().OptionalResidentGpuBytes;
    auto second = original;
    ++second.EntityID;
    pass.ResolveStreamingRequest(second);
    ASSERT_FALSE(second.StreamingFloor);
    EXPECT_EQ(second.StreamingKey, request.StreamingKey);
    EXPECT_NE(second.StreamingEntityKey, request.StreamingEntityKey);
    const auto entityCapacity = GroomDeformBufferLayout::Make(384, 2, 8).TotalBytes() + 65536u;
    EXPECT_EQ(budget.GetStats().OptionalResidentGpuBytes - first, entityCapacity);

    // A prepared immutable stream alone cannot authorize entity initialization.
    budget.BeginFrame(frame, 8u * 1024u * 1024u, 1);
    pass.BeginStreamingFrame(frame, true, 24);
    auto refused = original;
    pass.ResolveStreamingRequest(refused);
    EXPECT_TRUE(refused.StreamingFloor);
    EXPECT_EQ(refused.StreamingFallback, EGroomStreamingFallback::UploadBudget);
    EXPECT_GT(budget.GetStats().PinnedResidentGpuBytes, 0u);
}

TEST_F(GroomStreamingTest, DeferredSharedIntegrationRequiresTheCurrentFramesUploadAllowance)
{
    const auto surface = GroomBindingTest::MakeGrid(8);
    auto original = Request();
    original.Groom = GroomBindingTest::MakeCoat(384);
    GroomBindingBuildStats bindingStats;
    std::string reason;
    ASSERT_TRUE(GroomBindingBuilder::Build(*original.Groom, surface.View(), "StreamingBody",
                                           GroomBindingBuildSettings{}, original.Binding, bindingStats, reason))
        << reason;
    const auto prepared = PrepareGroomGeometry(original.Groom, original.Binding, nullptr, original.Build, original.Coat);
    ASSERT_TRUE(prepared);
    const u64 sharedUpload = prepared->Stats.VertexBytes + prepared->Stats.IndexBytes * 2u;
    const u64 entityUpload = GroomDeformBufferLayout::Make(static_cast<u32>(prepared->RootCurves.Num()), 0, 0).TotalBytes();
    ASSERT_GT(sharedUpload, entityUpload);
    auto& budget = RepresentationStreaming::Get();
    GroomRenderPass pass;
    pass.SetGpuDeformationEnabled(true);
    budget.BeginFrame(1, 1, 8u * 1024u * 1024u);
    pass.BeginStreamingFrame(1, true, 24);
    auto request = original;
    pass.ResolveStreamingRequest(request);
    const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
    u64 frame = 2;
    do
    {
        // Keep the ready stream out of resident admission until preparation
        // finishes, so the test controls the first possible integration frame.
        budget.BeginFrame(frame, 1, 8u * 1024u * 1024u);
        pass.BeginStreamingFrame(frame++, true, 24);
        request = original;
        pass.ResolveStreamingRequest(request);
        std::this_thread::yield();
    } while (request.StreamingPending && std::chrono::steady_clock::now() < deadline);
    ASSERT_FALSE(request.StreamingPending);
    ASSERT_EQ(request.StreamingFallback, EGroomStreamingFallback::ResidentBudget);

    budget.BeginFrame(frame, 8u * 1024u * 1024u, sharedUpload);
    pass.BeginStreamingFrame(frame++, true, 24);
    request = original;
    pass.ResolveStreamingRequest(request);
    ASSERT_TRUE(request.StreamingFloor);
    EXPECT_EQ(request.StreamingFallback, EGroomStreamingFallback::UploadBudget);
    EXPECT_GT(budget.GetStats().OptionalResidentGpuBytes, 0u);
    EXPECT_GT(budget.GetStats().StagingCpuBytes, 0u);

    // This allowance would initialize the entity if last frame's shared
    // reservation were incorrectly reused, but cannot upload the shared stream.
    budget.BeginFrame(frame, 8u * 1024u * 1024u, entityUpload);
    pass.BeginStreamingFrame(frame++, true, 24);
    request = original;
    pass.ResolveStreamingRequest(request);
    EXPECT_TRUE(request.StreamingFloor) << "unintegrated shared geometry must not reach the detail upload path";
    EXPECT_EQ(request.StreamingFallback, EGroomStreamingFallback::UploadBudget);
    EXPECT_EQ(pass.GetStreamingStats().DetailDraws, 0u);

    budget.BeginFrame(frame, 8u * 1024u * 1024u, sharedUpload + entityUpload);
    pass.BeginStreamingFrame(frame, true, 24);
    request = original;
    pass.ResolveStreamingRequest(request);
    ASSERT_FALSE(request.StreamingFloor);
    EXPECT_NE(request.StreamingEntityKey, 0u);
    EXPECT_EQ(budget.GetStats().UploadedBytesThisFrame, sharedUpload + entityUpload);
    const u64 admittedBytes = budget.GetStats().UploadedBytesThisFrame;
    auto repeated = original;
    pass.ResolveStreamingRequest(repeated);
    EXPECT_FALSE(repeated.StreamingFloor);
    EXPECT_EQ(budget.GetStats().UploadedBytesThisFrame, admittedBytes) << "shadow and beauty must share one transfer admission";
}

// #2108: the streaming figures describe the world being drawn. A world reset
// gave back the old world's loads and assets but left its requests, pending
// loads and CPU bytes in the stats, and the next world's first frame, at the
// frame index a test's set-up restarts, did not begin a frame that cleared them.
TEST_F(GroomStreamingTest, AWorldResetForgetsTheOldWorldsStreamingFigures)
{
    Tasks::FTaskEvent gate("GroomStreamingWorldReset");
    auto& budget = RepresentationStreaming::Get();
    budget.BeginFrame(1, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
    GroomRenderPass pass;
    // Destroyed before the pass, whose load queue waits for every task: a
    // failed assertion must not leave one waiting behind the closed gate.
    const OpensOnExit open{ gate };
    pass.SetStreamingStartGate(gate);
    pass.BeginStreamingFrame(1, true, 24);
    auto request = Request();
    const u32 groomRefsBefore = request.Groom->GetRefCount();
    pass.ResolveStreamingRequest(request);
    ASSERT_TRUE(request.StreamingPending);
    ASSERT_EQ(request.Build.MaxStrands, 24u) << "the pending coat draws the frame's fallback";
    const FGroomStreamingStats drawn = pass.GetStreamingStats();
    ASSERT_EQ(drawn.Requested, 1u);
    ASSERT_EQ(drawn.Pending, 1u);
    ASSERT_GT(drawn.BaseCpuBytes, 0u);

    pass.DropWorldCache();
    const FGroomStreamingStats reset = pass.GetStreamingStats();
    EXPECT_EQ(reset.Requested, 0u);
    EXPECT_EQ(reset.Pending, 0u);
    EXPECT_EQ(reset.DetailDraws, 0u);
    EXPECT_EQ(reset.FallbackDraws, 0u);
    EXPECT_EQ(reset.BaseCpuBytes, 0u);
    EXPECT_EQ(reset.FloorGpuBytes, 0u);
    EXPECT_EQ(reset.OptionalGpuBytes, 0u);
    EXPECT_EQ(budget.GetStats().StagingCpuBytes, 0u);
    // The preparation sits behind the closed gate: the reset cancelled it, and
    // the old world's groom must not live on in its work closure meanwhile.
    EXPECT_EQ(request.Groom->GetRefCount(), groomRefsBefore) << "the cancelled preparation still holds the old world's groom";

    // The next world's first frame, at the same frame index, is a frame: it
    // takes its own fallback, and counts its own coat once.
    budget.BeginFrame(1, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
    pass.BeginStreamingFrame(1, true, 12);
    auto next = Request();
    pass.ResolveStreamingRequest(next);
    EXPECT_EQ(next.Build.MaxStrands, 12u) << "the first frame after the reset kept the old world's fallback";
    EXPECT_EQ(pass.GetStreamingStats().Requested, 1u);
    EXPECT_EQ(pass.GetStreamingStats().BaseCpuBytes, drawn.BaseCpuBytes);

    pass.DropWorldCache();
}

// #2108: a preparation that failed is not asked for again, by key, and the key
// mixes the groom's address and the coat's settings, which the next world's
// coat can share. A world reset forgets the failure, so the same coat is tried
// again. (A preparation that builds no ribbon fails: no segment is allowed.)
TEST_F(GroomStreamingTest, AWorldResetLetsAFailedPreparationBeTriedAgain)
{
    auto& budget = RepresentationStreaming::Get();
    GroomRenderPass pass;
    const auto failing = []
    {
        auto request = Request();
        request.Build.MaxSegments = 0;
        return request;
    };
    const auto groom = failing().Groom;
    const auto resolve = [&](u64 frame)
    {
        budget.BeginFrame(frame, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
        pass.BeginStreamingFrame(frame, true, 24);
        auto request = failing();
        request.Groom = groom;
        pass.ResolveStreamingRequest(request);
        return request;
    };

    GroomStrandRequest request = resolve(1);
    ASSERT_TRUE(request.StreamingPending) << "the preparation was not queued";
    const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
    u64 frame = 2;
    while (request.StreamingFallback != EGroomStreamingFallback::PreparationFailed &&
           std::chrono::steady_clock::now() < deadline)
    {
        request = resolve(frame++);
        std::this_thread::yield();
    }
    ASSERT_EQ(request.StreamingFallback, EGroomStreamingFallback::PreparationFailed);
    request = resolve(frame++);
    ASSERT_EQ(request.StreamingFallback, EGroomStreamingFallback::PreparationFailed)
        << "a failed preparation was asked for again within its world";
    ASSERT_FALSE(request.StreamingPending);

    pass.DropWorldCache();
    request = resolve(frame++);
    EXPECT_TRUE(request.StreamingPending) << "the next world's same coat was not tried again";
    EXPECT_NE(request.StreamingFallback, EGroomStreamingFallback::PreparationFailed);

    pass.DropWorldCache();
}

TEST_F(GroomStreamingTest, StagingPressureLeavesAnExplicitFloorWithoutStartingWork)
{
    auto& budget = RepresentationStreaming::Get();
    budget.SetStagingBudget(1);
    budget.BeginFrame(1, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
    const Tests::ScopedWarningCapture warnings;
    GroomRenderPass pass;
    pass.BeginStreamingFrame(1, true, 24);
    auto request = Request();
    pass.ResolveStreamingRequest(request);
    EXPECT_TRUE(request.StreamingFloor);
    EXPECT_FALSE(request.StreamingPending);
    EXPECT_EQ(request.StreamingFallback, EGroomStreamingFallback::StagingBudget);
    EXPECT_EQ(pass.GetStreamingStats().LastFallback, EGroomStreamingFallback::StagingBudget);
    EXPECT_EQ(budget.GetStats().StagingCpuBytes, 0u);

    // A preparation bigger than the whole staging budget can never start: the
    // coat would stay on its floor for good. That is said, once, not per frame.
    budget.BeginFrame(2, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
    pass.BeginStreamingFrame(2, true, 24);
    auto again = Request();
    again.Groom = request.Groom;
    pass.ResolveStreamingRequest(again);
    EXPECT_EQ(warnings.Count("never streamed in"), 1u);
}

TEST_F(GroomStreamingTest, ATierLargerThanAFramesWholeUploadIsSaidToNeverStreamIn)
{
    // Prepared, the tier is built whole in one frame; with a one-byte upload
    // allowance it never is, frame after frame. Said once, with the floor kept.
    auto& budget = RepresentationStreaming::Get();
    const Tests::ScopedWarningCapture warnings;
    GroomRenderPass pass;
    const auto groom = Request().Groom;
    const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
    u64 frame = 1;
    u32 fallbacksAfterWarning = 0;
    while (std::chrono::steady_clock::now() < deadline && fallbacksAfterWarning < 3u)
    {
        budget.BeginFrame(frame, 8u * 1024u * 1024u, 1u);
        pass.BeginStreamingFrame(frame++, true, 24);
        auto request = Request();
        request.Groom = groom;
        pass.ResolveStreamingRequest(request);
        EXPECT_TRUE(request.StreamingFloor);
        if (warnings.Count("never streamed in") != 0u)
        {
            EXPECT_EQ(request.StreamingFallback, EGroomStreamingFallback::UploadBudget);
            ++fallbacksAfterWarning;
        }
        std::this_thread::yield();
    }
    EXPECT_EQ(fallbacksAfterWarning, 3u) << "the preparation never completed";
    EXPECT_EQ(warnings.Count("never streamed in"), 1u);
}

TEST_F(GroomStreamingTest, APreparationThatFitsTheStagingBudgetIsNotWarnedAbout)
{
    // The control: the fixture's 16 MiB staging budget fits the request, which
    // is queued, not refused, and nothing is said.
    auto& budget = RepresentationStreaming::Get();
    budget.BeginFrame(1, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
    const Tests::ScopedWarningCapture warnings;
    GroomRenderPass pass;
    pass.BeginStreamingFrame(1, true, 24);
    auto request = Request();
    pass.ResolveStreamingRequest(request);
    EXPECT_TRUE(request.StreamingPending);
    EXPECT_EQ(warnings.Count("never streamed in"), 0u);
}

TEST_F(GroomStreamingTest, ExtremeRetiringBackingReportsResidentPressureWithoutWrapping)
{
    auto& budget = RepresentationStreaming::Get();
    budget.SetRetiringGpuBytes(std::numeric_limits<u64>::max());
    budget.BeginFrame(1, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
    GroomRenderPass pass;
    pass.BeginStreamingFrame(1, true, 24);
    auto original = Request();
    auto request = original;
    pass.ResolveStreamingRequest(request);
    const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
    u64 frame = 2;
    do
    {
        budget.BeginFrame(frame, 8u * 1024u * 1024u, 8u * 1024u * 1024u);
        pass.BeginStreamingFrame(frame++, true, 24);
        request = original;
        pass.ResolveStreamingRequest(request);
        std::this_thread::yield();
    } while (request.StreamingPending && std::chrono::steady_clock::now() < deadline);
    EXPECT_FALSE(request.StreamingPending);
    EXPECT_TRUE(request.StreamingFloor);
    EXPECT_EQ(request.StreamingFallback, EGroomStreamingFallback::ResidentBudget);
    EXPECT_EQ(budget.GetStats().OptionalResidentGpuBytes, 0u);
}

// #1591: the rule that decides whether a frame builds an arriving bound coat.
// The pass's evidence tests drive it end to end; these pin each arm.
namespace
{
    [[nodiscard]] GroomFirstBuildInputs ArrivingCoat()
    {
        GroomFirstBuildInputs in;
        in.MaxFirstBuilds = 8;
        in.MaxRestStreamBuilds = 1;
        in.CacheBytes = 100;
        in.CacheBudgetBytes = 1000;
        return in;
    }
} // namespace

// #1839: a bound coat's rest stream is prepared on a task worker and built on
// the main thread from the payload. The worker reads the caster's order, pose
// and reach off the walk's measures; the main thread used to read them off the
// whole vertex array. The two must be the same caster, or a coat changing tier
// would cast another shadow than the same coat built inline.
TEST_F(GroomStreamingTest, AWorkerPreparedRestStreamCarriesTheCasterTheMainThreadWouldBuild)
{
    const auto surface = GroomBindingTest::MakeGrid(8);
    auto request = Request();
    request.Groom = GroomBindingTest::MakeCoat(384);
    GroomBindingBuildStats bindingStats;
    std::string reason;
    ASSERT_TRUE(GroomBindingBuilder::Build(*request.Groom, surface.View(), "PreparedBody", GroomBindingBuildSettings{},
                                           request.Binding, bindingStats, reason))
        << reason;

    // Through the queue and a task worker, as ResolveRestPreparation sends it.
    FRepresentationLoadQueue queue;
    const Ref<GroomAsset> groom = request.Groom;
    const Ref<GroomBindingAsset> binding = request.Binding;
    const auto build = request.Build;
    const auto coat = request.Coat;
    ASSERT_EQ(queue.Request(1839u, DescribeGroomGeometry(request),
                            [groom, binding, build, coat]()
                            { return PrepareGroomGeometry(groom, binding, nullptr, build, coat, nullptr, true)
                                  .As<FRepresentationPayload>(); }),
              ERepresentationRequestResult::Queued);
    TArray<FCompletedRepresentationLoad> completed;
    const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
    while (completed.IsEmpty() && std::chrono::steady_clock::now() < deadline)
    {
        queue.RetrieveCompleted(completed);
        std::this_thread::yield();
    }
    ASSERT_EQ(completed.Num(), 1);
    const u64 ticket = completed[0].StagingTicket;
    {
        const Ref<FPreparedGroomGeometry> prepared = completed[0].Payload.As<FPreparedGroomGeometry>();
        completed[0].Payload = nullptr;
        ASSERT_TRUE(prepared);
        ASSERT_TRUE(prepared->HasRestMeasures) << "a bound coat's preparation carried no reach";
        ASSERT_TRUE(prepared->Caster.IsUsable()) << "a bound coat's preparation carried no caster";
        EXPECT_GT(prepared->PrepareMicroseconds, 0u);

        // The main thread's form of the same caster, from the whole stream.
        const auto vertices = FPreparedGroomGeometry::View(prepared->Vertices);
        const GroomPreparedCaster reference = PrepareGroomCaster(
            vertices, FPreparedGroomGeometry::View(prepared->Indices),
            FPreparedGroomGeometry::View(prepared->StrandFirstIndex), FPreparedGroomGeometry::View(prepared->CasterStrands),
            FPreparedGroomGeometry::View(prepared->RootCurves), binding.Raw(), true, nullptr, nullptr);
        ASSERT_TRUE(reference.IsUsable());
        EXPECT_EQ(prepared->Caster.Order.Indices, reference.Order.Indices) << "the worker ordered the caster differently";
        ASSERT_EQ(prepared->Caster.Order.Runs.size(), reference.Order.Runs.size());
        for (sizet run = 0; run < reference.Order.Runs.size(); ++run)
        {
            EXPECT_EQ(prepared->Caster.Order.Runs[run].FirstIndex, reference.Order.Runs[run].FirstIndex) << "run " << run;
        }
        const GroomCasterPose& pose = prepared->Caster.Pose;
        ASSERT_TRUE(pose.IsUsable());
        EXPECT_EQ(pose.Runs.size(), reference.Pose.Runs.size());
        EXPECT_EQ(pose.Triangles, reference.Pose.Triangles);
        EXPECT_EQ(pose.EntryCurves, reference.Pose.EntryCurves);
        ASSERT_EQ(pose.Entries.size(), reference.Pose.Entries.size());
        for (sizet entry = 0; entry < pose.Entries.size(); ++entry)
        {
            EXPECT_EQ(pose.Entries[entry].Slot, reference.Pose.Entries[entry].Slot) << "entry " << entry;
            EXPECT_EQ(pose.Entries[entry].Strands, reference.Pose.Entries[entry].Strands) << "entry " << entry;
        }
        EXPECT_FLOAT_EQ(prepared->Caster.MaxStrandLength, reference.MaxStrandLength);

        f32 reachSq = 0.0f;
        f32 widest = 0.0f;
        for (const GroomStrandVertex& vertex : vertices)
        {
            AccumulateGroomRestReach(reachSq, widest, vertex.Position, vertex.Radius);
        }
        EXPECT_FLOAT_EQ(prepared->MaxReach, std::sqrt(reachSq));
        EXPECT_FLOAT_EQ(prepared->MaxRadius, widest);

        // A posed coat bake's centrelines, walked on the worker as the first
        // posed bake walks them on the main thread.
        ASSERT_TRUE(prepared->HasPoseSegments);
        std::vector<GroomRestPoseSegment> poseReference;
        const GroomCoatContext coatContext{ &coat, groom->GetGroupCoats() };
        (void)BuildGroomRestPoseSegments(GroomBuildSource::FromAsset(*groom), build, *binding, &coatContext,
                                         poseReference);
        ASSERT_EQ(prepared->PoseSegments.size(), poseReference.size());
        ASSERT_FALSE(poseReference.empty());
        EXPECT_EQ(std::memcmp(prepared->PoseSegments.data(), poseReference.data(),
                              poseReference.size() * sizeof(GroomRestPoseSegment)),
                  0)
            << "the worker walked other centrelines than the main thread";
    }
    // The payload is gone: its staging goes back, as TearDown checks.
    queue.ReleaseStaging(ticket);
}

TEST(GroomFirstBuild, ACoatAlreadyCachedIsNeverHeldBack)
{
    GroomFirstBuildInputs in = ArrivingCoat();
    in.Cached = true;
    in.NeedsRestStream = true;
    in.FirstBuildsThisFrame = in.MaxFirstBuilds;
    in.RestStreamBuildsThisFrame = in.MaxRestStreamBuilds;
    in.CacheBytes = 5000;
    in.EvictableBytes = 4000;
    EXPECT_EQ(DecideGroomFirstBuild(in), GroomFirstBuildVerdict::Admitted)
        << "a coat on screen that changes tier would vanish for a frame";
}

TEST(GroomFirstBuild, ArrivalsAreBuiltUpToTheFrameAllowance)
{
    GroomFirstBuildInputs in = ArrivingCoat();
    in.FirstBuildsThisFrame = in.MaxFirstBuilds - 1u;
    EXPECT_EQ(DecideGroomFirstBuild(in), GroomFirstBuildVerdict::Admitted);
    in.FirstBuildsThisFrame = in.MaxFirstBuilds;
    EXPECT_EQ(DecideGroomFirstBuild(in), GroomFirstBuildVerdict::Allowance);
}

TEST(GroomFirstBuild, OnlyOneNewRestStreamIsBuiltAFrame)
{
    GroomFirstBuildInputs in = ArrivingCoat();
    in.NeedsRestStream = true;
    EXPECT_EQ(DecideGroomFirstBuild(in), GroomFirstBuildVerdict::Admitted);
    in.RestStreamBuildsThisFrame = 1u;
    EXPECT_EQ(DecideGroomFirstBuild(in), GroomFirstBuildVerdict::Allowance);
    in.NeedsRestStream = false;
    EXPECT_EQ(DecideGroomFirstBuild(in), GroomFirstBuildVerdict::Admitted)
        << "a coat sharing an existing stream does not spend the stream allowance";
}

TEST(GroomFirstBuild, TheBudgetHoldsAnArrivalOnlyWhileEvictionCanMakeRoom)
{
    GroomFirstBuildInputs in = ArrivingCoat();
    in.CacheBytes = 1500;
    in.EvictableBytes = 300;
    EXPECT_EQ(DecideGroomFirstBuild(in), GroomFirstBuildVerdict::Budget);
    in.EvictableBytes = 0;
    EXPECT_EQ(DecideGroomFirstBuild(in), GroomFirstBuildVerdict::Admitted)
        << "with nothing to evict the scene needs more than the budget: build it and let the warning say so";
    in.CacheBytes = in.CacheBudgetBytes;
    in.EvictableBytes = 300;
    EXPECT_EQ(DecideGroomFirstBuild(in), GroomFirstBuildVerdict::Admitted) << "at the budget is within it";
}

TEST(GroomFirstBuild, TheAllowanceIsReportedBeforeTheBudget)
{
    GroomFirstBuildInputs in = ArrivingCoat();
    in.FirstBuildsThisFrame = in.MaxFirstBuilds;
    in.CacheBytes = 1500;
    in.EvictableBytes = 300;
    EXPECT_EQ(DecideGroomFirstBuild(in), GroomFirstBuildVerdict::Allowance);
}
