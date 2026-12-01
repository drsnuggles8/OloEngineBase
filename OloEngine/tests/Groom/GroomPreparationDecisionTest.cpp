// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"

#include "GroomStrandFixture.h"
#include "OloEngine/Groom/GroomPreparationDecision.h"
#include "OloEngine/Groom/GroomPreparedCoatVolume.h"

#include <gtest/gtest.h>

#include <cstring>
#include <limits>
#include <span>
#include <vector>

using namespace OloEngine; // NOLINT(google-build-using-namespace)

// =============================================================================
// What a coat changing tier hands a worker (#1839, #1895), pinned on the CPU.
//
// GroomRestPreparationEvidenceTest shows the same thing in a frame, on both
// backends, but only where a GPU runs. These run everywhere: a change that
// sends a crossing back to the inline build -- the 283-436 ms frame #1839
// removed, or the 83-152 ms coat bake #1895 removed -- fails here first.
// =============================================================================

namespace
{
    // A coat crossing into a tier whose stream is not built, with the tier it
    // drew still built and a worker slot free.
    [[nodiscard]] GroomRestPreparationState RestCrossing()
    {
        GroomRestPreparationState state;
        state.OnWorker = true;
        state.HasPreviousTier = true;
        state.InFlight = 0;
        state.InFlightCap = 2;
        return state;
    }

    // A coat baked at rest whose new tier has no volume of its own, while the
    // volume its previous tier baked is still held.
    [[nodiscard]] GroomCoatPreparationState CoatCrossing()
    {
        GroomCoatPreparationState state;
        state.OnWorker = true;
        state.WorkerCanBake = true;
        state.HasOwnVolume = false;
        state.HasPreviousVolume = true;
        state.InFlight = 0;
        state.InFlightCap = 2;
        return state;
    }
} // namespace

TEST(GroomPreparationDecision, ATierCrossingSendsTheRestStreamToAWorkerAndKeepsTheTier)
{
    // The case #1839 is about. Negative control: answering BuildHere here is
    // the inline walk, and this fails.
    EXPECT_EQ(DecideGroomRestPreparation(RestCrossing()), GroomRestPreparationAction::StartAndKeepTier);
}

TEST(GroomPreparationDecision, AWaitingCoatKeepsItsTierUntilItsVerticesAreUploadedAndTheFrameHasRoom)
{
    GroomRestPreparationState state = RestCrossing();
    state.PreparationExists = true;
    state.InFlight = 1;
    EXPECT_EQ(DecideGroomRestPreparation(state), GroomRestPreparationAction::KeepTier) << "still on the worker";
    state.PreparationUploaded = true;
    EXPECT_EQ(DecideGroomRestPreparation(state), GroomRestPreparationAction::KeepTier)
        << "uploaded, but the frame already built its one prepared stream";
    state.IntegrationGranted = true;
    EXPECT_EQ(DecideGroomRestPreparation(state), GroomRestPreparationAction::IntegrateNow);
}

TEST(GroomPreparationDecision, ARestStreamIsBuiltHereOnlyWhenThereIsNothingToKeepOrTheWorkerFailed)
{
    GroomRestPreparationState first = RestCrossing();
    first.HasPreviousTier = false;
    EXPECT_EQ(DecideGroomRestPreparation(first), GroomRestPreparationAction::BuildHere)
        << "a first build has no tier to keep: #1591's staged inline build";

    GroomRestPreparationState failed = RestCrossing();
    failed.PreparationExists = true;
    failed.PreparationFailed = true;
    EXPECT_EQ(DecideGroomRestPreparation(failed), GroomRestPreparationAction::BuildHere);

    GroomRestPreparationState resident = RestCrossing();
    resident.StreamResident = true;
    EXPECT_EQ(DecideGroomRestPreparation(resident), GroomRestPreparationAction::BuildHere) << "already built";

    GroomRestPreparationState off = RestCrossing();
    off.OnWorker = false;
    EXPECT_EQ(DecideGroomRestPreparation(off), GroomRestPreparationAction::BuildHere)
        << "the evidence suites' inline path";
}

TEST(GroomPreparationDecision, NoFreeWorkerSlotKeepsTheTierWithoutStartingOrBuilding)
{
    GroomRestPreparationState state = RestCrossing();
    state.InFlight = state.InFlightCap;
    EXPECT_EQ(DecideGroomRestPreparation(state), GroomRestPreparationAction::KeepTier);
}

