// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Guest scale from the first version (AUD-21, #1745): the kestrel.cp1.guests
// fixture, the one OloServer runs for the 1k to 200k ladder and the per-speed rate
// runs (Fixtures/cp1-guests.json), simulated for an operating day in-process at
// its 1k rung. Every guest arrives, buys a pass, chooses lifts and runs, queues and
// rides, and goes home: arrivals are conserved, every guest with a lift is in that
// lift's queue or line, the revenue is in the ledger and the ledger balances. The
// wall time per simulated hour is a test property; the PR's CPU per simulated
// hour comes from Release OloServer runs of the same fixture.

#include "KestrelTestSupport.h"

#include "Kestrel/Guests/KestrelGuests.h"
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

    TEST(KestrelGuestsScale, AThousandVisitorsCanUseAConstructedRestaurant)
    {
        const Json fixture = LoadDocument("cp1-guests.json");
        Json configuration = LoadDocument("cp1-guests-ladder.json").at("configurations").at(0);
        configuration["data"]["restaurant"] = 1u;
        auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
        const u32 steps = configuration.at("engine_steps").get<u32>();
        for (u32 step = 0; step < steps; ++step)
            scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
        Json metrics = Json::object();
        Json invariants = Json::object();
        GameModuleHost::GetActive()->GetFixtureHooks().Inspect(*scene, fixture, configuration.at("data"), metrics, invariants);
        SCOPED_TRACE(metrics.dump());
        EXPECT_GT(metrics.at("guests").at("meals").get<u64>(), 500u);
        EXPECT_GT(metrics.at("guests").at("crashes").get<u64>(), 0u);
        EXPECT_EQ(invariants.at("guest_meals_posted"), Json(true));
        for (const auto& [name, result] : invariants.items())
            EXPECT_EQ(result, Json(true)) << name;
    }

    TEST(KestrelGuestsScale, AThousandGuestsSkiAnOperatingDayOnARepresentativeNetwork)
    {
        const Json fixture = LoadDocument("cp1-guests.json");
        const Json configuration = LoadDocument("cp1-guests-ladder.json").at("configurations").at(0);
        ASSERT_EQ(configuration.at("id"), "guests-1k");
        const u32 steps = configuration.at("engine_steps").get<u32>();
        auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
        ASSERT_NE(Guests::Find(*scene), nullptr);

        const u64 first = Clock::Now(*scene);
        const auto start = std::chrono::steady_clock::now();
        for (u32 step = 0; step < steps; ++step)
            scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
        const f64 wallSeconds = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
        ASSERT_EQ(Clock::Now(*scene), first + 60ull * steps);

        Json metrics = Json::object();
        Json invariants = Json::object();
        GameModuleHost::GetActive()->GetFixtureHooks().Inspect(*scene, fixture, configuration.at("data"), metrics, invariants);
        SCOPED_TRACE(metrics.dump());
        for (const char* name : { "guests_conserved", "guest_counts_consistent", "guests_with_lifts_placed", "guest_revenue_posted", "guest_meals_posted", "guest_peak_reached", "lift_costs_posted",
                                  "ledger_balanced", "clock_delivery" })
        {
            ASSERT_TRUE(invariants.contains(name)) << name;
            EXPECT_EQ(invariants.at(name), Json(true)) << name;
        }
        const auto& guests = metrics.at("guests");
        EXPECT_GE(guests.at("peak_present").get<u32>(), 1'000u);
        EXPECT_GT(guests.at("rides").get<u64>(), 5'000u) << "a thousand guests ride all day";
        EXPECT_GT(guests.at("runs").get<u64>(), guests.at("rides").get<u64>()) << "every ride is followed by runs";
        EXPECT_EQ(guests.at("present").get<u32>(), 0u) << "by 18:00 every day visitor is home";
        EXPECT_EQ(guests.at("recovered").get<u64>(), 0u);

        const f64 simulatedHours = 60.0 * steps / 3600.0;
        RecordProperty("peak_present", std::to_string(guests.at("peak_present").get<u32>()));
        RecordProperty("rides", std::to_string(guests.at("rides").get<u64>()));
        RecordProperty("wall_ms_per_simulated_hour", std::format("{:.3f}", wallSeconds * 1'000.0 / simulatedHours));
        RecordProperty("digest", StateDigest::Compute(*scene).ToString());
    }
} // namespace Kestrel::Tests
