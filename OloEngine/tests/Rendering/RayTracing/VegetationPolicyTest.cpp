// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RayTracing/VegetationPolicy.h"
#include "OloEngine/Renderer/RayTracing/VegetationSurfaceCache.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    using RayTracing::VegetationFrameBudget;
    using RayTracing::VegetationPolicy;

    TEST(VegetationPolicy, SnapshotCannotSurviveResetReverseTimeOrItsErrorDeadline)
    {
        // The maximum declared error is reached at 25 ms for this velocity.
        EXPECT_TRUE(VegetationPolicy::CanReuseSnapshot(1.024f, 1.0f, 10.0f, true));
        EXPECT_FALSE(VegetationPolicy::CanReuseSnapshot(1.026f, 1.0f, 10.0f, true));
        EXPECT_FALSE(VegetationPolicy::CanReuseSnapshot(0.99f, 1.0f, 10.0f, true));
        EXPECT_FALSE(VegetationPolicy::CanReuseSnapshot(1.0f, 1.0f, 10.0f, false));
        EXPECT_FALSE(VegetationPolicy::CanReuseSnapshot(std::numeric_limits<f32>::infinity(), 1.0f, 10.0f, true));
        EXPECT_FALSE(VegetationPolicy::CanReuseSnapshot(1.0f, 1.0f, std::numeric_limits<f32>::quiet_NaN(), true));
        EXPECT_NEAR(VegetationPolicy::ProxyAgeLimit(0.0f), 0.05f, 1e-6f);
        EXPECT_NEAR(VegetationPolicy::ProxyAgeLimit(100.0f), 0.0025f, 1e-6f);
    }

    TEST(VegetationPolicy, ReservationRefusalLeavesCapacityForSmallerGroups)
    {
        VegetationFrameBudget budget;
        EXPECT_FALSE(budget.Reserve(std::numeric_limits<u64>::max(), 1u));
        EXPECT_TRUE(budget.Reserve(100u, 20u));
        EXPECT_FALSE(budget.Reserve(1u, std::numeric_limits<u64>::max()));
        EXPECT_EQ(budget.Updates, 1u);
        EXPECT_EQ(budget.Vertices, 100u);
        EXPECT_EQ(budget.Triangles, 20u);
        EXPECT_TRUE(budget.Reserve(VegetationPolicy::VerticesPerFrame - 100u,
                                   VegetationPolicy::TrianglesPerFrame - 20u));
        EXPECT_FALSE(budget.Reserve(1u, 0u));
        EXPECT_FALSE(budget.Reserve(0u, 1u));
    }

    TEST(VegetationPolicy, UpdateCountIsBoundedIndependentlyOfVertexAndTriangleCost)
    {
        VegetationFrameBudget budget;
        for (u32 i = 0; i < VegetationPolicy::UpdatesPerFrame; ++i)
            ASSERT_TRUE(budget.Reserve(4u, 2u));
        EXPECT_FALSE(budget.Reserve(4u, 2u));
        EXPECT_EQ(budget.Updates, VegetationPolicy::UpdatesPerFrame);
    }

    TEST(VegetationPolicy, WindRateHandlesFieldAndStillAirAndWorldScale)
    {
        const auto rate = [](bool field, f32 norm)
        {
            return VegetationPolicy::WindVelocityBound(2.0f, 1.1f, 0.7f, 0.8f, field, 8.0f, 0.6f, 0.4f, norm);
        };
        EXPECT_GT(rate(true, 1.0f), 0.0f);
        EXPECT_NEAR(rate(true, 3.0f), 3.0f * rate(true, 1.0f), 1e-5f);
        EXPECT_GT(rate(false, 1.0f), 0.0f);
        EXPECT_TRUE(std::isinf(rate(true, -1.0f)));
        EXPECT_TRUE(std::isinf(VegetationPolicy::WindVelocityBound(1.0f, 1.0f, 2.0f, 0.0f,
                                                                   true, 8.0f, 0.0f, 1.0f, 1.0f)));
    }

    // #1533: a layer that casts no raster shadow is masked out of shadow rays, so
    // only a reflection ray can read it. Traced for shadows alone, the showcase
    // dog's non-casting lawn overran the budget and withheld the whole TLAS.
    TEST(VegetationPolicy, ALayerThatCastsNoShadowIsTracedOnlyForReflections)
    {
        EXPECT_FALSE(VegetationPolicy::TracesLayer(/*castsShadows*/ false, /*reflectionsReadVegetation*/ false));
        EXPECT_TRUE(VegetationPolicy::TracesLayer(false, true));
        EXPECT_TRUE(VegetationPolicy::TracesLayer(true, false));
        EXPECT_TRUE(VegetationPolicy::TracesLayer(true, true));
    }

    // #1533: a layer that casts no shadow enters the ray-traced scene as cards,
    // nearest first, while they fit what the casting layers left -- geometry
    // AND acceleration structures -- and then the nearest card groups become
    // the mesh while the difference fits. Each pass ends at its first misfit,
    // so each tier is a disc around the camera; a card-only group (beyond the
    // mesh distance) is no misfit for the upgrade pass.
    TEST(VegetationPolicy, ReflectionOnlyGroupsAreCardsNearestFirstAndTheNearestBecomeTheMesh)
    {
        using Tier = VegetationPolicy::ReflectionTier;
        using Cost = VegetationPolicy::ReflectionGroupCost;
        const u64 g = VegetationPolicy::GeometryBytes / 16u;
        const u64 a = VegetationPolicy::AccelerationStructureBytes / 16u;
        const Cost meshGroup{ g, a, 4u * g, 4u * a }; // the mesh tier costs three more sixteenths
        const Cost cardOnly{ g, a, 0u, 0u };
        const std::array<Cost, 6> nearestFirst{ meshGroup, meshGroup, cardOnly, meshGroup, meshGroup, cardOnly };
        std::array<Tier, 6> tiers{};

        // Six cards leave ten sixteenths: three upgrades fit, the fourth does not.
        VegetationPolicy::ChooseReflectionTiers(nearestFirst, 0u, 0u, tiers);
        EXPECT_EQ(tiers, (std::array{ Tier::Mesh, Tier::Mesh, Tier::Card, Tier::Mesh, Tier::Card, Tier::Card }));

        // The acceleration-structure room binds on its own: the geometry would fit everything.
        VegetationPolicy::ChooseReflectionTiers(nearestFirst, 0u, VegetationPolicy::AccelerationStructureBytes - 2u * a, tiers);
        EXPECT_EQ(tiers, (std::array{ Tier::Card, Tier::Card, Tier::Out, Tier::Out, Tier::Out, Tier::Out }));

        // A card that does not fit ends admission: no far small group slips in behind it.
        const std::array<Cost, 3> bigThenSmall{ cardOnly, Cost{ VegetationPolicy::GeometryBytes, 0u, 0u, 0u }, cardOnly };
        std::array<Tier, 3> three{};
        VegetationPolicy::ChooseReflectionTiers(bigThenSmall, 0u, 0u, three);
        EXPECT_EQ(three, (std::array{ Tier::Card, Tier::Out, Tier::Out }));

        // Casting layers that took a whole budget leave nothing.
        VegetationPolicy::ChooseReflectionTiers(nearestFirst, VegetationPolicy::GeometryBytes, 0u, tiers);
        EXPECT_EQ(tiers, (std::array<Tier, 6>{}));
        VegetationPolicy::ChooseReflectionTiers(nearestFirst, std::numeric_limits<u64>::max(), std::numeric_limits<u64>::max(), tiers);
        EXPECT_EQ(tiers, (std::array<Tier, 6>{}));
        VegetationPolicy::ChooseReflectionTiers({}, 0u, 0u, std::span<Tier>{});
    }

    // #1533: last frame's unrecorded builds are spent before any refresh, so
    // refreshes plus retries never ask the backend for more than one frame's
    // budget. A debt larger than the frame saturates rather than wrapping.
    TEST(VegetationPolicy, ABuildDebtIsSpentBeforeAnyRefresh)
    {
        VegetationFrameBudget budget;
        budget.Charge({ 1u, 4u, VegetationPolicy::TrianglesPerFrame - 2u });
        EXPECT_TRUE(budget.Reserve(4u, 2u)) << "the room the debt left";
        EXPECT_FALSE(budget.Reserve(4u, 1u)) << "a refresh spent budget the retries need";

        VegetationFrameBudget overdrawn;
        overdrawn.Charge({ std::numeric_limits<u32>::max(), std::numeric_limits<u64>::max(), std::numeric_limits<u64>::max() });
        EXPECT_EQ(overdrawn.Updates, VegetationPolicy::UpdatesPerFrame);
        EXPECT_EQ(overdrawn.Vertices, VegetationPolicy::VerticesPerFrame);
        EXPECT_EQ(overdrawn.Triangles, VegetationPolicy::TrianglesPerFrame);
        EXPECT_FALSE(overdrawn.Reserve(0u, 0u));

        // One build per part, as the backend counts them.
        VegetationFrameBudget parts;
        parts.Charge({ VegetationPolicy::UpdatesPerFrame - 2u, 0u, 0u });
        EXPECT_FALSE(parts.Reserve(1u, 1u, 3u));
        EXPECT_TRUE(parts.Reserve(1u, 1u, 2u));
    }

    // #1533: what each kind of gap costs. A reflection-only group left out
    // nearest first costs nothing (it is counted); a refused one costs the
    // frame's completeness, which withholds the TLAS from reflections; only a
    // refused CASTING group costs what shadow rays need.
    TEST(VegetationPolicy, OnlyACastingGapCostsWhatShadowRaysNeed)
    {
        RayTracing::VegetationSurfaceCache cache;
        cache.SetEnabled(true);
        cache.BeginFrame();
        cache.CountBeyondReflectionBudget(3u, 96u, 12.5f, 0.8f);
        EXPECT_TRUE(cache.GetStats().Complete) << "a group left out nearest first is not a refusal";
        EXPECT_TRUE(cache.GetStats().CastersComplete);
        EXPECT_EQ(cache.GetStats().Refused, 0u);
        EXPECT_EQ(cache.GetStats().BeyondReflectionBudget, 3u);
        EXPECT_EQ(cache.GetStats().PlantsBeyondReflectionBudget, 96u);
        EXPECT_FLOAT_EQ(cache.GetStats().ReflectionReach, 12.5f);
        EXPECT_FLOAT_EQ(cache.GetStats().ReflectionDetailReach, 0.8f);

        cache.Refuse(/*castsShadows*/ false);
        RayTracing::VegetationSurfaceInput invalid; // no rest stream: refused by Queue
        invalid.CastShadows = false;
        cache.Queue(invalid);
        EXPECT_FALSE(cache.GetStats().Complete);
        EXPECT_TRUE(cache.GetStats().CastersComplete) << "a reflection-only refusal took shadow rays away";
        EXPECT_EQ(cache.GetStats().Refused, 2u);

        invalid.CastShadows = true;
        cache.Queue(invalid);
        EXPECT_FALSE(cache.GetStats().CastersComplete) << "a missing caster would leak light through it";

        cache.BeginFrame();
        EXPECT_TRUE(cache.GetStats().Complete);
        EXPECT_TRUE(cache.GetStats().CastersComplete);
        EXPECT_EQ(cache.GetStats().BeyondReflectionBudget, 0u);
        EXPECT_FLOAT_EQ(cache.GetStats().ReflectionReach, 0.0f);
        EXPECT_FLOAT_EQ(cache.GetStats().ReflectionDetailReach, 0.0f);
        cache.Shutdown();
    }

    // --- #1354: complete representations before the TLAS is withheld -------

    namespace
    {
        using Tier = VegetationPolicy::CastingTier;
        using GroupCost = VegetationPolicy::GroupCost;
        using CastingCost = VegetationPolicy::CastingGroupCost;

        // A mesh group and its card, as fractions of the limits: the mesh
        // costs `meshShare`ths of each, the card a 64th of the mesh.
        CastingCost MeshGroup(u64 meshShare, bool wasRequested = false)
        {
            const GroupCost mesh{ VegetationPolicy::GeometryBytes / meshShare, VegetationPolicy::AccelerationStructureBytes / meshShare,
                                  VegetationPolicy::VerticesPerFrame / meshShare, VegetationPolicy::TrianglesPerFrame / meshShare, 1u };
            const GroupCost card{ mesh.GeometryBytes / 64u, mesh.AccelerationBytes / 64u, mesh.RefreshVertices / 64u,
                                  mesh.RefreshTriangles / 64u, 1u };
            return { mesh, card, true, wasRequested };
        }
    } // namespace

    // A caster that does not fit at its requested tier is traced at its
    // complete lower-cost one instead of being refused: every plant stays in
    // the shadow rays' scene. The requested tier is a disc around the camera.
    TEST(VegetationCastingPlan, ACasterThatDoesNotFitIsTracedAsItsCardNotRefused)
    {
        // Six quarter-budget meshes: three fit after the cards, the rest are cards.
        std::array<CastingCost, 6> groups{};
        groups.fill(MeshGroup(4u));
        std::array<Tier, 6> tiers{};
        const auto plan = VegetationPolicy::ChooseCastingTiers(groups, tiers);
        EXPECT_EQ(tiers, (std::array{ Tier::Requested, Tier::Requested, Tier::Requested, Tier::Fallback, Tier::Fallback, Tier::Fallback }));
        EXPECT_EQ(plan.Out, 0u) << "a caster was refused while its card fitted";
        EXPECT_EQ(plan.Requested, 3u);
        EXPECT_EQ(plan.Fallbacks, 3u);
        EXPECT_NE(plan.Pressure, RayTracing::VegetationPressure::None) << "a fallback must name what forced it";
        const GroupCost upgrade = VegetationPolicy::Difference(groups[0].Requested, groups[0].Fallback);
        EXPECT_EQ(plan.Recovery.RefreshVertices, 3u * upgrade.RefreshVertices) << "recovery is the upgrades left undone";

        // Everything fits: everything is requested and nothing is under pressure.
        std::array<CastingCost, 2> two{ MeshGroup(16u), MeshGroup(16u) };
        std::array<Tier, 2> twoTiers{};
        const auto easy = VegetationPolicy::ChooseCastingTiers(two, twoTiers);
        EXPECT_EQ(twoTiers, (std::array{ Tier::Requested, Tier::Requested }));
        EXPECT_EQ(easy.Pressure, RayTracing::VegetationPressure::None);
        EXPECT_EQ(easy.Recovery.RefreshBuilds, 0u);
    }

    // An impostor layer traces its card as the complete lower tier only when the
    // card is the mesh's own bake (#1870). Without it, the #1259 acceptance
    // woodland's pines went in as their 20,888-vertex mesh and the casters never
    // fit a frame, so the shadow TLAS was withheld at every camera.
    TEST(VegetationCastingPlan, AnImpostorLayerHasACardTierOnlyWhenItsCardIsTheMeshsBake)
    {
        EXPECT_TRUE(VegetationPolicy::CastingHasCardTier(false, true, false, false)) << "a mesh layer lost its card tier";
        EXPECT_TRUE(VegetationPolicy::CastingHasCardTier(false, true, true, true)) << "a baked impostor card is this plant";
        EXPECT_FALSE(VegetationPolicy::CastingHasCardTier(false, true, true, false))
            << "a card from the layer's albedo is not this plant";
        EXPECT_FALSE(VegetationPolicy::CastingHasCardTier(true, true, false, true)) << "a card group has no lower tier";
        EXPECT_FALSE(VegetationPolicy::CastingHasCardTier(false, false, false, true)) << "no quad, no card";

        // The acceptance woodland's shape: 1,300 pines in groups of 32, all due
        // every frame (a 0.1 s editor frame against the 0.05 s proxy deadline).
        constexpr u64 plants = 32u;
        const GroupCost pine{ 1u, 1u, plants * 20888u, plants * 25146u, 3u };
        const GroupCost card{ 1u, 1u, plants * 4u, plants * 2u, 1u };
        std::vector<CastingCost> meshOnly(41u, CastingCost{ pine, {}, false, false });
        std::vector<CastingCost> withCards(41u, CastingCost{ pine, card, true, false });
        std::vector<Tier> tiers(41u);
        const auto before = VegetationPolicy::ChooseCastingTiers(meshOnly, tiers);
        EXPECT_GT(before.Out, 0u) << "the shape no longer reproduces the withheld casters";
        const auto after = VegetationPolicy::ChooseCastingTiers(withCards, tiers);
        EXPECT_EQ(after.Out, 0u) << "a pine was left out while its card fitted";
        EXPECT_GT(after.Requested, 0u) << "the nearest pines should still trace as the mesh";
        EXPECT_GT(after.Fallbacks, 0u);
    }

    // The velocity bound a refresh schedule reads (#1870): quarter octaves,
    // rounded up, with hysteresis per group. A walking actor's bend rate moved
    // the exact bound every frame, and a schedule on the exact bound
    // re-bucketed every proxy group every frame.
    TEST(VegetationPolicy, TheScheduleBoundMovesInQuarterOctavesWithHysteresis)
    {
        EXPECT_FLOAT_EQ(VegetationPolicy::QuantizeVelocityBound(0.0f), 0.0f) << "a still layer stays still";
        EXPECT_TRUE(std::isinf(VegetationPolicy::QuantizeVelocityBound(std::numeric_limits<f32>::infinity())));
        EXPECT_TRUE(std::isfinite(VegetationPolicy::QuantizeVelocityBound(3.0e38f))) << "a finite bound overflowed";
        for (const f32 bound : { 0.013f, 0.25f, 0.5f, 0.51f, 1.0f, 1.7f, 3.0f, 37.5f })
        {
            const f32 q = VegetationPolicy::QuantizeVelocityBound(bound);
            EXPECT_GE(q, bound) << "a schedule bound under the real one breaks the declared error bound";
            EXPECT_LE(q, bound * 1.1893f) << bound << ": more than a quarter octave over";
            const f32 quarters = std::log2(q) * 4.0f;
            EXPECT_NEAR(quarters, std::round(quarters), 1e-3f) << bound << " -> " << q << " is not on the quarter-octave grid";
        }

        // Rises at once: a faster plant must refresh sooner.
        const f32 start = VegetationPolicy::ScheduleVelocityBound(0.0f, 1.0f);
        EXPECT_GE(VegetationPolicy::ScheduleVelocityBound(start, start * 1.01f), start * 1.01f);
        // Holds while the bound swings below it, down to half.
        for (const f32 swing : { 0.99f, 0.8f, 0.6f, 0.51f })
            EXPECT_FLOAT_EQ(VegetationPolicy::ScheduleVelocityBound(start, start * swing), start) << swing;
        // Falls once the bound is below half of it.
        EXPECT_LT(VegetationPolicy::ScheduleVelocityBound(start, start * 0.3f), start * 0.5f);
        // The plant at rest goes back to never-due.
        EXPECT_FLOAT_EQ(VegetationPolicy::ScheduleVelocityBound(start, 0.0f), 0.0f);
    }

    // A snapshot is judged by the fastest its plants could have moved since it
    // was taken (#1870): a bound that fell when an actor left must not let a
    // bent pose outlive the declared error, and a group that missed a frame
    // cannot know what ran through it.
    TEST(VegetationPolicy, ASnapshotIsJudgedByTheFastestBoundSinceItWasTaken)
    {
        constexpr f32 taken = 10.0f;
        const f32 bound = VegetationPolicy::SnapshotVelocityBound(8.0f, 0.5f, true);
        EXPECT_FLOAT_EQ(bound, 8.0f) << "the running maximum survives the actor leaving";
        const f32 age = 0.04f; // inside the 0.05 s cap, past 0.25 m / 8 m/s
        EXPECT_TRUE(VegetationPolicy::CanHoldSnapshot(taken + age, taken, 0.5f, true))
            << "precondition: judged by the fallen bound alone, the bent pose would be held";
        EXPECT_FALSE(VegetationPolicy::CanHoldSnapshot(taken + age, taken, bound, true));
        EXPECT_FALSE(VegetationPolicy::CanReuseSnapshot(taken + age, taken, bound, true));

        const f32 gapped = VegetationPolicy::SnapshotVelocityBound(0.1f, 0.1f, false);
        EXPECT_TRUE(std::isinf(gapped)) << "a missed frame leaves the history unknown";
        EXPECT_FALSE(VegetationPolicy::CanHoldSnapshot(taken + 0.001f, taken, gapped, true));
        EXPECT_FALSE(VegetationPolicy::CanReuseSnapshot(taken + 0.001f, taken, gapped, true));
        EXPECT_FLOAT_EQ(VegetationPolicy::SnapshotVelocityBound(0.1f, 0.3f, true), 0.3f) << "a rise is taken at once";
    }

    // A tier's WORK is its full refresh times how often it refreshes in steady
    // state: every frame for a detailed group, once per error deadline for a
    // proxy. Charged at a full refresh every frame, the IntegratedRenderer
    // meadow (1,681 casting groups, more builds than a frame has) was withheld
    // for good although its staggered proxies fit with room to spare.
    TEST(VegetationCastingPlan, APlanChargesEachTiersSteadyRefreshDemand)
    {
        CastingCost workHeavy = MeshGroup(4u);
        workHeavy.Requested.GeometryBytes = 1u; // memory never binds here
        workHeavy.Requested.AccelerationBytes = 1u;
        workHeavy.Fallback.GeometryBytes = 1u;
        workHeavy.Fallback.AccelerationBytes = 1u;
        std::array<CastingCost, 8> groups{};
        groups.fill(workHeavy);
        std::array<Tier, 8> tiers{};
        const auto everyFrame = VegetationPolicy::ChooseCastingTiers(groups, tiers);
        EXPECT_EQ(everyFrame.Out, 0u);
        EXPECT_LE(everyFrame.DemandVertices, static_cast<f64>(VegetationPolicy::VerticesPerFrame));
        EXPECT_LE(everyFrame.DemandTriangles, static_cast<f64>(VegetationPolicy::TrianglesPerFrame));
        EXPECT_LE(everyFrame.DemandBuilds, static_cast<f64>(VegetationPolicy::UpdatesPerFrame));
        EXPECT_EQ(everyFrame.Pressure, RayTracing::VegetationPressure::FrameWork);
        EXPECT_LT(everyFrame.Requested, 8u);

        // The same groups as proxies refreshing every fourth frame: all fit.
        for (CastingCost& group : groups)
            group.RequestedRate = group.FallbackRate = 0.25f;
        const auto staggered = VegetationPolicy::ChooseCastingTiers(groups, tiers);
        EXPECT_EQ(staggered.Requested, 8u) << "a staggered proxy was charged a full refresh every frame";
        EXPECT_EQ(staggered.Pressure, RayTracing::VegetationPressure::None);

        // More groups than a frame has builds: every frame, the tail is out;
        // staggered, every one is in.
        std::vector<CastingCost> crowd(VegetationPolicy::UpdatesPerFrame + 600u, CastingCost{ { 1u, 1u, 4u, 2u, 1u }, {}, false, false });
        std::vector<Tier> crowdTiers(crowd.size());
        EXPECT_EQ(VegetationPolicy::ChooseCastingTiers(crowd, crowdTiers).Out, 600u);
        for (CastingCost& group : crowd)
            group.RequestedRate = 0.2f;
        const auto amortized = VegetationPolicy::ChooseCastingTiers(crowd, crowdTiers);
        EXPECT_EQ(amortized.Out, 0u) << "builds that refresh one frame in five were charged every frame";
        EXPECT_NEAR(amortized.DemandBuilds, 0.2 * static_cast<f64>(crowd.size()), 1e-3);

        // The build count binds on its own: one build per part, many parts.
        CastingCost manyParts{ { 1u, 1u, 1u, 1u, VegetationPolicy::UpdatesPerFrame / 2u }, { 1u, 1u, 1u, 1u, 1u }, true, false };
        std::array<CastingCost, 3> three{ manyParts, manyParts, manyParts };
        std::array<Tier, 3> threeTiers{};
        const auto builds = VegetationPolicy::ChooseCastingTiers(three, threeTiers);
        EXPECT_LE(builds.DemandBuilds, static_cast<f64>(VegetationPolicy::UpdatesPerFrame));
        EXPECT_EQ(threeTiers[2], Tier::Fallback);
    }

    // The steady refresh rate: a detailed group every frame, a proxy once per
    // refresh period (two steps short of its 0.25 m deadline), and nothing
    // while the wind clock is paused.
    TEST(VegetationCastingPlan, ARefreshRateFollowsTheProxyDeadline)
    {
        constexpr f32 velocity = 5.0f; // deadline 0.05 s
        EXPECT_FLOAT_EQ(VegetationPolicy::RefreshRate(true, velocity, 0.01f), 1.0f);
        EXPECT_FLOAT_EQ(VegetationPolicy::RefreshRate(false, velocity, 0.0125f), 0.5f);
        EXPECT_FLOAT_EQ(VegetationPolicy::RefreshRate(false, velocity, 0.2f), 1.0f) << "a frame longer than the deadline refreshes every frame";
        EXPECT_FLOAT_EQ(VegetationPolicy::RefreshRate(false, velocity, 0.0f), 0.0f);
        EXPECT_FLOAT_EQ(VegetationPolicy::RefreshRate(false, std::numeric_limits<f32>::infinity(), 0.01f), 1.0f);
    }

    // A proxy refreshes two steps before its deadline (#1870). A refresh lands
    // on the first frame after its bucket edge, so its snapshot is up to
    // period + 1 step old, and up to period + 2 steps once the frame budget
    // defers it a frame. At the deadline itself, every deferral was refused,
    // and each refusal withheld the shadow TLAS for RecoveryFrames.
    TEST(VegetationCastingPlan, AProxyRefreshesTwoStepsBeforeItsDeadlineSoADeferralHolds)
    {
        constexpr f32 step = 1.0f / 60.0f;
        constexpr f32 deadline = 0.1f; // six steps
        constexpr f32 bound = 5.0f;    // with a far-error scale of 2: 0.5 m / 5 m/s, the 0.1 s cap
        constexpr f32 errorScale = 2.0f;
        constexpr f32 taken = 3.0f;
        const f32 period = VegetationPolicy::ProxyRefreshPeriod(deadline, step);
        EXPECT_NEAR(period, deadline - 2.0f * step, 1e-6f);
        // The worst deferred age under the old period (the deadline) and the new.
        const f32 lateEdge = 0.9f * step; // the edge fell just after a frame
        EXPECT_FALSE(VegetationPolicy::CanHoldSnapshot(taken + deadline + lateEdge, taken, bound, true, errorScale))
            << "precondition: due at the deadline, a refresh deferred a frame cannot be held";
        EXPECT_TRUE(VegetationPolicy::CanHoldSnapshot(taken + period + step + lateEdge, taken, bound, true, errorScale))
            << "due two steps early, the same refresh deferred a frame holds";

        EXPECT_NEAR(VegetationPolicy::ProxyRefreshPeriod(2.5f * step, step), step, 1e-6f) << "under three steps: every frame";
        EXPECT_NEAR(VegetationPolicy::ProxyRefreshPeriod(0.5f * step, step), 0.5f * step, 1e-6f);
        EXPECT_FLOAT_EQ(VegetationPolicy::ProxyRefreshPeriod(deadline, 0.0f), deadline) << "no measured step: the deadline";

        // The period is cut on a SCHEDULE step: frame-time jitter must not move
        // the bucket grid, and the plan charges the period the cache cuts.
        f32 schedule = VegetationPolicy::ScheduleFrameStep(0.0f, step * 1.1f);
        EXPECT_FLOAT_EQ(schedule, step * 1.1f) << "the longest recent step, exactly";
        EXPECT_FLOAT_EQ(VegetationPolicy::ScheduleFrameStep(schedule, 0.0f), schedule) << "a paused clock keeps it";
        const f32 firstPeriod = VegetationPolicy::ProxyRefreshPeriod(deadline, schedule);
        for (const f32 jitter : { 0.97f, 1.03f, 0.9f, 1.1f, 1.0f, 0.6f })
        {
            schedule = VegetationPolicy::ScheduleFrameStep(schedule, step * jitter);
            EXPECT_FLOAT_EQ(VegetationPolicy::ProxyRefreshPeriod(deadline, schedule), firstPeriod) << jitter;
        }
        EXPECT_FLOAT_EQ(VegetationPolicy::ScheduleFrameStep(schedule, step * 1.2f), step * 1.2f) << "a longer frame raises it";
        EXPECT_FLOAT_EQ(VegetationPolicy::ScheduleFrameStep(12.0f * step, step), step) << "a hitch is forgotten at once";
        EXPECT_FLOAT_EQ(VegetationPolicy::RefreshRate(false, bound * 0.5f, step, schedule),
                        step / VegetationPolicy::ProxyRefreshPeriod(VegetationPolicy::ProxyAgeLimit(bound * 0.5f), schedule));
    }

    // When even the cheapest complete tier does not fit, the casters cannot be
    // complete. Admission stops at the first misfit (no far group slips in
    // behind a near one), the rest are OUT, and the plan says why and what
    // recovery would cost: the explicit technique fallback, never a silent gap.
    TEST(VegetationCastingPlan, WhenNoTierFitsTheCastersAreLeftOutAndCounted)
    {
        const CastingCost cardOnly{ { VegetationPolicy::GeometryBytes / 3u, 0u, 0u, 0u, 1u }, {}, false, false };
        std::array<CastingCost, 4> groups{ cardOnly, cardOnly, cardOnly, cardOnly };
        std::array<Tier, 4> tiers{};
        const auto plan = VegetationPolicy::ChooseCastingTiers(groups, tiers);
        EXPECT_EQ(tiers, (std::array{ Tier::Requested, Tier::Requested, Tier::Requested, Tier::Out }));
        EXPECT_EQ(plan.Out, 1u);
        EXPECT_EQ(plan.Pressure, RayTracing::VegetationPressure::GeometryMemory);
        EXPECT_EQ(plan.Recovery.GeometryBytes, cardOnly.Requested.GeometryBytes);

        // The resident-group cap is a limit like any other.
        std::vector<CastingCost> many(VegetationPolicy::ResidentGroups + 2u, CastingCost{ { 1u, 1u, 1u, 1u, 0u }, {}, false, false });
        std::vector<Tier> manyTiers(many.size());
        const auto crowded = VegetationPolicy::ChooseCastingTiers(many, manyTiers);
        EXPECT_EQ(crowded.Out, 2u);
        EXPECT_EQ(crowded.Pressure, RayTracing::VegetationPressure::ResidentGroups);
    }

    // Hysteresis on the tier: a group that was NOT at its requested tier last
    // frame is upgraded only with a margin of every budget left over, so a
    // group whose upgrade just fits does not flip, and rebuild, every frame.
    // One that held the tier keeps it while it still fits exactly.
    TEST(VegetationCastingPlan, AnUpgradeAtTheMarginNeedsHeadroomUnlessTheGroupHeldItsTier)
    {
        // One card group and one mesh group whose upgrade leaves less than
        // the margin of the geometry budget free.
        const u64 margin = VegetationPolicy::GeometryBytes / VegetationPolicy::UpgradeMarginDivisor;
        CastingCost atTheMargin{ { VegetationPolicy::GeometryBytes - margin / 2u, 0u, 0u, 0u, 1u }, { 1u, 0u, 0u, 0u, 1u }, true, false };
        std::array<CastingCost, 1> group{ atTheMargin };
        std::array<Tier, 1> tier{};
        VegetationPolicy::ChooseCastingTiers(group, tier);
        EXPECT_EQ(tier[0], Tier::Fallback) << "an upgrade into the margin would flip back next frame";

        group[0].WasRequested = true;
        VegetationPolicy::ChooseCastingTiers(group, tier);
        EXPECT_EQ(tier[0], Tier::Requested) << "a group that held its tier lost it while it still fitted";
    }

    // A group that misses only the margin stays a card, and the pass goes on:
    // a farther group that held its tier last frame keeps it while it fits.
    // Ending the disc at a margin miss downgraded every group behind it, which
    // then needed the margin too: the flip cascade the margin exists to stop.
    TEST(VegetationCastingPlan, AMarginOnlyMisfitDoesNotDowngradeTheGroupsBehindIt)
    {
        const u64 margin = VegetationPolicy::GeometryBytes / VegetationPolicy::UpgradeMarginDivisor;
        const CastingCost nearNotHeld{ { VegetationPolicy::GeometryBytes - margin / 2u, 0u, 0u, 0u, 1u }, { 1u, 0u, 0u, 0u, 1u }, true, false };
        const CastingCost farHeld{ { margin / 2u, 0u, 0u, 0u, 1u }, { 1u, 0u, 0u, 0u, 1u }, true, true };
        std::array<CastingCost, 2> groups{ nearNotHeld, farHeld };
        std::array<Tier, 2> tiers{};
        const auto plan = VegetationPolicy::ChooseCastingTiers(groups, tiers);
        EXPECT_EQ(tiers[0], Tier::Fallback) << "an upgrade into the margin was granted to a group that did not hold its tier";
        EXPECT_EQ(tiers[1], Tier::Requested) << "a margin miss in front took a held group's tier";
        EXPECT_EQ(plan.Pressure, RayTracing::VegetationPressure::GeometryMemory);
    }

    // Several foliage systems share one cache: a plan starts from what the
    // cache already holds this frame, or the second terrain's casters are
    // admitted at the mesh into room the first one spent, and refused.
    TEST(VegetationCastingPlan, APlanStartsFromWhatOtherProducersAlreadyHold)
    {
        const CastingCost group = MeshGroup(4u);
        std::array<CastingCost, 2> two{ group, group };
        std::array<Tier, 2> tiers{};
        VegetationPolicy::PlanRoom room;
        room.Take(VegetationPolicy::GeometryBytes - group.Fallback.GeometryBytes, 0u, 0u, 0.0, 0.0, 0.0);
        const auto plan = VegetationPolicy::ChooseCastingTiers(two, tiers, room);
        EXPECT_EQ(tiers, (std::array{ Tier::Fallback, Tier::Out })) << "the plan spent room another producer holds";
        EXPECT_EQ(plan.Pressure, RayTracing::VegetationPressure::GeometryMemory);

        VegetationPolicy::PlanRoom saturated;
        saturated.Take(std::numeric_limits<u64>::max(), std::numeric_limits<u64>::max(), std::numeric_limits<u32>::max(), 1e30, 1e30, 1e30);
        EXPECT_EQ(saturated.Geometry, 0u);
        EXPECT_EQ(saturated.Groups, 0u);
        EXPECT_DOUBLE_EQ(saturated.Builds, 0.0);
    }

    // Reflection-only groups charge the resident-group cap as well: a group
    // the planner admits past it would be refused by the cache, and a refusal
    // withholds the TLAS from every reflection ray.
    TEST(VegetationCastingPlan, ReflectionTiersStopAtTheResidentGroupCap)
    {
        using RTier = VegetationPolicy::ReflectionTier;
        const VegetationPolicy::ReflectionGroupCost tiny{ 1u, 1u, 0u, 0u };
        std::array<VegetationPolicy::ReflectionGroupCost, 4> groups{ tiny, tiny, tiny, tiny };
        std::array<RTier, 4> tiers{};
        VegetationPolicy::ChooseReflectionTiers(groups, 0u, 0u, tiers, VegetationPolicy::ResidentGroups - 2u);
        EXPECT_EQ(tiers, (std::array{ RTier::Card, RTier::Card, RTier::Out, RTier::Out }));
    }

    // Reduced cadence within a DECLARED bound: a caster holds a snapshot only
    // inside the proxies' deadline (shadow error 0.25 m), a reflection-only
    // group inside the looser reflection bound, and neither past it.
    TEST(VegetationCastingPlan, AHeldSnapshotStaysInsideItsDeclaredErrorBound)
    {
        constexpr f32 velocity = 10.0f; // proxy deadline 25 ms
        EXPECT_TRUE(VegetationPolicy::CanHoldSnapshot(1.02f, 1.0f, velocity, /*castsShadows*/ true));
        EXPECT_FALSE(VegetationPolicy::CanHoldSnapshot(1.03f, 1.0f, velocity, true)) << "a caster held past 0.25 m of error";
        EXPECT_TRUE(VegetationPolicy::CanHoldSnapshot(1.09f, 1.0f, velocity, false));
        EXPECT_FALSE(VegetationPolicy::CanHoldSnapshot(1.11f, 1.0f, velocity, false)) << "a reflection held past 1 m of error";
        EXPECT_FALSE(VegetationPolicy::CanHoldSnapshot(2.5f, 1.0f, 0.0f, false)) << "a still plant held forever";
        EXPECT_FALSE(VegetationPolicy::CanHoldSnapshot(0.5f, 1.0f, velocity, false)) << "time ran backwards";
        EXPECT_FALSE(VegetationPolicy::CanHoldSnapshot(1.0f, 1.0f, std::numeric_limits<f32>::infinity(), false));
        EXPECT_FALSE(VegetationPolicy::CanHoldSnapshot(std::numeric_limits<f32>::quiet_NaN(), 1.0f, 1.0f, true));
    }

    // The technique's hysteresis: a failure takes effect at once; recovery
    // waits for RecoveryFrames complete frames in a row, so demand flickering
    // at the budget degrades the technique once instead of every other frame.
    TEST(VegetationCastingPlan, RecoveryWaitsForAStableRunOfCompleteFrames)
    {
        u32 clean = VegetationPolicy::RecoveryFrames;
        EXPECT_TRUE(VegetationPolicy::Recovered(true, clean)) << "nothing has failed: publish at once";
        EXPECT_FALSE(VegetationPolicy::Recovered(false, clean));
        for (u32 frame = 1u; frame < VegetationPolicy::RecoveryFrames; ++frame)
            EXPECT_FALSE(VegetationPolicy::Recovered(true, clean)) << "published after " << frame << " complete frames";
        EXPECT_TRUE(VegetationPolicy::Recovered(true, clean));

        // Alternating frames never come back.
        u32 flicker = VegetationPolicy::RecoveryFrames;
        u32 published = 0u;
        for (u32 frame = 0u; frame < 64u; ++frame)
            published += VegetationPolicy::Recovered(frame % 2u == 1u, flicker) ? 1u : 0u;
        EXPECT_EQ(published, 0u) << "the technique oscillated with the demand";
    }

    TEST(VegetationCastingPlan, EveryPressureSourceHasAName)
    {
        for (u32 i = 0u; i < static_cast<u32>(RayTracing::VegetationPressure::Count); ++i)
            EXPECT_STRNE(RayTracing::ToString(static_cast<RayTracing::VegetationPressure>(i)), "unknown");
        RayTracing::VegetationSurfaceStats stats;
        EXPECT_EQ(stats.DominantPressure(), RayTracing::VegetationPressure::None);
        stats.Pressure[static_cast<sizet>(RayTracing::VegetationPressure::FrameWork)] = 2u;
        stats.Pressure[static_cast<sizet>(RayTracing::VegetationPressure::GeometryMemory)] = 5u;
        EXPECT_EQ(stats.DominantPressure(), RayTracing::VegetationPressure::GeometryMemory);
    }

    // The order-free plant term: a group's share of the representation
    // signature is the same however its plants are split into groups.
    TEST(VegetationCastingPlan, ThePlantSetSumDoesNotSeeHowPlantsAreGrouped)
    {
        u64 whole = 0u;
        for (u64 id = 100u; id < 164u; ++id)
            whole += RayTracing::VegetationPlantTerm(id);
        u64 left = 0u, right = 0u;
        for (u64 id = 100u; id < 120u; ++id)
            left += RayTracing::VegetationPlantTerm(id);
        for (u64 id = 120u; id < 164u; ++id)
            right += RayTracing::VegetationPlantTerm(id);
        EXPECT_EQ(left + right, whole);
        EXPECT_NE(RayTracing::VegetationPlantTerm(1u), RayTracing::VegetationPlantTerm(2u));
    }

    // --- #1578: the far casting field is grouped by area ---------------------

    namespace
    {
        constexpr f32 kRegistryCell = 16.0f; // FoliageInstanceRegistry::kGroupSize

        struct FieldGroups
        {
            u32 AreaGroups = 0u;
            u32 LegacyGroups = 0u; // the same far plants as 256-plant slices per registry cell
            u32 NearPlants = 0u;
            u32 FarPlants = 0u;
            u32 LargestGroup = 0u;
        };

        // A square field of `side` metres centred on the origin, one plant per
        // `spacing` metres (cell-centred, so none sits on a cell edge), seen
        // from the origin out to `viewDistance`: the producer's routing and
        // slicing, without the registry.
        FieldGroups GroupField(f32 side, f32 spacing, f32 viewDistance)
        {
            const u32 ratio = VegetationPolicy::CastingAreaCellRatio(viewDistance, kRegistryCell);
            const auto cellOf = [](f32 v)
            { return static_cast<i32>(std::floor(v / kRegistryCell)); };
            const auto pack = [](i32 x, i32 z)
            { return (static_cast<u64>(static_cast<u32>(x)) << 32u) | static_cast<u32>(z); };
            FieldGroups out;
            std::vector<u64> keys;
            std::map<u64, u32> legacyCells;
            const i32 count = static_cast<i32>(side / spacing);
            for (i32 i = 0; i < count; ++i)
                for (i32 j = 0; j < count; ++j)
                {
                    const f32 x = -side * 0.5f + spacing * (static_cast<f32>(i) + 0.5f);
                    const f32 z = -side * 0.5f + spacing * (static_cast<f32>(j) + 0.5f);
                    const f32 distance = std::sqrt(x * x + z * z);
                    if (distance > viewDistance)
                        continue;
                    if (!VegetationPolicy::GroupsCardByArea(true, distance))
                    {
                        ++out.NearPlants;
                        continue;
                    }
                    ++out.FarPlants;
                    keys.push_back(pack(VegetationPolicy::CastingAreaCoordinate(cellOf(x), ratio),
                                        VegetationPolicy::CastingAreaCoordinate(cellOf(z), ratio)));
                    ++legacyCells[pack(cellOf(x), cellOf(z))];
                }
            std::ranges::sort(keys);
            u32 covered = 0u;
            VegetationPolicy::SliceCastingAreas(keys, [&](sizet first, sizet plants)
                                                {
                                                    EXPECT_EQ(first, covered) << "groups must tile the sorted plants in order";
                                                    covered += static_cast<u32>(plants);
                                                    ++out.AreaGroups;
                                                    out.LargestGroup = std::max(out.LargestGroup, static_cast<u32>(plants)); });
            EXPECT_EQ(covered, out.FarPlants) << "a far plant was left out of every group";
            for (const auto& [cell, plants] : legacyCells)
                out.LegacyGroups += (plants + VegetationPolicy::CardPlantsPerGroup - 1u) / VegetationPolicy::CardPlantsPerGroup;
            return out;
        }
    } // namespace

    // The area cell is the smallest whole number of registry cells whose
    // count over the layer's view disc fits an eighth of the frame's builds.
    // The IntegratedRenderer meadow's three layers: 32 m, 48 m and 32 m.
    TEST(VegetationCastingAreas, TheAreaCellIsSizedFromTheBuildBudgetAndTheViewDistance)
    {
        EXPECT_EQ(VegetationPolicy::CastingAreaCellsPerLayer, VegetationPolicy::UpdatesPerFrame / 8u);
        for (const auto& [viewDistance, expected] : { std::pair{ 150.0f, 2u }, std::pair{ 170.0f, 3u }, std::pair{ 90.0f, 2u },
                                                      std::pair{ 20.0f, 1u }, std::pair{ 1000.0f, 13u } })
        {
            const u32 ratio = VegetationPolicy::CastingAreaCellRatio(viewDistance, kRegistryCell);
            EXPECT_EQ(ratio, expected) << "view distance " << viewDistance;
            const f32 cell = kRegistryCell * static_cast<f32>(ratio);
            EXPECT_LE(VegetationPolicy::CastingAreaCellBound(viewDistance, cell), static_cast<f64>(VegetationPolicy::CastingAreaCellsPerLayer));
            if (ratio > 1u)
                EXPECT_GT(VegetationPolicy::CastingAreaCellBound(viewDistance, cell - kRegistryCell),
                          static_cast<f64>(VegetationPolicy::CastingAreaCellsPerLayer))
                    << "a smaller cell would have fitted";
        }
        EXPECT_EQ(VegetationPolicy::CastingAreaCellRatio(std::numeric_limits<f32>::quiet_NaN(), kRegistryCell), 1u);
        EXPECT_EQ(VegetationPolicy::CastingAreaCellRatio(150.0f, 0.0f), 1u);

        // Floor division: the cells left of the origin are as wide as the rest.
        EXPECT_EQ(VegetationPolicy::CastingAreaCoordinate(0, 2u), 0);
        EXPECT_EQ(VegetationPolicy::CastingAreaCoordinate(3, 2u), 1);
        EXPECT_EQ(VegetationPolicy::CastingAreaCoordinate(-1, 2u), -1);
        EXPECT_EQ(VegetationPolicy::CastingAreaCoordinate(-2, 2u), -1);
        EXPECT_EQ(VegetationPolicy::CastingAreaCoordinate(-3, 2u), -2);
    }

    // A 192 m field at 4 plants per square metre, seen from its centre out to
    // 150 m: 36 groups of 32 m instead of 572 per-registry-cell slices. Each
    // group is one build, so the far field is a fixed handful of builds
    // however dense it is, and the plan admits every one of them.
    TEST(VegetationCastingAreas, AFarFieldCostsOneBuildPerAreaCellNotOnePer256Plants)
    {
        const FieldGroups field = GroupField(192.0f, 0.5f, 150.0f);
        EXPECT_EQ(field.AreaGroups, 36u);
        EXPECT_EQ(field.LegacyGroups, 572u);
        EXPECT_EQ(field.LargestGroup, 4096u) << "a full 32 m cell at 4 plants per square metre";
        EXPECT_GT(field.NearPlants, 0u);
        EXPECT_EQ(field.NearPlants + field.FarPlants, 192u * 192u * 4u);

        // As casting card groups refreshed every frame (a frame longer than
        // the proxy deadline), they fit; the per-cell slices of the same
        // plants needed 572 builds of the 1,024 for one layer alone.
        std::vector<CastingCost> groups(field.AreaGroups);
        const u64 plants = field.FarPlants / field.AreaGroups;
        for (CastingCost& group : groups)
            group = CastingCost{ { plants * 200u, plants * 160u, 4u * plants, 2u * plants, 1u }, {}, false, false };
        std::vector<Tier> tiers(groups.size());
        const auto plan = VegetationPolicy::ChooseCastingTiers(groups, tiers);
        EXPECT_EQ(plan.Out, 0u);
        EXPECT_DOUBLE_EQ(plan.DemandBuilds, 36.0);
    }

    // Near the camera nothing changes: a plant the detailed tier refreshes
    // every frame keeps its registry cell's slice, mesh groups keep 32
    // plants, a layer that casts nothing is never area-grouped, and no group
    // is so large that one build overruns a frame's vertices.
    TEST(VegetationCastingAreas, NearGroupsAndTheErrorBoundAreUnchanged)
    {
        EXPECT_FALSE(VegetationPolicy::GroupsCardByArea(true, VegetationPolicy::DetailedCardDistance));
        EXPECT_TRUE(VegetationPolicy::GroupsCardByArea(true, VegetationPolicy::DetailedCardDistance + 0.01f));
        EXPECT_FALSE(VegetationPolicy::GroupsCardByArea(false, 100.0f)) << "a reflection-only layer has its own plan";
        EXPECT_EQ(VegetationPolicy::PlantsPerGroup, 32u);
        EXPECT_EQ(VegetationPolicy::CardPlantsPerGroup, 256u);
        EXPECT_EQ(VegetationPolicy::UpdatesPerFrame, 1024u);
        EXPECT_FLOAT_EQ(VegetationPolicy::MaximumWorldDisplacementError, 0.25f);
        EXPECT_FLOAT_EQ(VegetationPolicy::MaximumProxyAge, 0.05f);
        EXPECT_LE(4ull * VegetationPolicy::CastingAreaPlantsPerGroup, VegetationPolicy::VerticesPerFrame / 4u);
        EXPECT_GE(VegetationPolicy::MaxPlantsPerGroup, VegetationPolicy::CastingAreaPlantsPerGroup);

        // A cell denser than the cap splits into near-equal contiguous groups.
        std::vector<u64> keys(10u, 1u);
        keys.insert(keys.end(), 2u * VegetationPolicy::CastingAreaPlantsPerGroup + 1u, 2u);
        keys.insert(keys.end(), 5u, 3u);
        std::vector<std::pair<sizet, sizet>> slices;
        VegetationPolicy::SliceCastingAreas(keys, [&slices](sizet first, sizet count)
                                            { slices.emplace_back(first, count); });
        ASSERT_EQ(slices.size(), 5u);
        EXPECT_EQ(slices[0], (std::pair<sizet, sizet>{ 0u, 10u }));
        for (sizet i = 1u; i < 4u; ++i)
        {
            EXPECT_LE(slices[i].second, VegetationPolicy::CastingAreaPlantsPerGroup);
            EXPECT_GE(slices[i].second, VegetationPolicy::CastingAreaPlantsPerGroup * 2u / 3u);
        }
        EXPECT_EQ(slices[4], (std::pair<sizet, sizet>{ keys.size() - 5u, 5u }));
    }

    // The vegetation and groom proxies feed only the armed RT shadow tier and RT
    // reflections (#1259): a light that asks for traced shadows on a frame whose
    // shadow technique is the raster one builds nothing.
    TEST(VegetationPolicy, HybridProducersRunOnlyForAnArmedConsumer)
    {
        using RayTracing::HybridProducersWanted;
        // extraction, RT available, Deferred, lights ask, tier armed, reflections
        EXPECT_TRUE(HybridProducersWanted(true, true, true, true, true, false));
        EXPECT_TRUE(HybridProducersWanted(true, true, true, false, false, true));
        EXPECT_TRUE(HybridProducersWanted(true, true, true, true, false, true));
        // Lights ask, the tier is not armed, no reflections: the acceptance
        // scene's Deferred cell, which built proxies for nothing.
        EXPECT_FALSE(HybridProducersWanted(true, true, true, true, false, false));
        // The tier is armed but no light asks.
        EXPECT_FALSE(HybridProducersWanted(true, true, true, false, true, false));
        // Any of the frame's preconditions missing.
        EXPECT_FALSE(HybridProducersWanted(false, true, true, true, true, true));
        EXPECT_FALSE(HybridProducersWanted(true, false, true, true, true, true));
        EXPECT_FALSE(HybridProducersWanted(true, true, false, true, true, true));
    }

    // #1578 option 3: a far casting group's error bound and deadline grow in
    // power-of-two distance bands, never past MaximumFarErrorScale, and not at
    // all with no reference distance.
    TEST(VegetationCastingPlan, TheFarErrorBoundGrowsInBandsPastItsReference)
    {
        constexpr f32 reference = 50.0f;
        EXPECT_FLOAT_EQ(VegetationPolicy::FarErrorScale(10.0f, reference), 1.0f);
        EXPECT_FLOAT_EQ(VegetationPolicy::FarErrorScale(50.0f, reference), 1.0f) << "the reference itself keeps the declared bound";
        EXPECT_FLOAT_EQ(VegetationPolicy::FarErrorScale(99.0f, reference), 1.0f);
        EXPECT_FLOAT_EQ(VegetationPolicy::FarErrorScale(100.0f, reference), 2.0f);
        EXPECT_FLOAT_EQ(VegetationPolicy::FarErrorScale(199.0f, reference), 2.0f);
        EXPECT_FLOAT_EQ(VegetationPolicy::FarErrorScale(200.0f, reference), 4.0f);
        EXPECT_FLOAT_EQ(VegetationPolicy::FarErrorScale(1.0e6f, reference),
                        static_cast<f32>(VegetationPolicy::MaximumFarErrorScale))
            << "capped";
        EXPECT_FLOAT_EQ(VegetationPolicy::FarErrorScale(1.0e6f, 0.0f), 1.0f) << "no reference: the bound never grows";
        EXPECT_FLOAT_EQ(VegetationPolicy::FarErrorScale(std::numeric_limits<f32>::infinity(), reference), 1.0f);
        EXPECT_FLOAT_EQ(VegetationPolicy::FarErrorScale(100.0f, 1.0e-39f), static_cast<f32>(VegetationPolicy::MaximumFarErrorScale))
            << "a reference so small the ratio overflows is the cap, not an undefined cast";
        // Banded, so a camera step inside a band leaves the deadline -- and so
        // the cache's refresh bucket -- where it was.
        EXPECT_FLOAT_EQ(VegetationPolicy::ProxyAgeLimit(5.0f, VegetationPolicy::FarErrorScale(120.0f, reference)),
                        VegetationPolicy::ProxyAgeLimit(5.0f, VegetationPolicy::FarErrorScale(180.0f, reference)));
        // The scaled bound is the declared one times the scale: 0.5 m of motion
        // at 2x, and the age cap doubles with it.
        EXPECT_FLOAT_EQ(VegetationPolicy::ProxyAgeLimit(5.0f, 2.0f), 2.0f * VegetationPolicy::ProxyAgeLimit(5.0f));
        EXPECT_FLOAT_EQ(VegetationPolicy::ProxyAgeLimit(0.0f, 4.0f), 4.0f * VegetationPolicy::MaximumProxyAge);
        EXPECT_FLOAT_EQ(VegetationPolicy::ProxyAgeLimit(5.0f, 100.0f), VegetationPolicy::ProxyAgeLimit(5.0f, 4.0f)) << "clamped";
        // A held caster obeys the scaled bound and no more.
        constexpr f32 velocity = 5.0f; // 0.05 s at 1x, 0.1 s at 2x
        EXPECT_TRUE(VegetationPolicy::CanHoldSnapshot(1.09f, 1.0f, velocity, true, 2.0f));
        EXPECT_FALSE(VegetationPolicy::CanHoldSnapshot(1.11f, 1.0f, velocity, true, 2.0f));
        EXPECT_FALSE(VegetationPolicy::CanHoldSnapshot(1.09f, 1.0f, velocity, true)) << "unscaled stays 0.25 m";
    }

    // #1578 option 2: a scaled frame budget raises every per-frame work limit
    // together, reserving and charging against the scaled limits.
    TEST(VegetationCastingPlan, AScaledFrameBudgetRaisesEveryWorkLimit)
    {
        VegetationFrameBudget unscaled;
        EXPECT_EQ(unscaled.UpdateLimit, VegetationPolicy::UpdatesPerFrame);
        const VegetationFrameBudget doubled = VegetationFrameBudget::Scaled(2u);
        EXPECT_EQ(doubled.UpdateLimit, 2u * VegetationPolicy::UpdatesPerFrame);
        EXPECT_EQ(doubled.VertexLimit, 2u * VegetationPolicy::VerticesPerFrame);
        EXPECT_EQ(doubled.TriangleLimit, 2u * VegetationPolicy::TrianglesPerFrame);
        VegetationFrameBudget budget = VegetationFrameBudget::Scaled(2u);
        EXPECT_TRUE(budget.Reserve(1u, 1u, VegetationPolicy::UpdatesPerFrame + 1u)) << "past the unscaled limit, inside the scaled one";
        EXPECT_FALSE(budget.Reserve(1u, 1u, VegetationPolicy::UpdatesPerFrame)) << "past the scaled limit";
        VegetationFrameBudget charged = VegetationFrameBudget::Scaled(2u);
        charged.Charge({ 10u * VegetationPolicy::UpdatesPerFrame, 0u, 0u });
        EXPECT_EQ(charged.Updates, charged.UpdateLimit) << "a debt saturates at the scaled limit";
        const VegetationPolicy::PlanRoom room = VegetationPolicy::PlanRoom::Scaled(1u, 2u);
        EXPECT_DOUBLE_EQ(room.Builds, 2.0 * VegetationPolicy::UpdatesPerFrame);
        EXPECT_EQ(room.Geometry, VegetationPolicy::GeometryBytes) << "the work scale leaves memory alone";
        // The upgrade margin is a fraction of the SCALED limit: a charge that
        // leaves a sixteenth of the doubled build budget free fits with margin,
        // one that leaves less does not.
        VegetationPolicy::PlanCharge charge;
        charge.Builds = 2.0 * VegetationPolicy::UpdatesPerFrame * (1.0 - 1.0 / VegetationPolicy::UpgradeMarginDivisor) - 1.0;
        EXPECT_EQ(room.Misfit(charge, VegetationPolicy::UpgradeMarginDivisor), RayTracing::VegetationPressure::None);
        charge.Builds += 2.0;
        EXPECT_EQ(room.Misfit(charge, VegetationPolicy::UpgradeMarginDivisor), RayTracing::VegetationPressure::FrameWork);
    }

    // #1578: past a doubled work limit the meadow is held by the 64 MiB of
    // geometry, so the memory limits scale on their own lever, through the one
    // limit function every enforcing check calls.
    TEST(VegetationCastingPlan, AScaledMemoryLimitAdmitsWhatTheShippedOneRefuses)
    {
        EXPECT_EQ(VegetationPolicy::GeometryByteLimit(1u), VegetationPolicy::GeometryBytes);
        EXPECT_EQ(VegetationPolicy::GeometryByteLimit(0u), VegetationPolicy::GeometryBytes) << "clamped up to the shipped limit";
        EXPECT_EQ(VegetationPolicy::GeometryByteLimit(64u), 16u * VegetationPolicy::GeometryBytes) << "clamped to 16x";
        EXPECT_EQ(VegetationPolicy::AccelerationByteLimit(2u), 2u * VegetationPolicy::AccelerationStructureBytes);

        const VegetationPolicy::PlanRoom shipped = VegetationPolicy::PlanRoom::Scaled(1u, 2u);
        const VegetationPolicy::PlanRoom doubled = VegetationPolicy::PlanRoom::Scaled(1u, 2u, 2u);
        EXPECT_EQ(doubled.Geometry, 2u * VegetationPolicy::GeometryBytes);
        EXPECT_EQ(doubled.Acceleration, 2u * VegetationPolicy::AccelerationStructureBytes);
        EXPECT_DOUBLE_EQ(doubled.Builds, shipped.Builds) << "the memory scale leaves frame work alone";
        EXPECT_EQ(doubled.Groups, VegetationPolicy::ResidentGroups);

        VegetationPolicy::PlanCharge charge;
        charge.Geometry = VegetationPolicy::GeometryBytes + VegetationPolicy::GeometryBytes / 2u; // 96 MiB
        EXPECT_EQ(shipped.Misfit(charge, 0u), RayTracing::VegetationPressure::GeometryMemory);
        EXPECT_EQ(doubled.Misfit(charge, 0u), RayTracing::VegetationPressure::None);
        // The margin is a fraction of the SCALED limit, as for frame work.
        charge.Geometry = 2u * VegetationPolicy::GeometryBytes - VegetationPolicy::GeometryBytes / 16u;
        EXPECT_EQ(doubled.Misfit(charge, VegetationPolicy::UpgradeMarginDivisor), RayTracing::VegetationPressure::GeometryMemory);

        // A divided room divides the scaled limit.
        EXPECT_EQ(VegetationPolicy::PlanRoom::Scaled(4u, 1u, 2u).Geometry, VegetationPolicy::GeometryBytes / 2u);

        // The scale can drop while more than the new limit is resident: the
        // room is then zero, never a wrapped u64 that admits everything.
        const u64 resident = 3u * VegetationPolicy::GeometryBytes;
        EXPECT_EQ(VegetationPolicy::RoomUnder(VegetationPolicy::GeometryByteLimit(1u), resident), 0u);
        EXPECT_EQ(VegetationPolicy::RoomUnder(VegetationPolicy::GeometryByteLimit(4u), resident), VegetationPolicy::GeometryBytes);

        // The reflection plan reads the same scaled limit as the cache: with
        // more than the shipped limit already staged by casters, a doubled
        // limit still has room for a card group, the shipped one none.
        using Cost = VegetationPolicy::ReflectionGroupCost;
        using Tier = VegetationPolicy::ReflectionTier;
        const std::array<Cost, 1> one{ Cost{ VegetationPolicy::GeometryBytes / 4u, 0u, 0u, 0u } };
        std::array<Tier, 1> tier{};
        const u64 staged = VegetationPolicy::GeometryBytes + VegetationPolicy::GeometryBytes / 4u;
        VegetationPolicy::ChooseReflectionTiers(one, staged, 0u, tier, 0u, 1u);
        EXPECT_EQ(tier[0], Tier::Out);
        VegetationPolicy::ChooseReflectionTiers(one, staged, 0u, tier, 0u, 2u);
        EXPECT_EQ(tier[0], Tier::Card);

        // Area grouping keeps the size the #1578 sweep measured; it is not
        // derived from the (doubled) frame limit.
        EXPECT_EQ(VegetationPolicy::CastingAreaPlantsPerGroup, 65536u);
    }
} // namespace OloEngine::Tests
