// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// How a new game starts (#2169): on 1 November 1950, on the snow of a simulated
// October. The October must be exactly the one a world started on 1 October lives
// through, must draw from no random stream but the weather's, and must never touch a
// world that has already started. A fixture or a lab that states another day keeps it.

#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Economy/KestrelEconomyComponent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Patrol/KestrelPatrolComponent.h"
#include "Kestrel/Playtest/NewGameMorning.h"
#include "Kestrel/Playtest/WinterNumber.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Signs/SignLayout.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Snow/KestrelFairWinter.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <fstream>
#include <iostream>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;
        constexpr u64 kOctober = 31;

        Ref<Scene> StartScene()
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            EXPECT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            scene->PinGameContent();
            return scene;
        }

        // The start scene as a new game with these parameters, up to its first instant.
        Ref<Scene> NewGame(const Json& data = Json::object(), std::optional<u64> seed = std::nullopt)
        {
            auto scene = StartScene();
            scene->PrepareNewGameWorld({ .Seed = seed, .Data = data });
            GameModuleHost::GetActive()->StartWorld(*scene);
            return scene;
        }

        void AdvanceTo(Scene& scene, u64 second)
        {
            auto& clock = Clock::Ensure(scene);
            clock.StepBudgetMicroseconds = 0;
            const auto receipt = scene.GetGameState().Commands.Submit(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ second, 0, 0 });
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            for (u32 i = 0; i < 10'000 && Clock::Now(scene) < second; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_EQ(Clock::Now(scene), second);
        }

        u64 Part(const Scene& scene, std::string_view name)
        {
            for (const auto& part : StateDigest::ComputeParts(scene))
            {
                if (part.Name == name)
                    return part.Value;
            }
            ADD_FAILURE() << "the digest has no part " << name;
            return 0;
        }

        CalendarDate Today(const Scene& scene)
        {
            return Calendar::DateOf(Clock::Now(scene), Clock::ConfigOf(*Clock::Find(scene)));
        }
    } // namespace

    TEST(KestrelNovemberStart, ANewGameOpensOnTheFirstOfNovemberOnTheSnowOfItsOctober)
    {
        ResetWaterSystems();
        auto scene = StartScene();
        const auto begin = std::chrono::steady_clock::now();
        scene->PrepareNewGameWorld({});
        const auto prepared = std::chrono::steady_clock::now();
        GameModuleHost::GetActive()->StartWorld(*scene);
        RecordProperty("prepare_ms", std::to_string(std::chrono::duration<f64, std::milli>(prepared - begin).count()));
        RecordProperty("start_world_ms", std::to_string(std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - prepared).count()));

        const auto* field = Snow::Find(*scene);
        ASSERT_NE(field, nullptr) << "the snow is there before the first frame";
        EXPECT_EQ(field->Hours, kOctober * 24);
        EXPECT_EQ(Clock::Now(*scene), 0u) << "no time passed for the player";
        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        const auto& view = camera.GetComponent<TransformComponent>();
        EXPECT_LT(glm::distance(view.Translation, FirstDescent::kOverlook), 0.01f) << "the game opens above its base";
        EXPECT_GT(glm::dot(view.GetRotation() * glm::vec3(0.0f, 0.0f, -1.0f), glm::normalize(FirstDescent::OverlookTarget() - FirstDescent::kOverlook)), 0.9999f);
        EXPECT_FALSE(Clock::Find(*scene)->State.StartDelivered);
        // The offered winters are tested from the same dates (KestrelFairWinter.h).
        EXPECT_EQ(Clock::ConfigOf(*Clock::Find(*scene)), Snow::kNewGameCalendar);
        EXPECT_EQ(Weather::Find(*scene)->SnowFromMonth, Snow::kNewGameSnowFromMonth);
        const u64 october = Part(*scene, "Kestrel.Snowpack");

        scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto date = Today(*scene);
        EXPECT_EQ(date.Year, 1950);
        EXPECT_EQ(date.Month, 11u);
        EXPECT_EQ(date.Day, 1u);
        EXPECT_FALSE(Calendar::IsSkiSeasonDay(date.Month, date.Day, Clock::ConfigOf(*Clock::Find(*scene)))) << "the player builds before the season";
        EXPECT_EQ(Weather::Find(*scene)->DayStart, 0u);
        EXPECT_EQ(Part(*scene, "Kestrel.Snowpack"), october) << "the first instant adds no second autumn";
        const auto* book = Ledger::FindBook(*Ledger::Find(*scene), Construction::kBook);
        ASSERT_NE(book, nullptr);
        EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*scene), Construction::kBook, { 1950, 11 }).OwnerContributions,
                  Ledger::ToMinorUnits(Construction::Find(*scene)->OpeningCapital));
    }

    // The proof that the October is not invented: the same seed, started on 1 October
    // and played to 1 November, holds the same snow and the same weather, and both go
    // on alike.
    TEST(KestrelNovemberStart, TheOctoberIsTheOneAWorldStartedInOctoberLivesThrough)
    {
        for (const u64 seed : { u64{ 42 }, u64{ 1737 } })
        {
            SCOPED_TRACE(seed);
            ResetWaterSystems();
            auto november = NewGame(Json::object(), seed);
            auto october = NewGame({ { "clock_start_month", 10 }, { "snow_from_month", 0 } }, seed);
            EXPECT_EQ(Snow::Find(*october), nullptr);
            november->OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*october, kOctober * kSecondsPerDay));
            EXPECT_EQ(Today(*october).Month, 11u);
            for (const u64 days : { u64{ 0 }, u64{ 3 } })
            {
                SCOPED_TRACE(days);
                if (days > 0)
                {
                    ASSERT_NO_FATAL_FAILURE(AdvanceTo(*november, days * kSecondsPerDay));
                    ASSERT_NO_FATAL_FAILURE(AdvanceTo(*october, (kOctober + days) * kSecondsPerDay));
                }
                EXPECT_EQ(Part(*november, "Kestrel.Snowpack"), Part(*october, "Kestrel.Snowpack"));
                EXPECT_EQ(Part(*november, "rng:Kestrel.Weather"), Part(*october, "rng:Kestrel.Weather"));
            }
        }
    }

    TEST(KestrelNovemberStart, TheOctoberDrawsOnlyTheWeatherAndFollowsTheSeed)
    {
        ResetWaterSystems();
        const auto scene = NewGame(Json::object(), 7);
        const auto again = NewGame(Json::object(), 7);
        const auto other = NewGame(Json::object(), 8);
        EXPECT_EQ(StateDigest::Compute(*scene), StateDigest::Compute(*again));
        EXPECT_NE(Part(*scene, "Kestrel.Snowpack"), Part(*other, "Kestrel.Snowpack"));
        const auto& simulation = *Simulation::Find(*scene);
        for (sizet i = 0; i < kRngDomainCount; ++i)
        {
            const auto domain = static_cast<RngDomain>(i);
            const bool untouched = simulation.Rng[domain] == Simulation::SeedDomain(7, domain);
            EXPECT_EQ(untouched, domain != RngDomain::Weather) << RngDomainName(domain);
        }
    }

    // Saved before the first instant or in the middle of a day, a world comes back with
    // the snow it had, even where the loading scene asks for an autumn.
    TEST(KestrelNovemberStart, ALoadedSaveKeepsItsSnowAndItsDate)
    {
        ResetWaterSystems();
        auto scene = NewGame();
        for (const bool started : { false, true })
        {
            SCOPED_TRACE(started);
            if (started)
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 2 * kSecondsPerDay + 7'200));
            const auto digest = StateDigest::Compute(*scene);
            const auto save = SaveGameSerializer::CaptureSceneState(*scene);
            auto loaded = StartScene();
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, save));
            Weather::Find(*loaded)->SnowFromMonth = 10;
            const SceneSession session(*loaded);
            EXPECT_EQ(Snow::SimulateAutumn(*loaded), 0u);
            EXPECT_EQ(StateDigest::Compute(*loaded), digest);
            EXPECT_EQ(Today(*loaded).Month, 11u);
        }
    }

    // A fixture that states January and bare ground plays the world the scene gave
    // before it named a start: nothing of the new start reaches it.
    TEST(KestrelNovemberStart, AStatedJanuaryIsTheWorldTheSceneGaveBefore)
    {
        ResetWaterSystems();
        auto stated = StartScene();
        stated->PrepareNewGameWorld(BareJanuary());
        auto before = StartScene();
        Weather::Find(*before)->SnowFromMonth = 0;
        before->TryGetEntityWithUUID(UUID(Simulation::kSimulationEntityId))->RemoveComponent<KestrelClockComponent>();
        before->PrepareNewGameWorld({});
        for (Scene* scene : { stated.Raw(), before.Raw() })
        {
            GameModuleHost::GetActive()->StartWorld(*scene);
            EXPECT_EQ(Snow::Find(*scene), nullptr);
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_NE(Snow::Find(*scene), nullptr);
            EXPECT_EQ(Snow::Find(*scene)->Grid.IntegratedMass(), 0);
            EXPECT_EQ(Today(*scene).Month, 1u);
        }
        EXPECT_EQ(StateDigest::Compute(*stated), StateDigest::Compute(*before));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*stated, 2 * kSecondsPerDay));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*before, 2 * kSecondsPerDay));
        EXPECT_EQ(StateDigest::Compute(*stated), StateDigest::Compute(*before));
    }

    // The First Descent lab and the benchmark's start view: 1 January, with the snow
    // since October under the skis.
    TEST(KestrelNovemberStart, MidwinterOpensInJanuaryWithSnowToSkiOn)
    {
        ResetWaterSystems();
        auto scene = NewGame(World::MidwinterStart());
        const auto* field = Snow::Find(*scene);
        ASSERT_NE(field, nullptr);
        EXPECT_EQ(field->Hours, (31u + 30u + 31u) * 24u);
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(Today(*scene).Year, 1950);
        EXPECT_EQ(Today(*scene).Month, 1u);
        EXPECT_EQ(Today(*scene).Day, 1u);
        // The tile under the lab's base area.
        const auto uv = Weather::TerrainUV(*Weather::Find(*scene)->Microclimate, FirstDescent::Metres(FirstDescent::kBase));
        ASSERT_TRUE(uv);
        const auto cell = [](f32 fraction)
        { return static_cast<i32>(fraction * Snow::kResolution); };
        const i32 depth = field->Grid[field->Grid.Index(cell(uv->x), cell(uv->y))].Snow.DepthMm();
        RecordProperty("lab_depth_mm", depth);
        EXPECT_GE(depth, 200) << "the lab promises snow to ski on";
    }

    TEST(KestrelNovemberStart, TheAutumnReachesBackAcrossTheNewYearAndStopsAtTheFirstOfItsMonth)
    {
        ResetWaterSystems();
        struct Case
        {
            u32 Start;
            u32 From;
            u64 Days;
        };
        for (const auto& [start, from, days] : { Case{ 1, 11, 61 }, Case{ 11, 11, 0 }, Case{ 11, 9, 61 }, Case{ 12, 0, 0 } })
        {
            SCOPED_TRACE(from);
            const auto scene = NewGame({ { "clock_start_month", start }, { "snow_from_month", from } });
            const auto* field = Snow::Find(*scene);
            EXPECT_EQ(field ? field->Hours : 0, days * 24);
        }
    }

    TEST(KestrelNovemberStart, AStartThatCannotBePlayedIsRefusedBeforeTheWorldChanges)
    {
        ResetWaterSystems();
        auto scene = StartScene();
        EXPECT_THROW(scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = { { "snow_from_month", 13 } } }), std::invalid_argument);
        EXPECT_EQ(Weather::Find(*scene)->SnowFromMonth, 10u);
        EXPECT_EQ(Ledger::Find(*scene), nullptr);

        auto flat = Scene::Create();
        flat->SetRenderingEnabled(false);
        EXPECT_THROW(flat->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = { { "snow_from_month", 10 } } }), std::invalid_argument);
        EXPECT_NO_THROW(flat->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = { { "snow_from_month", 0 } } }));

        auto running = NewGame();
        running->OnUpdateRuntime(Timestep{ 0.0f });
        running->GetGameState().WorldPrepared = false;
        EXPECT_THROW(running->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = { { "snow_from_month", 9 } } }), std::invalid_argument);
    }

    // What a player does in the first minutes: a lift and a piste on the first morning, both
    // opened, then the Advance dialog's "Ski season opens". It must be a matter of seconds, and
    // what was built must be open on the opening day, in a winter the New game page offers.
    TEST(KestrelNovemberStart, WhatIsBuiltInNovemberIsOpenOnTheOpeningDayAFewSecondsLater)
    {
        const auto load = [](const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return Json::parse(input);
        };
        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        const auto normals = Weather::ReadSliceNormals(*content->Database);
        ASSERT_TRUE(normals);
        const auto need = Snow::NeedOf(content->Database.get(), "kestrel.piste_rule.eu_blue");
        u64 number = 1;
        while (number < 100 && !Snow::IsGoodFirstWinter(*normals, number, FirstDescent::kBaseAltitudeMetres, need))
            ++number;
        ASSERT_LT(number, 100u) << "two numbers in ten should pass";

        ResetWaterSystems();
        auto scene = PrepareGameFixtureScene(load("cp2-first-winter.json"), load("cp2-first-winter-season.json").at("configurations").at(0), number);
        auto& clock = *Clock::Find(*scene);
        clock.StepBudgetMicroseconds = KestrelClockComponent{}.StepBudgetMicroseconds;
        const u64 from = Clock::Now(*scene);
        EXPECT_EQ(from / kSecondsPerDay, 0u) << "built and opened on the first morning";

        // The dialog sends one command up to the season's midnight and one from there to its morning.
        u32 frames = 0;
        f64 seconds = 0.0;
        const auto advance = [&](ClockEventClass until)
        {
            const auto receipt = scene->GetGameState().Commands.Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ 0, ClockEventBit(until), 0 });
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            const u32 first = frames;
            do
            {
                const auto begin = std::chrono::steady_clock::now();
                scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                // A frame that is done early still waits for the screen.
                seconds += std::max(1.0 / 60.0, std::chrono::duration<f64>(std::chrono::steady_clock::now() - begin).count());
                ++frames;
            } while (clock.Pacing.Advancing && frames < first + 20'000);
            ASSERT_FALSE(clock.Pacing.Advancing);
            ASSERT_EQ(clock.Pacing.LastStop.Reason, ClockStopReason::Event);
            ASSERT_EQ(clock.Pacing.LastStop.EventClass, until);
        };
        ASSERT_NO_FATAL_FAILURE(advance(ClockEventClass::SkiSeasonOpen));
        ASSERT_NO_FATAL_FAILURE(advance(ClockEventClass::LiftsOpen));
        std::cout << "[First winter] winter " << number << ": from 1 November to the opening morning in " << frames << " frames, " << seconds << " s\n";
        RecordProperty("opening_frames", frames);
        RecordProperty("opening_seconds", std::to_string(seconds));
        EXPECT_LT(seconds, 30.0) << "the player waits too long for the first guests";
        const auto opening = Today(*scene);
        EXPECT_EQ(opening.Month, 12u);
        EXPECT_EQ(opening.Day, 15u);
        EXPECT_EQ(opening.SecondOfDay, Clock::ConfigOf(clock).LiftsOpenSecond);

        // On to the first morning with snow on the run, as "First run opens" goes, and into that day.
        const auto* site = Construction::Find(*scene);
        ASSERT_EQ(site->Records.Num(), 2);
        const u64 run = site->Records.Last().Id;
        u32 days = 0;
        while (Snow::IsRunClosedForSnow(*scene, run) && days < 14)
        {
            ASSERT_NO_FATAL_FAILURE(advance(ClockEventClass::LiftsOpen));
            ++days;
        }
        std::cout << "[First winter] the run opens " << days << " days later, " << seconds << " s after the first morning\n";
        EXPECT_FALSE(Snow::IsRunClosedForSnow(*scene, run)) << "an offered winter opens its first run by the end of December";
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + 3 * 3600));
        const auto* lifts = Lifts::Find(*scene);
        ASSERT_EQ(lifts->Operated.Num(), 1);
        EXPECT_EQ(Lifts::StatusOf(*scene, lifts->Operated[0]).State, Lifts::LiftState::Running) << "its operators come by themselves";
        const auto* guests = Guests::Find(*scene);
        ASSERT_NE(guests, nullptr);
        EXPECT_GT(guests->ArrivedToday, 0u) << "and people ski";
    }

    // One seed of the thirty the report plays (Fixtures/cp2-first-winter*.json): the
    // tow and its run, built on the first morning with the opening money and opened with
    // the season, stay in the black until spring, and every day is observed.
    TEST(KestrelNovemberStart, TheOpeningMoneyLastsThroughTheGamesFirstWinter)
    {
        const auto load = [](const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return Json::parse(input);
        };
        const Json fixture = load("cp2-first-winter.json");
        const Json configuration = load("cp2-first-winter-season.json").at("configurations").at(0);
        ResetWaterSystems();
        auto scene = PrepareGameFixtureScene(fixture, configuration, KestrelSimulationComponent{}.WorldSeed);
        const auto& hooks = GameModuleHost::GetActive()->GetFixtureHooks();
        Json metrics = Json::object(), invariants = Json::object();
        const u32 steps = configuration.at("engine_steps").get<u32>();
        for (u32 step = 0; step < steps; ++step)
        {
            scene->OnUpdateRuntimeFixed(Timestep{ 1.0f / 60.0f }, 1.0f / 60.0f);
            hooks.Observe(*scene, fixture, metrics);
        }
        hooks.Inspect(*scene, fixture, configuration.at("data"), metrics, invariants);
        for (const auto& [name, result] : invariants.items())
            EXPECT_EQ(result, Json(true)) << name;
        const Json& winter = metrics.at("winter");
        RecordProperty("winter", winter.dump());
        const auto cash = winter.at("cash_minor").get<std::vector<i64>>();
        ASSERT_EQ(cash.size(), 181u);
        EXPECT_GT(*std::ranges::min_element(cash), 0);
        const auto visitors = winter.at("visitors").get<std::vector<u64>>();
        const auto firstGuests = std::ranges::find_if(visitors, [](u64 count)
                                                      { return count > 0; });
        ASSERT_NE(firstGuests, visitors.end());
        EXPECT_GE(firstGuests - visitors.begin(), 44) << "nobody comes before the season opens on 15 December";
    }

    // The clock jumps from midnight to the first morning; the sun must not be seen running after it. The
    // player's own advance keeps its running sun.
    // The New game page promises a snowy winter: in the full game the first run, a blue one at the start area, is open
    // when the lifts open for the first time. Numbers as the page offers them, from dice that always fall alike.
    TEST(KestrelNovemberStart, TheFirstRunOfAnOfferedWinterIsOpenOnTheFirstMorning)
    {
        const auto content = GameModuleHost::GetActiveContent();
        const auto normals = Weather::ReadSliceNormals(*content->Database);
        ASSERT_TRUE(normals);
        const auto need = Snow::NeedOf(content->Database.get(), "kestrel.piste_rule.eu_blue");
        std::mt19937 dice(20'261'225u);
        for (u32 game = 0; game < 8; ++game)
        {
            const u64 number = WinterNumber::Offer([&]() -> u32
                                                   { return dice(); },
                                                   [&](u64 offered)
                                                   { return Snow::IsGoodFirstWinter(*normals, offered, FirstDescent::kBaseAltitudeMetres, need); })
                                   .Number;
            SCOPED_TRACE(std::format("winter {}", number));
            auto scene = NewGame(Json::object(), number);
            World::OpenResort(*scene);
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            const auto apply = [&](std::string_view command, const auto& payload)
            {
                const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
                ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
                scene->OnUpdateRuntime(Timestep{ 0.0f });
                ASSERT_EQ(scene->GetGameState().Commands.GetOutcome(receipt.Id).Status, GameCommandStatus::Applied) << command;
            };
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, FirstDescent::kNewGameMorning));
            const auto& records = Construction::Find(*scene)->Records;
            ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
            ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *LiftTool::FindBuilt(*scene, records.Last().Id))));
            const u64 run = records.Last().Id;
            ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ run }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 44 * kSecondsPerDay + Clock::ConfigOf(*Clock::Find(*scene)).LiftsOpenSecond));
            EXPECT_FALSE(Snow::IsRunClosedForSnow(*scene, run)) << "closed on the morning of 15 December";
        }
    }

    TEST(KestrelNovemberStart, TheFirstMorningIsLightFromItsFirstFrame)
    {
        auto scene = NewGame();
        const auto frame = [&]
        { scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); };
        frame();
        auto suns = scene->GetAllEntitiesWith<TimeOfDayComponent>();
        ASSERT_NE(suns.begin(), suns.end());
        const auto& sun = suns.get<TimeOfDayComponent>(*suns.begin());
        ASSERT_LT(sun.m_TimeOfDayHours, 1.0f) << "a world begins at midnight";
        const auto& clock = *Clock::Find(*scene);
        const auto calendarHour = [&]
        { return static_cast<f32>(Clock::Now(*scene) % kSecondsPerDay) / 3600.0f; };

        NewGameMorning morning;
        morning.Await();
        for (u32 i = 0; i < 100 && morning.IsPending(); ++i)
        {
            ASSERT_TRUE(morning.Frame(*scene));
            frame();
            EXPECT_NEAR(sun.m_TimeOfDayHours, calendarHour(), 0.05f) << "frame " << i << " shows another hour than the clock's";
        }
        ASSERT_FALSE(morning.IsPending());
        EXPECT_GE(Clock::Now(*scene), FirstDescent::kNewGameMorning);
        EXPECT_EQ(clock.Pacing.Speed, clock.StartSpeed) << "a new game runs";

        EXPECT_FALSE(clock.Rate.SunAtOnce);

        const u64 noon = 12 * 3600;
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, noon));
        EXPECT_LT(sun.m_TimeOfDayHours, 11.0f) << "the sun of an ordinary advance runs, it does not jump";
        EXPECT_TRUE(clock.Rate.SolarHandoff);
    }

    // Snow opens a run days after the season began, and the player builds nothing in between. Whoever keeps a list of
    // the open runs has to notice: the patrol once did not, held the run every morning, and nobody ever came.
    TEST(KestrelNovemberStart, GuestsComeOnceSnowOpensTheRunAfterTheSeasonBegan)
    {
        auto scene = NewGame(Json::object(), 725'839);
        World::OpenResort(*scene);
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto apply = [&](std::string_view command, const auto& payload)
        {
            const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        };
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, FirstDescent::kNewGameMorning));
        const auto& records = Construction::Find(*scene)->Records;
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 lift = records.Last().Id;
        // A red run needs more snow than a blue one, so it opens later.
        auto trail = FirstDescent::Run(*scene, *LiftTool::FindBuilt(*scene, lift));
        trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
        ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, trail));
        const u64 run = records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ lift }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + Construction::Find(*scene)->TestDurationSeconds));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ lift }));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ run }));

        const u64 season = 44; // 15 December
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, season * kSecondsPerDay + 11 * 3600));
        ASSERT_TRUE(Snow::IsRunClosedForSnow(*scene, run)) << "this winter must open the run after the season's first day, or the test proves nothing";
        EXPECT_EQ(Economy::Find(*scene)->VisitingToday, 0u);
        const u64 closedSigns = Signs::SourceKey(*scene);

        u64 day = season;
        while (day < season + 20 && Snow::IsRunClosedForSnow(*scene, run))
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, ++day * kSecondsPerDay + 11 * 3600));
        ASSERT_FALSE(Snow::IsRunClosedForSnow(*scene, run)) << "no snow for the run in this winter's December";
        EXPECT_NE(Signs::SourceKey(*scene), closedSigns) << "the signs still say closed";
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, ++day * kSecondsPerDay + 11 * 3600));
        EXPECT_GT(Economy::Find(*scene)->VisitingToday, 0u) << "the run is open and nobody comes";
    }

    // "First run opens" as the HUD asks for it: from morning to morning, stopping for an alert. The same game is
    // played twice: hour by hour, to learn when this winter opens the run, and then with the advance, which must
    // stand in that very hour by day, and on the next morning when the snow came overnight.
    TEST(KestrelNovemberStart, AnAdvanceStopsInTheHourTheFirstRunGetsItsSnow)
    {
        struct Winter
        {
            u64 Number;
            std::string_view Rating;
            bool OpensByDay;
        };
        // The first gets its snow in the evening of 15 December, the second at midday.
        for (const Winter winter : { Winter{ 725'839, "kestrel.piste_rule.eu_red", false }, Winter{ 100'005, "kestrel.piste_rule.eu_blue", true } })
        {
            SCOPED_TRACE(winter.Number);
            Ref<Scene> scene;
            u64 run = 0;
            CalendarConfig config;
            const auto apply = [&](std::string_view command, const auto& payload)
            {
                const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
                ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
                scene->OnUpdateRuntime(Timestep{ 0.0f });
                const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
                ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
            };
            // To the lifts' opening on 15 December, with a tow and a run the player has opened.
            const auto play = [&]
            {
                scene = NewGame(Json::object(), winter.Number);
                World::OpenResort(*scene);
                scene->OnUpdateRuntime(Timestep{ 0.0f });
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, FirstDescent::kNewGameMorning));
                const auto& records = Construction::Find(*scene)->Records;
                ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
                const u64 lift = records.Last().Id;
                auto trail = FirstDescent::Run(*scene, *LiftTool::FindBuilt(*scene, lift));
                trail.Advertised = ContentRef::FromId(winter.Rating);
                ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, trail));
                run = records.Last().Id;
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ lift }));
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + Construction::Find(*scene)->TestDurationSeconds));
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ lift }));
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ run }));
                config = Clock::ConfigOf(*Clock::Find(*scene));
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 44 * kSecondsPerDay + config.LiftsOpenSecond));
                ASSERT_EQ(Snow::AnyOpenRun(*scene), 0u) << "this winter must open the run after the season's first morning, or the test proves nothing";
            };
            ASSERT_NO_FATAL_FAILURE(play());
            u64 opens = 44 * kSecondsPerDay + config.LiftsOpenSecond - config.LiftsOpenSecond % 3600;
            while (opens < 64 * kSecondsPerDay && Snow::AnyOpenRun(*scene) == 0)
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, opens += 3600));
            ASSERT_EQ(Snow::AnyOpenRun(*scene), run) << "no snow for the run in this winter's December";
            const u64 hour = opens % kSecondsPerDay;
            const bool day = hour > config.LiftsOpenSecond && hour < config.LiftsCloseSecond;
            ASSERT_EQ(day, winter.OpensByDay) << "this winter opens its run at " << hour / 3600 << ":00 now; choose another one";
            const u64 morning = opens - hour + (hour > config.LiftsOpenSecond ? kSecondsPerDay : 0) + config.LiftsOpenSecond;

            ASSERT_NO_FATAL_FAILURE(play());
            const auto& clock = *Clock::Find(*scene);
            const u32 stops = ClockEventBit(ClockEventClass::LiftsOpen) | ClockEventBit(ClockEventClass::Alert) | ClockEventBit(ClockEventClass::SkiSeasonClose);
            for (u32 look = 0; look < 20 && Snow::AnyOpenRun(*scene) == 0; ++look)
            {
                ASSERT_NO_FATAL_FAILURE(apply(Clock::kAdvanceToCommand, AdvanceToCommand{ 0, stops, 0 }));
                for (u32 i = 0; i < 10'000 && clock.Pacing.Advancing; ++i)
                    scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                ASSERT_FALSE(clock.Pacing.Advancing);
            }
            ASSERT_EQ(Snow::AnyOpenRun(*scene), run);
            EXPECT_EQ(Clock::Now(*scene), day ? opens : morning);
            EXPECT_EQ(clock.Pacing.LastStop.EventClass, day ? ClockEventClass::Alert : ClockEventClass::LiftsOpen);
            EXPECT_EQ(clock.Pacing.LastStop.Code, day ? Snow::kFirstRunOpenAlertCode : 0u);
            // The patrol sweeps it first, and the piste says so at the stop already (#2177).
            if (day)
            {
                const auto told = Problems::About(*scene, run);
                EXPECT_TRUE(std::ranges::any_of(told, [](const auto& problem)
                                                { return problem.Cause == Problems::Cause::SweepPending; }))
                    << "guests are kept off it, and nobody says why";
            }

            // Once, not every hour.
            const auto alerts = [&]
            { return clock.State.Delivered[static_cast<sizet>(ClockEventClass::Alert)]; };
            const u64 raised = alerts();
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + 3 * kSecondsPerDay));
            EXPECT_EQ(alerts(), raised);
        }
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    // The same as a player does it: a new game from the start scene with its own scripts, never saved, and the HUD's
    // dialog. In this winter the run opens on 23 December at two in the morning. The HUD's script runs before the
    // build mode's here, whose copy of the snow's report was a frame old: the clock stood on the 24th.
    TEST(KestrelNovemberStart, InANewGameTheHudsAdvanceStopsOnTheMorningTheFirstRunIsOpen)
    {
        ASSERT_TRUE(StartScriptRuntimeOnce());
        auto scene = StartScene();
        scene->PrepareNewGameWorld({ .Seed = 145'800 });
        const SceneSession session(*scene);
        const auto apply = [&](std::string_view command, const auto& payload)
        {
            const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        };
        World::OpenResort(*scene);
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, FirstDescent::kNewGameMorning));
        const auto& records = Construction::Find(*scene)->Records;
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 lift = records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *LiftTool::FindBuilt(*scene, lift))));
        const u64 run = records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ lift }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + Construction::Find(*scene)->TestDurationSeconds));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ lift }));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ run }));
        const u64 opening = Clock::ConfigOf(*Clock::Find(*scene)).LiftsOpenSecond;
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 44 * kSecondsPerDay + opening));
        ASSERT_EQ(Snow::AnyOpenRun(*scene), 0u);

        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* advance = checks.GetMethod("AdvanceHud", 1);
        ASSERT_NE(advance, nullptr);
        i32 firstRun = 2; // AdvanceTarget.FirstRun
        void* arguments[] = { &firstRun };
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, advance, arguments, &threw);
        ASSERT_FALSE(threw);
        // The dialog sends one advance after another: it is there once the clock has stood still for a while.
        u32 still = 0;
        for (u32 i = 0; i < 20'000 && still < 30; ++i)
        {
            const u64 before = Clock::Now(*scene);
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            still = Clock::Now(*scene) == before ? still + 1 : 0;
        }
        EXPECT_EQ(Snow::AnyOpenRun(*scene), run);
        EXPECT_EQ(Clock::Now(*scene), 52 * kSecondsPerDay + opening) << "day " << Clock::Now(*scene) / kSecondsPerDay << " instead of 52, 23 December";
        // What the feed says of it: swept, still held by the patrol, and with a lift that stands still or is closed (#2177).
        ScriptClass seams("Kestrel.UI", "HudSeamChecks");
        MonoMethod* runs = seams.GetMethod("CheckRuns", 3);
        ASSERT_NE(runs, nullptr);
        const auto expectBest = [&](u32 best)
        {
            u32 opened = 1, snow = 1;
            void* expected[] = { &opened, &snow, &best };
            bool failed = false;
            (void)seams.InvokeMethod(nullptr, runs, expected, &failed);
            EXPECT_FALSE(failed) << "best run " << best;
        };
        const auto sweeps = [&](Patrol::SweepState state)
        {
            for (auto& sweep : Patrol::Find(*scene)->Runs)
                sweep.State = state;
        };
        ASSERT_NE(Patrol::Find(*scene), nullptr);
        ASSERT_FALSE(Patrol::Find(*scene)->Runs.IsEmpty());
        sweeps(Patrol::SweepState::Swept);
        expectBest(2);
        sweeps(Patrol::SweepState::Pending);
        expectBest(1);
        sweeps(Patrol::SweepState::Swept);
        ASSERT_NO_FATAL_FAILURE(apply(Lifts::kSetOperatorLimitCommand, Lifts::SetOperatorLimitCommand{ 0 }));
        expectBest(0);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kClose, Construction::ObjectCommand{ lift }));
        expectBest(0);
    }
