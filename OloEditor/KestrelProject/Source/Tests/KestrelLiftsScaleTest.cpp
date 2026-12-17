// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Lift scale evidence early (AUD-21, #1743): the kestrel.cp1.lifts fixture, the one
// OloServer runs for the CPU measurement (Fixtures/cp1-lifts.json), simulated for
// an operating day in-process. Dozens of lifts of every 1950-65 type carry
// thousands of riders an hour at representative load (a saturated mixed-skill
// queue); riders are conserved, the costs post, and the ledger balances. The
// wall time per simulated hour is recorded as a test property; the PR's CPU per
// simulated hour comes from a Release OloServer run of the same fixture.

#include "KestrelTestSupport.h"

#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <format>
#include <fstream>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;
        constexpr u64 kSeed = 42;
        constexpr f32 kFixedStep = 1.0f / 60.0f;

        Json LoadDocument(const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return Json::parse(input);
        }
    } // namespace

    // The 96-lift stress configuration builds every lift record: its opening
    // capital pays for the lift-kind records at the content's prices (#1990).
    TEST(KestrelLiftsScale, TheStressConfigurationAffordsAllItsLifts)
    {
        const Json fixture = LoadDocument("cp1-lifts.json");
        const Json configuration = LoadDocument("cp1-lifts-batch.json").at("configurations").at(1);
        ASSERT_EQ(configuration.at("id"), "lifts-96");
        auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
        ASSERT_NE(scene, nullptr);
        const auto* lifts = Lifts::Find(*scene);
        ASSERT_NE(lifts, nullptr);
        EXPECT_EQ(lifts->Operated.Num(), 96);
    }

    TEST(KestrelLiftsScale, DozensOfLiftsCarryThousandsOfRidersAnHourThroughAnOperatingDay)
    {
        const Json fixture = LoadDocument("cp1-lifts.json");
        const Json configuration = LoadDocument("cp1-lifts-batch.json").at("configurations").at(0);
        ASSERT_EQ(configuration.at("id"), "lifts-48");
        const u32 steps = configuration.at("engine_steps").get<u32>();
        auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
        const auto* lifts = Lifts::Find(*scene);
        ASSERT_NE(lifts, nullptr);
        ASSERT_EQ(lifts->Operated.Num(), 48);

        // Keep the fixture source and machines, but pay actual operators.
        ASSERT_TRUE(scene->GetGameState().Commands.Submit(*scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 0, 0 }).Accepted);
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_EQ(lifts->Staffing, Lifts::StaffingPolicy::Required);
        // The server's single-step entry: one tick (60 simulated seconds) a step,
        // from the minute the fixture's station test runs took.
        const u64 first = Clock::Now(*scene);
        const auto start = std::chrono::steady_clock::now();
        for (u32 step = 0; step < steps; ++step)
            scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
        const f64 wallSeconds = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
        ASSERT_EQ(Clock::Now(*scene), first + 60ull * steps);

        Json metrics = Json::object();
        Json invariants = Json::object();
        GameModuleHost::GetActive()->GetFixtureHooks().Inspect(*scene, fixture, configuration.at("data"), metrics, invariants);
        for (const char* name : { "lift_riders_conserved", "lift_costs_posted", "ledger_balanced", "clock_delivery" })
        {
            ASSERT_TRUE(invariants.contains(name)) << name;
            EXPECT_EQ(invariants.at(name), Json(true)) << name;
        }
        const auto& lift = metrics.at("lifts");
        // Eight operating hours, 08:30 to 16:30, and the queues served after.
        const u64 boarded = lift.at("boarded").get<u64>();
        EXPECT_GT(boarded / 8, 10'000u) << "thousands of riders an hour across the resort";
        EXPECT_GT(lift.at("queuing").get<u64>() + lift.at("on_line").get<u64>(), 0u) << "a saturated day ends with its last queues still riding";
        EXPECT_GT(lift.at("seats_missed").get<u64>(), 0u) << "the mixed queue's beginners miss seats";
        EXPECT_EQ(lift.at("turned_away").get<u64>(), 0u);

        const f64 simulatedHours = 60.0 * steps / 3600.0;
        EXPECT_EQ(lifts->Roster.Hired, 48u);
        EXPECT_EQ(lifts->UnpostedWages, 0);
        const auto* book = Ledger::FindBook(*Ledger::Find(*scene), Construction::kBook);
        ASSERT_NE(book, nullptr);
        const i64 wages = Ledger::Balance(*book, Ledger::Account::Wages);
        EXPECT_GE(wages, 48 * 8 * lifts->Roster.HourlyWage);
        RecordProperty("wages_minor", std::to_string(wages));
        RecordProperty("lifts", "48");
        RecordProperty("riders_boarded", std::to_string(boarded));
        RecordProperty("riders_per_operating_hour", std::to_string(boarded / 8));
        RecordProperty("wall_ms_per_simulated_hour", std::format("{:.3f}", wallSeconds * 1'000.0 / simulatedHours));
        RecordProperty("digest", StateDigest::Compute(*scene).ToString());
    }
} // namespace Kestrel::Tests
