// OLO_TEST_LAYER: Functional
//
// A toboggan run in the world (#2185): built, changed, taken back and paid like every other
// construction; ridden by guests alone and in pairs, up on foot or by a chairlift; worn by
// the sleds, mended in the evening, and lower when there is little snow. Riding costs
// nothing beside the lift pass.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelFunRunTestSupport.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/FunAreas/KestrelFunRuns.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Terrain/Foliage/Forest.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;
    namespace F = FunRuns;
    namespace G = Guests;
    namespace N = PisteNetwork;
    using KestrelFunRuns = KestrelSceneTest;

    namespace
    {
        constexpr u64 kHour = 3'600;
        constexpr u64 kAccess = 77;

        // A hillside of 1 km that falls 17 % along +X, on a winter day in 1958, with an access node
        // where the runs below end. `snowy` adds the weather and its snow.
        void StartHill(Scene& scene, bool snowy = false)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Hill");
            auto& surface = terrain.AddComponent<TerrainComponent>();
            surface.m_WorldSizeX = surface.m_WorldSizeZ = 1'024.0f;
            surface.m_HeightScale = 0.17f * 1'024.0f;
            // Posts 8 m apart, as in the start valley: a building's terrace moves those around it only.
            const auto path = FreshTempDir("FunRuns") / "hill.pgm";
            std::ofstream file(path, std::ios::binary);
            file << "P5\n129 129\n65535\n";
            for (i32 z = 0; z < 129; ++z)
            {
                for (i32 x = 0; x < 129; ++x)
                {
                    const i32 height = 65'535 * (128 - x) / 128;
                    file.put(static_cast<char>(height >> 8));
                    file.put(static_cast<char>(height & 0xFF));
                }
            }
            file.close();
            surface.m_HeightmapPath = path.string();
            if (snowy)
            {
                terrain.AddComponent<KestrelGeoReferenceComponent>(KestrelGeoReferenceComponent{ 47.36f, 12.68f, 800.0f, 180.0f, true, {} });
                terrain.AddComponent<KestrelWeatherComponent>();
            }
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 1'000'000;
            auto& clock = Clock::Ensure(scene);
            clock.StartYear = 1958;
            clock.StartMonth = 1;
            clock.StartDay = 6;
            scene.PrepareNewGameWorld({});
            auto& started = Clock::Ensure(scene);
            started.Pacing.Speed = 0;
            started.StepBudgetMicroseconds = 0;
            started.DriveTimeOfDay = false;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            Apply(scene, N::kEditNode, N::Node{ kAccess, { 50'000, 50'000 }, N::NodeKind::Access });
        }

        // Six stretches that wind down the hill beside z = 500 m + `aside`, with walls and one stretch of waves.
        F::BuildCommand Winding(const Scene& scene, i32 aside = 0, u32 wall = 100)
        {
            F::BuildCommand run;
            run.Definition = ContentRef::FromId("kestrel.run.toboggan");
            run.Count = 7;
            for (u32 i = 0; i < run.Count; ++i)
            {
                run.Points[i] = { 10'000 + static_cast<i32>(i) * 6'600, 50'000 + aside * 100 + (i % 2 == 1 ? 8'800 : 0) };
                run.WallsCm[i] = i == 0 || i + 1 == run.Count ? 0 : wall;
            }
            run.WavesCm[2] = 30;
            std::ranges::copy(std::string_view("Larch run"), run.Name.begin());
            run.QuotedCost = C::GetRunPreview(scene, run).Cost;
            return run;
        }

        const C::Record& Last(const Scene& scene)
        {
            return C::Find(scene)->Records.Last();
        }

        // Builds the run, sends a test rider and opens it.
        u64 OpenRun(Scene& scene, const F::BuildCommand& run)
        {
            Apply(scene, F::kBuild, run);
            const u64 id = Last(scene).Id;
            Apply(scene, C::kTest, C::ObjectCommand{ id });
            AdvanceTo(scene, (Clock::Now(scene) + C::Find(scene)->TestDurationSeconds + 59) / 60 * 60);
            Apply(scene, C::kOpen, C::ObjectCommand{ id });
            return id;
        }

        void Refuses(Scene& scene, const F::BuildCommand& run, std::string_view expected)
        {
            const auto before = StateDigest::Compute(scene);
            const auto preview = C::GetRunPreview(scene, run);
            EXPECT_FALSE(preview.Verdict.Accepted);
            const auto receipt = Submit(scene, F::kBuild, run);
            EXPECT_FALSE(receipt.Accepted);
            EXPECT_NE(receipt.Reason.find(expected), std::string::npos) << receipt.Reason;
            EXPECT_EQ(StateDigest::Compute(scene), before);
        }

        // `count` people who paid for a day pass and decide between half past nine and ten.
        void Visitors(Scene& scene, u64 run, u32 count, i64 pass = 200)
        {
            G::DemandArrivalBatch batch;
            batch.AccessNode = batch.Run = run;
            batch.Count = count;
            batch.DayPassPrice = pass;
            batch.ReferenceDayPrice = pass;
            batch.WindowFrom = 9 * kHour + 1'800;
            batch.WindowTo = 10 * kHour;
            batch.AccountingMonthIndex = Ledger::LedgerMonth{ 1958, 1 }.ToIndex();
            G::AdmitDemandVisitors(scene, Simulation::Rng(scene, RngDomain::Guests), batch);
        }

        void Forward(Scene& scene, u64 when)
        {
            Apply(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 });
            for (i32 i = 0; i < 100'000 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene), when);
        }

        i64 Revenue(const Scene& scene, Ledger::Account account)
        {
            return Ledger::Balance(*Ledger::FindBook(*Ledger::Find(scene), C::kBook), account);
        }

        Snow::Field& Mountain(Scene& scene)
        {
            return Simulation::WorldEntity(scene).GetComponent<KestrelSnowpackComponent>().Mountain;
        }

        // The same packed snow everywhere, `mm` of water.
        void Cover(Scene& scene, i32 mm)
        {
            auto& field = Mountain(scene);
            for (i32 i = 0; i < field.Grid.Size(); ++i)
            {
                field.Grid[i].Snow = { .Old = mm * 1'000 };
                field.Wear[i] = 0;
            }
        }
    } // namespace

    // ── Building ────────────────────────────────────────────────────────────

    TEST_F(KestrelFunRuns, ARunIsBuiltTestedOpenedAndTakenBackLikeEveryOtherConstruction)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene));
        const auto cash = Cash(*m_Scene);
        const auto quote = C::GetRunPreview(*m_Scene, Winding(*m_Scene));
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        EXPECT_GT(quote.Cost, 0);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, F::kBuild, Winding(*m_Scene)));
        const C::Record built = Last(*m_Scene);
        EXPECT_EQ(built.Kind, C::Kind::Run);
        EXPECT_EQ(built.Run.Name.ToView(), "Larch run");
        EXPECT_EQ(built.Run.Line, quote.Laid.Line) << "the run is the one the player saw";
        EXPECT_EQ(built.Run.Pieces.Num(), 6);
        EXPECT_GT(built.Run.Line[0].Height, built.Run.Line.Last().Height + 5'000);
        EXPECT_EQ(Cash(*m_Scene), cash - quote.Cost);
        ExpectRefusal(*m_Scene, C::kOpen, built.Id, "");

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ built.Id }));
        EXPECT_EQ(Cash(*m_Scene), cash);
        EXPECT_EQ(F::Find(*m_Scene, built.Id), nullptr);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{ built.Id }));
        ASSERT_NE(F::Find(*m_Scene, built.Id), nullptr);
        EXPECT_EQ(F::Find(*m_Scene, built.Id)->Run.Line, built.Run.Line);

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kTest, C::ObjectCommand{ built.Id }));
        AdvanceTo(*m_Scene, (Clock::Now(*m_Scene) + C::Find(*m_Scene)->TestDurationSeconds + 59) / 60 * 60);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ built.Id }));
        EXPECT_TRUE(F::IsRideable(*F::Find(*m_Scene, built.Id), F::SnowOn(*m_Scene, {})));
    }

    TEST_F(KestrelFunRuns, AChangedRunCostsOnlyTheDifferenceAndHasToBeClosed)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene));
        auto run = Winding(*m_Scene, 0, 50);
        const u64 id = OpenRun(*m_Scene, run);
        const i64 paid = run.QuotedCost;
        run = Winding(*m_Scene, 0, 150);
        run.Edit = id;
        Refuses(*m_Scene, run, "Close this run");
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kClose, C::ObjectCommand{ id }));
        const auto quote = C::GetRunPreview(*m_Scene, run);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        EXPECT_GT(quote.Cost, paid) << "higher walls cost more";
        EXPECT_EQ(quote.Credit, paid);
        run.QuotedCost = quote.Cost;
        const auto cash = Cash(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, F::kBuild, run));
        EXPECT_EQ(Cash(*m_Scene), cash - (quote.Cost - paid));
        ASSERT_NE(F::Find(*m_Scene, id), nullptr);
        EXPECT_EQ(F::Find(*m_Scene, id)->Run.WallsCm[1], 150u);
        EXPECT_EQ(C::Find(*m_Scene)->Records.Num(), 1);
    }

    // The owner's answer: a run that is too fast may be opened, with a clear warning.
    TEST_F(KestrelFunRuns, ADangerousRunIsAllowedAndAnUphillOneIsNot)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene));
        auto run = Winding(*m_Scene);
        run.WavesCm = {};
        // Straight down the fall line into a corner without a wall.
        run.Count = 4;
        run.Points = { F::Point{ 10'000, 50'000 }, { 40'000, 50'000 }, { 40'500, 58'000 }, { 50'000, 60'000 } };
        run.WallsCm = {};
        const auto quote = C::GetRunPreview(*m_Scene, run);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        const auto rated = F::Assess(F::CourseOf(quote.Laid, F::SnowOn(*m_Scene, {}), nullptr), {}, 100);
        EXPECT_NE(rated.Worst, F::Warning::None);
        run.QuotedCost = quote.Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, F::kBuild, run));

        auto uphill = Winding(*m_Scene, 150);
        std::reverse(uphill.Points.begin(), uphill.Points.begin() + uphill.Count);
        Refuses(*m_Scene, uphill, "uphill");
        auto high = Winding(*m_Scene, 150);
        high.WallsCm[1] = 151;
        Refuses(*m_Scene, high, "at most 150 cm");
        auto nameless = Winding(*m_Scene, 150);
        nameless.Name = {};
        Refuses(*m_Scene, nameless, "name");
        auto dear = Winding(*m_Scene, 150);
        ++dear.QuotedCost;
        EXPECT_FALSE(Submit(*m_Scene, F::kBuild, dear).Accepted);
    }

    TEST_F(KestrelFunRuns, ARunKeepsItsGroundToItself)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, F::kBuild, Winding(*m_Scene)));
        Refuses(*m_Scene, Winding(*m_Scene, 5), "ten metres to either side");
        auto hut = C::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, 166.0f, 588.0f);
        const auto refused = C::QuotePlacement(*m_Scene, hut);
        EXPECT_FALSE(refused.Verdict.Accepted) << "no building on the bed";
        EXPECT_NE(refused.Verdict.Reason.find("toboggan run"), std::string::npos) << refused.Verdict.Reason;
        // Beside it another one fits.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, F::kBuild, Winding(*m_Scene, 150)));
    }

    // A building's terrace (#2157) reaches farther than its walls: it may not move the snow a run was laid on.
    TEST_F(KestrelFunRuns, NothingBuiltLaterMovesTheGroundUnderARun)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, F::kBuild, Winding(*m_Scene)));
        const C::Record run = Last(*m_Scene);
        bool overlapped = false, moved = false, accepted = false;
        // Away from the finish at (496, 500), across the slope.
        for (f32 z = 500.0f; z > 460.0f && !accepted; z -= 0.5f)
        {
            const auto quote = C::QuotePlacement(*m_Scene, C::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, 494.0f, z));
            accepted = quote.Verdict.Accepted;
            overlapped = overlapped || quote.Verdict.Reason.find("already runs here") != std::string::npos;
            moved = moved || quote.Verdict.Reason.find("move the ground under the toboggan run Larch run") != std::string::npos;
        }
        EXPECT_TRUE(overlapped);
        EXPECT_TRUE(moved) << "a terrace that reaches under the run";
        EXPECT_TRUE(accepted) << "a little farther away it fits";
    }

    // ── The start valley ────────────────────────────────────────────────────

    // The order a player acts in: the first picture before anything is built, then a run, then its
    // guests, who come by coach and from the village of their own accord and all go home again.
    TEST_F(KestrelFunRuns, GuestsOfTheStartValleyComeToSledAndGoHome)
    {
        ResetWaterSystems();
        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetRenderingEnabled(false);
        scene->PinGameContent();
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = Kestrel::World::MidwinterStart() });
        Clock::Ensure(*scene).Pacing.Speed = 0;
        Clock::Ensure(*scene).StepBudgetMicroseconds = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        GuestCrowd::ProxyWorld world;
        GuestCrowd::Refresh(*scene, world);
        ASSERT_TRUE(world.FunRuns.Tracks.empty());

        const auto command = ValleyRun(*scene);
        const auto quote = C::GetRunPreview(*scene, command);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        const u64 id = OpenRun(*scene, command);
        ASSERT_FALSE(HasFatalFailure());
        const auto& run = *F::Find(*scene, id);
        ASSERT_TRUE(F::WalkFromArrival(*scene, F::FootOf(run))) << "people can walk there from the coach";
        GuestCrowd::Refresh(*scene, world);
        ASSERT_TRUE(world.FunRuns.Tracks.contains(id));
        EXPECT_EQ(world.FunRuns.Tracks.at(id).Slices.Num(), run.Run.Line.Num());
        // No tree on the bed, the path or the hut, on the terrain the forest is planted from (#1855).
        const glm::vec3 hut = world.FunRuns.Tracks.at(id).Hut;
        u32 trees = 0, checked = 0;
        for (const auto handle : scene->GetAllEntitiesWith<TerrainComponent>())
        {
            Entity terrain{ handle, scene.Raw() };
            const auto& data = terrain.GetComponent<TerrainComponent>().m_TerrainData;
            ASSERT_TRUE(data);
            const glm::vec3 corner = scene->RebasedToAbsolute(terrain.GetComponent<TransformComponent>().Translation);
            const auto stands = [&](glm::vec2 at)
            {
                ++checked;
                trees += IsForestCleared(data->GetForestClearings(), at - glm::vec2(corner.x, corner.z)) ? 0 : 1;
            };
            for (const auto& slice : world.FunRuns.Tracks.at(id).Slices)
            {
                stands({ slice.Position.x, slice.Position.z });
                stands({ slice.Path.x, slice.Path.z });
            }
            stands({ hut.x, hut.z });
            const glm::vec3 start = world.FunRuns.Tracks.at(id).Slices[0].Position; // far from the village
            const glm::vec2 beside = glm::vec2(start.x, start.z) + glm::vec2(-40.0f, 0.0f);
            EXPECT_FALSE(IsForestCleared(data->GetForestClearings(), beside - glm::vec2(corner.x, corner.z))) << "and nowhere else";
        }
        EXPECT_GT(checked, 600u);
        EXPECT_EQ(trees, 0u);

        const u64 today = Clock::Now(*scene) / kSecondsPerDay * kSecondsPerDay + kSecondsPerDay;
        ASSERT_NO_FATAL_FAILURE(Forward(*scene, today + 7 * kHour));
        u32 seen = 0, onSleds = 0, byCoach = 0, onFoot = 0;
        for (u64 when = today + 8 * kHour; when <= today + 18 * kHour; when += 600)
        {
            ASSERT_NO_FATAL_FAILURE(Forward(*scene, when));
            GuestCrowd::Refresh(*scene, world);
            const auto now = static_cast<f64>(when);
            for (const G::Guest& guest : G::Find(*scene)->Present)
            {
                if (guest.Act == G::Activity::Departed)
                    continue;
                EXPECT_EQ(guest.Trip.Run, id) << "there is no lift, so nobody comes to ski";
                byCoach += guest.Act == G::Activity::Travelling && guest.FromVillage == 0;
                onFoot += guest.Act == G::Activity::Walking && guest.FromVillage != 0;
                if (!G::IsAtRun(guest.Act) || guest.Since >= when)
                    continue;
                GuestCrowd::Proxy proxy;
                ASSERT_TRUE(GuestCrowd::MapGuest(guest, world, now, 0.0f, proxy)) << static_cast<u32>(guest.About);
                ++seen;
                onSleds += guest.Act == G::Activity::Sledding ? 1 : 0;
                const auto ground = C::GroundHeight(*scene, { proxy.Position.x, proxy.Position.z });
                ASSERT_TRUE(ground);
                EXPECT_NEAR(proxy.Position.y, *ground, 2.5f) << "errand " << static_cast<u32>(guest.About);
                f32 away = 1.0e9f;
                for (const F::Step& step : run.Run.Line)
                    away = std::min(away, glm::distance(glm::vec2(proxy.Position.x, proxy.Position.z), glm::vec2(static_cast<f32>(step.X), static_cast<f32>(step.Z)) * 0.01f));
                EXPECT_LT(away, 25.0f) << "errand " << static_cast<u32>(guest.About);
            }
        }
        const auto& guests = *G::Find(*scene);
        const auto* day = F::StateOf(guests, id);
        ASSERT_NE(day, nullptr);
        std::cout << "[FunRuns] valley: arrived=" << guests.ArrivedToday << " riders=" << day->Riders << " rides=" << day->Rides << " again=" << day->Again
                  << " falls=" << day->Falls << " top=" << day->TopSpeed << " seen=" << seen << " on_sleds=" << onSleds << '\n';
        EXPECT_GT(guests.ArrivedToday, 20u);
        EXPECT_GT(byCoach, 0u);
        EXPECT_GT(onFoot, 0u);
        EXPECT_GT(onSleds, 0u);
        EXPECT_GT(day->Riders, guests.ArrivedToday * 8 / 10);
        EXPECT_GT(day->Again, day->Riders / 2);
        EXPECT_LT(day->Falls, day->Rides / 3);
        EXPECT_EQ(G::CensusOf(guests).Present, 0u);
        EXPECT_EQ(guests.LeftToday[static_cast<u32>(G::Departure::NoTerrain)], 0u);
        EXPECT_EQ(guests.LeftToday[static_cast<u32>(G::Departure::Recovered)], 0u);
    }

    // ── A day of sledding ───────────────────────────────────────────────────

    // Everybody goes round: hire, up, down, and home before the end of the day. Two on one
    // sled do the same thing in the same second.
    TEST_F(KestrelFunRuns, PeopleWalkUpAndRideDownAllDayAloneAndInPairs)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene));
        const u64 run = OpenRun(*m_Scene, Winding(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, 9 * kHour));
        const i64 passes = Revenue(*m_Scene, Ledger::Account::PassSales);
        Visitors(*m_Scene, run, 100);
        const u32 came = static_cast<u32>(G::Find(*m_Scene)->ArrivedToday);
        ASSERT_GT(came, 60u);
        EXPECT_EQ(Revenue(*m_Scene, Ledger::Account::PassSales) - passes, static_cast<i64>(came) * 200) << "everybody buys the lift pass";

        u32 pairs = 0, together = 0, sledding = 0;
        for (u64 when = 9 * kHour + 60; when <= 17 * kHour; when += 60)
        {
            ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, when));
            const auto& guests = *G::Find(*m_Scene);
            EXPECT_EQ(G::CensusOf(guests).AtRuns, G::CountGuests(guests).AtRuns);
            for (const G::Guest& guest : guests.Present)
            {
                if (guest.Act == G::Activity::Departed)
                    continue;
                EXPECT_EQ(guest.Trip.Run, run);
                EXPECT_EQ(guest.Runs, 0u) << "nobody on a sled skis";
                sledding += guest.Act == G::Activity::Sledding ? 1 : 0;
                if (!guest.Trip.Leads || guest.Act != G::Activity::Sledding)
                    continue;
                const auto* other = G::FindGuest(guests, guest.Trip.With);
                if (!other || other->Trip.With != guest.Id)
                    continue;
                ++pairs;
                together += other->Act == G::Activity::Sledding && other->Since == guest.Since && other->WakeAt == guest.WakeAt ? 1 : 0;
            }
        }
        EXPECT_GT(sledding, 20u);
        EXPECT_GT(pairs, 0u);
        EXPECT_EQ(together, pairs) << "one sled";
        const auto& guests = *G::Find(*m_Scene);
        const auto* day = F::StateOf(guests, run);
        ASSERT_NE(day, nullptr);
        EXPECT_GT(day->Riders, came * 9 / 10);
        EXPECT_LE(day->Riders, came);
        EXPECT_GT(day->Again, day->Riders / 2) << "a good run is ridden again";
        EXPECT_GT(day->Rides, day->Riders * 2);
        EXPECT_LT(day->Falls, day->Rides / 4);
        EXPECT_GT(day->TopSpeed, 400u);
        EXPECT_EQ(G::CensusOf(guests).Present, 0u) << "home after closing";
        EXPECT_EQ(guests.LeftToday[static_cast<u32>(G::Departure::Recovered)], 0u);

        // Riding is free; a sled costs one for the day, and at most every second person needs one.
        EXPECT_EQ(Revenue(*m_Scene, Ledger::Account::PassSales) - passes, static_cast<i64>(came) * 200);
        EXPECT_GT(guests.HireRevenueToday, 0);
        EXPECT_EQ(guests.HireRevenueToday % 100, 0);
        EXPECT_LT(guests.HireRevenueToday, static_cast<i64>(came) * 100);
        // The view says the same to the player.
        const auto& views = m_Scene->GetGameState().Views;
        ASSERT_EQ(views.GetColumn<u64>(F::kView, "Id").size(), 1u);
        EXPECT_EQ(views.GetColumn<u64>(F::kView, "Id")[0], run);
        EXPECT_EQ(views.GetColumn<u32>(F::kView, "AgainToday")[0], day->Again);
        EXPECT_EQ(views.GetColumn<u32>(F::kView, "OnIt")[0], 0u);
    }

    // The number the panel leads with tells a good run from one on which everybody tips over.
    TEST_F(KestrelFunRuns, FewerPeopleRideAPoorRunAgain)
    {
        std::array<f64, 2> again{};
        for (const bool good : { true, false })
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            ASSERT_NO_FATAL_FAILURE(StartHill(*scene));
            auto command = Winding(*scene);
            if (!good)
            {
                // Straight down into bare corners.
                command.WavesCm = {};
                command.WallsCm = {};
                command.Count = 5;
                command.Points = { F::Point{ 10'000, 50'000 }, { 30'000, 50'000 }, { 30'500, 56'000 }, { 45'000, 56'000 }, { 50'000, 50'000 } };
                command.QuotedCost = C::GetRunPreview(*scene, command).Cost;
            }
            const u64 run = OpenRun(*scene, command);
            ASSERT_FALSE(HasFatalFailure());
            ASSERT_NO_FATAL_FAILURE(Forward(*scene, 9 * kHour));
            Visitors(*scene, run, 100);
            ASSERT_NO_FATAL_FAILURE(Forward(*scene, 17 * kHour));
            const auto& guests = *G::Find(*scene);
            const auto* day = F::StateOf(guests, run);
            ASSERT_NE(day, nullptr);
            ASSERT_GT(day->Riders, 50u);
            again[good ? 0 : 1] = static_cast<f64>(day->Again) / day->Riders;
            std::cout << "[FunRuns] " << (good ? "good" : "poor") << ": riders=" << day->Riders << " rides=" << day->Rides << " again=" << day->Again
                      << " falls=" << day->Falls << " fun=" << day->FunSum / day->Rides << " unhappy=" << guests.LeftToday[static_cast<u32>(G::Departure::Unhappy)] << '\n';
        }
        EXPECT_GT(again[0], 0.7);
        EXPECT_LT(again[1], again[0] - 0.2);
    }

    // A chairlift beside the run saves the climb; a tow that pulls a standing skier does not.
    TEST_F(KestrelFunRuns, AChairliftTakesSledsUpAndATowDoesNot)
    {
        for (const std::string_view type : { "kestrel.lift.single_chair", "kestrel.lift.t_bar" })
        {
            SCOPED_TRACE(type);
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            ASSERT_NO_FATAL_FAILURE(StartHill(*scene));
            const auto content = Content::ForScene(*scene);
            for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift" })
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, Research::kResearchCommand,
                                              Research::ResearchCommand{ ContentRef::FromId(tech), content->Find(tech)->GetInteger("ResearchCost").value() }));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 }));
            const std::array<glm::vec2, 2> line{ glm::vec2{ 490.0f, 460.0f }, glm::vec2{ 110.0f, 460.0f } };
            auto lift = C::ShapeAt(C::Kind::Lift, ContentRef::FromId(type), 0, line, kLiftCorridor);
            const auto quote = C::QuotePlacement(*scene, lift);
            ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            lift.QuotedCost = quote.Cost;
            lift.Uses = quote.Required;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, lift));
            const u64 record = Last(*scene).Id;
            const auto built = LiftTool::FindBuilt(*scene, record);
            ASSERT_TRUE(built);
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kTest, C::ObjectCommand{ record }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, (Clock::Now(*scene) + C::Find(*scene)->TestDurationSeconds + 59) / 60 * 60));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ record }));
            const u64 run = OpenRun(*scene, Winding(*scene));
            TArray<F::LiftWay> ways;
            F::LiftWaysOf(*scene, *F::Find(*scene, run), ways);
            const bool chair = type == "kestrel.lift.single_chair";
            ASSERT_EQ(ways.Num(), chair ? 1 : 0);
            if (chair)
                EXPECT_EQ(ways[0].Lift, built->Segment);

            ASSERT_NO_FATAL_FAILURE(Forward(*scene, 9 * kHour));
            Visitors(*scene, run, 40);
            ASSERT_NO_FATAL_FAILURE(Forward(*scene, 17 * kHour));
            const auto* operated = Lifts::FindLift(*Lifts::Find(*scene), built->Segment);
            ASSERT_NE(operated, nullptr);
            if (chair)
                EXPECT_GT(operated->DeliveredToday, 40u);
            else
                EXPECT_EQ(operated->BoardedToday, 0u);
            const auto* day = F::StateOf(*G::Find(*scene), run);
            ASSERT_NE(day, nullptr);
            EXPECT_GT(day->Rides, 40u) << "without a lift that takes sleds they walk";
            EXPECT_EQ(G::CensusOf(*G::Find(*scene)).Present, 0u);
        }
    }

    // Lift staffing and operating hours update the run's Lift column even with no guest activity.
    TEST_F(KestrelFunRuns, TheViewTracksLiftOperatingStateWithoutGuestActivity)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene));
        const auto content = Content::ForScene(*m_Scene);
        for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift" })
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Research::kResearchCommand,
                                          Research::ResearchCommand{ ContentRef::FromId(tech), content->Find(tech)->GetInteger("ResearchCost").value() }));
        const std::array<glm::vec2, 2> line{ glm::vec2{ 490.0f, 460.0f }, glm::vec2{ 110.0f, 460.0f } };
        auto lift = C::ShapeAt(C::Kind::Lift, ContentRef::FromId("kestrel.lift.single_chair"), 0, line, kLiftCorridor);
        const auto quote = C::QuotePlacement(*m_Scene, lift);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        lift.QuotedCost = quote.Cost;
        lift.Uses = quote.Required;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, LiftTool::kBuildCommand, lift));
        const u64 record = Last(*m_Scene).Id;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kTest, C::ObjectCommand{ record }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*m_Scene, (Clock::Now(*m_Scene) + C::Find(*m_Scene)->TestDurationSeconds + 59) / 60 * 60));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ record }));
        (void)OpenRun(*m_Scene, Winding(*m_Scene));

        const auto liftColumn = [&]() -> u32
        {
            const auto col = m_Scene->GetGameState().Views.GetColumn<u32>(F::kView, "Lift");
            EXPECT_EQ(col.size(), 1u);
            return col.empty() ? 99u : col[0];
        };
        // During operating hours but without operators: lift is not running.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Lifts::kSetOperatorLimitCommand, Lifts::SetOperatorLimitCommand{ 0 }));
        ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, 9 * kHour));
        EXPECT_EQ(liftColumn(), 0u);
        // Satisfying staffing updates the view while paused with no guests.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 }));
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(liftColumn(), 1u);
        // After closing time: lift stops.
        ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, 17 * kHour));
        EXPECT_EQ(liftColumn(), 0u);
        // Next morning after opening time: lift runs again.
        ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, 24 * kHour + 9 * kHour));
        EXPECT_EQ(liftColumn(), 1u);
    }

    // ── Snow, wear and the evening ──────────────────────────────────────────

    TEST_F(KestrelFunRuns, LittleSnowMakesLowWallsAndNoneClosesTheRun)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene, true));
        const u64 id = OpenRun(*m_Scene, Winding(*m_Scene, 0, 150));
        const auto& run = *F::Find(*m_Scene, id);
        const std::span<const F::Step> line{ run.Run.Line.GetData(), static_cast<sizet>(run.Run.Line.Num()) };
        const auto wall = [&]
        {
            const auto course = F::CourseOf(run.Run, F::SnowOn(*m_Scene, line), nullptr);
            return *std::ranges::max_element(course.Wall);
        };
        Cover(*m_Scene, 200);
        EXPECT_EQ(wall(), 150);
        EXPECT_TRUE(F::IsRideable(run, F::SnowOn(*m_Scene, line)));
        Cover(*m_Scene, 60);
        EXPECT_LT(wall(), 100);
        EXPECT_GT(wall(), 40);
        Cover(*m_Scene, 5);
        EXPECT_FALSE(F::IsRideable(run, F::SnowOn(*m_Scene, line))) << "stones";
    }

    TEST_F(KestrelFunRuns, SledsWearTheWallsAndTheEveningCrewMendsThem)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene, true));
        const u64 id = OpenRun(*m_Scene, Winding(*m_Scene));
        Cover(*m_Scene, 200);
        ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, 9 * kHour));
        Visitors(*m_Scene, id, 150);
        ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, 16 * kHour));
        const auto& run = *F::Find(*m_Scene, id);
        const auto* state = F::StateOf(*G::Find(*m_Scene), id);
        ASSERT_NE(state, nullptr);
        const u32 worn = F::PiecesToMend(*state, run.Run);
        ASSERT_GT(worn, 0u);
        const auto course = F::CourseOf(run.Run, F::SnowOn(*m_Scene, {}), state);
        EXPECT_LT(*std::ranges::max_element(course.Wall), 100) << "worn walls are lower";
        ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, 17 * kHour));
        const auto& operations = Mountain(*m_Scene).Operations;
        const auto evening = std::ranges::find(operations, id, &Snow::Operation::Id);
        ASSERT_NE(evening, operations.end());
        EXPECT_EQ(evening->Kind, Snow::Service::TobogganRun);
        EXPECT_GT(evening->Units, 0);
        EXPECT_LT(F::PiecesToMend(*F::StateOf(*G::Find(*m_Scene), id), run.Run), worn);
    }

    TEST_F(KestrelFunRuns, TheMostWornPieceIsMendedFirst)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, F::kBuild, Winding(*m_Scene)));
        const auto& design = Last(*m_Scene).Run;
        F::RunState state;
        state.Wear[1] = 300;
        state.Wear[4] = 700;
        state.Wear[5] = 5; // not worth the way
        EXPECT_EQ(F::PiecesToMend(state, design), 2u);
        const auto repair = F::Mend(state, design, 1);
        EXPECT_EQ(repair.Pieces, 2u);
        EXPECT_EQ(repair.Done, 1u);
        EXPECT_EQ(state.Wear[4], 0u);
        EXPECT_EQ(state.Wear[1], 300u);
    }

    // ── Saving, demand and size ─────────────────────────────────────────────

    TEST_F(KestrelFunRuns, ASaveInTheMiddleOfADayGoesOnTheSame)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene));
        const u64 run = OpenRun(*m_Scene, Winding(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, 9 * kHour));
        Visitors(*m_Scene, run, 60);
        ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, 11 * kHour));
        ASSERT_GT(G::CensusOf(*G::Find(*m_Scene)).AtRuns, 0u);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(*m_Scene)));
        ASSERT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
        Clock::Find(*restored)->StepBudgetMicroseconds = 0;
        for (auto* scene : { restored.Raw(), m_Scene.Raw() })
            ASSERT_NO_FATAL_FAILURE(Forward(*scene, 13 * kHour));
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
        // Everything a run remembers is part of the digest.
        const auto digest = StateDigest::Compute(*m_Scene);
        ++G::Ensure(*m_Scene).FunRuns[0].Wear[2];
        EXPECT_NE(StateDigest::Compute(*m_Scene), digest);
    }

    TEST_F(KestrelFunRuns, PeopleAtHomeComeForAnOpenRunAndNotForAClosedOne)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, F::kBuild, Winding(*m_Scene)));
        const u64 id = Last(*m_Scene).Id;
        const u64 close = 16 * kHour + 1'800;
        EXPECT_TRUE(F::OffersOf(*m_Scene, 9 * kHour, close).IsEmpty());
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kTest, C::ObjectCommand{ id }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*m_Scene, (C::Find(*m_Scene)->TestDurationSeconds + 119) / 60 * 60));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ id }));
        const auto offers = F::OffersOf(*m_Scene, 9 * kHour, close);
        ASSERT_EQ(offers.Num(), 1);
        EXPECT_EQ(offers[0].Run, id);
        EXPECT_GT(offers[0].Fun, 40);
        EXPECT_LT(offers[0].LatestArrival, close);
        EXPECT_TRUE(F::OffersOf(*m_Scene, close - 600, close).IsEmpty()) << "too late to come";
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kClose, C::ObjectCommand{ id }));
        EXPECT_TRUE(F::OffersOf(*m_Scene, 9 * kHour, close).IsEmpty());
    }

    // Three runs side by side and three hundred people: everybody counted, everybody home.
    TEST_F(KestrelFunRuns, ThreeHundredPeopleOnThreeRuns)
    {
        ASSERT_NO_FATAL_FAILURE(StartHill(*m_Scene));
        std::array<u64, 3> runs{};
        for (i32 i = 0; i < 3; ++i)
            runs[static_cast<sizet>(i)] = OpenRun(*m_Scene, Winding(*m_Scene, 130 * (i - 1)));
        ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, 9 * kHour));
        for (const u64 run : runs)
            Visitors(*m_Scene, run, 100, 0);
        ASSERT_NO_FATAL_FAILURE(Forward(*m_Scene, 17 * kHour));
        const auto& guests = *G::Find(*m_Scene);
        EXPECT_EQ(guests.ArrivedToday, 300u);
        u64 riders = 0, left = 0;
        for (const u64 run : runs)
            riders += F::StateOf(guests, run)->Riders;
        for (const u64 count : guests.LeftToday)
            left += count;
        EXPECT_GT(riders, 270u);
        EXPECT_EQ(left, 300u);
        EXPECT_EQ(G::CensusOf(guests).Present, 0u);
    }
} // namespace Kestrel::Tests