#endif

    // Prints what a player's first open days are like, hour by hour: who comes, who waits and how long.
    // OLO_KESTREL_OPENING_DAYS lists the runs to play as winters:lifts:market:restaurant, for example "3:1:100:0,1:2:50:0".
    // The restaurant beside the bottom station: 0 none, 1 before the opening, 2 bought on the first evening.
    TEST(KestrelNovemberStart, OpeningDaysHourByHour)
    {
        const auto wanted = Env::Get("OLO_KESTREL_OPENING_DAYS");
        if (!wanted || wanted->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_OPENING_DAYS=3:1:100:0 to print the first open days";
        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        const auto normals = Weather::ReadSliceNormals(*content->Database);
        ASSERT_TRUE(normals);
        const auto need = Snow::NeedOf(content->Database.get(), "kestrel.piste_rule.eu_blue");

        const auto play = [&](u64 number, u32 lifts, u32 market, u32 restaurant)
        {
            ResetWaterSystems();
            auto scene = NewGame(Json::object(), number);
            World::OpenResort(*scene);
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            auto economies = scene->GetAllEntitiesWith<KestrelEconomyComponent>();
            ASSERT_NE(economies.begin(), economies.end());
            economies.get<KestrelEconomyComponent>(*economies.begin()).MarketPercent = market;
            const auto apply = [&](std::string_view command, const auto& payload)
            {
                const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
                ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
                scene->OnUpdateRuntime(Timestep{ 0.0f });
                const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
                ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
            };
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, FirstDescent::kNewGameMorning));

            // The tow and its run, and with the money that is left a second tow beside it with a run on its other side.
            const auto& records = Construction::Find(*scene)->Records;
            std::vector<u64> built, runs;
            ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
            built.push_back(records.Last().Id);
            const auto firstRun = FirstDescent::Run(*scene, *LiftTool::FindBuilt(*scene, built[0]));
            ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, firstRun));
            runs.push_back(records.Last().Id);
            if (lifts > 1)
            {
                const std::array line{ glm::vec2(3'575.0f, -2'805.0f), glm::vec2(3'585.0f, -3'020.0f) };
                auto second = Construction::ShapeAt(Construction::Kind::Lift, ContentRef::FromId("kestrel.lift.rope_tow"), 0, line, 2.0f);
                const auto quote = Construction::QuotePlacement(*scene, second);
                ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
                second.QuotedCost = quote.Cost;
                second.Uses = quote.Required;
                ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, second));
                built.push_back(records.Last().Id);
                const auto tow = LiftTool::FindBuilt(*scene, built[1]);
                ASSERT_TRUE(tow);
                bool drawn = false;
                std::set<std::string> refused;
                // A run leaves a station above it and reaches one from below, so the corners stand beyond both.
                for (const std::string_view rating : { "kestrel.piste_rule.eu_blue", "kestrel.piste_rule.eu_red" })
                {
                    for (const i32 above : { 100, 400, 900 })
                    {
                        for (const i32 below : { 100, 400, 900 })
                        {
                            for (i32 aside = 1'600; aside <= 4'400 && !drawn; aside += 200)
                            {
                                auto trail = firstRun;
                                trail.Advertised = ContentRef::FromId(rating);
                                trail.From = tow->Top;
                                trail.To = tow->Bottom;
                                trail.Points[0] = { 358'500, -302'000 };
                                trail.Points[1] = { 358'500 + aside, -302'000 - above };
                                trail.Points[2] = { 357'500 + aside, -280'500 + below };
                                trail.Points[3] = { 357'500, -280'500 };
                                const auto preview = Construction::GetTrailPreview(*scene, trail);
                                if (!preview.Verdict.Accepted)
                                {
                                    refused.insert(preview.Verdict.Reason);
                                    continue;
                                }
                                trail.QuotedCost = preview.Cost;
                                trail.TerrainSource = preview.Required.TerrainSource;
                                trail.ForestSource = preview.Required.ForestSource;
                                ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, trail));
                                runs.push_back(records.Last().Id);
                                std::cout << "[Opening] the second run: " << rating << ", " << aside / 100 << " m beside its tow\n";
                                drawn = true;
                            }
                        }
                    }
                }
                for (const auto& reason : refused)
                {
                    if (!drawn)
                        std::cout << "[Opening] refused: " << reason << '\n';
                }
                ASSERT_TRUE(drawn);
            }
            const auto cash = [&]
            { return Ledger::Balance(*Ledger::FindBook(*Ledger::Find(*scene), Construction::kBook), Ledger::Account::Cash); };
            std::cout << "[Opening] winter " << number << ", lifts " << lifts << ", market " << market << " %, restaurant " << restaurant << ": " << cash() << " left after building\n";
            for (const u64 lift : built)
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ lift }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + Construction::Find(*scene)->TestDurationSeconds));
            for (const auto& objects : { built, runs })
            {
                for (const u64 object : objects)
                    ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ object }));
            }

            const auto openRestaurant = [&]
            {
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kPlace, FirstDescent::Restaurant(*scene)));
                const u64 kitchen = records.Last().Id;
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ kitchen }));
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + Construction::Find(*scene)->TestDurationSeconds));
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ kitchen }));
                std::cout << "[Opening] a restaurant opens, " << cash() << " left\n";
            };
            if (restaurant == 1)
                ASSERT_NO_FATAL_FAILURE(openRestaurant());

            // The season opens on 15 December, 44 days after the start; on to the first morning with snow on the run.
            u64 day = 44;
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, day * kSecondsPerDay + 8 * 3'600));
            while (Snow::IsRunClosedForSnow(*scene, runs[0]) && day < 75)
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, ++day * kSecondsPerDay + 8 * 3'600));
            for (const u64 first = day, last = day + 3; day < last; ++day)
            {
                const auto date = [&]
                { return Today(*scene); }();
                static constexpr std::array<const char*, 7> kWeek{ "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
                std::cout << std::format("[Opening] {} {}-{:02}-{:02}\n[Opening] hour present waiting queue_min posted_min mood arrived rides/guest left_tired unhappy closing other\n",
                                         kWeek[static_cast<sizet>((Calendar::DaysFromCivil(date.Year, date.Month, date.Day) % 7 + 11) % 7)], date.Year, date.Month, date.Day);
                for (u64 hour = 9; hour <= 17; ++hour)
                {
                    ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, day * kSecondsPerDay + hour * 3'600));
                    u64 waiting = 0;
                    u32 longest = 0, posted = 0;
                    for (const auto& lift : Lifts::Find(*scene)->Operated)
                    {
                        waiting += lift.QueueLength();
                        longest = std::max(longest, Lifts::WaitEstimateSeconds(*scene, lift));
                        posted = std::max(posted, Lifts::AverageWaitSecondsToday(lift));
                    }
                    const auto* guests = Guests::Find(*scene);
                    ASSERT_NE(guests, nullptr);
                    const u64 present = static_cast<u64>(guests->Present.Num()) - guests->Departed;
                    const auto left = [&](Guests::Departure why)
                    { return guests->LeftToday[static_cast<sizet>(why)]; };
                    std::cout << std::format("[Opening] {:>4} {:>7} {:>7} {:>9} {:>10} {:>4} {:>7} {:>11.1f} {:>10} {:>7} {:>7} {:>5}\n", hour, present, waiting, longest / 60, posted / 60,
                                             present > 0 ? guests->MoodSum / present : 0, guests->ArrivedToday,
                                             static_cast<f64>(guests->RidesToday) / static_cast<f64>(std::max<u64>(guests->ArrivedToday, 1)), left(Guests::Departure::Tired),
                                             left(Guests::Departure::Unhappy), left(Guests::Departure::Closing), left(Guests::Departure::NoTerrain) + left(Guests::Departure::Injured));
                }
                const auto& economy = *Economy::Find(*scene);
                std::cout << std::format("[Opening] day: {} thought of coming, {} came, {} stayed away; satisfaction {}, cash {}\n", economy.CandidatesToday, economy.VisitingToday,
                                         economy.ChoseNotToVisitToday, Guests::Satisfaction(*Guests::Find(*scene)), cash());
                const auto told = [&](Guests::Reason why)
                { return Guests::Find(*scene)->Day.Complaints[static_cast<sizet>(why)]; };
                constexpr u32 kBoth = 1u << static_cast<u32>(Guests::Reason::Hunger) | 1u << static_cast<u32>(Guests::Reason::Cold);
                const auto both = std::ranges::count_if(Guests::Find(*scene)->Present, [](const Guests::Guest& guest)
                                                        { return (guest.Day.Complaints & kBoth) == kBoth; });
                std::cout << "[Opening] meals sold: " << Guests::Find(*scene)->Day.Meals << ", hungry: " << told(Guests::Reason::Hunger)
                          << ", cold: " << told(Guests::Reason::Cold) << ", both: " << both << '\n';
                if (restaurant == 2 && day == first)
                    ASSERT_NO_FATAL_FAILURE(openRestaurant());
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, (day + 1) * kSecondsPerDay + 8 * 3'600));
            }
            // What four weeks of it earn: when is the next lift paid for?
            std::cout << "[Opening] after_days came posted_min satisfaction cash\n";
            for (u32 since = 4; since <= 28; ++since, ++day)
            {
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, day * kSecondsPerDay + 18 * 3'600));
                u32 posted = 0;
                for (const auto& lift : Lifts::Find(*scene)->Operated)
                    posted = std::max(posted, Lifts::AverageWaitSecondsToday(lift));
                std::cout << std::format("[Opening] {:>10} {:>4} {:>10} {:>12} {:>6}\n", since, Economy::Find(*scene)->VisitingToday, posted / 60, Guests::Satisfaction(*Guests::Find(*scene)), cash());
            }
        };

        std::istringstream list(*wanted);
        for (std::string entry; std::getline(list, entry, ',');)
        {
            u64 winters = 0;
            u32 lifts = 0, market = 0, restaurant = 0;
            char first = 0, second = 0, third = 0;
            std::istringstream fields(entry);
            ASSERT_TRUE(fields >> winters >> first >> lifts >> second >> market >> third >> restaurant && first == ':' && second == ':' && third == ':') << entry;
            for (u64 number = 1; winters > 0 && number < 1'000; ++number)
            {
                if (!Snow::IsGoodFirstWinter(*normals, number, FirstDescent::kBaseAltitudeMetres, need))
                    continue;
                ASSERT_NO_FATAL_FAILURE(play(number, lifts, market, restaurant)) << entry;
                --winters;
            }
        }
    }
} // namespace Kestrel::Tests
