// OLO_TEST_LAYER: Functional
//
// How guests come to the start valley and leave it (#2209): the coaches' timetable, the
// time a way on foot takes, which stations people walk to, and one whole day in which
// every guest is followed from the edge of the map or its house to a lift and back.
// Nobody's record begins or ends anywhere else, and at the watch speed nobody is drawn
// appearing or vanishing in the open.

#include "OloEnginePCH.h"

#include "KestrelGuestFlowTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Economy/KestrelEconomyComponent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/PeopleAt.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <chrono>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace A = Arrival;
    namespace G = Guests;
    namespace GC = GuestCrowd;
    using Point = A::Point;

    namespace
    {
        constexpr u64 At(u64 hour, u64 minute = 0)
        {
            return (hour * 60 + minute) * 60;
        }

        constexpr Point Beside(i32 xMetres, i32 zMetres)
        {
            return { A::Places::kStop.X + xMetres * 100, A::Places::kStop.Z + zMetres * 100 };
        }

        // Ground that rises `grade` metres for every metre along +X.
        std::shared_ptr<const A::Valley> Plane(f32 grade)
        {
            return A::ReadValley([grade](glm::vec2 at)
                                 { return std::optional(1'000.0f + grade * at.x); });
        }

        void AdvanceClockTo(Scene& scene, u64 when)
        {
            if (Clock::Now(scene) >= when)
                return;
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 }));
            for (u32 i = 0; i < 20'000 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_EQ(Clock::Now(scene), when);
        }

        // First Descent's tow and piste, open before the first guest decides to come. Only
        // the resort's own offer brings guests: there is no test source.
        struct Resort
        {
            Ref<Scene> World;
            u64 Bottom = 0; // the tow's valley station

            // With the autumn's snow, or the run stays closed (#2169).
            void Open(bool withPatrol = false)
            {
                ASSERT_NO_FATAL_FAILURE(BuildFirstDescent(World, { .Seed = std::nullopt, .Data = Kestrel::World::MidwinterStart() }));
                if (withPatrol)
                    (void)Patrol::Ensure(*World);
                Clock::Find(*World)->StepBudgetMicroseconds = 0;
                const auto* site = Construction::Find(*World);
                const auto built = LiftTool::FindBuilt(*World, site->Records[0].Id);
                ASSERT_TRUE(built);
                Bottom = built->Bottom;
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*World, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 }));
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*World, Construction::kTest, Construction::ObjectCommand{ built->Record }));
                ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(*World, (Clock::Now(*World) + site->TestDurationSeconds + 59) / 60 * 60));
                for (const u64 object : { built->Record, site->Records[1].Id })
                    ASSERT_NO_FATAL_FAILURE(ApplyNow(*World, Construction::kOpen, Construction::ObjectCommand{ object }));
            }
        };

        // The guest's record and what is foreseen of it, for a failure.
        std::string DoesWhat(const Scene& scene, const GC::ProxyWorld& world, u64 serial)
        {
            const auto line = [](u64 at, const G::Guest& guest)
            {
                return std::format("\n  at {}: act {} errand {} where {} to {} home {} since {} until {} leaving {} rides {} runs {}", at, static_cast<u32>(guest.Act),
                                   static_cast<u32>(guest.About), guest.Where, guest.Destination, guest.Home, guest.Since, guest.WakeAt, static_cast<u32>(guest.Leaving),
                                   guest.Rides, guest.Runs);
            };
            std::string out;
            const u64 id = Lifts::kGuestRiderBit | serial;
            const auto* guests = G::Find(scene);
            if (const auto* guest = guests ? G::FindGuest(*guests, id) : nullptr)
                out += line(Clock::Now(scene), *guest);
            for (const auto& act : world.Ahead.Known())
            {
                if (act.After.Id == id)
                    out += line(act.At, act.After);
            }
            return out;
        }

        const G::Guest* Known(const Scene& scene, u64 id)
        {
            const auto* guests = G::Find(scene);
            return guests ? G::FindGuest(*guests, id) : nullptr;
        }
    } // namespace

    // ── The timetable ───────────────────────────────────────────────────────

    TEST(KestrelArrival, TheCoachesComeBeforeTheLiftsOpenAndWaitForTheLastGuests)
    {
        const CalendarConfig config;
        const auto runs = A::RunsOf(3 * kSecondsPerDay, config);
        ASSERT_GT(runs.Num(), 20);
        const u64 day = 3 * kSecondsPerDay;
        EXPECT_EQ(runs[0].At, day + At(8, 15));
        for (i32 i = 0; i < runs.Num(); ++i)
        {
            SCOPED_TRACE(i);
            EXPECT_GE(runs[i].Leaves, runs[i].At + A::Tuning::kStandSeconds);
            EXPECT_GE(runs[i].Enters(), day);
            EXPECT_LE(runs[i].Gone(), day + kSecondsPerDay) << "off the map before midnight";
            if (i > 0)
                EXPECT_GT(runs[i].At, runs[i - 1].Leaves) << "one run at the stop at a time";
            EXPECT_EQ(A::RunAt(runs[i].At, config)->Leaves, runs[i].Leaves);
        }
        const auto evening = A::NextLeaving(day + At(16, 21), config);
        ASSERT_TRUE(evening);
        EXPECT_EQ(evening->At, day + At(16, 35)) << "after the lifts have closed";
        EXPECT_EQ(evening->Leaves, day + At(17, 15));
        EXPECT_EQ(A::NextEntering(day + At(23, 59), config)->At, day + kSecondsPerDay + At(8, 15)) << "the next morning's first";
        EXPECT_EQ(day + A::DecidingFrom(config) + A::Tuning::kEverySeconds, runs[0].Enters()) << "one interval of guests in the first coach";
    }

    // ── Ways on foot ────────────────────────────────────────────────────────

    TEST(KestrelArrival, APlaceSurvivesBeingPackedAndNoneIsNothing)
    {
        for (const Point point : { Point{ 0, 0 }, Point{ -500'000, 500'000 }, Point{ 1, -1 }, A::Places::kStop })
        {
            EXPECT_EQ(A::Unpack(A::Pack(point)), point);
            EXPECT_NE(A::Pack(point), 0u);
        }
    }

    TEST(KestrelArrival, PeopleWalkFourKilometresAnHourAndLongerUphill)
    {
        const auto level = Plane(0.0f);
        ASSERT_TRUE(level);
        const Point there = Beside(300, 0);
        const auto flat = A::WalkSeconds(*level, A::Places::kStop, there);
        ASSERT_TRUE(flat);
        EXPECT_NEAR(*flat, 270.0, 2.0);
        EXPECT_EQ(A::WalkSeconds(*level, there, A::Places::kStop), flat);
        EXPECT_EQ(A::WalkSeconds(*Plane(0.0f), A::Places::kStop, there), flat) << "a function of the ground alone";

        const auto slope = Plane(0.10f);
        const auto up = A::WalkSeconds(*slope, A::Places::kStop, there);
        const auto down = A::WalkSeconds(*slope, there, A::Places::kStop);
        ASSERT_TRUE(up && down);
        EXPECT_NEAR(*up, 270.0 + 180.0, 4.0) << "30 m of climb are three minutes";
        EXPECT_NEAR(*down, 270.0, 4.0);

        const auto zigzag = A::WalkSeconds(*Plane(0.50f), A::Places::kStop, there);
        EXPECT_TRUE(!zigzag || *zigzag > A::Tuning::kWalkLimitSeconds) << "up a black run only in zigzags, and nobody does it for a lift";
        EXPECT_FALSE(A::WalkSeconds(*Plane(0.80f), A::Places::kStop, there)) << "nor up a cliff at all";
        EXPECT_FALSE(A::WalkSeconds(*level, A::Places::kStop, Beside(9'000, 0))) << "nor for hours";
        EXPECT_FALSE(A::ReadValley([](glm::vec2)
                                   { return std::optional<f32>{}; }))
            << "no ground, no valley";

        TArray<Point> way;
        A::Way(*level, there, A::Places::kStop, way);
        ASSERT_GT(way.Num(), 2);
        EXPECT_EQ(way[0], there);
        EXPECT_EQ(way.Last(), A::Places::kStop);
    }

    // ── The real valley ─────────────────────────────────────────────────────

    TEST(KestrelArrival, ALiftMayStandAnywhereAndTheWalkDecidesWhoComes)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        const auto& scene = *resort.World;
        const auto* valley = A::Of(scene);
        ASSERT_TRUE(valley);
        const auto* network = PisteNetwork::Find(scene);
        const auto& bottom = network->GetNodes().at(resort.Bottom);
        EXPECT_TRUE(A::OnFoot(*valley, *network, bottom));
        const auto walk = A::WalkSeconds(*valley, A::Places::kStop, bottom.Position);
        ASSERT_TRUE(walk);
        EXPECT_GT(*walk, 60u);
        EXPECT_LT(*walk, 6 * 60u) << "the guided first lift is close to the coach";
        // The old limit was a circle of 45 m around it. Ten minutes past the village is as good.
        auto station = bottom;
        station.Position = Beside(-500, 300);
        EXPECT_TRUE(A::OnFoot(*valley, *network, station));
        station.Position = { -200'000, -300'000 };
        EXPECT_FALSE(A::OnFoot(*valley, *network, station)) << "kilometres up the valley";
        for (const auto& house : A::Places::kHouses)
        {
            const auto way = A::WalkSeconds(*valley, house.At, bottom.Position);
            ASSERT_TRUE(way) << "somebody cannot leave the village";
            EXPECT_LT(*way, 15 * 60u);
            EXPECT_TRUE(A::WalkSeconds(*valley, house.At, Beside(-500, 300))) << "every house walks to any walkable valley station";
        }

        // Nobody builds a house on the road, and nothing else is refused because of it.
        const auto refusal = [&](glm::vec2 at)
        {
            const auto command = Construction::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, at.x, at.y);
            return Construction::QuotePlacement(scene, command).Verdict.Reason;
        };
        const auto metres = [](Point point)
        { return glm::vec2(static_cast<f32>(point.X), static_cast<f32>(point.Z)) * 0.01f; };
        EXPECT_NE(refusal(metres(A::Places::kStop)).find("road"), std::string::npos);
        EXPECT_TRUE(A::Blocks(metres(A::Places::kHouses[0].At), { 7.0f, 7.0f }));
        EXPECT_FALSE(A::Blocks(metres(bottom.Position), { 7.0f, 7.0f }));
    }

    // The first picture of a new game, before anything is built: road, coaches and village are
    // there, and no tree stands on them.
    // A hut's corner is as much in the way as its middle.
    TEST(KestrelArrival, NothingIsBuiltIntoTheCoachStopNotEvenWithACorner)
    {
        EXPECT_TRUE(A::Blocks({ 3'625.0f, -2'853.0f }, { 7.0f, 7.0f })) << "its corner is 24.8 m from the stop";
        EXPECT_FALSE(A::Blocks({ 3'545.0f, -3'050.0f }, { 7.0f, 7.0f })) << "control: up on the slope";
    }

    // The ways on foot come from the mountain as it was before anybody built: the same before and after a load.
    // And a read that is refused once is asked for again.
    TEST(KestrelArrival, TheWalkingGroundIsTheUntouchedMountainAndIsAskedForAgain)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        auto& scene = *resort.World;
        auto& site = *const_cast<KestrelConstructionComponent*>(Construction::Find(std::as_const(scene)));
        const auto station = PisteNetwork::Find(scene)->GetNodes().at(resort.Bottom).Position;
        const auto around = [&](const Construction::GroundHeightQuery& height)
        {
            std::vector<f32> heights;
            for (f32 x = -14.0f; x <= 14.0f; x += 1.0f)
                for (f32 z = -14.0f; z <= 14.0f; z += 1.0f)
                    heights.push_back(height({ static_cast<f32>(station.X) * 0.01f + x, static_cast<f32>(station.Z) * 0.01f + z }).value_or(0.0f));
            return heights;
        };
        std::vector<f32> authored, built;
        ASSERT_TRUE(Construction::WithGroundHeights(scene, site, Construction::TerrainRead::VerifySource, [&](const Construction::GroundHeightQuery& height, const auto&, const auto&)
                                                    { built = around(height); })
                        .Accepted);
        ASSERT_TRUE(Construction::WithAuthoredHeights(scene, site, [&](const Construction::GroundHeightQuery& height)
                                                      { authored = around(height); })
                        .Accepted);
        f32 moved = 0.0f;
        for (sizet i = 0; i < authored.size(); ++i)
            moved = std::max(moved, std::abs(authored[i] - built[i]));
        EXPECT_GT(moved, 0.02f) << "the station stands on ground that was levelled for it";

        ASSERT_TRUE(A::Of(std::as_const(scene)));
        const auto known = site.TerrainFingerprint;
        ASSERT_TRUE(known);
        site.Walks.reset();
        site.TerrainFingerprint = *known ^ 1;
        A::Prepare(scene);
        EXPECT_FALSE(A::Of(std::as_const(scene))) << "control: another terrain is refused";
        site.TerrainFingerprint = known;
        A::Prepare(scene);
        EXPECT_TRUE(A::Of(std::as_const(scene))) << "and read when it can be";
    }

    // What the build preview says about a spot for a hut (#2318), on the mountain the game is played on.
    TEST(KestrelArrival, ASpotHasLessSunAndViewInTheForestUntilItIsCleared)
    {
        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetRenderingEnabled(false);
        scene->PinGameContent();
        scene->PrepareNewGameWorld(BareJanuary());
        Clock::Ensure(*scene).Pacing.Speed = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto& site = *Construction::Find(std::as_const(*scene));

        u32 sunny = 0, dark = 0, wide = 0, narrow = 0;
        TArray<Construction::StandingTree> trees;
        glm::vec2 wood{ 0.0f };
        sizet densest = 0;
        u32 looked = 0;
        const auto begin = std::chrono::steady_clock::now();
        for (f32 x = 1'500.0f; x <= 4'500.0f; x += 250.0f)
        {
            for (f32 z = -4'500.0f; z <= -1'000.0f; z += 250.0f)
            {
                const auto spot = Guests::LookAtSpot(*scene, x, z, 0.0f);
                if (!spot)
                    continue;
                ++looked;
                sunny += spot->SunHours() >= 6;
                dark += spot->SunHours() <= 2;
                wide += spot->View >= 70;
                narrow += spot->View < 40;
                Construction::ReadStandingTrees(*scene, site, { x, z }, 40.0f, trees);
                if (static_cast<sizet>(trees.Num()) > densest && spot->SunHours() <= 3)
                {
                    densest = static_cast<sizet>(trees.Num());
                    wood = { x, z };
                }
            }
        }
        const f64 each = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count() / std::max(looked, 1u);
        std::cout << std::format("spots {}: sunny {} dark {} wide {} narrow {}, {:.3f} ms each, wood {} {} with {} trees\n", looked, sunny, dark, wide, narrow, each,
                                 wood.x, wood.y, densest);
        EXPECT_GT(looked, 100u);
        EXPECT_GT(sunny, 0u);
        EXPECT_GT(dark, 0u);
        EXPECT_GT(wide, 0u);
        EXPECT_GT(narrow, 0u);
        ASSERT_GT(densest, 10u);

        // What the preview says is what the hut or restaurant then has, though the ground under it is levelled.
        u32 built = 0;
        for (f32 x = 1'900.0f; x <= 4'500.0f; x += 130.0f)
        {
            for (f32 z = -4'000.0f; z <= -1'500.0f; z += 190.0f)
            {
                const bool restaurant = (built & 1u) != 0;
                auto house = Construction::BuildingAt(ContentRef::FromId(restaurant ? "kestrel.building.restaurant" : "kestrel.building.hut"), 0, x, z);
                const auto quote = Construction::QuotePlacement(*scene, house);
                if (!quote.Verdict.Accepted || quote.Pads.IsEmpty())
                    continue;
                house.QuotedCost = quote.Cost;
                house.Uses = quote.Required;
                const auto promised = Guests::LookAtSpot(*scene, x, z, 0.0f, quote.Pads[0].Level);
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kPlace, house));
                scene->OnUpdateRuntime(Timestep{ 0.0f });
                const auto standing = Guests::LookAtSpot(*scene, x, z, 0.0f);
                ASSERT_TRUE(promised && standing);
                EXPECT_EQ(promised->ShadedHours, standing->ShadedHours) << x << " " << z;
                EXPECT_EQ(promised->View, standing->View) << x << " " << z;
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kUndo, Construction::ObjectCommand{ site.Records.Last().Id }));
                scene->OnUpdateRuntime(Timestep{ 0.0f });
                ++built;
            }
        }
        EXPECT_GT(built, 20u);
        const auto before = Guests::LookAtSpot(*scene, wood.x, wood.y, 0.0f);
        const std::array square{ wood + glm::vec2(-25, -25), wood + glm::vec2(25, -25), wood + glm::vec2(25, 25), wood + glm::vec2(-25, 25) };
        auto clearing = Construction::ShapeAt(Construction::Kind::Clear, ContentRef::FromId("kestrel.work.clear"), 0, square, 0.0f);
        clearing.QuotedCost = Construction::QuotePlacement(*scene, clearing).Cost;
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kPlace, clearing));
        const auto after = Guests::LookAtSpot(*scene, wood.x, wood.y, 0.0f);
        ASSERT_TRUE(before && after);
        std::cout << std::format("sun {} -> {}, view {} -> {}\n", before->SunHours(), after->SunHours(), before->View, after->View);
        EXPECT_GT(after->SunHours() * 100 + after->View, before->SunHours() * 100 + before->View) << "the trees hid it";
        // The same whether the clearing has reached the drawn forest yet or not.
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto drawn = Guests::LookAtSpot(*scene, wood.x, wood.y, 0.0f);
        ASSERT_TRUE(drawn);
        EXPECT_EQ(drawn->ShadedHours, after->ShadedHours);
        EXPECT_EQ(drawn->View, after->View);
    }

    // A hut that is turned (#2318): the preview and the built hut give the same spot, and its extension stands turned like it.
    TEST(KestrelArrival, ATurnedHutHasTheSpotItsPreviewPromisedAndIsExtendedAsItStands)
    {
        ResetWaterSystems();
        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetRenderingEnabled(false);
        scene->PinGameContent();
        scene->PrepareNewGameWorld(BareJanuary());
        Clock::Ensure(*scene).Pacing.Speed = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto& site = *Construction::Find(std::as_const(*scene));

        u32 built = 0, other = 0;
        for (f32 x = 1'900.0f; x <= 4'500.0f; x += 130.0f)
        {
            for (f32 z = -4'000.0f; z <= -1'500.0f; z += 190.0f)
            {
                const f32 heading = glm::radians(15.0f * static_cast<f32>(1 + built % 23));
                auto hut = Construction::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, x, z, heading);
                const auto quote = Construction::QuotePlacement(*scene, hut);
                if (!quote.Verdict.Accepted || quote.Pads.IsEmpty())
                    continue;
                hut.QuotedCost = quote.Cost;
                hut.Uses = quote.Required;
                const auto promised = Guests::LookAtSpot(*scene, x, z, heading, quote.Pads[0].Level);
                const auto straight = Guests::LookAtSpot(*scene, x, z, 0.0f, quote.Pads[0].Level);
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kPlace, hut));
                scene->OnUpdateRuntime(Timestep{ 0.0f });
                const Construction::Record placed = site.Records.Last();
                const auto standing = Guests::LookAtSpot(*scene, placed.Center.x, placed.Center.z, placed.TargetHeight);
                ASSERT_TRUE(promised && straight && standing);
                EXPECT_EQ(placed.TargetHeight, heading);
                EXPECT_EQ(promised->ShadedHours, standing->ShadedHours) << x << " " << z;
                EXPECT_EQ(promised->View, standing->View) << x << " " << z;
                other += promised->ShadedHours != straight->ShadedHours;

                const auto expectTurned = [&](bool extended)
                {
                    const Construction::Record& now = site.Records.Last();
                    EXPECT_EQ(now.Id, placed.Id);
                    EXPECT_TRUE(now.Present);
                    EXPECT_EQ(now.Extended, extended);
                    EXPECT_EQ(now.TargetHeight, heading);
                    EXPECT_EQ(now.Center, placed.Center);
                    EXPECT_EQ(now.Size, placed.Size);
                    EXPECT_EQ(now.Shape.Points, placed.Shape.Points);
                    Construction::DrawBuildings(*scene);
                    const Entity drawn = scene->FindEntityByName("Hut");
                    ASSERT_TRUE(drawn);
                    EXPECT_NEAR(drawn.GetComponent<TransformComponent>().GetRotationEuler().y, heading, 1.0e-4f);
                };
                if (built < 3)
                {
                    ASSERT_NO_FATAL_FAILURE(expectTurned(false));
                    ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kExtend, Construction::ObjectCommand{ placed.Id }));
                    ASSERT_NO_FATAL_FAILURE(expectTurned(true));
                    ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kUndo, Construction::ObjectCommand{ placed.Id }));
                    ASSERT_NO_FATAL_FAILURE(expectTurned(false));
                }
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kUndo, Construction::ObjectCommand{ placed.Id }));
                scene->OnUpdateRuntime(Timestep{ 0.0f });
                ++built;
            }
        }
        EXPECT_GT(built, 20u);
        EXPECT_GT(other, 0u) << "control: trees somewhere shade a turned terrace at another hour than a straight one";
    }

    // A save from an hour in which the mountain or trees shade a hut: its panel says so before the clock moves.
    TEST(KestrelArrival, AShadedTerraceIsKnownRightAfterALoad)
    {
        ResetWaterSystems();
        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetRenderingEnabled(false);
        scene->PinGameContent();
        scene->PrepareNewGameWorld(BareJanuary());
        Clock::Ensure(*scene).Pacing.Speed = 0;
        Guests::Ensure(*scene);
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(*scene, At(12)));
        // A fine day, so that only the ground can take the sun away.
        auto& weather = *const_cast<KestrelWeatherComponent*>(Weather::Find(std::as_const(*scene)));
        for (auto* day : { &weather.Today.Station, &weather.Today.Summit })
        {
            day->TemperatureC = 4.0f;
            day->PrecipitationMm = 0.0f;
            day->WindMetresPerSecond = 1.0f;
            day->CloudFraction = 0.0f;
        }
        const auto& site = *Construction::Find(std::as_const(*scene));
        const auto fine = [](const Scene& world, const Construction::Record& hut)
        {
            const auto hour = Weather::AtHour(world, world.AbsoluteToRebased(hut.Center), 12);
            return hour && Guests::TerraceIn(hour->Weather.TemperatureC, hour->Weather.WindMetresPerSecond, hour->Weather.PrecipitationMm,
                                             hour->Weather.CloudFraction, hour->SolarRadiationFraction) == Guests::TerraceState::Open;
        };
        // One hut in the shade and one in the sun.
        std::array<u64, 2> huts{};
        for (f32 x = 1'900.0f; x <= 4'500.0f; x += 130.0f)
        {
            for (f32 z = -4'000.0f; z <= -1'500.0f; z += 190.0f)
            {
                auto hut = Construction::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, x, z);
                const auto spot = Guests::LookAtSpot(*scene, x, z, 0.0f);
                if (!spot)
                    continue;
                u64& wanted = huts[(spot->ShadedHours >> 12 & 1u) != 0 ? 0 : 1];
                if (wanted)
                    continue;
                const auto quote = Construction::QuotePlacement(*scene, hut);
                if (!quote.Verdict.Accepted)
                    continue;
                hut.QuotedCost = quote.Cost;
                hut.Uses = quote.Required;
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kPlace, hut));
                scene->OnUpdateRuntime(Timestep{ 0.0f });
                const Construction::Record& placed = site.Records.Last();
                // The pad lifts or lowers the eyes a little: what counts is the hut as it stands.
                const auto stands = Guests::LookAtSpot(*scene, placed.Center.x, placed.Center.z, placed.TargetHeight);
                if (stands && stands->ShadedHours == spot->ShadedHours && fine(*scene, placed))
                    wanted = placed.Id;
                else
                    ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kUndo, Construction::ObjectCommand{ placed.Id }));
            }
        }
        ASSERT_TRUE(huts[0] && huts[1]);

        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(*scene)));
        // Asked in the very first frame, before the forest is there, the panel must not keep an answer without trees.
        (void)Guests::SeatingOf(*restored, huts[0]);
        EXPECT_TRUE(Guests::Find(*restored)->Routing.ShownSpots.IsEmpty());
        Clock::Ensure(*restored).Pacing.Speed = 0;
        restored->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_EQ(Clock::Now(*restored), At(12));
        for (const u64 hut : huts)
        {
            const auto& record = *std::ranges::find(site.Records, hut, &Construction::Record::Id);
            const auto before = Guests::LookAtSpot(*scene, record.Center.x, record.Center.z, record.TargetHeight);
            const auto after = Guests::LookAtSpot(*restored, record.Center.x, record.Center.z, record.TargetHeight);
            ASSERT_TRUE(before && after) << hut;
            EXPECT_EQ(after->ShadedHours, before->ShadedHours) << hut;
            EXPECT_EQ(after->View, before->View) << hut;
        }
        EXPECT_EQ(Guests::SeatingOf(*restored, huts[0])->Outdoors, Guests::TerraceState::NoSun);
        EXPECT_EQ(Guests::SeatingOf(*restored, huts[1])->Outdoors, Guests::TerraceState::Open);
        EXPECT_EQ(Guests::Find(*restored)->Routing.ShownSpots.Num(), 2) << "looked at once, not with every frame";
        (void)Guests::SeatingOf(*restored, huts[0]);
        EXPECT_EQ(Guests::Find(*restored)->Routing.ShownSpots.Num(), 2);
    }

    TEST(KestrelArrival, TheRoadIsThereBeforeAnythingIsBuilt)
    {
        ResetWaterSystems();
        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetRenderingEnabled(false);
        scene->PinGameContent();
        scene->PrepareNewGameWorld(BareJanuary());
        Clock::Ensure(*scene).Pacing.Speed = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto& site = *Construction::Find(std::as_const(*scene));
        ASSERT_TRUE(site.Records.IsEmpty());
        ASSERT_TRUE(A::Of(std::as_const(*scene)));

        const glm::vec2 stop = glm::vec2(static_cast<f32>(A::Places::kStop.X), static_cast<f32>(A::Places::kStop.Z)) * 0.01f;
        EXPECT_TRUE(Construction::ReadForestCleared(*scene, site, stop));
        // From where a new game begins the church is seen, with the forest behind it.
        const glm::vec2 church = glm::vec2(static_cast<f32>(A::Places::kChurch.At.X), static_cast<f32>(A::Places::kChurch.At.Z)) * 0.01f;
        const glm::vec2 from = glm::normalize(glm::vec2(FirstDescent::kOverlook.x, FirstDescent::kOverlook.z) - church);
        for (const f32 metres : { 20.0f, 40.0f, 60.0f })
            EXPECT_TRUE(Construction::ReadForestCleared(*scene, site, church + from * metres)) << metres;
        EXPECT_FALSE(Construction::ReadForestCleared(*scene, site, church - from * 60.0f));
        bool cleared = false;
        for (const auto handle : scene->GetAllEntitiesWith<TerrainComponent>())
        {
            const auto& terrain = scene->GetAllEntitiesWith<TerrainComponent>().get<TerrainComponent>(handle);
            cleared = cleared || (terrain.m_TerrainData && terrain.m_TerrainData->GetForestClearings().size() >= A::Places::kRoad.size());
        }
        EXPECT_TRUE(cleared) << "the trees stay off the road on the terrain too";

        GC::ProxyWorld world;
        GC::Refresh(*scene, world);
        ASSERT_GT(world.Valley.Road.Points.Num(), 100);
        TArray<ValleyVisuals::Coach> coaches;
        ValleyVisuals::PlaceCoaches(world.Valley, nullptr, Clock::ConfigOf(*Clock::Find(std::as_const(*scene))), static_cast<f64>(At(8, 17)), coaches);
        ASSERT_EQ(coaches.Num(), 1);
        EXPECT_LT(glm::distance(glm::vec2(coaches[0].At.Position.x, coaches[0].At.Position.z), stop), 16.0f) << "at the stop";

        // Never beside the driven snow: on the road, or on the circle.
        f32 farthest = 0.0f;
        for (const glm::vec3& at : world.Valley.Drive.Points)
        {
            f32 aside = std::numeric_limits<f32>::max();
            for (const glm::vec3& point : world.Valley.Road.Points)
                aside = std::min(aside, glm::distance(glm::vec2(at.x, at.z), glm::vec2(point.x, point.z)));
            if (glm::distance(glm::vec2(at.x, at.z), stop) > 15.0f)
                farthest = std::max(farthest, aside);
        }
        EXPECT_LT(farthest, 4.0f) << "a coach drives through the snow";

        // Level across on any hillside, with no ground coming through, and no steeper than a coach climbs.
        const auto& road = world.Valley.Road;
        u32 buried = 0;
        f32 steepest = 0.0f;
        const auto read = Construction::WithGroundHeights(
            *scene, site, Construction::TerrainRead::Preview,
            [&](const Construction::GroundHeightQuery& ground, const Construction::GroundCellCrossings&, const LiftLine::BandCeiling&)
            {
                for (i32 i = 0; i < road.Points.Num(); ++i)
                {
                    const auto at = road.At(road.Along[i]);
                    const glm::vec2 side = glm::normalize(glm::vec2(at.Forward.z, -at.Forward.x));
                    for (const f32 aside : { -2.9f, 0.0f, 2.9f })
                    {
                        const auto height = ground(glm::clamp(glm::vec2(at.Position.x, at.Position.z) + side * aside, glm::vec2(-4'999.0f), glm::vec2(4'999.0f)));
                        buried += height && *height > at.Position.y + 0.14f;
                    }
                }
                for (i32 i = 0; i + 25 < road.Points.Num() && road.Along[i + 25] < world.Valley.StopAlong; ++i)
                    steepest = std::max(steepest, std::abs(road.Points[i + 25].y - road.Points[i].y) / (road.Along[i + 25] - road.Along[i]));
            });
        ASSERT_TRUE(read.Accepted) << read.Reason;
        EXPECT_EQ(buried, 0u) << "ground above the road";
        EXPECT_LT(steepest, 0.12f) << "over 100 m";
    }

    // Acceptance: every guest of a day has a place it comes from and one it goes to, and
    // each leg of its way begins where the last one ended.
    TEST(KestrelArrival, EveryGuestOfADayComesFromSomewhereAndGoesBackThere)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        auto& scene = *resort.World;
        auto& guests = G::Ensure(scene);
        guests.RecordActs = true;
        Economy::Find(scene)->MarketPercent = 300; // enough people for several coaches at once
        const CalendarConfig config = Clock::ConfigOf(*Clock::Find(scene));
        const u64 stop = A::Pack(A::Places::kStop);
        const u64 station = A::Pack(PisteNetwork::Find(scene)->GetNodes().at(resort.Bottom).Position);

        std::map<u64, G::Guest> last;
        std::map<u64, u32> carried; // people in each run's coaches, both ways apart
        u32 byCoach = 0, onFoot = 0, gone = 0, skied = 0;
        const auto begins = [&](const G::Guest& guest)
        {
            if (guest.Act == G::Activity::Travelling)
            {
                const auto run = A::RunAt(guest.Where, config);
                ASSERT_TRUE(run);
                EXPECT_EQ(guest.Since, run->Enters()) << "over the edge of the map";
                ++byCoach;
                ++carried[2 * run->At];
                return;
            }
            ASSERT_EQ(guest.Act, G::Activity::Walking);
            EXPECT_EQ(guest.Where, A::Pack(A::HouseOf(guest.Id).At)) << "out of its house";
            EXPECT_EQ(guest.FromVillage, 1u);
            ++onFoot;
        };
        const auto follows = [&](const G::Guest& before, const G::Guest& after)
        {
            const auto place = [&](const G::Guest& guest, bool end) -> u64
            {
                switch (guest.Act)
                {
                    case G::Activity::Travelling:
                        return stop;
                    case G::Activity::Walking:
                        return end ? guest.Destination : guest.Where;
                    case G::Activity::Waiting:
                        return guest.Where;
                    case G::Activity::Brought:
                        return end ? stop : guest.Where;
                    default:
                        return guest.Home == resort.Bottom ? station : 0;
                }
            };
            const bool mountain = before.About == G::Errand::None, still = after.About == G::Errand::None;
            if (mountain && still)
            {
                skied += after.Runs > before.Runs;
                return;
            }
            if (after.Act == G::Activity::Brought)
            {
                EXPECT_NE(after.Spot, 0u);
                EXPECT_EQ(after.Where, after.Spot) << "rescue starts where the guest is";
                EXPECT_TRUE(after.Destination == station || after.Destination == stop);
                return;
            }
            EXPECT_EQ(place(before, true), place(after, false)) << "guest " << after.Id << " from errand " << static_cast<u32>(before.About) << " to "
                                                                << static_cast<u32>(after.About);
        };

        u32 convoys = 0;
        for (u64 when = Clock::Now(scene) + 60; when <= At(23, 0); when += 60)
        {
            // The coaches that enter in this minute, as the picture draws them before it has run.
            const auto enters = A::NextEntering(when - 60, config);
            const bool now = enters && enters->Enters() == when - 60;
            const u32 drawn = now ? std::max(1u, G::CoachesNeeded(guests, config, *enters)) : 0;
            ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, when));
            if (now)
            {
                const auto sent = std::ranges::find(guests.Coaches, enters->At, &G::CoachRun::At);
                EXPECT_EQ(sent != guests.Coaches.end() ? std::max(1u, sent->Coaches) : 1u, drawn) << "a coach appears or vanishes on the road";
                convoys += drawn > 1;
            }
            // Whoever is new has not acted yet: its record is the one it began with, unless
            // the tick it came in already saw it act.
            std::map<u64, std::vector<G::Guest>> acts;
            for (const auto& act : guests.Acts)
                acts[act.After.Id].push_back(act.After);
            guests.Acts.Reset();
            for (const auto& guest : guests.Present)
            {
                if (last.contains(guest.Id))
                    continue;
                ASSERT_FALSE(acts.contains(guest.Id)) << "nobody comes and acts within one minute";
                ASSERT_NO_FATAL_FAILURE(begins(guest));
                last.emplace(guest.Id, guest);
            }
            for (const auto& [id, steps] : acts)
            {
                for (const auto& guest : steps)
                {
                    auto& before = last.at(id);
                    if (guest.Act != G::Activity::Departed)
                    {
                        follows(before, guest);
                        if (guest.Act == G::Activity::Travelling)
                            ++carried[2 * guest.Where + 1];
                        before = guest;
                        continue;
                    }
                    ++gone;
                    if (before.Act == G::Activity::Travelling)
                        EXPECT_EQ(before.WakeAt, A::RunAt(before.Where, config)->Gone()) << "over the edge of the map";
                    else
                    {
                        EXPECT_EQ(before.Act, G::Activity::Walking);
                        EXPECT_EQ(before.Destination, A::Pack(A::HouseOf(id).At)) << "into its house";
                    }
                    before = guest;
                }
            }
            // Seats for everybody, in the coaches that are on the map.
            for (const auto& run : guests.Coaches)
            {
                if (run.Coaches > 0)
                    EXPECT_LE(std::max(run.In, run.Out), run.Coaches * A::Tuning::kCoachSeats);
            }
        }
        EXPECT_GT(convoys, 0u) << "one run at least needs more than one coach";
        EXPECT_GT(byCoach, 50u);
        EXPECT_GT(onFoot, 30u);
        EXPECT_GT(skied, 500u);
        EXPECT_EQ(gone, byCoach + onFoot);
        EXPECT_EQ(guests.ArrivedToday, byCoach + onFoot);
        EXPECT_EQ(G::CensusOf(guests).Present, 0u) << "everybody is home at eleven";
        EXPECT_EQ(guests.LeftToday[static_cast<u32>(G::Departure::Recovered)], 0u);
        u32 fullest = 0;
        u64 when = 0;
        for (const auto& [key, people] : carried)
        {
            if (key % 2 == 1 && people > fullest)
            {
                fullest = people;
                when = key / 2;
            }
        }
        EXPECT_TRUE(A::RunAt(when, config)) << "people leave with a run of the timetable";
        EXPECT_GE(when, At(9)) << "nobody leaves before the lifts have run a while";
        RecordProperty("by_coach", static_cast<int>(byCoach));
        RecordProperty("on_foot", static_cast<int>(onFoot));
        RecordProperty("evening_passengers", static_cast<int>(fullest));
    }

    // And so is who walks from one lift to the next then: that is no way home yet.
    TEST(KestrelArrival, WhoWalksBetweenLiftsLateAtNightIsFetchedToo)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        auto& scene = *resort.World;
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, At(20)));
        auto& guests = G::Ensure(scene);
        G::Guest guest;
        guest.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
        guest.Home = resort.Bottom;
        guest.Skill = 500;
        guest.Mood = 500;
        guest.StaminaSeconds = 9'000;
        guest.Act = G::Activity::Walking;
        guest.About = G::Errand::Across;
        guest.Where = A::Pack(Beside(-100, -300));
        guest.Destination = guest.Spot = A::Pack(Beside(-130, -300));
        guest.Since = At(22, 29);
        guest.WakeAt = At(22, 35);
        guests.Present.Add(guest);
        ++guests.ArrivedToday;
        G::Recount(guests);
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, At(22, 31)));
        const auto* fetched = Known(scene, guest.Id);
        ASSERT_TRUE(fetched);
        EXPECT_EQ(fetched->Act, G::Activity::Brought);
        EXPECT_EQ(fetched->Leaving, G::Departure::Recovered);
    }

    // Whoever is still on the mountain late at night is fetched and driven home before midnight.
    TEST(KestrelArrival, StragglersAreFetchedAndLeaveByCoach)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        auto& scene = *resort.World;
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, At(20)));
        auto& guests = G::Ensure(scene);
        ASSERT_EQ(G::CensusOf(guests).Present, 0u);
        const u64 stop = A::Pack(A::Places::kStop);
        const u64 station = A::Pack(PisteNetwork::Find(scene)->GetNodes().at(resort.Bottom).Position);
        const CalendarConfig config = Clock::ConfigOf(*Clock::Find(scene));
        const u64 fallSpot = A::Pack(Beside(-100, -300));
        G::Guest guest;
        guest.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
        guest.Home = guest.Where = resort.Bottom;
        guest.Skill = 500;
        guest.Mood = 500;
        guest.StaminaSeconds = 9'000;
        guest.Since = At(20);
        guest.WakeAt = At(23, 50); // a decision that never comes in time
        guest.Spot = fallSpot;
        guests.Present.Add(guest);
        ++guests.ArrivedToday;
        G::Recount(guests);
        guests.RecordActs = true;
        guests.Acts.Reset();
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, At(22, 31)));
        const auto* fetched = Known(scene, guest.Id);
        ASSERT_TRUE(fetched);
        EXPECT_EQ(fetched->Act, G::Activity::Brought);
        EXPECT_EQ(fetched->Leaving, G::Departure::Recovered);
        // The sled goes past the station to the coach stop: where the guest would stand by the lift changes nothing about that.
        {
            ASSERT_EQ(fetched->Destination, station);
            GC::ProxyWorld world;
            GC::Refresh(scene, world);
            const f64 begins = static_cast<f64>(fetched->Since), ends = static_cast<f64>(fetched->WakeAt);
            const ValleyVisuals::Seen plain{ .From = begins, .AtOnce = true, .Calendar = config };
            ValleyVisuals::Seen beside = plain;
            beside.Station = ValleyVisuals::Spot{ world.Nodes.at(resort.Bottom), 0.0f };
            for (const f64 share : { 0.25, 0.5, 0.75, 0.9 })
            {
                const f64 now = glm::mix(begins, ends, share);
                const auto expected = ValleyVisuals::Person(world.Valley, *fetched, now, plain), shown = ValleyVisuals::Person(world.Valley, *fetched, now, beside);
                ASSERT_TRUE(expected && shown) << share;
                EXPECT_LT(glm::distance(expected->At.Position, shown->At.Position), 0.01f) << share;
            }
        }
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, At(23, 59)));
        EXPECT_EQ(G::CensusOf(guests).Present, 0u);
        EXPECT_EQ(guests.LeftToday[static_cast<u32>(G::Departure::Recovered)], 1u);
        std::vector<G::Guest> steps;
        for (const auto& act : guests.Acts)
        {
            if (act.After.Id == guest.Id)
                steps.push_back(act.After);
        }
        ASSERT_EQ(steps.size(), 4u) << "Brought -> Waiting -> Travelling -> Departed";
        EXPECT_EQ(steps[0].Act, G::Activity::Brought);
        EXPECT_EQ(steps[0].Where, fallSpot);
        EXPECT_TRUE(steps[0].Destination == station || steps[0].Destination == stop);
        EXPECT_EQ(steps[1].Act, G::Activity::Waiting);
        EXPECT_EQ(steps[1].Where, stop);
        EXPECT_EQ(steps[1].About, G::Errand::Coach);
        EXPECT_EQ(steps[2].Act, G::Activity::Travelling);
        EXPECT_EQ(steps[2].Where, steps[1].Destination);
        ASSERT_TRUE(A::RunAt(steps[2].Where, config));
        EXPECT_EQ(steps[2].WakeAt, A::RunAt(steps[2].Where, config)->Gone());
        EXPECT_EQ(steps[3].Act, G::Activity::Departed);
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, kSecondsPerDay));
        EXPECT_EQ(guests.RecoveredOvernight, 0u) << "nobody is left to vanish at midnight";
    }

    // The ski patrol brings somebody hurt to the end of its run (#1857); from there a sled goes on
    // to the coach stop, and the guest leaves the valley by coach.
    TEST(KestrelArrival, WhoeverThePatrolBringsDownGoesOnToTheCoach)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open(/*withPatrol=*/true));
        auto& scene = *resort.World;
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, At(10)));
        auto& guests = G::Ensure(scene);
        const auto run = [&]() -> u64
        {
            for (const auto& guest : guests.Present)
            {
                if (guest.Act == G::Activity::Skiing && guest.Day.Injured == 0 && guest.WakeAt > Clock::Now(scene) + 30)
                    return guest.Where;
            }
            return 0;
        };
        for (u64 when = At(10); run() == 0 && when < At(12); when += 60)
            ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, when + 60));
        ASSERT_NE(run(), 0u);
        // Under the pointer everybody on the way says what they are about, and so does who leads the sled.
        u32 onTheWay = 0;
        for (const auto& guest : guests.Present)
        {
            if (guest.About == G::Errand::None || guest.Act == G::Activity::Departed)
                continue;
            const std::string words = PeopleAt::Describe(scene, guest.Id & ~Lifts::kGuestRiderBit);
            EXPECT_FALSE(words.empty() || words.ends_with("\nOn the way")) << words;
            ++onTheWay;
        }
        EXPECT_GT(onTheWay, 0u) << "control: somebody is on the way";
        EXPECT_EQ(PeopleAt::Describe(scene, GC::kHelperMember | 1), "Rescuer\nLeads the sled to the coach");
        guests.RecordActs = true;
        guests.Acts.Reset();
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, G::kInjureSkierCommand, G::InjureSkierCommand{ run() }));
        const auto hurt = std::ranges::find_if(guests.Present, [](const G::Guest& guest)
                                               { return guest.Day.Injured != 0; });
        ASSERT_NE(hurt, guests.Present.end());
        const u64 id = hurt->Id;
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, At(14)));
        std::vector<G::Guest> steps;
        for (const auto& act : guests.Acts)
        {
            if (act.After.Id == id)
                steps.push_back(act.After);
        }
        ASSERT_EQ(steps.size(), 5u) << "down -> brought -> waiting -> in the coach -> gone";
        EXPECT_EQ(steps[0].Day.Injured, G::kDown);
        const auto* end = &PisteNetwork::Find(scene)->GetNodes().at(steps[0].Destination);
        EXPECT_EQ(steps[1].Act, G::Activity::Brought);
        EXPECT_EQ(steps[1].Where, A::Pack(end->Position)) << "from the end of the run it fell on";
        EXPECT_EQ(steps[1].Day.Injured, 0u);
        EXPECT_EQ(steps[1].Leaving, G::Departure::Injured);
        EXPECT_EQ(steps[2].Act, G::Activity::Waiting);
        EXPECT_EQ(steps[2].Where, A::Pack(A::Places::kStop));
        EXPECT_EQ(steps[3].Act, G::Activity::Travelling);
        EXPECT_EQ(steps[4].Act, G::Activity::Departed);
        EXPECT_GE(guests.LeftToday[static_cast<u32>(G::Departure::Injured)], 1u);
    }

    TEST(KestrelArrival, ASaveOnTheWayInAndOnTheWayOutGoesOnTheSame)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        auto& scene = *resort.World;
        u32 totalWalking = 0;
        // 08:32: the 08:35 inbound coach is on the road (entered 08:30) and villagers are walking.
        // Then the first coach from noon on that has left with somebody in it.
        const auto rides = [&](const G::Guest& guest)
        { return guest.Act == G::Activity::Travelling && guest.About == G::Errand::Coach; };
        for (const bool out : { false, true })
        {
            SCOPED_TRACE(out ? "out" : "in");
            u64 when = out ? At(12) : At(8, 32);
            ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, when));
            for (; out && when < At(18) && std::ranges::none_of(G::Find(scene)->Present, rides); when += 60)
                ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, when + 60));
            const auto& guests = *G::Find(scene);
            const auto census = G::CensusOf(guests);
            ASSERT_GT(census.OnTheWay, 0u);
            EXPECT_EQ(census.OnTheWay, G::CountGuests(guests).OnTheWay);
            u32 travelling = 0, walking = 0;
            for (const auto& guest : guests.Present)
            {
                travelling += guest.Act == G::Activity::Travelling;
                walking += guest.Act == G::Activity::Walking;
            }
            ASSERT_GT(travelling, 0u) << "checkpoint must exercise a moving coach";
            totalWalking += walking;
            auto restored = Scene::Create();
            restored->SetRenderingEnabled(false);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(scene)));
            ASSERT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(scene));
            Clock::Find(*restored)->StepBudgetMicroseconds = 0;
            ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(*restored, when + 40 * 60));
            ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, when + 40 * 60));
            EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(scene));
        }
        EXPECT_GT(totalWalking, 0u) << "checkpoints must also exercise a guest walking";
    }

    // The first minute after a load already knows that guests decide to come before the lifts open.
    TEST(KestrelArrival, ASaveFromBeforeTheFirstGuestDecidesGoesOnTheSame)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        auto& scene = *resort.World;
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, At(7, 45)));
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(scene)));
        Clock::Find(*restored)->StepBudgetMicroseconds = 0;
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(*restored, At(8, 20)));
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, At(8, 20)));
        EXPECT_GT(G::CensusOf(*G::Find(scene)).OnTheWay, 0u);
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(scene));
    }

    // The lift can be built away under those who wait for it to open: they walk home, and nobody fetches them.
    TEST(KestrelArrival, WhoeverWaitsAtALiftThatGoesTurnsBackOnFoot)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        auto& scene = *resort.World;
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, At(8, 28)));
        std::vector<u64> waiting;
        for (const auto& guest : G::Find(scene)->Present)
        {
            if (guest.About == G::Errand::Opening)
                waiting.push_back(guest.Id);
        }
        ASSERT_FALSE(waiting.empty());
        // The piste first: it ends at the lift.
        const auto& records = Construction::Find(scene)->Records;
        for (const u64 object : { records[1].Id, records[0].Id })
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Construction::kDemolish, Construction::ObjectCommand{ object }));
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, At(8, 31)));
        for (const u64 id : waiting)
        {
            const auto* guest = Known(scene, id);
            ASSERT_TRUE(guest);
            EXPECT_EQ(guest->Act, G::Activity::Walking) << id << " does " << static_cast<u32>(guest->Act) << ", errand " << static_cast<u32>(guest->About);
            EXPECT_EQ(guest->Leaving, G::Departure::NoTerrain) << id;
        }
    }

    // ── The picture ─────────────────────────────────────────────────────────

    // Two coaches full of people stand about in pairs, in threes and alone, and no skis on their shoulders cross; nobody in the
    // sign or the coaches' way, and nobody moves when others come and go. Twelve full coaches still find room.
    TEST(KestrelArrival, EverybodyAtTheStopHasRoomForTheSkis)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        GC::ProxyWorld world;
        GC::Refresh(*resort.World, world);
        const CalendarConfig config = Clock::ConfigOf(*Clock::Find(*resort.World));
        KestrelGuestsComponent guests;
        const auto come = [&](u64 first, u32 count, u64 step)
        {
            for (u32 i = 0; i < count; ++i)
            {
                G::Guest guest;
                guest.Id = Lifts::kGuestRiderBit | (first + i * step);
                guest.Act = G::Activity::Waiting;
                guest.About = G::Errand::Coach;
                guest.Where = A::Pack(A::Places::kStop);
                guest.Destination = At(16, 40);
                guest.Since = At(16, 0);
                guest.WakeAt = At(16, 40);
                guests.Present.Add(guest);
            }
        };
        const auto stand = [&]
        {
            ValleyVisuals::GiveSpots(world.Valley, &guests);
            std::map<u64, ValleyVisuals::Spot> places;
            for (const auto& guest : guests.Present)
            {
                const auto figure = ValleyVisuals::Person(world.Valley, guest, static_cast<f64>(At(16, 10)), { .From = static_cast<f64>(guest.Since), .AtOnce = true, .Calendar = config });
                if (figure)
                    places.emplace(guest.Id, figure->At);
            }
            return places;
        };
        // How near two of them stand, and how near anybody's skis come to another's: on the right shoulder, 1.2 m back and
        // 0.7 m ahead (StandWithSkis). Sampled every 5 cm.
        const auto closest = [&](const std::map<u64, ValleyVisuals::Spot>& places)
        {
            const auto along = [](const ValleyVisuals::Spot& spot)
            {
                std::vector<glm::vec2> points;
                const glm::vec2 at(spot.Position.x, spot.Position.z), ahead(std::sin(spot.Yaw), std::cos(spot.Yaw)), right(-ahead.y, ahead.x);
                for (f32 z = -1.2f; z <= 0.71f; z += 0.05f)
                    points.push_back(at + 0.22f * right + z * ahead);
                return points;
            };
            std::pair least{ std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max() };
            for (auto a = places.begin(); a != places.end(); ++a)
            {
                EXPECT_GT(glm::distance(glm::vec2(a->second.Position.x, a->second.Position.z), glm::vec2(world.Valley.Circle.x, world.Valley.Circle.z)), 14.0f);
                for (auto b = std::next(a); b != places.end(); ++b)
                {
                    const f32 away = glm::distance(a->second.Position, b->second.Position);
                    least.first = std::min(least.first, away);
                    if (away > 3.5f)
                        continue;
                    for (const glm::vec2 one : along(a->second))
                        for (const glm::vec2 other : along(b->second))
                            least.second = std::min(least.second, glm::distance(one, other));
                }
            }
            return least;
        };
        come(1'000, 29, 1);
        come(5'003, 29, 251);
        const auto first = stand();
        ASSERT_EQ(first.size(), 58u);
        EXPECT_GT(closest(first).first, 1.5f);
        EXPECT_GT(closest(first).second, 0.35f) << "no skis cross";
        // They stand as people do who wait: some turned to each other, the others mostly to the coach, no rows.
        u32 talk = 0, look = 0, alone = 0;
        std::vector<f32> nearest;
        for (const auto& [id, spot] : first)
        {
            f32 least = std::numeric_limits<f32>::max();
            bool faced = false;
            for (const auto& [other, there] : first)
            {
                if (other == id)
                    continue;
                const glm::vec3 to = there.Position - spot.Position;
                least = std::min(least, glm::length(to));
                faced |= glm::length(to) < 1.8f && std::cos(std::atan2(to.x, to.z) - spot.Yaw) > 0.8f;
            }
            nearest.push_back(least);
            talk += faced ? 1 : 0;
            if (faced)
                continue;
            ++alone;
            const glm::vec3 to = world.Valley.Circle - spot.Position;
            look += std::cos(std::atan2(to.x, to.z) - spot.Yaw) > 0.3f ? 1 : 0;
        }
        EXPECT_GE(talk, 12u) << "pairs and threes";
        EXPECT_GE(alone, 12u);
        EXPECT_GT(2 * look, alone) << "most of the others look to the coach";
        std::ranges::sort(nearest);
        EXPECT_GT(nearest[nearest.size() * 9 / 10] - nearest[nearest.size() / 10], 0.6f) << "not all as far apart";

        while (guests.Present.Num() > 40)
            guests.Present.RemoveAt(0);
        come(90'000, 30, 7);
        const auto then = stand();
        ASSERT_EQ(then.size(), 70u);
        EXPECT_GT(closest(then).first, 1.5f);
        EXPECT_GT(closest(then).second, 0.35f);
        for (const auto& [id, place] : then)
        {
            if (const auto before = first.find(id); before != first.end())
                EXPECT_LT(glm::distance(before->second.Position, place.Position), 0.001f);
        }

        come(200'000, 278, 3);
        const auto many = stand();
        ASSERT_EQ(many.size(), 348u);
        EXPECT_GT(closest(many).first, 0.85f);
        EXPECT_GT(closest(many).second, 0.05f);

        // Who left with a coach, or is still on the road in one, has none; the records stay for the day.
        for (i32 i = 0; i < guests.Present.Num(); ++i)
            guests.Present[i].Act = i % 2 ? G::Activity::Departed : G::Activity::Travelling;
        stand();
        EXPECT_TRUE(world.Valley.StandsOn.empty());
    }

    // Whoever comes to the stop in the last seconds and has a seat in the last of ten coaches gets into the front
    // one instead, from its place on the stop. It is not suddenly beside the coach. And how skis are carried.
    TEST(KestrelArrival, WhoeverIsLateTakesTheFrontCoachAndSkisAreCarriedToTheLift)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        auto& scene = *resort.World;
        GC::ProxyWorld world;
        GC::Refresh(scene, world);
        const CalendarConfig config = Clock::ConfigOf(*Clock::Find(scene));
        const auto run = A::NextLeaving(At(16, 40), config);
        ASSERT_TRUE(run);
        KestrelGuestsComponent guests;
        guests.Coaches.Add(G::CoachRun{ run->At, 0, 290, 10 });
        G::Guest guest;
        guest.Id = Lifts::kGuestRiderBit | 1'000;
        while (guest.Id % 10 != 9) // its seat is in the last coach
            ++guest.Id;
        guest.Act = G::Activity::Waiting;
        guest.About = G::Errand::Coach;
        guest.Where = A::Pack(A::Places::kStop);
        guest.Destination = run->At;
        guest.Since = run->Leaves - A::Tuning::kBoardSeconds;
        guest.WakeAt = run->Leaves;
        TArray<ValleyVisuals::Coach> coaches;
        std::optional<glm::vec3> before;
        f32 farthest = 0.0f, goes = 0.0f;
        for (f64 now = static_cast<f64>(guest.Since); now < static_cast<f64>(run->Leaves); now += 0.1)
        {
            ValleyVisuals::PlaceCoaches(world.Valley, &guests, config, now, coaches);
            ASSERT_EQ(coaches.Num(), 10);
            const auto figure = ValleyVisuals::Person(world.Valley, guest, now, { .From = static_cast<f64>(guest.Since), .AtOnce = true, .Coaches = std::span<const ValleyVisuals::Coach>(coaches.GetData(), static_cast<sizet>(coaches.Num())), .Calendar = config });
            if (!figure)
                break;
            if (before)
            {
                farthest = std::max(farthest, glm::distance(*before, figure->At.Position));
                goes += glm::distance(*before, figure->At.Position);
            }
            before = figure->At.Position;
        }
        ASSERT_TRUE(before);
        EXPECT_GT(goes, 12.0f);
        EXPECT_LT(farthest, 0.35f) << "in a tenth of a second";
        EXPECT_LT(glm::distance(*before, coaches[0].At.Position), 6.0f) << "gets in";

        // The owner's order (#2209): out of the coach on foot, the skis from its back onto the shoulder, carried to
        // the lift, and put on there. In the evening the same backwards.
        using ValleyVisuals::Look;
        const auto looks = [&](const G::Guest& who, const std::optional<ValleyVisuals::Spot>& station)
        {
            std::vector<Look> order;
            for (f64 now = static_cast<f64>(who.Since); now < static_cast<f64>(who.WakeAt); now += 0.1)
            {
                ValleyVisuals::PlaceCoaches(world.Valley, &guests, config, now, coaches);
                const auto figure = ValleyVisuals::Person(world.Valley, who, now, { .From = static_cast<f64>(who.Since), .AtOnce = true, .Coaches = std::span<const ValleyVisuals::Coach>(coaches.GetData(), static_cast<sizet>(coaches.Num())), .Calendar = config, .Station = station });
                if (figure && (order.empty() || order.back() != figure->Pose))
                    order.push_back(figure->Pose);
            }
            return order;
        };
        const auto morning = A::RunAt(At(8, 35), config);
        ASSERT_TRUE(morning);
        guests.Coaches.Reset();
        guests.Coaches.Add(G::CoachRun{ morning->At, 29, 0, 1 });
        G::Guest arrives = guest;
        arrives.About = G::Errand::Skis;
        arrives.Destination = 0;
        arrives.Since = morning->At + 20;
        arrives.WakeAt = arrives.Since + A::Tuning::kSkisSeconds;
        EXPECT_EQ(looks(arrives, std::nullopt), (std::vector{ Look::OnFoot, Look::TakeSkis, Look::Walk, Look::Carry }));

        arrives.Act = G::Activity::Walking;
        arrives.About = G::Errand::Station;
        arrives.Home = resort.Bottom;
        const auto station = PisteNetwork::Find(scene)->GetNodes().at(resort.Bottom).Position;
        arrives.Destination = A::Pack(station);
        arrives.Since = arrives.WakeAt;
        arrives.WakeAt = arrives.Since + *A::WalkSeconds(*world.Valley.Valley, A::Places::kStop, station);
        ValleyVisuals::LayWay(scene, world.Valley, arrives);
        const glm::vec2 lift = glm::vec2(static_cast<f32>(station.X), static_cast<f32>(station.Z)) * 0.01f;
        const ValleyVisuals::Spot there{ { lift.x, world.Valley.Platform.Position.y, lift.y }, 0.0f };
        const auto in = looks(arrives, there);
        ASSERT_GE(in.size(), 2u);
        EXPECT_EQ(in.back(), Look::PutOnSkis);
        EXPECT_TRUE(std::ranges::find(in, Look::Stand) == in.end() && std::ranges::find(in, Look::Walk) != in.end()) << "carries them all the way";

        // Where the way is left for the own place, the walk goes on: no hop, though the way bends in its last metre and
        // a half, and whoever it is walks beside it.
        {
            auto& way = world.Valley.Ways.at({ arrives.Where, arrives.Destination });
            const glm::vec3 end = way.Points.Last();
            const auto laid = way;
            way = {};
            for (const glm::vec2 back : { glm::vec2(40.0f, 1.5f), glm::vec2(0.0f, 1.5f), glm::vec2(0.0f, 0.0f) })
                way.Add(end - glm::vec3(back.x, 0.0f, back.y));
            const ValleyVisuals::Spot beyond{ { end.x, end.y, end.z + 8.0f }, 0.0f };
            for (u64 id = 0; id < 20; ++id)
            {
                G::Guest who = arrives;
                who.Id += id;
                std::optional<ValleyVisuals::Figure> last;
                f32 hop = 0.0f;
                for (f64 now = static_cast<f64>(who.Since); now < static_cast<f64>(who.WakeAt); now += 0.01)
                {
                    const auto figure = ValleyVisuals::Person(world.Valley, who, now, { .From = static_cast<f64>(who.Since), .AtOnce = true, .Calendar = config, .Station = beyond });
                    ASSERT_TRUE(figure);
                    if (figure->Pose != Look::Walk)
                    {
                        last.reset();
                        continue;
                    }
                    if (last && figure->Left < 12.0f)
                        hop = std::max(hop, glm::distance(last->At.Position, figure->At.Position));
                    last = figure;
                }
                EXPECT_GT(hop, 0.0f);
                EXPECT_LT(hop, 0.1f) << "guest " << id << ", in a hundredth of a second";
            }
            way = laid;
        }

        std::swap(arrives.Where, arrives.Destination);
        arrives.About = G::Errand::Home;
        ValleyVisuals::LayWay(scene, world.Valley, arrives);
        const auto home = looks(arrives, there);
        ASSERT_GE(home.size(), 2u);
        EXPECT_EQ(home.front(), Look::PutOnSkis) << "backwards: off";
        EXPECT_TRUE(std::ranges::find(home, Look::Stand) == home.end());

        guests.Coaches.Reset();
        guests.Coaches.Add(G::CoachRun{ run->At, 0, 29, 1 });
        G::Guest leaves = guest;
        leaves.Since = run->At;
        EXPECT_EQ(looks(leaves, std::nullopt), (std::vector{ Look::Carry, Look::Walk, Look::TakeSkis, Look::OnFoot }));
    }

    // On a quiet day nobody waits at the lift: whoever walks up to it takes the next carrier from the place where the
    // skis were put on, and does not jump part of the way there.
    TEST(KestrelArrival, WhoeverWalksUpToAnEmptyLiftSkisOnToTheCarrier)
    {
        constexpr f32 kStep = 0.1f;
        u32 watched = 0;
        f32 unseen = 0.0f; // control: the longest step of somebody the picture takes for new at the lift
        // Who would jump depends on when the next carrier comes: watched until one would have, three at least.
        const auto enough = [&]
        { return watched >= 12 || (watched >= 3 && unseen > GC::kWatchMetresPerSecond * kStep); };
        // The dearer the pass, the fewer come: about 90 on this day. Two prices, should the demand change a little.
        for (const i64 price : { 1'700, 1'850 })
        {
            if (enough())
                break;
            SCOPED_TRACE(std::format("day pass {}", price));
            Resort resort;
            ASSERT_NO_FATAL_FAILURE(resort.Open());
            auto& scene = *resort.World;
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Economy::kSetPassPriceCommand, Economy::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), price }));
            // Somebody who gets there within the next minute, with nobody at the lift.
            const auto next = [&]() -> const G::Guest*
            {
                // Looked up each time: the scene moves its components.
                const auto* lifts = Lifts::Find(std::as_const(scene));
                const auto* guests = G::Find(std::as_const(scene));
                if (!guests || !lifts || lifts->Operated.IsEmpty() || lifts->Operated[0].QueueLength() != 0)
                    return nullptr;
                for (const auto& guest : guests->Present)
                {
                    if (guest.Act == G::Activity::Walking && guest.About == G::Errand::Station && guest.WakeAt > Clock::Now(scene) + 5 && guest.WakeAt <= Clock::Now(scene) + 65)
                        return &guest;
                }
                return nullptr;
            };
            for (u64 when = At(9, 1); !enough() && when < At(16); when = Clock::Now(scene) / 60 * 60 + 60)
            {
                ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, when));
                const auto* found = next();
                if (!found)
                    continue;
                const u64 id = found->Id, arrives = found->WakeAt;
                SCOPED_TRACE(std::format("guest {} at {}", id & ~Lifts::kGuestRiderBit, arrives));
                ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
                GC::ProxyWorld world;
                world.Watching = true;
                world.Cableways.Joining = &world.Ahead.Joining;
                world.Cableways.ForecastSeconds = 20.0;
                std::array<GC::BodyClips, GC::kMaxBodies> clips{};
                for (auto& body : clips)
                    body.Duration.fill(1.0f);
                GC::Frame previous, frame, previousNew, asNew;
                std::optional<glm::vec3> before, beforeNew;
                bool queued = false;
                f32 longest = 0.0f;
                for (u32 i = 0; i < 4'000 && GC::PresentationSeconds(scene) < static_cast<f64>(arrives + 100); ++i) // past the end of its tick
                {
                    scene.OnUpdateRuntime(Timestep{ kStep });
                    const f64 now = GC::PresentationSeconds(scene);
                    LookAhead::Refresh(scene, world.Ahead);
                    LiftVisuals::Present(scene, world.Cableways, now, false);
                    GC::Refresh(scene, world);
                    (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previous, frame);
                    const auto placeIn = [&](const GC::Frame& shown) -> std::optional<glm::vec3>
                    {
                        for (const auto& body : shown.Members)
                        {
                            for (const auto& member : body)
                            {
                                if (member.StableID == (id & ~Lifts::kGuestRiderBit))
                                    return scene.RebasedToAbsolute(glm::vec3(member.Transform[3]));
                            }
                        }
                        return std::nullopt;
                    };
                    const auto at = placeIn(frame);
                    // The same instant once more, as it was before Came::Walked.
                    std::vector<LookAhead::Came*> walked;
                    if (const auto arrival = world.Ahead.Arrivals.find(id); arrival != world.Ahead.Arrivals.end() && arrival->second.From == LookAhead::Came::Walked)
                        walked.push_back(&arrival->second.From);
                    for (auto& act : world.Ahead.Acts)
                    {
                        if (act.After.Id == id && act.From == LookAhead::Came::Walked)
                            walked.push_back(&act.From);
                    }
                    for (auto* came : walked)
                        *came = LookAhead::Came::Other;
                    (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previousNew, asNew);
                    for (auto* came : walked)
                        *came = LookAhead::Came::Walked;
                    const auto there = placeIn(asNew);
                    if (there && beforeNew)
                        longest = std::max(longest, glm::distance(*there, *beforeNew));
                    beforeNew = there;
                    std::swap(previousNew, asNew);
                    ASSERT_TRUE(at) << "gone at " << now;
                    if (before)
                        ASSERT_LT(glm::distance(*at, *before), GC::kWatchMetresPerSecond * kStep) << "jumps at " << now << DoesWhat(scene, world, id & ~Lifts::kGuestRiderBit);
                    before = at;
                    const auto* guest = Known(scene, id);
                    queued |= guest && guest->Act == G::Activity::WithLift;
                    std::swap(previous, frame);
                }
                EXPECT_TRUE(queued) << "control: it took the lift";
                ++watched;
                unseen = std::max(unseen, longest);
                std::cout << "[Arrival] guest " << (id & ~Lifts::kGuestRiderBit) << " at " << arrives << ": taken for new, a step of " << longest << " m\n";
                ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 }));
            }
            const auto* came = G::Find(std::as_const(scene));
            std::cout << "[Arrival] day pass " << price << ": " << (came ? came->Present.Num() : 0) << " guests, " << watched << " watched at an empty lift\n";
        }
        EXPECT_GE(watched, 3u) << "control: somebody walked up to an empty lift";
        EXPECT_GT(unseen, GC::kWatchMetresPerSecond * kStep) << "control: they jump when the picture takes them for new";
    }

    // Whoever lives in the village goes in and out by the door of their house, in the morning and in the evening:
    // not through a wall, not over the bench before it, nor through a neighbour's house.
    TEST(KestrelArrival, EverybodyUsesTheDoorOfTheirHouse)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        auto& scene = *resort.World;
        GC::ProxyWorld world;
        GC::Refresh(scene, world);
        ASSERT_EQ(world.Valley.Doors.Num(), static_cast<i32>(A::Places::kHouses.size()));
        const CalendarConfig config = Clock::ConfigOf(*Clock::Find(scene));
        // Walls and benches by the models' builders (build_farmhouse.py, build_gasthof.py), told apart by how the door
        // stands to the house: X to the house's left, Z ahead.
        struct Box
        {
            glm::vec2 Low{ 0.0f }, High{ 0.0f };
            [[nodiscard]] bool Has(glm::vec2 at) const
            {
                return at.x > Low.x && at.x < High.x && at.y > Low.y && at.y < High.y;
            }
        };
        struct Model
        {
            const char* Name;
            glm::vec2 Door;
            Box Walls;
            std::vector<Box> Before; // benches and the garden's fence
        };
        const std::array<Model, 4> models{ {
            { "log house", { 4.10f, 2.19f }, { { -4.1f, -3.9f }, { 4.1f, 3.7f } }, { { { 4.1f, -2.65f }, { 4.6f, -0.65f } } } },
            { "rendered house", { -2.84f, 4.40f }, { { -4.5f, -5.8f }, { 4.5f, 4.4f } }, { { { -1.78f, 4.4f }, { -0.03f, 4.9f } }, { { 0.45f, 4.4f }, { 4.75f, 6.3f } } } },
            { "house with barn", { -1.46f, 6.45f }, { { -4.3f, -7.15f }, { 4.3f, 6.45f } }, { { { -0.3f, 6.45f }, { 1.7f, 6.95f } } } },
            { "inn", { 0.0f, 4.95f }, { { -7.2f, -6.05f }, { 7.2f, 4.95f } }, { { { -5.25f, 4.95f }, { -3.05f, 5.5f } }, { { 2.95f, 4.95f }, { 5.15f, 5.5f } } } },
        } };
        const auto own = [&](sizet house, const glm::vec3& at)
        {
            const auto& place = A::Places::kHouses[house];
            const f32 yaw = static_cast<f32>(place.Yaw) * 0.001f;
            const glm::vec2 off = glm::vec2(at.x, at.z) - glm::vec2(static_cast<f32>(place.At.X), static_cast<f32>(place.At.Z)) * 0.01f;
            return glm::vec2(glm::dot(off, glm::vec2(std::cos(yaw), -std::sin(yaw))), glm::dot(off, glm::vec2(std::sin(yaw), std::cos(yaw))));
        };
        std::array<const Model*, A::Places::kHouses.size()> stands{};
        std::set<std::string_view> seen;
        for (sizet i = 0; i < stands.size(); ++i)
        {
            const glm::vec2 door = own(i, world.Valley.Doors[static_cast<i32>(i)].Threshold);
            const auto found = std::ranges::find_if(models, [&](const Model& model)
                                                    { return glm::distance(model.Door, door) < 0.02f; });
            ASSERT_NE(found, models.end()) << "house " << i << " has its door at " << door.x << ", " << door.y;
            stands[i] = &*found;
            seen.insert(found->Name);
        }
        EXPECT_EQ(seen.size(), models.size()) << "control: every model stands in the village";

        const u64 stop = A::Pack(A::Places::kStop), lift = A::Pack(PisteNetwork::Find(scene)->GetNodes().at(resort.Bottom).Position);
        for (sizet house = 0; house < stands.size(); ++house)
        {
            const u64 home = A::Pack(A::Places::kHouses[house].At);
            const auto& door = world.Valley.Doors[static_cast<i32>(house)];
            for (const u64 other : { lift, stop })
            {
                for (const bool leaves : { true, false })
                {
                    for (u64 serial = 1; serial <= 10; ++serial)
                    {
                        SCOPED_TRACE(std::format("{} {}, {} {}, guest {}", stands[house]->Name, house, leaves ? "leaves for" : "comes from", other == lift ? "the lift" : "the stop", serial));
                        G::Guest guest;
                        guest.Id = Lifts::kGuestRiderBit | (serial * 77);
                        guest.Act = G::Activity::Walking;
                        guest.About = leaves ? G::Errand::Station : G::Errand::Home;
                        guest.Where = leaves ? home : other;
                        guest.Destination = leaves ? other : home;
                        guest.Since = 1'000;
                        const auto takes = A::WalkSeconds(*world.Valley.Valley, A::Unpack(guest.Where), A::Unpack(guest.Destination));
                        ASSERT_TRUE(takes);
                        guest.WakeAt = guest.Since + *takes;
                        ValleyVisuals::LayWay(scene, world.Valley, guest);
                        std::optional<glm::vec3> first, last;
                        f32 longest = 0.0f;
                        for (f64 now = 1'000.0; now <= static_cast<f64>(guest.WakeAt); now += 0.05)
                        {
                            const auto figure = ValleyVisuals::Person(world.Valley, guest, now, { .From = 1'000.0, .AtOnce = true, .Calendar = config });
                            if (!figure)
                                continue;
                            const glm::vec3& at = figure->At.Position;
                            if (last)
                                longest = std::max(longest, glm::distance(at, *last));
                            if (!first)
                                first = at;
                            last = at;
                            const bool inDoor = glm::distance(glm::vec2(at.x, at.z), glm::vec2(door.Threshold.x, door.Threshold.z)) < 0.6f;
                            for (sizet each = 0; each < stands.size(); ++each)
                            {
                                const glm::vec2 there = own(each, at);
                                ASSERT_FALSE(stands[each]->Walls.Has(there) && !(each == house && inDoor)) << "in the walls of house " << each << " at " << there.x << ", " << there.y;
                                for (const Box& box : stands[each]->Before)
                                    ASSERT_FALSE(box.Has(there)) << "over a bench or a fence of house " << each << " at " << there.x << ", " << there.y;
                            }
                        }
                        ASSERT_TRUE(first && last);
                        EXPECT_LT(glm::distance(leaves ? *first : *last, door.Threshold), 0.4f) << "at the door";
                        EXPECT_LT(longest, 0.3f) << "in a twentieth of a second";
                    }
                }
            }
        }
    }

    // The valley is built with snow where snow lies, and does not flicker at the limit: a new game begins on a green
    // meadow in November.
    TEST(KestrelArrival, RoadAndRoofsHaveSnowWhereItLies)
    {
        using ValleyVisuals::ShowsSnow;
        EXPECT_FALSE(ShowsSnow(0.0f, false, true)) << "a new game in November";
        EXPECT_TRUE(ShowsSnow(0.6f, false, false)) << "a loaded one in January";
        bool snow = false;
        std::vector<f32> turns;
        const std::array depths{ 0.0f, 0.01f, 0.03f, 0.049f, 0.051f, 0.045f, 0.03f, 0.021f, 0.051f, 0.021f, 0.019f, 0.03f, 0.049f, 0.03f, 0.2f };
        for (const f32 depth : depths)
        {
            const bool now = ShowsSnow(depth, true, snow);
            if (now != snow)
                turns.push_back(depth);
            snow = now;
        }
        EXPECT_EQ(turns, (std::vector{ 0.051f, 0.019f, 0.2f }));
    }

    // The skis are on the roof when they have been put up there: at the coach that stands five minutes and at the last
    // ones of the evening, which wait for forty.
    TEST(KestrelArrival, TheRoofFillsWhilePeopleGetIn)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        GC::ProxyWorld world;
        GC::Refresh(*resort.World, world);
        const CalendarConfig config = Clock::ConfigOf(*Clock::Find(*resort.World));
        u64 longest = 0;
        for (const u64 at : { At(14, 35), At(16, 35) })
        {
            SCOPED_TRACE(at);
            const auto run = A::RunAt(at, config);
            ASSERT_TRUE(run);
            longest = std::max(longest, run->Leaves - run->At);
            KestrelGuestsComponent guests;
            guests.Coaches.Add(G::CoachRun{ run->At, 0, 58, 2 });
            const auto load = [&](f64 now)
            {
                TArray<ValleyVisuals::Coach> coaches;
                ValleyVisuals::PlaceCoaches(world.Valley, &guests, config, now, coaches);
                const auto found = std::ranges::find(coaches, run->At, &ValleyVisuals::Coach::Run);
                return found != coaches.end() ? found->Load : -1.0f;
            };
            const auto from = static_cast<f64>(run->At);
            EXPECT_LE(std::abs(load(from + 70.0)), 0.0f) << "nobody gets in yet";
            EXPECT_GT(load(from + 115.0), 0.12f) << "the first skis are up";
            EXPECT_GT(load(from + 210.0), 0.69f) << "most people are in";
            EXPECT_GT(load(static_cast<f64>(run->Leaves) - 20.0), 0.99f) << "it leaves with a full roof";
            f32 before = 0.0f;
            for (f64 now = from + 70.0; now < static_cast<f64>(run->Leaves); now += 5.0)
            {
                EXPECT_GE(load(now), before - 1e-5f);
                before = load(now);
            }
        }
        EXPECT_GE(longest, 30u * 60) << "control: one of them is the evening's";
    }

    // Where a guest stands is looked for once and kept until something is built (ProxyWorld::Standing): the crowd must be
    // the same, to the last bit, as when it is worked out for every guest in every frame.
    TEST(KestrelArrival, RememberedPlacesDrawTheSameCrowd)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open(/*withPatrol=*/true));
        auto& scene = *resort.World;
        const auto same = [](const GC::Frame& a, const GC::Frame& b)
        {
            for (sizet body = 0; body < a.Members.size(); ++body)
            {
                if (a.Members[body].Num() != b.Members[body].Num())
                    return false;
                for (i32 i = 0; i < a.Members[body].Num(); ++i)
                {
                    const auto &one = a.Members[body][i], &other = b.Members[body][i];
                    if (one.StableID != other.StableID || std::memcmp(&one.Transform, &other.Transform, sizeof(one.Transform)) != 0)
                        return false;
                }
            }
            return true;
        };
        for (const bool watching : { true, false })
        {
            SCOPED_TRACE(watching ? "watch speed" : "other speeds");
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 }));
            ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, watching ? At(10) : At(12)));
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
            GC::ProxyWorld world;
            world.Watching = watching;
            world.Cableways.Joining = &world.Ahead.Joining;
            world.Cableways.ForecastSeconds = 20.0;
            std::array<GC::BodyClips, GC::kMaxBodies> clips{};
            for (auto& body : clips)
                body.Duration.fill(1.0f);
            GC::Frame previous, frame, workedOut;
            for (u32 i = 0; i < 600; ++i)
            {
                scene.OnUpdateRuntime(Timestep{ 0.2f });
                const f64 now = GC::PresentationSeconds(scene);
                if (watching)
                    LookAhead::Refresh(scene, world.Ahead);
                LiftVisuals::Present(scene, world.Cableways, now, false);
                GC::Refresh(scene, world);
                (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previous, frame);
                const auto kept = std::exchange(world.Standing, std::vector<GC::Settled>(world.Standing.size()));
                (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previous, workedOut);
                world.Standing = kept;
                ASSERT_TRUE(same(frame, workedOut)) << "at " << now;
                std::swap(previous, frame);
            }
            EXPECT_GT(std::ranges::count_if(world.Standing, [](const GC::Settled& settled)
                                            { return settled.Stop.has_value(); }),
                      20)
                << "control: guests stopped by a station";

            // Kept wrong on purpose: the crowd shows it, and it is gone as soon as the stations are read again.
            for (auto& settled : world.Standing)
                settled.Beside.Offset += glm::vec2(5.0f, 0.0f);
            const f64 now = GC::PresentationSeconds(scene);
            const auto kept = std::exchange(world.Standing, std::vector<GC::Settled>(world.Standing.size()));
            (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previous, workedOut);
            world.Standing = kept;
            (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previous, frame);
            EXPECT_FALSE(same(frame, workedOut)) << "control: the kept places are used";
            world.NetworkRevision = ~0ull;
            GC::Refresh(scene, world);
            (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previous, frame);
            // Not the places of before: who stands with whom is settled anew with the stations.
            std::ranges::fill(world.Standing, GC::Settled{});
            (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previous, workedOut);
            EXPECT_TRUE(same(frame, workedOut)) << "kept after the network changed";
        }
    }

    // Acceptance: never on or off the screen in one frame. At the watch speed, over the
    // coach in the morning and one in the afternoon, whoever is drawn for the first time or the last is at
    // a coach's door, in a house or in a hut, and nobody jumps in between.
    // The resort has a ski patrol, as every new game has. A lab without one may move somebody who
    // is hurt on a run of a few seconds from where they fell to the run's end (guests.md).
    TEST(KestrelArrival, NobodyAppearsOrVanishesInTheOpen)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open(/*withPatrol=*/true));
        auto& scene = *resort.World;
        constexpr f32 kStep = 0.2f;
        u32 appeared = 0, vanished = 0, coaches = 0;
        for (const auto& [from, to] : { std::pair{ At(8, 30), At(8, 52) }, std::pair{ At(14, 28), At(14, 50) } })
        {
            SCOPED_TRACE(from);
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 }));
            ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, from));
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
            GC::ProxyWorld world;
            world.Watching = true;
            world.Cableways.Joining = &world.Ahead.Joining;
            world.Cableways.ForecastSeconds = 20.0;
            std::array<GC::BodyClips, GC::kMaxBodies> clips{};
            for (auto& body : clips)
                body.Duration.fill(1.0f);
            GC::Frame previous, frame;
            std::map<u64, glm::vec3> before;
            std::map<u64, glm::vec3> coachesBefore;
            bool first = true;
            for (u32 i = 0; i < 20'000 && Clock::Now(scene) < to; ++i)
            {
                scene.OnUpdateRuntime(Timestep{ kStep });
                const f64 now = GC::PresentationSeconds(scene);
                LookAhead::Refresh(scene, world.Ahead);
                LiftVisuals::Present(scene, world.Cableways, now, false);
                GC::Refresh(scene, world);
                (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previous, frame);
                std::map<u64, glm::vec3> places;
                for (const auto& body : frame.Members)
                {
                    for (const auto& member : body)
                    {
                        if (member.StableID < GC::kAttendantIds)
                            places.emplace(member.StableID, scene.RebasedToAbsolute(glm::vec3(member.Transform[3])));
                    }
                }
                const auto hidden = [&](const glm::vec3& at)
                {
                    for (const auto& coach : frame.Coaches)
                    {
                        if (glm::distance(at, coach.At.Position) < 5.0f)
                            return true;
                    }
                    for (const auto& door : world.Valley.Doors)
                    {
                        if (glm::distance(at, door.Threshold) < 1.2f)
                            return true;
                    }
                    return false;
                };
                for (const auto& [id, at] : places)
                {
                    for (const auto& coach : frame.Coaches)
                    {
                        const glm::vec2 away(at.x - coach.At.Position.x, at.z - coach.At.Position.z), ahead(std::sin(coach.At.Yaw), std::cos(coach.At.Yaw));
                        const f32 along = glm::dot(away, ahead), left = glm::dot(away, glm::vec2(ahead.y, -ahead.x));
                        const bool door = left < 0.0f && std::abs(along - 2.1f) < 1.2f;
                        EXPECT_FALSE(std::abs(left) < 0.95f && std::abs(along) < 4.0f && !door) << "guest " << id << " walks through coach " << coach.Index << " at " << now;
                    }
                    const auto was = before.find(id);
                    if (was != before.end())
                        EXPECT_LT(glm::distance(at, was->second), GC::kWatchMetresPerSecond * kStep) << "guest " << id << " jumps at " << now << DoesWhat(scene, world, id);
                    else if (!first)
                    {
                        ++appeared;
                        EXPECT_TRUE(hidden(at)) << "guest " << id << " appears at " << at.x << ", " << at.z << " at " << now;
                    }
                }
                for (const auto& [id, at] : before)
                {
                    if (places.contains(id))
                        continue;
                    ++vanished;
                    EXPECT_TRUE(hidden(at)) << "guest " << id << " vanishes at " << at.x << ", " << at.z << " at " << now;
                }
                // The coaches themselves come out of the gallery and go back into it.
                std::map<u64, glm::vec3> shown;
                for (const auto& coach : frame.Coaches)
                {
                    if (!coach.Hidden)
                        shown.emplace(coach.Run * 16 + coach.Index, coach.At.Position);
                }
                const auto inGallery = [&](const glm::vec3& at)
                { return glm::distance(at, world.Valley.Road.At(0.0f).Position) < 24.0f; };
                for (const auto& [id, at] : shown)
                {
                    if (!coachesBefore.contains(id) && !first)
                    {
                        ++coaches;
                        EXPECT_TRUE(inGallery(at)) << "a coach appears at " << at.x << ", " << at.z;
                    }
                }
                for (const auto& [id, at] : coachesBefore)
                    EXPECT_TRUE(shown.contains(id) || inGallery(at)) << "a coach vanishes at " << at.x << ", " << at.z;
                coachesBefore = std::move(shown);
                before = std::move(places);
                std::swap(previous, frame);
                first = false;
            }
        }
        EXPECT_GT(appeared, 10u);
        EXPECT_GT(vanished, 10u);
        EXPECT_GT(coaches, 0u);
    }

    // The owner, 26 December: people go through those who stand in the queue, and through the lift (#2377). Follows
    // everybody drawn at First Descent's tow through a morning, noon and the evening.
    TEST(KestrelArrival, NobodyGoesThroughTheLiftOrItsQueue)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        auto& scene = *resort.World;
        constexpr f32 kStep = 0.2f;
        constexpr f32 kBodies = 0.4f; // two people nearer than that are in each other
        struct Seen
        {
            glm::vec3 At{ 0.0f };
            const G::Guest* Record = nullptr;
            f32 Speed = 0.0f;
            glm::vec2 Ahead{ 0.0f, 1.0f };
        };
        // The skis of two people as thin lines of 1.9 m: how near they come to each other.
        const auto skisApart = [](const Seen& a, const Seen& b)
        {
            f32 nearest = std::numeric_limits<f32>::max();
            for (const auto& [one, other] : { std::pair{ &a, &b }, std::pair{ &b, &a } })
            {
                for (f32 along = -0.95f; along <= 0.951f; along += 0.19f)
                {
                    const glm::vec2 offset = glm::vec2(one->At.x, one->At.z) + along * one->Ahead - glm::vec2(other->At.x, other->At.z);
                    nearest = std::min(nearest, glm::distance(offset, std::clamp(glm::dot(offset, other->Ahead), -0.95f, 0.95f) * other->Ahead));
                }
            }
            return nearest;
        };
        constexpr f32 kSkis = 0.2f; // a pair is 0.35 m wide: nearer than that they lie on each other
        std::map<std::string, u64> skis;
        std::set<std::pair<u64, u64>> marks;
        const auto does = [](const Seen& person)
        {
            return person.Record ? std::format("act {} errand {} {}", static_cast<u32>(person.Record->Act), static_cast<u32>(person.Record->About), person.Speed > 3.0f ? "fast" : person.Speed > 0.2f ? "moving"
                                                                                                                                                                                                       : "standing")
                                 : std::string("unknown");
        };
        std::set<std::pair<u64, u64>> pairs;
        u64 inLift = 0, inEachOther = 0, looked = 0, most = 0;
        std::map<std::string, u64> kinds;
        for (const auto& [from, to] : { std::pair{ At(8, 45), At(9, 15) }, std::pair{ At(12, 0), At(12, 10) }, std::pair{ At(16, 0), At(16, 20) } })
        {
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 }));
            ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, from));
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
            GC::ProxyWorld world;
            world.Watching = true;
            world.Cableways.Joining = &world.Ahead.Joining;
            world.Cableways.ForecastSeconds = 65.0;
            std::array<GC::BodyClips, GC::kMaxBodies> clips{};
            for (auto& body : clips)
                body.Duration.fill(1.0f);
            GC::Frame previous, frame;
            std::map<u64, glm::vec3> before;
            for (u32 i = 0; i < 20'000 && Clock::Now(scene) < to; ++i)
            {
                scene.OnUpdateRuntime(Timestep{ kStep });
                const f64 now = GC::PresentationSeconds(scene);
                LookAhead::Refresh(scene, world.Ahead);
                LiftVisuals::Present(scene, world.Cableways, now, false);
                GC::Refresh(scene, world);
                (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previous, frame);
                std::map<u64, const G::Guest*> records;
                for (const auto& guest : G::Find(scene)->Present)
                    records[guest.Id & ~Lifts::kGuestRiderBit] = &guest;
                for (const auto& act : world.Ahead.Known())
                {
                    if (static_cast<f64>(act.At) <= now)
                        records[act.After.Id & ~Lifts::kGuestRiderBit] = &act.After;
                }
                std::map<u64, Seen> seen;
                for (const auto& body : frame.Members)
                {
                    for (const auto& member : body)
                    {
                        const auto record = records.find(member.StableID);
                        if (member.StableID >= GC::kAttendantIds)
                            continue;
                        const glm::vec3 at = scene.RebasedToAbsolute(glm::vec3(member.Transform[3]));
                        const auto was = before.find(member.StableID);
                        seen[member.StableID] = { at, record == records.end() ? nullptr : record->second, was == before.end() ? 0.0f : glm::distance(at, was->second) / kStep, glm::normalize(glm::vec2(member.Transform[2].x, member.Transform[2].z)) };
                    }
                }
                before.clear();
                for (const auto& [id, person] : seen)
                    before.emplace(id, person.At);
                for (const auto& [record, line] : world.Cableways.Lines)
                {
                    const auto& valley = line.Bottom;
                    const f32 cosine = std::cos(line.Yaw), sine = std::sin(line.Yaw);
                    std::map<u64, Seen> close;
                    for (const auto& [id, person] : seen)
                    {
                        const glm::vec3 offset = person.At - line.Stations[0].Origin;
                        if (glm::length(glm::vec2(offset.x, offset.z)) > 60.0f)
                            continue;
                        close.emplace(id, person);
                        const glm::vec2 here(offset.x * cosine - offset.z * sine, offset.x * sine + offset.z * cosine);
                        const glm::vec4& box = valley.Footprint;
                        if (here.x <= box.x || here.y <= box.y || here.x >= box.z || here.y >= box.w)
                            continue;
                        // Along the queue's head and the way to the carrier everybody goes there, and they ride away.
                        f32 beside = std::numeric_limits<f32>::max();
                        for (const auto* way : { &valley.Queue, &valley.Path })
                        {
                            for (f32 along = 0.0f; along < std::min(way->Length(), 12.0f); along += 0.1f)
                                beside = std::min(beside, glm::distance(here, glm::vec2(way->At(along).At.x, way->At(along).At.z)));
                        }
                        if (beside < 0.7f || (here.y > valley.Mark.z - 0.5f && std::abs(here.x - valley.HalfGauge) < 1.0f))
                            continue;
                        ++kinds["in the lift: " + does(person)];
                        if (++inLift <= 12)
                            ADD_FAILURE() << "guest " << id << " is in the station, at " << here.x << ", " << here.y << ", " << now << DoesWhat(scene, world, id);
                    }
                    looked += close.size();
                    most = std::max<u64>(most, close.size());
                    for (auto one = close.begin(); one != close.end(); ++one)
                    {
                        for (auto other = std::next(one); other != close.end(); ++other)
                        {
                            const glm::vec3 apart = one->second.At - other->second.At;
                            const auto wears = [](const Seen& person)
                            { return person.Record && person.Record->Act == G::Activity::WithLift; };
                            if (std::abs(apart.y) < 0.8f && glm::length(glm::vec2(apart.x, apart.z)) < 2.0f && wears(one->second) && wears(other->second) &&
                                (one->second.Speed > 0.2f || other->second.Speed > 0.2f) && skisApart(one->second, other->second) < kSkis)
                            {
                                const glm::vec3 offset = one->second.At - line.Stations[0].Origin;
                                const f32 z = offset.x * sine + offset.z * cosine;
                                if (z > -1.0f && marks.emplace(one->first, other->first).second && marks.size() <= 14)
                                {
                                    const auto in = [&](const Seen& person)
                                    {
                                        const glm::vec3 from = person.At - line.Stations[0].Origin;
                                        return std::format("{:.2f} {:.2f} at {:.1f} m/s", from.x * cosine - from.z * sine, from.x * sine + from.z * cosine, person.Speed);
                                    };
                                    std::cout << std::format("[Mark] {} {}: {} and {}: {}\n", now, one->first, in(one->second), other->first, in(other->second));
                                }
                                // Who came within half a minute walks into the queue or along it; the others move up with it.
                                const auto joins = [&](const Seen& person)
                                { return person.Speed > 0.2f && now - static_cast<f64>(person.Record->Since) < 30.0; };
                                if (z <= -1.0f && (joins(one->second) || joins(other->second)))
                                    ++skis["of somebody who joins"];
                                ++skis[z > -1.0f ? "at the mark" : one->second.Speed > 0.2f && other->second.Speed > 0.2f ? "in the queue, both move"
                                                                                                                          : "in the queue, one stands"];
                            }
                            if (std::abs(apart.y) > 1.2f || glm::length(glm::vec2(apart.x, apart.z)) >= kBodies)
                                continue;
                            const std::string a = does(one->second), b = does(other->second);
                            ++kinds["in each other: " + std::min(a, b) + " and " + std::max(a, b)];
                            ++inEachOther;
                            if (pairs.emplace(one->first, other->first).second && pairs.size() <= 25)
                                std::cout << std::format("[Meet] {} {} and {} {}, {:.1f}: at {:.1f}, {:.1f} from the station\n", one->first, a, other->first, b, now,
                                                         (one->second.At.x - line.Stations[0].Origin.x) * cosine - (one->second.At.z - line.Stations[0].Origin.z) * sine,
                                                         (one->second.At.x - line.Stations[0].Origin.x) * sine + (one->second.At.z - line.Stations[0].Origin.z) * cosine)
                                          << (wears(one->second) && wears(other->second) ? DoesWhat(scene, world, one->first) + DoesWhat(scene, world, other->first) + "\n" : "");
                        }
                    }
                }
                std::swap(previous, frame);
            }
        }
        std::cout << "[Solid] looked at " << looked << " people, " << most << " at once: " << inLift << " in the lift, " << inEachOther << " in each other, " << pairs.size() << " pairs\n";
        for (const auto& [where, count] : skis)
            std::cout << "[Skis] " << count << " x on each other " << where << "\n";
        for (const auto& [kind, count] : kinds)
            std::cout << "[Solid] " << count << " x " << kind << "\n";
        EXPECT_EQ(inLift, 0u);
        // Before #2377: 121 in the lift and 2,495 in each other, 2,197 of them on the way into the queue. What is left are
        // mostly skiers who come in fast where somebody stands: collisions on the runs are a later step.
        // 108 of the 200 now are one guest who gave up the queue and waits where the others ski in: whoever decides where
        // people stand has to send such a guest aside.
        EXPECT_LT(inEachOther, 220u);
        u64 inQueue = 0;
        for (const auto& [kind, count] : kinds)
            inQueue += kind.starts_with("in each other: act 2") && kind.find("and act 2") != std::string::npos ? count : 0;
        // 5 of 575,000 before #2358, 37 of 826,000 now. All of them are two who end their run within two seconds of each other
        // and walk to the end of the queue together: since most ski on at once, those who rode up together come down together.
        EXPECT_LT(inQueue, 50u) << "through the people in the queue";
        EXPECT_GT(most, 20u) << "control: a queue to go round";
    }

    // The same at the coach stop, in the morning when they get out and in the evening when they get in (#2377, step 2):
    // nobody goes through a coach, and few through somebody who stands there.
    TEST(KestrelArrival, NobodyGoesThroughAnotherAtTheStop)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        auto& scene = *resort.World;
        constexpr f32 kStep = 0.2f;
        constexpr f32 kBodies = 0.4f; // two people nearer than that are in each other
        u64 looked = 0, inCoach = 0, inEachOther = 0, most = 0;
        std::set<std::pair<u64, u64>> pairs;
        for (const auto& [from, to] : { std::pair{ At(8, 50), At(9, 5) }, std::pair{ At(16, 0), At(16, 45) } })
        {
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 }));
            ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, from));
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
            GC::ProxyWorld world;
            world.Watching = true;
            world.Cableways.Joining = &world.Ahead.Joining;
            world.Cableways.ForecastSeconds = 20.0;
            std::array<GC::BodyClips, GC::kMaxBodies> clips{};
            for (auto& body : clips)
                body.Duration.fill(1.0f);
            GC::Frame previous, frame;
            for (u32 i = 0; i < 20'000 && Clock::Now(scene) < to; ++i)
            {
                scene.OnUpdateRuntime(Timestep{ kStep });
                const f64 now = GC::PresentationSeconds(scene);
                LookAhead::Refresh(scene, world.Ahead);
                LiftVisuals::Present(scene, world.Cableways, now, false);
                GC::Refresh(scene, world);
                (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previous, frame);
                std::vector<std::pair<u64, glm::vec3>> here;
                for (const auto& body : frame.Members)
                {
                    for (const auto& member : body)
                    {
                        const glm::vec3 at = scene.RebasedToAbsolute(glm::vec3(member.Transform[3]));
                        if (member.StableID < GC::kAttendantIds && glm::distance(at, world.Valley.Circle) < 45.0f)
                            here.emplace_back(member.StableID, at);
                    }
                }
                looked += here.size();
                most = std::max<u64>(most, here.size());
                for (sizet one = 0; one < here.size(); ++one)
                {
                    const auto& [id, at] = here[one];
                    for (const auto& coach : frame.Coaches)
                    {
                        const glm::vec2 away(at.x - coach.At.Position.x, at.z - coach.At.Position.z), ahead(std::sin(coach.At.Yaw), std::cos(coach.At.Yaw));
                        const f32 along = glm::dot(away, ahead), left = glm::dot(away, glm::vec2(ahead.y, -ahead.x));
                        const bool door = left < 0.0f && std::abs(along - 2.1f) < 1.2f;
                        if (!coach.Hidden && std::abs(left) < 0.95f && std::abs(along) < 4.0f && !door && ++inCoach <= 5)
                            ADD_FAILURE() << "guest " << id << " is in coach " << coach.Index << " at " << now;
                    }
                    for (sizet other = one + 1; other < here.size(); ++other)
                    {
                        const glm::vec3 apart = at - here[other].second;
                        if (std::abs(apart.y) > 1.2f || glm::length(glm::vec2(apart.x, apart.z)) >= kBodies)
                            continue;
                        ++inEachOther;
                        if (pairs.emplace(std::min(id, here[other].first), std::max(id, here[other].first)).second && pairs.size() <= 20)
                            std::cout << std::format("[Stop] {} and {} at {:.1f}, {:.1f} {:.1f} from the circle", id, here[other].first, now, at.x - world.Valley.Circle.x, at.z - world.Valley.Circle.z)
                                      << DoesWhat(scene, world, id) << DoesWhat(scene, world, here[other].first) << "\n";
                    }
                }
                std::swap(previous, frame);
            }
        }
        std::cout << "[Stop] looked at " << looked << " people, " << most << " at once: " << inCoach << " in a coach, " << inEachOther << " in each other, " << pairs.size() << " pairs\n";
        EXPECT_EQ(inCoach, 0u);
        EXPECT_GT(most, 10u) << "control: people to go round";
        // 107 before; what is left stands close together behind the coach for the skis.
        EXPECT_LT(inEachOther, 40u);
    }

    // From an office's middle to a place before its front, turned with it, and back with the other sign.
    static glm::vec2 TurnedBy(f32 heading, glm::vec2 at)
    {
        const f32 c = std::cos(heading), s = std::sin(heading);
        return { c * at.x + s * at.y, c * at.y - s * at.x };
    }

    // On clear ground between the coach stop and the lift; `away`: where the road and its banks do not reach.
    static void OpenTicketOffice(Scene& scene, A::Point station, bool away, f32 heading)
    {
        const auto metres = [](A::Point at)
        { return glm::vec2(static_cast<f32>(at.X), static_cast<f32>(at.Z)) * 0.01f; };
        ValleyVisuals::World road;
        ValleyVisuals::Refresh(scene, road);
        for (const f32 share : { 0.75f, 0.85f, 0.65f, 0.90f })
        {
            for (const glm::vec2 off : { glm::vec2{ 0.0f, 0.0f }, glm::vec2{ 16.0f, 0.0f }, glm::vec2{ -16.0f, 0.0f }, glm::vec2{ 0.0f, 16.0f }, glm::vec2{ 0.0f, -16.0f } })
            {
                const glm::vec2 at = glm::mix(metres(A::Places::kStop), metres(station), share) + off;
                auto command = Construction::BuildingAt(ContentRef::FromId(A::kTicketOffice), 0, at.x, at.y, heading);
                const auto quote = Construction::QuotePlacement(scene, command);
                const glm::vec2 window = at + TurnedBy(heading, { 0.0f, 3.25f });
                if (!quote.Verdict.Accepted || (away && ValleyVisuals::OffRoad(road, { window.x, 0.0f, window.y }) < 1.0f))
                    continue;
                command.QuotedCost = quote.Cost;
                ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Construction::kPlace, command));
                ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Construction::kOpen, Construction::ObjectCommand{ Construction::Find(scene)->Records.Last().Id }));
                return;
            }
        }
        FAIL() << "no valid site for the ticket office";
    }

    // As the crowd draws them, whose feet follow the ground near the camera: not through the boards at the windows.
    static void ExpectBuyersOnTheBoards(f32 heading)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        Scene& scene = *resort.World;
        const auto station = PisteNetwork::Find(scene)->GetNodes().at(resort.Bottom).Position;
        ASSERT_NO_FATAL_FAILURE(OpenTicketOffice(scene, station, true, heading));
        const auto& record = Construction::Find(scene)->Records.Last();
        const f32 boards = record.Center.y - 0.5f * record.Size.y + 0.07f;

        auto& clock = Clock::Ensure(scene);
        const u64 arrives = (Clock::Now(scene) / 60 + 1) * 60;
        auto& guests = G::Ensure(scene);
        guests.Present.Reset();
        for (u32 i = 0; i < 2; ++i)
        {
            G::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | (101 + i);
            guest.Act = G::Activity::Waiting;
            guest.About = G::Errand::Paying;
            guest.Where = A::Pack(A::DoorOf(record));
            guest.Since = arrives;
            guest.WakeAt = arrives + A::Tuning::kPaySeconds;
            guests.Present.Add(guest);
        }
        ++guests.Revision;

        GC::ProxyWorld world;
        world.Watching = true;
        std::array<GC::BodyClips, GC::kMaxBodies> clips{};
        for (auto& body : clips)
            body.Duration.fill(1.0f);
        GC::Frame previous, frame;
        clock.State.Now = arrives;
        u32 stood = 0;
        for (u32 second = 3; second < 8; ++second)
        {
            clock.Pacing.OwedMicroseconds = second * 1'000'000ull;
            GC::Refresh(scene, world);
            (void)GC::BuildMembers(scene, world, GC::PresentationSeconds(scene), 0.0f, clips, previous, frame);
            for (const auto& body : frame.Members)
            {
                for (const auto& member : body)
                {
                    const glm::vec3 at = scene.RebasedToAbsolute(glm::vec3(member.Transform[3]));
                    const glm::vec2 local = TurnedBy(-heading, { at.x - record.Center.x, at.z - record.Center.z });
                    if (std::abs(local.x) > 1.5f || local.y < 2.35f || local.y > 3.6f)
                        continue;
                    ++stood;
                    EXPECT_NEAR(at.y, boards, 0.01f) << second;
                    EXPECT_LT(*Construction::ReadDrawnHeight(scene, *Construction::Find(scene), { at.x, at.z }), boards - 0.03f) << "control: the ground is lower";
                }
            }
            std::swap(previous, frame);
        }
        EXPECT_EQ(stood, 10u) << "both, in each of the five seconds";
    }

    TEST(KestrelArrival, AwayFromTheRoadBuyersStandOnTheTicketOfficesBoards)
    {
        ExpectBuyersOnTheBoards(0.0f);
    }

    TEST(KestrelArrival, ATurnedTicketOfficeHasItsBuyersOnItsBoards)
    {
        for (const f32 degrees : { 75.0f, 180.0f, 285.0f })
        {
            SCOPED_TRACE(degrees);
            ExpectBuyersOnTheBoards(glm::radians(degrees));
        }
    }

    static void ExpectOneBuyerAfterAnother(f32 heading)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open());
        Scene& scene = *resort.World;

        const auto station = PisteNetwork::Find(scene)->GetNodes().at(resort.Bottom).Position;
        ASSERT_NO_FATAL_FAILURE(OpenTicketOffice(scene, station, false, heading));
        const auto* site = Construction::Find(scene);

        const auto* valley = A::Of(scene);
        ASSERT_NE(valley, nullptr);
        const auto door = A::OfficeOnTheWay(scene, *valley, A::Places::kStop, station);
        ASSERT_TRUE(door.has_value());
        const u64 place = A::Pack(*door);

        // Everybody walks there from the coach stop, pays for the simulation's minute and goes on to the lift: three who
        // come one after the other, and then a coachload in the same second.
        struct Buyer
        {
            G::Guest Comes, Pays, Goes;
        };
        std::vector<Buyer> buyers;
        const u64 there = *A::WalkSeconds(*valley, A::Places::kStop, *door), on = *A::WalkSeconds(*valley, *door, station);
        constexpr u64 kFirst = 100'000;
        for (u32 i = 0; i < 32; ++i)
        {
            const u64 arrives = kFirst + (i < 3 ? 7 * i : 24);
            Buyer buyer;
            G::Guest& comes = buyer.Comes;
            comes.Id = Lifts::kGuestRiderBit | (101 + i);
            comes.Act = G::Activity::Walking;
            comes.About = G::Errand::Office;
            comes.Where = A::Pack(A::Places::kStop);
            comes.Destination = place;
            comes.Since = arrives - there;
            comes.WakeAt = arrives;
            buyer.Pays = comes;
            buyer.Pays.Act = G::Activity::Waiting;
            buyer.Pays.About = G::Errand::Paying;
            buyer.Pays.Where = place;
            buyer.Pays.Destination = 0;
            buyer.Pays.Since = arrives;
            buyer.Pays.WakeAt = arrives + A::Tuning::kPaySeconds;
            buyer.Goes = comes;
            buyer.Goes.About = G::Errand::Station;
            buyer.Goes.Where = place;
            buyer.Goes.Destination = A::Pack(station);
            buyer.Goes.Since = buyer.Pays.WakeAt;
            buyer.Goes.WakeAt = buyer.Pays.WakeAt + on;
            buyers.push_back(buyer);
        }

        ValleyVisuals::World vw;
        ValleyVisuals::Refresh(scene, vw);
        ValleyVisuals::Build(scene, vw);
        ValleyVisuals::Seen seen{};
        seen.AtOnce = true;
        const glm::vec3 middle = site->Records.Last().Center;

        constexpr f64 kStep = 0.1;
        std::vector<std::optional<glm::vec3>> before(buyers.size());
        std::vector<i32> atWindow(buyers.size());
        f32 farthest = 0.0f, closest = 100.0f;
        i32 mostAtOnce = 0, inWall = 0;
        for (f64 now = static_cast<f64>(kFirst) - 20.0; now < static_cast<f64>(kFirst) + 180.0; now += kStep)
        {
            KestrelGuestsComponent guests;
            for (const Buyer& buyer : buyers)
                guests.Present.Add(now < static_cast<f64>(buyer.Pays.Since) ? buyer.Comes : now < static_cast<f64>(buyer.Goes.Since) ? buyer.Pays
                                                                                                                                     : buyer.Goes);
            ValleyVisuals::LayWays(scene, vw, guests);
            ValleyVisuals::GiveSpots(vw, &guests, {}, now);
            std::vector<glm::vec3> stand;
            i32 served = 0;
            for (sizet i = 0; i < buyers.size(); ++i)
            {
                const G::Guest& guest = guests.Present[static_cast<i32>(i)];
                const auto figure = ValleyVisuals::Person(vw, guest, now, seen);
                if (!figure)
                {
                    before[i].reset();
                    continue;
                }
                const glm::vec3 at = figure->At.Position;
                const glm::vec2 flat = TurnedBy(-heading, { at.x - middle.x, at.z - middle.z });
                const glm::vec3 local(flat.x, at.y - middle.y, flat.y);
                if (before[i])
                    farthest = std::max(farthest, glm::distance(glm::vec2(before[i]->x, before[i]->z), glm::vec2(at.x, at.z)));
                before[i] = at;
                // The model's walls, and its steps left alone.
                inWall += std::abs(local.x) < 4.0f && local.z > -3.05f && local.z < 2.6f ? 1 : 0;
                // Between its rails (0 and 1.48 m from the middle), not through them.
                if (local.z > 2.6f && local.z < 3.9f && std::abs(local.x) < 1.8f)
                    EXPECT_LT(std::abs(std::abs(local.x) - 0.7f), 0.3f) << "through a rail at " << now;
                if (guest.About != G::Errand::Paying)
                    continue;
                if (figure->Pose == ValleyVisuals::Look::Carry)
                    stand.push_back(at);
                if (local.z < 3.3f && figure->Pose == ValleyVisuals::Look::Carry)
                {
                    ++atWindow[i];
                    ++served;
                    EXPECT_LT(std::cos(figure->At.Yaw - heading), -0.99f) << "it looks at the window";
                }
            }
            mostAtOnce = std::max(mostAtOnce, served);
            for (sizet a = 0; a < stand.size(); ++a)
                for (sizet b = a + 1; b < stand.size(); ++b)
                    closest = std::min(closest, glm::distance(glm::vec2(stand[a].x, stand[a].z), glm::vec2(stand[b].x, stand[b].z)));
        }
        // 0.1 s apart: a hurried walk, and nobody jumps between walking, paying and walking on.
        EXPECT_LT(farthest, 0.45f);
        EXPECT_GT(closest, 0.6f) << "nobody stands in somebody else";
        EXPECT_EQ(inWall, 0);
        EXPECT_EQ(mostAtOnce, 2) << "one at each of the two windows";
        for (sizet i = 0; i < 3; ++i)
            EXPECT_GT(atWindow[i], 50) << "who comes alone buys its own ticket, " << i;
        const auto bought = std::ranges::count_if(atWindow, [](i32 steps)
                                                  { return steps > 40; });
        // Of the 29 of the coach about half, each for a friend too.
        EXPECT_GE(bought, 3 + 10);
        EXPECT_LE(bought, 3 + 16);
        EXPECT_EQ(bought + std::ranges::count(atWindow, 0), static_cast<std::ptrdiff_t>(buyers.size()));

        if (std::abs(heading) > 0.0f)
            return;
        // What the queue costs a frame among 5,000 guests: nobody at the office, and ten coachloads there at once.
        // As GuestCrowdCost: only on request, and no assertion on a time.
        if (!OloEngine::Env::Get("OLO_KESTREL_GUEST_CROWD_COST"))
            return;
        for (const i32 atOffice : { 0, 290 })
        {
            KestrelGuestsComponent guests;
            for (i32 i = 0; i < 5'000; ++i)
            {
                G::Guest guest = buyers.back().Pays;
                guest.Id = Lifts::kGuestRiderBit | static_cast<u64>(10'000 + i);
                guest.Since = kFirst + static_cast<u64>(i % 10) * 5;
                guest.WakeAt = guest.Since + A::Tuning::kPaySeconds;
                if (i >= atOffice)
                {
                    guest.Act = G::Activity::Skiing;
                    guest.About = G::Errand::None;
                }
                guests.Present.Add(guest);
            }
            std::vector<f64> samples;
            for (i32 i = 0; i < 400; ++i)
            {
                const f64 now = static_cast<f64>(kFirst) + 50.0 + 0.01 * i;
                const auto begins = std::chrono::steady_clock::now();
                ValleyVisuals::LayWays(scene, vw, guests);
                ValleyVisuals::GiveSpots(vw, &guests, {}, now);
                for (i32 who = 0; who < atOffice; ++who)
                    (void)ValleyVisuals::Person(vw, guests.Present[who], now, seen);
                samples.push_back(std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begins).count());
            }
            std::ranges::sort(samples);
            std::printf("5000 guests, %d at the ticket office: median %.4f ms, p95 %.4f ms, most %.4f ms\n", atOffice, samples[200], samples[380], samples.back());
        }
    }

    TEST(KestrelArrival, TicketOfficeGuestsStepToWindowStopBuyAndGoOnOneAfterAnother)
    {
        ExpectOneBuyerAfterAnother(0.0f);
    }

    // Windows, line, rails and the way aside turn with it, and nobody walks through its walls.
    TEST(KestrelArrival, ATurnedTicketOfficeServesItsLineAtItsWindows)
    {
        for (const f32 degrees : { 75.0f, 180.0f, 285.0f })
        {
            SCOPED_TRACE(degrees);
            ExpectOneBuyerAfterAnother(glm::radians(degrees));
        }
    }
} // namespace Kestrel::Tests
