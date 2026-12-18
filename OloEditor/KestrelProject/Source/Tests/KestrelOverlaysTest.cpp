// OLO_TEST_LAYER: Functional
//
// KESTREL's map overlays (#1754) read authoritative state and change none:
// the slope overlay bands the construction terrain's gradients by the piste
// rules, and the run-difficulty overlay paints each run's corridor in its
// assessed grade, or in the class that says it is advertised wrongly or invalid,
// with one note per run giving the reasons. The rendered half of the layer is
// the engine's TerrainDataOverlayEvidenceTest.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <set>
#include <string>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace PisteNetwork;

    namespace
    {
        constexpr u64 kTerrainId = 17541001;
        constexpr u64 kSiteId = 17541002;
        constexpr u64 kOtherTerrainId = 17541099;
        constexpr std::string_view kBlue = "kestrel.piste_rule.eu_blue";
        constexpr std::string_view kRed = "kestrel.piste_rule.eu_red";

        template<typename T>
        void Edit(Scene& scene, std::string_view command, const T& payload)
        {
            auto& queue = scene.GetGameState().Commands;
            const auto receipt = queue.Submit(scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            ASSERT_EQ(queue.ApplyPending(scene), 1u);
            const auto outcome = queue.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << outcome.Reason;
        }

        PisteEdit Piste(Id id, std::string_view name, Id segment, std::string_view assessed, std::string_view advertised)
        {
            PisteEdit record;
            record.Key = id;
            record.SegmentCount = 1;
            record.Segments[0] = segment;
            std::ranges::copy(name, record.Name.begin());
            std::ranges::copy(assessed, record.Assessed.begin());
            std::ranges::copy(advertised, record.Advertised.begin());
            std::ranges::copy(assessed, record.Current.begin());
            return record;
        }

        // A straight 200 m run down the parcel at x metres, dropping `dropCm`, 20 m wide.
        void StraightRun(Scene& scene, Id first, i32 xMetres, i32 dropCm)
        {
            const Point top{ xMetres * 100, 2'000 };
            const Point bottom{ xMetres * 100, 22'000 };
            ASSERT_NO_FATAL_FAILURE(Edit(scene, kEditNode, Node{ first, top, NodeKind::Access }));
            ASSERT_NO_FATAL_FAILURE(Edit(scene, kEditNode, Node{ first + 1, bottom, NodeKind::Access }));
            CorridorEdit corridor;
            corridor.Edge = Link{ first + 2, first, first + 1, 60, 20 };
            corridor.SampleCount = 2;
            corridor.Samples[0] = { top, dropCm, 2'000 };
            corridor.Samples[1] = { bottom, 0, 2'000 };
            ASSERT_NO_FATAL_FAILURE(Edit(scene, kEditCorridor, corridor));
        }

        bool AnyNoteContains(const Overlays::Description& description, std::string_view a, std::string_view b = {})
        {
            return std::ranges::any_of(description.Notes, [&](const FString& note)
                                       {
                                           const std::string_view text(note);
                                           return text.find(a) != std::string_view::npos && (b.empty() || text.find(b) != std::string_view::npos); });
        }

        i32 ClassIndex(const Overlays::Description& description, std::string_view labelStart)
        {
            for (i32 i = 0; i < description.Legend.Classes.Num(); ++i)
            {
                if (std::string_view(description.Legend.Classes[i].Label).starts_with(labelStart))
                    return i;
            }
            return -1;
        }
    } // namespace

    class KestrelOverlays : public KestrelSceneTest
    {
      protected:
        void SetUp() override
        {
            KestrelSceneTest::SetUp();
            Entity terrain = m_Scene->CreateEntityWithUUID(UUID(kTerrainId), "Buildable Ground");
            terrain.AddComponent<TerrainComponent>();
            auto& site = m_Scene->CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 10'000;
            m_Scene->PrepareNewGameWorld({});
            Clock::Ensure(*m_Scene).Pacing.Speed = 0;
            m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        }

        // Three runs across the 256 m parcel: as advertised, advertised easier
        // than assessed, and too steep for its grade.
        void BuildRuns()
        {
            ASSERT_NO_FATAL_FAILURE(StraightRun(*m_Scene, 10, 20, 1'000));   // 5 %
            ASSERT_NO_FATAL_FAILURE(StraightRun(*m_Scene, 20, 120, 6'000));  // 30 %
            ASSERT_NO_FATAL_FAILURE(StraightRun(*m_Scene, 30, 220, 15'000)); // 75 %
            ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditPiste, Piste(1, "Gentle", 12, kBlue, kBlue)));
            ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditPiste, Piste(2, "Mislabelled", 22, kRed, kBlue)));
            ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditPiste, Piste(3, "Too steep", 32, kRed, kRed)));
        }
    };

    TEST_F(KestrelOverlays, NarrowRunKeepsItsBlueInteriorAndTransparentEdges)
    {
        auto strip = TerrainOverlayField::Empty(4096, 1);
        strip.Classes[32] = 0;
        auto settings = DefaultTerrainOverlayBakeSettings(strip);
        std::ranges::fill(strip.Classes, 0);
        EXPECT_EQ(DefaultTerrainOverlayBakeSettings(strip).OutlineWidth, TerrainOverlayBakeSettings{}.OutlineWidth);
        EXPECT_GE(12.0 * settings.Resolution / 10000.0, 4.0);
        // Crop a five-texel-wide run without allocating a mountain-sized bake.
        settings.Resolution = 32;
        auto field = TerrainOverlayField::Empty(32, 32);
        for (u32 z = 0; z < 32; ++z)
            for (u32 x = 14; x < 19; ++x)
                field.Classes[static_cast<i32>(32 * z + x)] = 0;
        TerrainOverlayLegend legend;
        legend.Classes.Add({ "Blue", glm::vec3(0.05f, 0.2f, 1.0f), TerrainOverlayPattern::Solid });
        const auto image = BakeTerrainOverlay(field, legend, settings);
        ASSERT_EQ(image.Width, 32u);
        for (i32 x = 13; x <= 19; ++x)
        {
            const i32 pixel = (16 * 32 + x) * 4;
            if (x == 13 || x == 19)
                EXPECT_EQ(image.Rgba[pixel + 3], 0);
            else
            {
                EXPECT_GT(image.Rgba[pixel + 2], 240);
                EXPECT_GT(image.Rgba[pixel + 3], 220);
            }
        }
    }

    TEST_F(KestrelOverlays, RunDifficultyShowsEachRunsGradeAndWhyItIsNotAsAdvertised)
    {
        ASSERT_NO_FATAL_FAILURE(BuildRuns());
        const auto before = StateDigest::Compute(*m_Scene);

        Overlays::Description description;
        std::string reason;
        ASSERT_TRUE(Overlays::Describe(*m_Scene, Overlays::Kind::RunDifficulty, description, reason)) << reason;
        const i32 blue = ClassIndex(description, "Blue: as advertised");
        const i32 invalid = ClassIndex(description, "Invalid");
        const i32 easier = ClassIndex(description, "Advertised easier");
        ASSERT_GE(blue, 0);
        ASSERT_GE(invalid, 0);
        ASSERT_GE(easier, 0);

        // Colour-independent: no two classes share a pattern.
        std::set<TerrainOverlayPattern> patterns;
        for (const auto& entry : description.Legend.Classes)
            patterns.insert(entry.Pattern);
        EXPECT_EQ(patterns.size(), static_cast<sizet>(description.Legend.Classes.Num()));

        // One note per run, with its grades and, for the invalid one, the reason in words.
        EXPECT_TRUE(AnyNoteContains(description, "Gentle: advertised Blue, assessed Blue", "As advertised"));
        EXPECT_TRUE(AnyNoteContains(description, "Mislabelled: advertised Blue, assessed Red", "Advertised easier"));
        EXPECT_TRUE(AnyNoteContains(description, "Too steep: advertised Red, assessed Red", "Invalid"));
        std::string_view gradient = Describe(GeometryReason::AboveMaximumGradient);
        if (gradient.ends_with('.'))
            gradient.remove_suffix(1);
        EXPECT_TRUE(AnyNoteContains(description, "Too steep", gradient));
        EXPECT_FALSE(AnyNoteContains(description, ". (segment")) << "a reason ends once, before its segment and sample";
        EXPECT_TRUE(AnyNoteContains(description, "Width not checked for", "Gentle"))
            << "the rules carry no minimum width: said once, naming the runs it applies to";
        EXPECT_FALSE(AnyNoteContains(description, "Gentle", "Invalid"));

        // The corridors in the field: the parcel is 256 m across the run field.
        TerrainOverlayField field;
        u64 terrain = 0;
        ASSERT_TRUE(Overlays::BuildField(*m_Scene, Overlays::Kind::RunDifficulty, field, terrain, reason)) << reason;
        EXPECT_EQ(terrain, kTerrainId);
        ASSERT_TRUE(field.IsValid());
        const auto cell = [&](f32 x, f32 z)
        { return field.At(static_cast<u32>(x / 256.0f * static_cast<f32>(field.Width)), static_cast<u32>(z / 256.0f * static_cast<f32>(field.Height))); };
        EXPECT_EQ(cell(20.0f, 120.0f), blue);
        EXPECT_EQ(cell(120.0f, 120.0f), easier);
        EXPECT_EQ(cell(220.0f, 120.0f), invalid);
        EXPECT_EQ(cell(70.0f, 120.0f), kTerrainOverlayNoData) << "between runs the terrain stays uncovered";
        EXPECT_EQ(cell(20.0f, 250.0f), kTerrainOverlayNoData) << "past a run's end the terrain stays uncovered";

        EXPECT_EQ(StateDigest::Compute(*m_Scene), before) << "describing and building an overlay changed authoritative state";
    }

    // Runs are stored in absolute centimetres; a floating-origin rebase moves the
    // terrain's transform, not the runs, so the corridors must stay on the same cells.
    TEST_F(KestrelOverlays, RunCorridorsStayOnTheTerrainAfterAnOriginRebase)
    {
        ASSERT_NO_FATAL_FAILURE(BuildRuns());
        TerrainOverlayField before;
        u64 terrain = 0;
        std::string reason;
        ASSERT_TRUE(Overlays::BuildField(*m_Scene, Overlays::Kind::RunDifficulty, before, terrain, reason)) << reason;
        m_Scene->RebaseOrigin(glm::vec3(100.0f, 0.0f, -60.0f));
        ASSERT_GT(glm::length(m_Scene->GetWorldOrigin()), 1.0f) << "the rebase must move the origin for this test to mean anything";
        TerrainOverlayField after;
        ASSERT_TRUE(Overlays::BuildField(*m_Scene, Overlays::Kind::RunDifficulty, after, terrain, reason)) << reason;
        ASSERT_EQ(after.Classes.Num(), before.Classes.Num());
        i32 moved = 0;
        for (i32 i = 0; i < before.Classes.Num(); ++i)
            moved += before.Classes[i] != after.Classes[i] ? 1 : 0;
        EXPECT_EQ(moved, 0) << "the corridors moved with the origin";
    }

    // A run 20 m wide is painted 20 m wide in both directions on a terrain scaled 2:1.
    TEST_F(KestrelOverlays, RunCorridorsKeepTheirWidthOnANonUniformlyScaledTerrain)
    {
        Entity terrain = *m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        terrain.GetComponent<TransformComponent>().Scale = { 2.0f, 1.0f, 1.0f }; // 512 x 256 m in the world
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });                              // propagate the world transform, as every frame does
        const auto corridor = [&](Id first, Point a, Point b)
        {
            ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ first, a, NodeKind::Access }));
            ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ first + 1, b, NodeKind::Access }));
            CorridorEdit edit;
            edit.Edge = Link{ first + 2, first, first + 1, 60, 20 };
            edit.SampleCount = 2;
            edit.Samples[0] = { a, 1'000, 2'000 };
            edit.Samples[1] = { b, 0, 2'000 };
            ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditCorridor, edit));
        };
        ASSERT_NO_FATAL_FAILURE(corridor(10, { 10'000, 2'000 }, { 10'000, 22'000 }));  // along z at x = 100 m
        ASSERT_NO_FATAL_FAILURE(corridor(20, { 30'000, 15'000 }, { 48'000, 15'000 })); // along x at z = 150 m
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditPiste, Piste(1, "Along z", 12, kBlue, kBlue)));
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditPiste, Piste(2, "Along x", 22, kBlue, kBlue)));

        TerrainOverlayField field;
        u64 id = 0;
        std::string reason;
        ASSERT_TRUE(Overlays::BuildField(*m_Scene, Overlays::Kind::RunDifficulty, field, id, reason)) << reason;
        // The terrain is 256 m square locally: world metres per cell are 512 / W along x and 256 / H along z.
        const f32 metresPerCellX = 512.0f / static_cast<f32>(field.Width);
        const f32 metresPerCellZ = 256.0f / static_cast<f32>(field.Height);
        u32 across = 0;
        const auto rowZ = static_cast<u32>(120.0f / metresPerCellZ);
        for (u32 x = 0; x < field.Width; ++x)
            across += field.At(x, rowZ) != kTerrainOverlayNoData ? 1u : 0u; // only the corridor along z crosses z = 120 m
        EXPECT_NEAR(static_cast<f32>(across) * metresPerCellX, 20.0f, 2.0f * metresPerCellX) << "a corridor along z, measured across x";
        across = 0;
        const auto columnX = static_cast<u32>(390.0f / metresPerCellX);
        for (u32 z = 0; z < field.Height; ++z)
            across += field.At(columnX, z) != kTerrainOverlayNoData ? 1u : 0u;
        EXPECT_NEAR(static_cast<f32>(across) * metresPerCellZ, 20.0f, 2.0f * metresPerCellZ) << "a corridor along x, measured across z";
    }

    // On a terrain tilted 20 degrees about x, world z maps to local z * cos 20 at the
    // ground plane, so a 20 m corridor along x spans 20 * cos 20 m of local z: the
    // metric must be the exact inverse of the map that places the samples.
    class KestrelOverlaysInPlan : public KestrelOverlays
    {
      protected:
        // A tilt about x and, optionally, local heights as a function of local z.
        void ExpectARunAlongXInPlan(f32 tiltDegrees, const std::function<f32(f32)>& heightOfZ)
        {
            const bool sloped = static_cast<bool>(heightOfZ);
            Entity terrain = *m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
            const f32 tilt = glm::radians(tiltDegrees);
            terrain.GetComponent<TransformComponent>().SetRotationEuler({ tilt, 0.0f, 0.0f });
            m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
            auto& surface = terrain.GetComponent<TerrainComponent>();
            if (sloped)
            {
                // The heights over the 256 m parcel, after the update (which may
                // regenerate the terrain's data); CPU heights, as this process has no GPU.
                constexpr u32 kResolution = 65;
                ASSERT_GT(surface.m_HeightScale, 0.0f);
                TArray<f32> heights;
                heights.Init(0.0f, static_cast<i32>(kResolution * kResolution));
                for (u32 z = 0; z < kResolution; ++z)
                    for (u32 x = 0; x < kResolution; ++x)
                        heights[static_cast<i32>(z * kResolution + x)] =
                            heightOfZ(256.0f * static_cast<f32>(z) / static_cast<f32>(kResolution - 1)) / surface.m_HeightScale;
                surface.m_TerrainData = TerrainData::FromCPUHeights(kResolution, std::move(heights));
                ASSERT_NEAR((surface.m_TerrainData->GetHeightAt(0.5f, 0.75f) - surface.m_TerrainData->GetHeightAt(0.5f, 0.25f)) *
                                surface.m_HeightScale,
                            heightOfZ(192.0f) - heightOfZ(64.0f), 0.5f)
                    << "the height field varies along z (rows are z)";
            }
            ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 20, { 3'000, 12'000 }, NodeKind::Access }));
            ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 21, { 21'000, 12'000 }, NodeKind::Access }));
            CorridorEdit edit;
            edit.Edge = Link{ 22, 20, 21, 60, 20 };
            edit.SampleCount = 2;
            edit.Samples[0] = { { 3'000, 12'000 }, 1'000, 2'000 };
            edit.Samples[1] = { { 21'000, 12'000 }, 0, 2'000 };
            ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditCorridor, edit));
            ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditPiste, Piste(2, "Along x", 22, kBlue, kBlue)));

            TerrainOverlayField field;
            u64 id = 0;
            std::string reason;
            ASSERT_TRUE(Overlays::BuildField(*m_Scene, Overlays::Kind::RunDifficulty, field, id, reason)) << reason;
            const u32 column = field.Width / 2; // local x = 128 m, inside the run's x = 30..210 m
            u32 first = field.Height;
            u32 last = 0;
            for (u32 z = 0; z < field.Height; ++z)
            {
                if (field.At(column, z) != kTerrainOverlayNoData)
                {
                    first = std::min(first, z);
                    last = std::max(last, z);
                }
            }
            ASSERT_LE(first, last) << "the corridor crosses the middle column";

            // The covered cells' edges, as the terrain's surface points, in world z.
            const glm::mat4 world = m_Scene->GetWorldTransform(static_cast<entt::entity>(terrain));
            const f32 metresPerCell = 256.0f / static_cast<f32>(field.Height);
            const auto worldZ = [&](f32 localZ)
            {
                const f32 localX = 128.0f;
                const f32 h = surface.m_TerrainData
                                  ? surface.m_TerrainData->GetHeightAt(localX / 256.0f, localZ / 256.0f) * surface.m_HeightScale
                                  : 0.0f;
                return m_Scene->RebasedToAbsolute(glm::vec3(world * glm::vec4(localX, h, localZ, 1.0f))).z;
            };
            const f32 low = worldZ(static_cast<f32>(first) * metresPerCell);
            const f32 high = worldZ(static_cast<f32>(last + 1) * metresPerCell);
            EXPECT_NEAR((low + high) * 0.5f, 120.0f, 0.5f) << "the corridor's centre, in world z";
            EXPECT_NEAR(std::abs(high - low), 20.0f, 0.75f) << "a 20 m corridor, measured in plan";
        }
    };

    TEST_F(KestrelOverlaysInPlan, RunCorridorsKeepTheirPlanPositionAndWidthOnATiltedTerrain)
    {
        ExpectARunAlongXInPlan(20.0f, {});
    }

    // Without the slope term a 20 m corridor here measures about 23.6 m.
    TEST_F(KestrelOverlaysInPlan, RunCorridorsKeepTheirPlanPositionAndWidthOnATiltedSlopedTerrain)
    {
        ExpectARunAlongXInPlan(20.0f, [](f32 z)
                               { return 0.5f * z; });
    }

    // Tilted -45 degrees with heights 256 - z, the surface is level in world space: one
    // plan point per position, but a fixed-point iteration swings between the parcel's
    // edges there (its step is exactly one). Newton's method lands it.
    TEST_F(KestrelOverlaysInPlan, RunCorridorsArePlacedWhereAFixedPointIterationWouldOscillate)
    {
        ExpectARunAlongXInPlan(-45.0f, [](f32 z)
                               { return 256.0f - z; });
    }

    // Tilted 20 degrees with a cliff that nearly folds the plan map (nine rows, 240 m then
    // 152.4 m): one plan point per position, near local z 40 m, but a Newton step from the
    // flat guess overshoots so far that only a step under 1/64 of it gets closer.
    TEST_F(KestrelOverlaysInPlan, RunCorridorsArePlacedWhereNewtonNeedsDeepDamping)
    {
        ExpectARunAlongXInPlan(20.0f, [](f32 z)
                               {
                                   constexpr std::array<f32, 9> kRows{ 240.0f, 240.0f, 240.0f, 240.0f, 152.4f, 152.4f, 152.4f, 152.4f, 152.4f };
                                   const f32 at = std::clamp(z / 32.0f, 0.0f, 8.0f);
                                   const auto row = std::min(static_cast<sizet>(at), sizet{ 7 });
                                   return kRows[row] + (kRows[row + 1] - kRows[row]) * (at - static_cast<f32>(row)); });
    }

    TEST(KestrelOverlayGrades, OnlyARankOrdersTwoGrades)
    {
        using Overlays::CompareGrades;
        using Overlays::GradeComparison;
        EXPECT_EQ(CompareGrades("blue", 1, "blue", 1), GradeComparison::Same);
        EXPECT_EQ(CompareGrades("blue", 1, "red", 2), GradeComparison::AdvertisedEasier);
        EXPECT_EQ(CompareGrades("red", 2, "blue", 1), GradeComparison::AdvertisedHarder);
        EXPECT_EQ(CompareGrades("eu_red", 2, "us_blue", 2), GradeComparison::AdvertisedOtherGradeOfTheSameRank)
            << "two different grades of one rank are not 'as advertised'";
    }

    // Another terrain with the same geometry: the overlay must move to it.
    TEST_F(KestrelOverlays, ARunOverlayFollowsTheParcelToAnotherTerrain)
    {
        Entity second = m_Scene->CreateEntityWithUUID(UUID(kOtherTerrainId), "Other Ground");
        second.AddComponent<TerrainComponent>();
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        const u64 before = Overlays::Revision(*m_Scene, Overlays::Kind::RunDifficulty);
        m_Scene->TryGetEntityWithUUID(UUID(kSiteId))->GetComponent<KestrelConstructionComponent>().Parcel = kOtherTerrainId;
        EXPECT_NE(Overlays::Revision(*m_Scene, Overlays::Kind::RunDifficulty), before);
    }

    // A strip that cannot be measured is a refusal with a reason, never a silently empty field.
    TEST_F(KestrelOverlays, ARunThatCannotBeMeasuredIsARefusal)
    {
        ASSERT_NO_FATAL_FAILURE(BuildRuns());
        Entity terrain = *m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        terrain.GetComponent<TransformComponent>().Scale = glm::vec3(1.0e-6f, 1.0f, 1.0e-6f);
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        TerrainOverlayField field;
        u64 id = 0;
        std::string reason;
        EXPECT_FALSE(Overlays::BuildField(*m_Scene, Overlays::Kind::RunDifficulty, field, id, reason));
        EXPECT_FALSE(reason.empty());
    }

    // Normalised before rise over run: a large uniform scale (which leaves every slope
    // as it is) must not make flat ground read as vertical.
    TEST_F(KestrelOverlays, SlopeIsUnchangedByAUniformScale)
    {
        auto* site = Construction::Find(*m_Scene);
        ASSERT_NE(site, nullptr);
        TArray<f32> unscaled, scaled;
        u32 cells = 0;
        std::string reason;
        ASSERT_TRUE(Construction::ReadParcelGradients(*m_Scene, *site, unscaled, cells, reason)) << reason;
        Entity terrain = *m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        terrain.GetComponent<TransformComponent>().Scale = glm::vec3(1.0e7f);
        ASSERT_TRUE(Construction::ReadParcelGradients(*m_Scene, *site, scaled, cells, reason)) << reason;
        ASSERT_EQ(scaled.Num(), unscaled.Num());
        for (i32 i = 0; i < scaled.Num(); ++i)
            ASSERT_NEAR(scaled[i], unscaled[i], 1e-3f * std::max(1.0f, unscaled[i])) << "cell " << i;
    }

    TEST_F(KestrelOverlays, RunDifficultyFollowsTheNetworkAndSlopeDoesNot)
    {
        const u64 runs = Overlays::Revision(*m_Scene, Overlays::Kind::RunDifficulty);
        const u64 slope = Overlays::Revision(*m_Scene, Overlays::Kind::Slope);
        Overlays::Description empty;
        std::string reason;
        ASSERT_TRUE(Overlays::Describe(*m_Scene, Overlays::Kind::RunDifficulty, empty, reason)) << reason;
        EXPECT_TRUE(AnyNoteContains(empty, "No runs yet"));

        ASSERT_NO_FATAL_FAILURE(BuildRuns());
        EXPECT_NE(Overlays::Revision(*m_Scene, Overlays::Kind::RunDifficulty), runs) << "a run edit must refresh the run overlay";
        EXPECT_EQ(Overlays::Revision(*m_Scene, Overlays::Kind::Slope), slope) << "a run edit does not change the terrain";
    }

    TEST_F(KestrelOverlays, SlopeBandsTheConstructionTerrainByThePisteRules)
    {
        Overlays::Description description;
        std::string reason;
        ASSERT_TRUE(Overlays::Describe(*m_Scene, Overlays::Kind::Slope, description, reason)) << reason;
        ASSERT_EQ(description.Legend.Classes.Num(), 4) << "three piste rules and 'steeper than any grade'";
        EXPECT_EQ(std::string_view(description.Legend.Classes[0].Label), "Up to 25 %: Blue grade");
        EXPECT_EQ(std::string_view(description.Legend.Classes[2].Label), "Up to 100 %: Black grade");
        EXPECT_TRUE(std::string_view(description.Legend.Classes[3].Label).starts_with("Over 100 %"));
        EXPECT_TRUE(AnyNoteContains(description, "Buildings need ground of 18 degrees"));

        // The field is the gradients construction validates against, banded at 25, 40 and 100 %.
        TerrainOverlayField field;
        u64 terrain = 0;
        ASSERT_TRUE(Overlays::BuildField(*m_Scene, Overlays::Kind::Slope, field, terrain, reason)) << reason;
        TArray<f32> gradients;
        u32 cells = 0;
        ASSERT_TRUE(Construction::ReadParcelGradients(*m_Scene, *Construction::Find(*m_Scene), gradients, cells, reason)) << reason;
        if (field.Width != cells)
        {
            // A coarse field is banded after a bilinear resample to the overlay's resolution.
            ASSERT_GT(field.Width, cells);
            gradients = ResampleScalarField({ gradients.GetData(), static_cast<sizet>(gradients.Num()) }, cells, cells, field.Width, field.Height);
        }
        ASSERT_EQ(field.Classes.Num(), gradients.Num());
        for (i32 i = 0; i < gradients.Num(); ++i)
        {
            const f32 g = gradients[i];
            const u8 expected = g <= 25.0f ? 0 : g <= 40.0f ? 1
                                             : g <= 100.0f  ? 2
                                                            : 3;
            ASSERT_EQ(field.Classes[i], expected) << "cell " << i << " at " << g << " %";
        }
    }
} // namespace Kestrel::Tests