TEST(GroomPreparationDecision, ACoatChangingTierBakesOnAWorkerAndDrawsItsPreviousVolume)
{
    // The case #1895 is about. Negative control: answering BakeHere here is
    // the inline bake, and this fails.
    EXPECT_EQ(DecideGroomCoatPreparation(CoatCrossing()), GroomCoatPreparationAction::StartAndBorrow);

    GroomCoatPreparationState waiting = CoatCrossing();
    waiting.PreparationExists = true;
    waiting.InFlight = 1;
    EXPECT_EQ(DecideGroomCoatPreparation(waiting), GroomCoatPreparationAction::WaitOnBorrowed);
    waiting.PreparationLanded = true;
    EXPECT_EQ(DecideGroomCoatPreparation(waiting), GroomCoatPreparationAction::WaitOnBorrowed)
        << "landed, but the frame already installed its one";
    waiting.InstallGranted = true;
    EXPECT_EQ(DecideGroomCoatPreparation(waiting), GroomCoatPreparationAction::InstallNow);

    GroomCoatPreparationState full = CoatCrossing();
    full.InFlight = full.InFlightCap;
    EXPECT_EQ(DecideGroomCoatPreparation(full), GroomCoatPreparationAction::WaitOnBorrowed)
        << "no free slot: it waits on what it draws, it does not bake here";
}

TEST(GroomPreparationDecision, ACoatVolumeIsBakedHereWhenNothingCouldBeDrawnMeanwhile)
{
    GroomCoatPreparationState arrival = CoatCrossing();
    arrival.HasPreviousVolume = false;
    EXPECT_EQ(DecideGroomCoatPreparation(arrival), GroomCoatPreparationAction::BakeHere)
        << "an arrival has no previous tier's volume to draw";

    GroomCoatPreparationState noPose = CoatCrossing();
    noPose.WorkerCanBake = false;
    EXPECT_EQ(DecideGroomCoatPreparation(noPose), GroomCoatPreparationAction::BakeHere)
        << "nothing a worker could bake from (a posed coat with no drawn pose this frame)";

    GroomCoatPreparationState own = CoatCrossing();
    own.HasOwnVolume = true;
    EXPECT_EQ(DecideGroomCoatPreparation(own), GroomCoatPreparationAction::BakeHere)
        << "a coat with a volume of its own keeps drawing it under the count budget";

    GroomCoatPreparationState failed = CoatCrossing();
    failed.PreparationExists = true;
    failed.PreparationFailed = true;
    EXPECT_EQ(DecideGroomCoatPreparation(failed), GroomCoatPreparationAction::BakeHere);

    GroomCoatPreparationState off = CoatCrossing();
    off.OnWorker = false;
    EXPECT_EQ(DecideGroomCoatPreparation(off), GroomCoatPreparationAction::BakeHere);
}

namespace
{
    // The main thread's rest bake, as GroomRenderPass::AcquireCoatVolume makes
    // it from a kept walk: the subset its occupancy allows, the width scale,
    // the bin and the pack.
    struct InlineBake
    {
        GroomCoatShadow::DensityVolume Volume;
        std::vector<u16> Half;
        std::vector<f32> Float;
        bool IsHalf = true;
        u32 Stride = 1;
        u32 Emitted = 0;
        u32 Occupied = 0;
    };

    [[nodiscard]] InlineBake BakeInline(std::span<const GroomCoatShadow::CoatSegment> walked, u32 occupied,
                                        u32 occupancyResolution, u32 resolution, f32 widthScale, f32 perVoxel)
    {
        InlineBake bake;
        bake.Stride = GroomCoatShadow::CoatBakeSubsetStride(
            walked.size(), GroomCoatShadow::EstimateCoatOccupiedVoxels(occupied, occupancyResolution, resolution),
            perVoxel);
        std::vector<GroomCoatShadow::CoatSegment> segments;
        (void)GroomCoatShadow::SubsampleCoatSegments(walked, bake.Stride, segments);
        for (GroomCoatShadow::CoatSegment& segment : segments)
        {
            segment.RadiusA *= widthScale;
            segment.RadiusB *= widthScale;
        }
        const f32 extent = segments.size() < walked.size() && !walked.empty()
                               ? static_cast<f32>(segments.size()) / static_cast<f32>(walked.size())
                               : 1.0f;
        bake.Emitted = static_cast<u32>(segments.size());
        GroomCoatShadow::DensityVolumeSettings settings;
        settings.Resolution = resolution;
        settings.RadiusExtent = extent;
        GroomCoatShadow::DensityVolumeBuildStats stats;
        EXPECT_TRUE(GroomCoatShadow::BuildDensityVolume(segments, settings, bake.Volume, &stats));
        bake.Occupied = stats.OccupiedVoxels;
        bake.IsHalf = PackGroomCoatVolume(bake.Volume, bake.Half, bake.Float);
        return bake;
    }

