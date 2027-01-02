// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/GroomingVisuals.h"
#include "Kestrel/Presentation/PisteReport.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/SaveGame/SaveGameSerializer.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif
#include "OloEngine/Serialization/Archive.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace ConstructionFixture;
        using namespace OloEngine;

        void StartMountain(Scene& scene, i32 year = 1950, f32 grade = 0.0f, f32 width = 256.0f, f32 originX = 0.0f, f32 depth = 256.0f)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Mountain");
            auto& surface = terrain.AddComponent<TerrainComponent>();
            surface.m_WorldSizeX = width;
            surface.m_WorldSizeZ = depth;
            terrain.GetComponent<TransformComponent>().Translation.x = originX;
            if (grade > 0.0f)
            {
                const auto path = FreshTempDir("NightShift") / "slope.pgm";
                std::ofstream(path, std::ios::binary) << "P5\n2 2\n255\n"
                                                      << '\xff' << '\0' << '\xff' << '\0';
                surface.m_HeightmapPath = path.string();
                surface.m_HeightScale = grade * width;
            }
            terrain.AddComponent<KestrelGeoReferenceComponent>(KestrelGeoReferenceComponent{ 47.36f, 12.68f, 800.0f, 180.0f, true, {} });
            terrain.AddComponent<KestrelWeatherComponent>();
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 100'000;
            Clock::Ensure(scene).StartYear = year;
            scene.PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(scene);
            clock.Pacing.Speed = 0;
            clock.StepBudgetMicroseconds = 0;
            clock.DriveTimeOfDay = false;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_NE(Snow::Find(scene), nullptr);
        }

        void Trail(Scene& scene, u64 id, f32 x)
        {
            Apply(scene, C::kPlace, Shaped(scene, C::Kind::Trail, "kestrel.work.trail", { { x, 30 }, { x, 60 } }, 3.0f));
            Apply(scene, C::kOpen, C::ObjectCommand{ id });
        }

        PisteNetwork::TrailCommand Ridge()
        {
            PisteNetwork::TrailCommand run;
            run.Work = ContentRef::FromId("kestrel.work.trail");
            run.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
            run.Name = { 'R', 'i', 'd', 'g', 'e' };
            run.Count = 2;
            run.Points = { PisteNetwork::Point{ 4000, 3000 }, { 4000, 9000 } };
            run.WidthsCm = { 600, 600 };
            return run;
        }

        void ResearchNode(Scene& scene, std::string_view node)
        {
            const auto key = ContentRef::FromId(node);
            const auto* definition = GameModuleHost::GetActiveContent()->Database->Find(key);
            ASSERT_NE(definition, nullptr);
            Apply(scene, Research::kResearchCommand, Research::ResearchCommand{ key, definition->GetInteger("ResearchCost").value() });
        }

        void BuildGun(Scene& scene, f32 reservoirX = 100.0f)
        {
            ResearchNode(scene, "kestrel.tech.roller_packing");
            ResearchNode(scene, "kestrel.tech.snow_guns");
            Trail(scene, 1, 60);
            Apply(scene, C::kPlace, Request(reservoirX, "kestrel.building.reservoir"));
            Apply(scene, C::kPlace, Request(80, "kestrel.building.snow_gun"));
            for (u64 id : { 2u, 3u })
                Apply(scene, C::kOpen, C::ObjectCommand{ id });
        }

        void WeatherHour(Scene& scene, f32 temperature, f32 rain, u8 start)
        {
            auto& day = Weather::Find(scene)->Today;
            day.Station = day.Summit = { temperature, rain, 0.0f, 0.95f, 0.95f, 0, 0.0f };
            day.PrecipitationStartHour = start;
            day.PrecipitationHours = 1;
        }

        Snow::Field& Mountain(Scene& scene)
        {
            return Simulation::WorldEntity(scene).GetComponent<KestrelSnowpackComponent>().Mountain;
        }

        glm::ivec2 Address(Scene& scene, f32 x, f32 z)
        {
            const auto uv = Weather::TerrainUV(*Weather::Find(scene)->Microclimate, { x, z });
            EXPECT_TRUE(uv);
            return glm::ivec2(uv.value() * static_cast<f32>(Snow::kResolution));
        }

        Snow::Quality QualityAt(Scene& scene, glm::ivec2 cell)
        {
            const auto& field = Mountain(scene);
            const auto index = field.Grid.Index(cell.x, cell.y);
            return Snow::Classify(field.Grid[index].Snow, field.Wear[index]);
        }

        i64 Expense(Scene& scene, Ledger::Account account)
        {
            return Ledger::Balance(*Ledger::FindBook(*Ledger::Find(scene), C::kBook), account);
        }
    } // namespace

    using KestrelSnowOperations = KestrelSceneTest;

    // The pistes and their row of the list name snow guns from the day they are researched (#2177).
    TEST_F(KestrelSnowOperations, SnowGunsAreAdviceOnceTheyAreResearched)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        StartMountain(*scene, 1963);
        CoverWithSnow(*scene, 140);
        Trail(*scene, 1, 60);
        Trail(*scene, 2, 100);
        const auto said = [&]
        {
            // Two pistes with their own dates: the row says it for both.
            auto& runs = Snow::Find(*scene)->Operations;
            EXPECT_EQ(runs.Num(), 2);
            runs[1].OpensInDays = runs[0].OpensInDays + 30;
            std::vector<std::string> helps;
            for (const u64 run : { 1u, 2u })
                for (const auto& problem : Problems::About(*scene, run))
                    if (problem.Cause == Problems::Cause::NoSnow)
                    {
                        EXPECT_EQ(problem.Helps.IsEmpty(), !Snow::HasGunResearch(*scene)) << "waiting is no help";
                        EXPECT_FALSE(problem.Outlook.IsEmpty()) << "when it opens by itself, with guns or without";
                        helps.push_back(problem.Helps.ToStdString() + problem.Outlook.ToStdString());
                    }
            for (const auto& problem : Problems::Collect(*scene))
                if (problem.Cause == Problems::Cause::NoSnow)
                {
                    EXPECT_EQ(problem.Helps.IsEmpty(), !Snow::HasGunResearch(*scene)) << "waiting is no help";
                    EXPECT_FALSE(problem.Outlook.IsEmpty()) << "when it opens by itself, with guns or without";
                    helps.push_back(problem.Helps.ToStdString() + problem.Outlook.ToStdString());
                }
            EXPECT_EQ(helps.size(), 3u);
            return helps;
        };
        EXPECT_FALSE(Snow::HasGunResearch(*scene));
        for (const auto& helps : said())
            EXPECT_FALSE(helps.contains("guns")) << helps;
        ResearchNode(*scene, "kestrel.tech.roller_packing");
        ResearchNode(*scene, "kestrel.tech.snow_guns");
        EXPECT_TRUE(Snow::HasGunResearch(*scene));
        for (const auto& helps : said())
            EXPECT_TRUE(helps.contains("guns")) << helps;
    }

    TEST(KestrelSnowGun, OutputFollowsWetBulbNotDryBulb)
    {
        Climate::Conditions air;
        air.TemperatureC = -1;
        air.RelativeHumidity = 1;
        EXPECT_NEAR(Climate::WetBulbC(air, 85), -1.0f, 0.001f);
        EXPECT_EQ(Snow::OutputPermille(Climate::WetBulbC(air, 85)), 0);
        air.RelativeHumidity = 0.2f;
        EXPECT_GT(Snow::OutputPermille(Climate::WetBulbC(air, 85)), 0);
        EXPECT_EQ(Snow::OutputPermille(-2.0f), 0);
        EXPECT_EQ(Snow::OutputPermille(-5.0f), 500);
        EXPECT_EQ(Snow::OutputPermille(-12.0f), 1000);
        EXPECT_EQ(Snow::OutputPermille(std::numeric_limits<f32>::quiet_NaN()), 0);
    }

    TEST(KestrelSnowGun, WetBulbPreservesSaturatedStationExtremes)
    {
        Climate::Conditions air;
        for (f32 dry : { -470.0f, -235.0f, -120.0f, -110.0f, 440.0f })
        {
            air.TemperatureC = dry;
            air.RelativeHumidity = 1.0f;
            EXPECT_FLOAT_EQ(Climate::WetBulbC(air, 85), dry);
            air.RelativeHumidity = 0.3f;
            const auto wet = Climate::WetBulbC(air, 85);
            EXPECT_TRUE(std::isfinite(wet));
            EXPECT_LE(wet, dry);
        }
    }

    TEST_F(KestrelSnowOperations, BootCrewHonoursPriorityHoursAndPowderExclusionsBeforeOpening)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene));
        auto& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(Trail(scene, 1, 30));
        ASSERT_NO_FATAL_FAILURE(Trail(scene, 2, 60));
        ASSERT_NO_FATAL_FAILURE(Trail(scene, 3, 90));
        EXPECT_FALSE(Submit(scene, C::kPlace, Request(120, "kestrel.building.snow_gun")).Accepted);
        EXPECT_FALSE(Submit(scene, C::kPlace, Request(120, "kestrel.building.groomer_depot")).Accepted);
        EXPECT_FALSE(Submit(scene, Snow::kSetGrooming, Snow::GroomingCommand{ 4, Snow::Priority::First }).Accepted);
        EXPECT_FALSE(Submit(scene, Snow::kSetGrooming, Snow::GroomingCommand{ 1, Snow::Priority::First, 1 }).Accepted);
        Apply(scene, Snow::kSetGrooming, Snow::GroomingCommand{ 2, Snow::Priority::First });
        Apply(scene, Snow::kSetGrooming, Snow::GroomingCommand{ 3, Snow::Priority::Natural });
        AdvanceTo(scene, 8 * 3600);
        auto& field = Mountain(scene);
        for (i32 i = 0; i < field.Grid.Size(); ++i)
            field.Grid[i].Snow = { .Fresh = 60'000 };
        for (f32 x : { 30.0f, 60.0f, 90.0f })
        {
            const auto cell = Address(scene, x, 30);
            ASSERT_EQ(QualityAt(scene, cell), Snow::Quality::Powder);
            ASSERT_TRUE(Snow::RecordTraffic(scene, { cell.x, cell.y, 100, 10, 1 }));
            EXPECT_EQ(QualityAt(scene, cell), Snow::Quality::Crud);
        }
        const auto before = field.Grid.IntegratedMass();
        AdvanceTo(scene, 8 * 3600 + 1800);
        EXPECT_EQ(field.Grid.IntegratedMass(), before);
        ASSERT_EQ(field.Operations.Num(), 3);
        EXPECT_EQ(field.Operations[0].Result, Snow::Outcome::NoShift);
        EXPECT_EQ(field.Operations[1].Units, 16);
        EXPECT_EQ(field.Operations[2].Result, Snow::Outcome::Natural);
        // The piste and the list say what the shift did not do, and nothing about an order kept (#2177).
        // These have too little snow to be open (#2169), which would be all they say.
        for (auto& run : field.Operations)
            run.Cover = Snow::RunCover::Open;
        const auto told = [&](u64 piste)
        {
            const auto about = Problems::About(scene, piste);
            const auto found = std::ranges::find(about, Problems::Cause::NotGroomed, &Problems::Problem::Cause);
            return found != about.end() ? std::string(found->Why.ToView()) : std::string();
        };
        EXPECT_EQ(told(1), Snow::Describe(Snow::Outcome::NoShift));
        EXPECT_EQ(told(2), Snow::Describe(Snow::Outcome::NoShift)) << "the crew spent all of its shift here, and more was left";
        EXPECT_EQ(told(3), "");
        EXPECT_EQ(QualityAt(scene, Address(scene, 60, 30)), Snow::Quality::Packed);
        EXPECT_EQ(QualityAt(scene, Address(scene, 30, 30)), Snow::Quality::Crud);
        EXPECT_EQ(QualityAt(scene, Address(scene, 90, 30)), Snow::Quality::Crud);
        EXPECT_EQ(Expense(scene, Ledger::Account::Grooming), 16 * 90);
        const auto priorities = scene.GetGameState().Views.GetColumn<u32>(Snow::kOperationsView, "Priority");
        ASSERT_EQ(priorities.size(), 3u);
        EXPECT_EQ(priorities[1], 2u);
        EXPECT_EQ(priorities[2], 0u);
    }

    TEST_F(KestrelSnowOperations, ShiftChargesOnlyForSnowInsideTheTaperAndSurvivesClosure)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene));
        auto& scene = *m_Scene;
        auto run = Ridge();
        run.WidthsCm[1] = 3000;
        run.QuotedCost = C::GetTrailPreview(scene, run).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, PisteNetwork::kBuildTrail, run));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ 1 }));
        auto& field = Mountain(scene);
        // Half-width grows from 3 to 15 m. Only the middle sample at
        // 6 m and the final one at 12 m are inside the corridor.
        const auto narrow = Address(scene, 46, 31);
        const auto inside = Address(scene, 46, 60);
        const auto outside = Address(scene, 52, 60);
        const auto wide = Address(scene, 52, 88);
        for (auto cell : { narrow, inside, outside, wide })
        {
            constexpr i32 side = Snowpack::Grid::kSide;
            field.Refine(cell.y / side * Snow::kTiles + cell.x / side);
            field.Grid[field.Grid.Index(cell.x, cell.y)].Snow = { .Fresh = 60'000 };
        }
        Snow::Groom(scene, field, CalendarConfig{}, 16 * 3600 + 1800);
        EXPECT_EQ(QualityAt(scene, narrow), Snow::Quality::Powder);
        EXPECT_EQ(QualityAt(scene, inside), Snow::Quality::Packed);
        EXPECT_EQ(QualityAt(scene, outside), Snow::Quality::Powder);
        EXPECT_EQ(QualityAt(scene, wide), Snow::Quality::Packed);
        EXPECT_EQ(Expense(scene, Ledger::Account::Grooming), 2 * 90);

        const auto checkShift = [&](Snow::Outcome outcome, i32 units)
        {
            const auto& views = scene.GetGameState().Views;
            const auto results = views.GetColumn<u32>(Snow::kOperationsView, "Result");
            const auto counts = views.GetColumn<i32>(Snow::kOperationsView, "Units");
            const auto costs = views.GetColumn<i64>(Snow::kOperationsView, "Cost");
            ASSERT_EQ(results.size(), 1u);
            ASSERT_EQ(counts.size(), 1u);
            ASSERT_EQ(costs.size(), 1u);
            EXPECT_EQ(results[0], static_cast<u32>(outcome));
            EXPECT_EQ(counts[0], units);
            EXPECT_EQ(costs[0], units * 90);
        };
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kClose, C::ObjectCommand{ 1 }));
        checkShift(Snow::Outcome::Packed, 2);
        Snow::Groom(scene, field, CalendarConfig{}, 16 * 3600 + 1800);
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ 1 }));
        checkShift(Snow::Outcome::Closed, 0);
    }

    // The piste's panel (#2288): the cells of the run by what a guest feels, and nothing changes by asking.
    TEST_F(KestrelSnowOperations, ThePanelCountsTheRunsOwnSnowBySurface)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene));
        auto& scene = *m_Scene;
        auto run = Ridge();
        run.QuotedCost = C::GetTrailPreview(scene, run).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, PisteNetwork::kBuildTrail, run));
        EXPECT_FALSE(PisteReport::SurfaceOf(scene, 99));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ 1 }));
        auto& field = Mountain(scene);
        ASSERT_EQ(field.Runs.Num(), 1) << "opening it measures it";
        const auto cells = field.Runs[0].Addresses;
        ASSERT_GE(cells.Num(), 5);
        constexpr i32 side = Snowpack::Grid::kSide;
        for (const i32 cell : cells)
            field.Refine(cell / Snow::kResolution / side * Snow::kTiles + cell % Snow::kResolution / side);
        // One cell of each surface, and the rest smooth.
        for (i32 i = 0; i < cells.Num(); ++i)
        {
            const i32 index = field.Grid.Index(cells[i] % Snow::kResolution, cells[i] / Snow::kResolution);
            field.Grid[index].Snow = i == 0 ? Snowpack::Column{} : Snowpack::Column{ .Fresh = 60'000, .FreshDensity = 450 };
            field.Wear[index] = i == 1 ? 300 : 0;
            if (i == 2)
                field.Grid[index].Snow = { .Old = 60'000, .Crust = 600, .OldDensity = 450 };
            if (i == 3)
                field.Grid[index].Snow.Liquid = 100;
        }
        const auto before = StateDigest::Compute(scene);
        const auto surface = PisteReport::SurfaceOf(scene, 1);
        ASSERT_TRUE(surface);
        EXPECT_EQ(surface->Bare, 1u);
        EXPECT_EQ(surface->Bumpy, 1u);
        EXPECT_EQ(surface->Icy, 1u);
        EXPECT_EQ(surface->Wet, 1u);
        EXPECT_EQ(surface->Smooth, static_cast<u32>(cells.Num() - 4));
        EXPECT_FALSE(surface->Groomed) << "no shift has been here";
        EXPECT_EQ(StateDigest::Compute(scene), before);
        Snow::Groom(scene, field, CalendarConfig{}, 16 * 3600 + 1800);
        EXPECT_TRUE(PisteReport::SurfaceOf(scene, 1)->Groomed);
        EXPECT_EQ(PisteReport::SurfaceOf(scene, 1)->Bumpy, 0u);
    }

    TEST_F(KestrelSnowOperations, ShiftPacksTheOutsideOfABendOnceWithoutLeavingTheTaper)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene));
        auto& scene = *m_Scene;
        // A right angle at (60, 60), 15 m to each side there and 3 m at both ends.
        auto run = Ridge();
        run.Count = 3;
        run.Points = { PisteNetwork::Point{ 6000, 4000 }, { 6000, 6000 }, { 4000, 6000 } };
        run.WidthsCm = { 600, 3000, 600 };
        run.QuotedCost = C::GetTrailPreview(scene, run).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, PisteNetwork::kBuildTrail, run));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ 1 }));
        auto& field = Mountain(scene);
        // Neither segment's end section reaches past the corner.
        const std::array wedge{ Address(scene, 69, 69), Address(scene, 73, 64), Address(scene, 64, 73) };
        // Past the corner's own 15 m, then beside each taper: 11 m out where the
        // half-width is under 10 m, which a full disk around the corner would cover.
        const std::array outside{ Address(scene, 73, 73), Address(scene, 71, 51), Address(scene, 51, 71) };
        const auto cover = [&](glm::ivec2 cell)
        {
            constexpr i32 side = Snowpack::Grid::kSide;
            field.Refine(cell.y / side * Snow::kTiles + cell.x / side);
            field.Grid[field.Grid.Index(cell.x, cell.y)].Snow = { .Fresh = 60'000 };
        };
        for (const auto cell : wedge)
            cover(cell);
        for (const auto cell : outside)
            cover(cell);
        Snow::Groom(scene, field, CalendarConfig{}, 16 * 3600 + 1800);
        for (const auto cell : wedge)
            EXPECT_EQ(QualityAt(scene, cell), Snow::Quality::Packed) << cell.x << ", " << cell.y;
        for (const auto cell : outside)
            EXPECT_EQ(QualityAt(scene, cell), Snow::Quality::Powder) << cell.x << ", " << cell.y;
        ASSERT_EQ(field.Operations.Num(), 1);
        EXPECT_EQ(field.Operations[0].Units, 3);
        EXPECT_EQ(Expense(scene, Ledger::Account::Grooming), 3 * 90);
    }

    TEST_F(KestrelSnowOperations, ShiftReachesEveryCellFarFromTheWorldOrigin)
    {
        // At 2^23 m an f32 moves in whole metres. These cells are 0.8 m across.
        constexpr i32 origin = 1 << 23;
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene, 1950, 0.0f, 128.0f, static_cast<f32>(origin)));
        auto& scene = *m_Scene;
        auto run = Ridge();
        run.Count = 3;
        run.Points = { PisteNetwork::Point{ origin * 100 + 6000, 4000 }, { origin * 100 + 6000, 6000 }, { origin * 100 + 4000, 6000 } };
        run.WidthsCm = { 600, 3000, 600 };
        run.QuotedCost = C::GetTrailPreview(scene, run).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, PisteNetwork::kBuildTrail, run));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ 1 }));
        auto& field = Mountain(scene);
        // x = 63.2 to 64 m holds no whole metre but the last. Its centres from
        // z = 61.6 to 72.8 m lie outside the bend, within 15 m of the corner.
        constexpr i32 column = 79;
        for (i32 row = 38; row <= 45; ++row)
        {
            constexpr i32 side = Snowpack::Grid::kSide;
            field.Refine(row / side * Snow::kTiles + column / side);
            field.Grid[field.Grid.Index(column, row)].Snow = { .Fresh = 60'000 };
        }
        Snow::Groom(scene, field, CalendarConfig{}, 16 * 3600 + 1800);
        ASSERT_EQ(field.Operations.Num(), 1);
        EXPECT_EQ(field.Operations[0].Units, 8);
    }

    TEST_F(KestrelSnowOperations, PaidPisteEditsKeepTheOrderButClearThePreviousShift)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene));
        auto& scene = *m_Scene;
        auto run = Ridge();
        run.QuotedCost = C::GetTrailPreview(scene, run).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, PisteNetwork::kBuildTrail, run));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ 1 }));
        auto& field = Mountain(scene);
        for (const auto order : { Snow::Priority::First, Snow::Priority::Natural })
        {
            ASSERT_NO_FATAL_FAILURE(Apply(scene, Snow::kSetGrooming, Snow::GroomingCommand{ 1, order }));
            ASSERT_EQ(field.Operations.Num(), 1);
            const auto oldAsset = field.Operations[0].Asset;
            ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kClose, C::ObjectCommand{ 1 }));
            run.Edit = 1;
            run.Points[1].Z += 1000;
            run.QuotedCost = C::GetTrailPreview(scene, run).Cost;
            ASSERT_GT(run.QuotedCost, 0);
            ASSERT_NO_FATAL_FAILURE(Apply(scene, PisteNetwork::kBuildTrail, run));
            ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ 1 }));
            const auto& views = scene.GetGameState().Views;
            const auto priorities = views.GetColumn<u32>(Snow::kOperationsView, "Priority");
            const auto costs = views.GetColumn<i64>(Snow::kOperationsView, "Cost");
            ASSERT_EQ(priorities.size(), 1u);
            ASSERT_EQ(costs.size(), 1u);
            EXPECT_EQ(priorities[0], static_cast<u32>(order));
            EXPECT_EQ(costs[0], 0);

            for (i32 i = 0, count = field.Grid.Size(); i < count; ++i)
                field.Grid[i].Snow = { .Fresh = 60'000 };
            const auto before = Expense(scene, Ledger::Account::Grooming);
            Snow::Groom(scene, field, CalendarConfig{}, 16 * 3600 + 1800);
            ASSERT_EQ(field.Operations.Num(), 1);
            const auto& op = field.Operations[0];
            const auto* site = C::Find(scene);
            ASSERT_NE(site, nullptr);
            ASSERT_EQ(site->Records.Num(), 1);
            ASSERT_NE(site->Records[0].Asset, oldAsset);
            EXPECT_EQ(op.Asset, site->Records[0].Asset);
            EXPECT_EQ(op.Order, order);
            if (order == Snow::Priority::First)
            {
                EXPECT_GT(Expense(scene, Ledger::Account::Grooming), before);
            }
            else
            {
                EXPECT_EQ(op.Result, Snow::Outcome::Natural);
                EXPECT_EQ(Expense(scene, Ledger::Account::Grooming), before);
                EXPECT_EQ(QualityAt(scene, Address(scene, 40, 30)), Snow::Quality::Powder);
            }
        }
    }

    TEST_F(KestrelSnowOperations, RainFundsOnlyOneInventoryAndColdProductionSurvivesReload)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene, 1963));
        auto& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(BuildGun(scene));
        auto& field = Mountain(scene);
        WeatherHour(scene, -20, 0, 0);
        AdvanceTo(scene, 3600);
        ASSERT_EQ(field.Operations.Num(), 3);
        EXPECT_EQ(field.Operations[2].Result, Snow::Outcome::Dry);
        EXPECT_EQ(Expense(scene, Ledger::Account::Snowmaking), 0);
        WeatherHour(scene, 18, 30, 1);
        AdvanceTo(scene, 7200);
        EXPECT_EQ(field.Operations[2].Result, Snow::Outcome::Warm);
        const auto water = field.Operations[1].Water;
        ASSERT_GT(water, 0u);
        EXPECT_EQ(field.Grid.IntegratedMass(), 0);
        EXPECT_EQ(Expense(scene, Ledger::Account::Snowmaking), 0);
        Apply(scene, Snow::kSetGrooming, Snow::GroomingCommand{ 1, Snow::Priority::Natural });
        const auto save = SaveGameSerializer::CaptureSceneState(scene);
        ASSERT_FALSE(save.empty());
        auto other = Scene::Create();
        other->SetRenderingEnabled(false);
        other->PinGameContent();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*other, save));
        EXPECT_EQ(StateDigest::Compute(*other), StateDigest::Compute(scene));
        for (auto* world : { &scene, other.Raw() })
        {
            WeatherHour(*world, -20, 0, 2);
            AdvanceTo(*world, 10800);
            auto& resumed = Mountain(*world);
            ASSERT_EQ(resumed.Operations.Num(), 3);
            EXPECT_EQ(resumed.Operations[0].Order, Snow::Priority::Natural);
            EXPECT_EQ(resumed.Operations[2].Result, Snow::Outcome::Producing);
            EXPECT_LT(resumed.Operations[1].Water, water);
            // 256 m terrain / 160 addresses = 2.56 m² per fine cell.
            EXPECT_EQ(water - resumed.Operations[1].Water, resumed.Grid.IntegratedMass() * 2560);
            EXPECT_GT(Expense(*world, Ledger::Account::Snowmaking), 0);
            EXPECT_EQ(Expense(*world, Ledger::Account::Snowmaking), resumed.Operations[2].Cost);
            EXPECT_EQ(QualityAt(*world, Address(*world, 60, 30)), Snow::Quality::Packed);
        }
        EXPECT_EQ(StateDigest::Compute(*other), StateDigest::Compute(scene));
        ++Mountain(*other).Operations[1].Water;
        EXPECT_NE(StateDigest::Compute(*other), StateDigest::Compute(scene));
        Apply(scene, C::kClose, C::ObjectCommand{ 2 });
        const auto cost = Expense(scene, Ledger::Account::Snowmaking);
        AdvanceTo(scene, 14400);
        EXPECT_EQ(field.Operations[2].Result, Snow::Outcome::NoCoverage);
        EXPECT_EQ(Expense(scene, Ledger::Account::Snowmaking), cost);
    }

    namespace
    {
        constexpr u64 kCrewsBegin = 7 * 3600 + 1800;
        constexpr u64 kCrewsEnd = 8 * 3600 + 1800;

        // Two pistes of 700 m and the roller to pack them, at seven in the morning in powder; the second one goes
        // first. Each lies in one row of 26 m cells, and a night's work is enough for both.
        void LongMorning(Scene& scene, f32 depth = 4096.0f)
        {
            ASSERT_NO_FATAL_FAILURE(StartMountain(scene, 1963, 0.0f, 4096.0f, 0.0f, depth));
            ResearchNode(scene, "kestrel.tech.roller_packing");
            for (const u64 id : { 1ull, 2ull })
            {
                const f32 z = id == 1 ? 64.0f : 192.0f;
                Apply(scene, C::kPlace, Shaped(scene, C::Kind::Trail, "kestrel.work.trail", { { 400, z }, { 1100, z } }, 6.0f));
                Apply(scene, C::kOpen, C::ObjectCommand{ id });
            }
            Apply(scene, Snow::kSetGrooming, Snow::GroomingCommand{ 2, Snow::Priority::First });
            AdvanceTo(scene, kSecondsPerDay + 7 * 3600);
            auto& field = Mountain(scene);
            for (i32 i = 0; i < field.Grid.Size(); ++i)
            {
                field.Grid[i].Snow = { .Fresh = 60'000 };
                field.Wear[i] = {};
            }
            WeatherHour(scene, -8.0f, 0.0f, 7);
        }

        // How many cells under a piste are packed.
        i32 Packed(Scene& scene, f32 z)
        {
            i32 count = 0;
            i32 before = -1;
            for (f32 x = 400; x <= 1100; x += 5)
            {
                const auto cell = Address(scene, x, z);
                count += cell.x != before && QualityAt(scene, cell) == Snow::Quality::Packed ? 1 : 0;
                before = cell.x;
            }
            return count;
        }
    } // namespace

    TEST_F(KestrelSnowOperations, TheCrewsGoDownOnePisteAfterTheOtherInTheHourBeforeTheLifts)
    {
        ASSERT_NO_FATAL_FAILURE(LongMorning(*m_Scene));
        auto& scene = *m_Scene;
        const u64 day = Clock::Now(scene) / kSecondsPerDay * kSecondsPerDay;
        AdvanceTo(scene, day + kCrewsBegin);
        EXPECT_EQ(Packed(scene, 64) + Packed(scene, 192), 0);
        EXPECT_FALSE(Snow::CrewAt(scene, static_cast<f64>(day + kCrewsBegin - 1)));
        const auto& field = Mountain(scene);
        u32 seenOn[2] = {};
        i32 first = 0, second = 0;
        for (u64 now = day + kCrewsBegin + 60; now <= day + kCrewsEnd; now += 60)
        {
            AdvanceTo(scene, now);
            const i32 a = Packed(scene, 192), b = Packed(scene, 64);
            EXPECT_GE(a, first) << "what is packed stays so";
            EXPECT_GE(b, second);
            first = a;
            second = b;
            const auto crew = Snow::CrewAt(scene, static_cast<f64>(now));
            if (!crew)
                continue;
            EXPECT_EQ(crew->With, Snow::Gear::Roller);
            ASSERT_TRUE(crew->Piste == 1 || crew->Piste == 2);
            ++seenOn[crew->Piste - 1];
            if (crew->Piste == 1)
                EXPECT_EQ(a, field.Operations[1].Units) << "the first piste is done before they go to the next";
            else
                EXPECT_LE(b, 4) << "nobody works the next piste yet";
            // A cell is 26 m, a minute of the roller 90: packed as far as they are, and no further than they get by
            // the end of the next minute.
            const f32 cells = crew->Share * static_cast<f32>(field.Operations[static_cast<i32>(crew->Piste) - 1].Units);
            const auto packed = static_cast<f32>(crew->Piste == 2 ? a : b);
            EXPECT_GE(packed, std::floor(cells) - 1.0f) << now - day;
            EXPECT_LE(packed, cells + 6.0f) << now - day;
            // The picture has them on that piste.
            const auto drawn = GroomingVisuals::Place(scene, static_cast<f64>(now));
            ASSERT_EQ(drawn.Num(), 1);
            EXPECT_EQ(drawn[0].What, GroomingVisuals::Kind::Roller);
            EXPECT_NEAR(drawn[0].Position.z, crew->Piste == 2 ? 192.0f : 64.0f, 6.0f);
            EXPECT_NEAR(drawn[0].Position.x, 400.0f + 700.0f * crew->Share, 3.0f);
        }
        EXPECT_GE(seenOn[0], 7u);
        EXPECT_GE(seenOn[1], 7u);
        EXPECT_EQ(first, field.Operations[1].Units);
        EXPECT_EQ(second, field.Operations[0].Units);
        EXPECT_GT(first, 25);
        EXPECT_FALSE(Snow::CrewAt(scene, static_cast<f64>(day + kCrewsEnd))) << "the lifts run";
        EXPECT_TRUE(GroomingVisuals::Place(scene, static_cast<f64>(day + 12 * 3600)).IsEmpty());
        EXPECT_TRUE(Snow::CrewAt(scene, static_cast<f64>(day + 30 * kSecondsPerDay + kCrewsEnd - 60)));
        EXPECT_FALSE(Snow::CrewAt(scene, static_cast<f64>(day + 180 * kSecondsPerDay + kCrewsEnd - 60))) << "nobody works in summer";
    }

    TEST_F(KestrelSnowOperations, CrewsWhoseNightIsTooShortTurnBackWhereTheirWorkEnds)
    {
        // Cells of 26 by 1.6 m: a night of the roller is enough for a part of one piste only.
        auto& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(LongMorning(scene, 256.0f));
        const u64 day = Clock::Now(scene) / kSecondsPerDay * kSecondsPerDay;
        AdvanceTo(scene, day + kCrewsEnd - 60);
        const auto& first = Mountain(scene).Operations[1];
        ASSERT_EQ(first.Result, Snow::Outcome::NoShift);
        ASSERT_GT(first.Units, 0);
        const auto crew = Snow::CrewAt(scene, static_cast<f64>(day + kCrewsEnd - 1));
        ASSERT_TRUE(crew);
        EXPECT_EQ(crew->Piste, 2u);
        EXPECT_GT(crew->Share, 0.15f);
        EXPECT_LT(crew->Share, 0.5f) << "they do not drive on over snow they leave alone";
    }

    TEST_F(KestrelSnowOperations, ASaveInTheCrewsHourGoesOnWhereTheyAre)
    {
        ASSERT_NO_FATAL_FAILURE(LongMorning(*m_Scene));
        auto& scene = *m_Scene;
        const u64 day = Clock::Now(scene) / kSecondsPerDay * kSecondsPerDay;
        AdvanceTo(scene, day + kCrewsEnd - 600);
        const auto before = Snow::CrewAt(scene, static_cast<f64>(Clock::Now(scene)));
        ASSERT_TRUE(before);
        const auto save = SaveGameSerializer::CaptureSceneState(scene);
        ASSERT_FALSE(save.empty());
        auto other = Scene::Create();
        other->SetRenderingEnabled(false);
        other->PinGameContent();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*other, save));
        AdvanceTo(scene, day + kCrewsEnd - 540);
        AdvanceTo(*other, day + kCrewsEnd - 540);
        const auto here = Snow::CrewAt(scene, static_cast<f64>(Clock::Now(scene)));
        const auto there = Snow::CrewAt(*other, static_cast<f64>(Clock::Now(*other)));
        ASSERT_TRUE(here && there);
        EXPECT_EQ(there->Piste, here->Piste);
        EXPECT_FLOAT_EQ(there->Share, here->Share);
        AdvanceTo(scene, day + kCrewsEnd + 60);
        AdvanceTo(*other, day + kCrewsEnd + 60);
        EXPECT_EQ(StateDigest::Compute(*other), StateDigest::Compute(scene));
        EXPECT_EQ(Packed(*other, 60), Mountain(*other).Operations[0].Units);
    }

    TEST_F(KestrelSnowOperations, OnlyTheResearchedMachineCanPackAFiftyPercentSlope)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene, 1963, 0.50f));
        auto& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(Trail(scene, 1, 128));
        auto& field = Mountain(scene);
        for (i32 i = 0; i < field.Grid.Size(); ++i)
            field.Grid[i].Snow = { .Fresh = 20'000 };
        const auto shift = [&]()
        {
            Snow::Groom(scene, field, CalendarConfig{}, 16 * 3600 + 1800);
        };
        shift();
        ASSERT_EQ(field.Operations.Num(), 1);
        EXPECT_EQ(field.Operations[0].Result, Snow::Outcome::Steep);
        // Slush further down does not hide that most of it is too steep.
        for (const i32 z : { Address(scene, 128, 55).y, Address(scene, 128, 58).y })
            field.Grid[field.Grid.Index(Address(scene, 128, 30).x, z)].Snow = { .Old = 120'000, .Liquid = 6'000, .OldDensity = 320 };
        shift();
        EXPECT_EQ(field.Operations[0].Result, Snow::Outcome::Steep);
        for (i32 i = 0; i < field.Grid.Size(); ++i)
            field.Grid[i].Snow = { .Fresh = 20'000 };
        ResearchNode(scene, "kestrel.tech.roller_packing");
        shift();
        EXPECT_EQ(field.Operations[0].Result, Snow::Outcome::Steep);
        EXPECT_EQ(Expense(scene, Ledger::Account::Grooming), 0);
        ResearchNode(scene, "kestrel.tech.machine_grooming");
        shift();
        ASSERT_EQ(field.Operations.Num(), 1);
        EXPECT_EQ(field.Operations[0].Result, Snow::Outcome::Packed);
        EXPECT_GT(field.Operations[0].Units, 0);
        EXPECT_EQ(Expense(scene, Ledger::Account::Grooming), field.Operations[0].Units * 35);
        EXPECT_EQ(QualityAt(scene, Address(scene, 128, 30)), Snow::Quality::Packed);
    }

    TEST_F(KestrelSnowOperations, OnlyAnOpenDepotAddsASecondRollerCrew)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene, 1963));
        auto& scene = *m_Scene;
        ResearchNode(scene, "kestrel.tech.roller_packing");
        Apply(scene, C::kPlace, Shaped(scene, C::Kind::Trail, "kestrel.work.trail", { { 60, 30 }, { 60, 180 } }, 3.0f));
        Apply(scene, C::kOpen, C::ObjectCommand{ 1 });
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kPlace, Request(80, "kestrel.building.groomer_depot")));
        Apply(scene, C::kClose, C::ObjectCommand{ 2 });
        auto& field = Mountain(scene);
        const auto shift = [&](i32 crews)
        {
            for (i32 i = 0; i < field.Grid.Size(); ++i)
                field.Grid[i].Snow = { .Fresh = 20'000 };
            Snow::Groom(scene, field, CalendarConfig{}, 16 * 3600 + 1800);
            ASSERT_EQ(field.Operations.Num(), 2);
            EXPECT_EQ(field.Operations[0].Units, crews * 8 * 8);
            EXPECT_EQ(field.Operations[1].Units, (crews - 1) * 8);
        };
        shift(1);
        Apply(scene, C::kOpen, C::ObjectCommand{ 2 });
        shift(2);
        Apply(scene, C::kClose, C::ObjectCommand{ 2 });
        shift(1);
    }

    TEST_F(KestrelSnowOperations, OutOfRangeReservoirCannotSupplyAnOpenGun)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene, 1963, 0, 1024));
        auto& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(BuildGun(scene, 700));
        WeatherHour(scene, 15, 20, 0);
        AdvanceTo(scene, 3600);
        WeatherHour(scene, -20, 0, 1);
        AdvanceTo(scene, 7200);
        const auto& field = Mountain(scene);
        ASSERT_EQ(field.Operations.Num(), 3);
        EXPECT_GT(field.Operations[1].Water, 0u);
        EXPECT_EQ(field.Operations[2].Result, Snow::Outcome::NoCoverage);
        EXPECT_EQ(field.Grid.IntegratedMass(), 0);
        EXPECT_EQ(Expense(scene, Ledger::Account::Snowmaking), 0);
    }

    TEST_F(KestrelSnowOperations, FailedPaymentLeavesInventoryAndSurfaceUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene, 1963));
        auto& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(BuildGun(scene));
        WeatherHour(scene, 15, 20, 0);
        AdvanceTo(scene, 3600);
        auto& field = Mountain(scene);
        ASSERT_EQ(field.Operations.Num(), 3);
        const auto full = field.Operations[1].Water;
        ASSERT_GT(full, 0u);
        ASSERT_EQ(Ledger::RecordExpense(*Ledger::Find(scene), C::kBook, { 1963, 1 }, Ledger::ExpenseCategory::OtherExpense, Cash(scene)),
                  Ledger::PostingError::None);
        WeatherHour(scene, -20, 0, 1);
        AdvanceTo(scene, 7200);
        EXPECT_EQ(field.Operations[2].Result, Snow::Outcome::NoFunds);
        EXPECT_EQ(field.Operations[1].Water, full);
        EXPECT_EQ(field.Grid.IntegratedMass(), 0);
        EXPECT_EQ(Expense(scene, Ledger::Account::Snowmaking), 0);
        for (i32 i = 0; i < field.Grid.Size(); ++i)
            field.Grid[i].Snow = { .Fresh = 20'000 };
        Snow::Groom(scene, field, CalendarConfig{}, 16 * 3600 + 1800);
        EXPECT_EQ(field.Operations[0].Result, Snow::Outcome::NoFunds);
        EXPECT_EQ(QualityAt(scene, Address(scene, 60, 30)), Snow::Quality::Powder);
        EXPECT_EQ(Expense(scene, Ledger::Account::Grooming), 0);
    }

    TEST_F(KestrelSnowOperations, ColdGunReadingSurvivesReload)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene, 1963));
        auto& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(BuildGun(scene));
        WeatherHour(scene, -120, 0, 0);
        AdvanceTo(scene, 3600);
        const auto& ops = Mountain(scene).Operations;
        ASSERT_EQ(ops.Num(), 3);
        ASSERT_LT(ops[2].WetTenths, -1100);
        const auto save = SaveGameSerializer::CaptureSceneState(scene);
        ASSERT_FALSE(save.empty());
        auto other = Scene::Create();
        other->SetRenderingEnabled(false);
        other->PinGameContent();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*other, save));
        ASSERT_EQ(Mountain(*other).Operations.Num(), 3);
        EXPECT_EQ(Mountain(*other).Operations[2].WetTenths, ops[2].WetTenths);
    }

    TEST_F(KestrelSnowOperations, CorruptStockCannotReplaceTheLiveBlock)
    {
        const auto* info = GameModuleHost::FindActiveComponent("KestrelSnowpackComponent");
        ASSERT_TRUE(info);
        KestrelSnowpackComponent source;
        source.Mountain.Operations.Add(Snow::Operation{ .Id = 1, .Kind = Snow::Service::Reservoir, .Water = Snow::kTankMg });
        std::vector<u8> bytes;
        FMemoryWriter writer(bytes);
        info->SerializeSaveGame(writer, &source);
        ASSERT_FALSE(writer.IsError());
        // Header, 9 words per column, count, id, asset, service, order and result.
        const sizet offset = (2 + 9 * Snow::kSectors + 1 + 4 + 3) * sizeof(u32);
        ASSERT_GT(bytes.size(), offset + sizeof(u64));
        bytes[offset + sizeof(u64) - 1] = 0xff;
        FMemoryReader invalid(bytes);
        info->SerializeSaveGame(invalid, &source);
        EXPECT_TRUE(invalid.IsError());
        ASSERT_EQ(source.Mountain.Operations.Num(), 1);
        EXPECT_EQ(source.Mountain.Operations[0].Water, Snow::kTankMg);
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    using KestrelSnowScript = KestrelScriptTest;

    TEST_F(KestrelSnowScript, HudReadsThePisteAndQueuesItsPolicyThroughTheJournal)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(Trail(*m_Scene, 1, 60));
        ScriptClass checks("Kestrel.UI", "HudSeamChecks");
        auto* method = checks.GetMethod("ChangeGrooming", 0);
        ASSERT_NE(method, nullptr);
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, method, nullptr, &threw);
        ASSERT_FALSE(threw);
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 1u);
        RunFrames(1, 0.0f);
        const auto& orders = Mountain(*m_Scene).Operations;
        ASSERT_EQ(orders.Num(), 1);
        EXPECT_EQ(orders[0].Order, Snow::Priority::First);
    }

    // The advance to the first open run is decided by this, in the frame after the clock has stopped.
    TEST_F(KestrelSnowScript, HudKnowsOfARunsSnowAfterOneFrame)
    {
        ASSERT_NO_FATAL_FAILURE(StartMountain(*m_Scene));
        const auto reads = [&](u32 opened, u32 snow)
        {
            ScriptClass checks("Kestrel.UI", "HudSeamChecks");
            auto* method = checks.GetMethod("CheckRuns", 3);
            ASSERT_NE(method, nullptr);
            // No patrol and no network here: a run with snow is open.
            u32 best = snow != 0 ? 3u : 0u;
            void* parameters[] = { &opened, &snow, &best };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, method, parameters, &threw);
            EXPECT_FALSE(threw) << "opened " << opened << ", snow " << snow;
        };
        RunFrames(1, 0.0f);
        reads(0, 0);
        ASSERT_NO_FATAL_FAILURE(CoverWithSnow(*m_Scene, 50));
        ASSERT_NO_FATAL_FAILURE(Trail(*m_Scene, 1, 60));
        RunFrames(1, 0.0f);
        reads(1, 0);
        ASSERT_NO_FATAL_FAILURE(CoverWithSnow(*m_Scene, 500));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*m_Scene, Clock::Now(*m_Scene) + 3600));
        reads(1, 1);
        // Closed for the weather it has its snow, but nobody can ski: the way to the first run goes on.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ 1, static_cast<u32>(C::Closure::Weather) }));
        RunFrames(1, 0.0f);
        reads(1, 0);
    }
#endif
} // namespace Kestrel::Tests