    void ExpectSameBake(const FPreparedCoatVolume& worker, const InlineBake& inlineBake)
    {
        EXPECT_EQ(worker.Stride, inlineBake.Stride);
        EXPECT_EQ(worker.Emitted, inlineBake.Emitted);
        EXPECT_EQ(worker.OccupiedVoxels, inlineBake.Occupied);
        EXPECT_EQ(worker.Volume.Dimensions, inlineBake.Volume.Dimensions);
        ASSERT_EQ(worker.Half, inlineBake.IsHalf);
        if (worker.Half)
        {
            ASSERT_EQ(worker.HalfTexels.size(), inlineBake.Half.size());
            EXPECT_EQ(std::memcmp(worker.HalfTexels.data(), inlineBake.Half.data(), inlineBake.Half.size() * sizeof(u16)),
                      0)
                << "the worker's texels are not the main thread's";
        }
        else
        {
            ASSERT_EQ(worker.FloatTexels.size(), inlineBake.Float.size());
            EXPECT_EQ(
                std::memcmp(worker.FloatTexels.data(), inlineBake.Float.data(), inlineBake.Float.size() * sizeof(f32)),
                0);
        }
    }
} // namespace

TEST(GroomPreparedCoatVolume, AWorkerBakeIsTheBakeTheMainThreadMakesWithOrWithoutAKeptWalk)
{
    const Tests::GroomStrandFixture::StrandCoat coat = Tests::GroomStrandFixture::MakePelt(600u, 8u);
    ASSERT_TRUE(coat.Groom);
    GroomStrandBuildSettings build;
    build.MaxStrands = 300u;
    const GroomCoatShadow::CoatRebakePolicy policy;
    constexpr u32 kResolution = 32u;
    constexpr f32 kWidthScale = 1.5f;

    // The walk the pass keeps (AcquireRestWalk walks through the same function).
    TArray<GroomCoatShadow::CoatSegment> walk;
    std::vector<GroomRestCentreline> lines;
    std::vector<GroomCoatShadow::CoatSegment> scratch;
    WalkGroomRestCoat(*coat.Groom, build, nullptr, lines, scratch, walk);
    ASSERT_GT(walk.Num(), 0);
    const std::span<const GroomCoatShadow::CoatSegment> walked{ walk.GetData(), static_cast<sizet>(walk.Num()) };

    GroomRestCoatBakeJob job;
    job.Groom = coat.Groom;
    job.Build = build;
    job.Resolution = kResolution;
    job.WidthScale = kWidthScale;
    job.SegmentsPerOccupiedVoxel = policy.BakeSegmentsPerOccupiedVoxel;

    // No walk kept: the worker walks, and hands the walk back to be kept.
    const Ref<FPreparedCoatVolume> walkedHere = PrepareGroomRestCoatVolume(job);
    ASSERT_TRUE(walkedHere);
    EXPECT_TRUE(walkedHere->Walked);
    ASSERT_EQ(walkedHere->Walk.Num(), walk.Num());
    EXPECT_EQ(std::memcmp(walkedHere->Walk.GetData(), walk.GetData(),
                          static_cast<sizet>(walk.Num()) * sizeof(GroomCoatShadow::CoatSegment)),
              0)
        << "the worker's walk is not the pass's";
    ExpectSameBake(*walkedHere, BakeInline(walked, 0u, 0u, kResolution, kWidthScale, policy.BakeSegmentsPerOccupiedVoxel));

    // A kept walk whose occupancy allows a subset: the worker reads it in place
    // and takes the subset the main thread would.
    job.WalkOwner = Ref<FPreparedCoatVolume>::Create(); // any RefCounted owner keeps a span alive
    job.Walked = walked;
    job.WalkOccupiedVoxels = 40u;
    job.WalkOccupancyResolution = kResolution;
    const Ref<FPreparedCoatVolume> fromKept = PrepareGroomRestCoatVolume(job);
    ASSERT_TRUE(fromKept);
    EXPECT_FALSE(fromKept->Walked);
    EXPECT_EQ(fromKept->Walk.Num(), 0);
    const InlineBake subset =
        BakeInline(walked, 40u, kResolution, kResolution, kWidthScale, policy.BakeSegmentsPerOccupiedVoxel);
    EXPECT_GT(subset.Stride, 1u) << "the occupancy chosen should allow a subset, or this case pins nothing new";
    ExpectSameBake(*fromKept, subset);
    EXPECT_LT(fromKept->RadiusExtent, 1.0f);
}

TEST(GroomPreparedCoatVolume, AWidthScaleThatIsNotAPositiveNumberBakesNothing)
{
    const Tests::GroomStrandFixture::StrandCoat coat = Tests::GroomStrandFixture::MakePelt(100u, 6u);
    GroomRestCoatBakeJob job;
    job.Groom = coat.Groom;
    job.Resolution = 16u;
    job.WidthScale = 0.0f;
    EXPECT_FALSE(PrepareGroomRestCoatVolume(job));
    job.WidthScale = std::numeric_limits<f32>::quiet_NaN();
    EXPECT_FALSE(PrepareGroomRestCoatVolume(job));
}

TEST(GroomPreparedCoatVolume, AWorkerPoseBakeIsTheBakeTheMainThreadMakesAndKeepsItsPose)
{
    // A drawn pose stands in as the asset's segments: the bake reads only them.
    const Tests::GroomStrandFixture::StrandCoat coat = Tests::GroomStrandFixture::MakePelt(400u, 8u);
    ASSERT_TRUE(coat.Groom);
    TArray<GroomCoatShadow::CoatSegment> walk;
    std::vector<GroomRestCentreline> lines;
    std::vector<GroomCoatShadow::CoatSegment> scratch;
    WalkGroomRestCoat(*coat.Groom, GroomStrandBuildSettings{}, nullptr, lines, scratch, walk);
    ASSERT_GT(walk.Num(), 0);
    const std::vector<GroomCoatShadow::CoatSegment> pose(walk.GetData(), walk.GetData() + walk.Num());
    constexpr u32 kResolution = 32u;
    constexpr f32 kWidthScale = 1.25f;
    constexpr f32 kExtent = 0.5f; // a half subset, as the pass passes it

    GroomPoseCoatBakeJob job;
    job.Pose = pose;
    job.WidthScale = kWidthScale;
    job.Resolution = kResolution;
    job.RadiusExtent = kExtent;
    job.PoseStride = 2u;
    job.FullPoseSegments = pose.size() * 2u;
    const Ref<FPreparedCoatVolume> worker = PrepareGroomPoseCoatVolume(std::move(job));
    ASSERT_TRUE(worker);

    // The inline pose bake (AcquireCoatVolume): segments from the pose at the
    // width scale, binned on the full pose's grid, packed.
    std::vector<GroomCoatShadow::CoatSegment> segments;
    const u32 emitted = GroomCoatShadow::BuildCoatSegmentsFromPose(pose, kWidthScale, segments);
    GroomCoatShadow::DensityVolumeSettings settings;
    settings.Resolution = kResolution;
    settings.RadiusExtent = kExtent;
    GroomCoatShadow::DensityVolume volume;
    GroomCoatShadow::DensityVolumeBuildStats stats;
    ASSERT_TRUE(GroomCoatShadow::BuildDensityVolume(segments, settings, volume, &stats));
    std::vector<u16> half;
    std::vector<f32> full;
    const bool isHalf = PackGroomCoatVolume(volume, half, full);

    EXPECT_TRUE(worker->FromPose);
    EXPECT_EQ(worker->Emitted, emitted);
    EXPECT_EQ(worker->OccupiedVoxels, stats.OccupiedVoxels);
    EXPECT_EQ(worker->PoseStride, 2u);
    EXPECT_EQ(worker->FullPoseSegments, pose.size() * 2u);
    ASSERT_EQ(worker->Half, isHalf);
    ASSERT_EQ(worker->HalfTexels.size(), half.size());
    EXPECT_EQ(std::memcmp(worker->HalfTexels.data(), half.data(), half.size() * sizeof(u16)), 0)
        << "the worker's pose bake is not the main thread's";
    ASSERT_EQ(worker->Pose.size(), pose.size()) << "the pose the install captures as baked is not the one binned";
    EXPECT_EQ(std::memcmp(worker->Pose.data(), pose.data(), pose.size() * sizeof(GroomCoatShadow::CoatSegment)), 0);
}
