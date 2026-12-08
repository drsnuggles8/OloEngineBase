#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelFixture.h"

#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Probe/KestrelProbeSystem.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <numeric>
#include <stdexcept>
#include <string>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;
        constexpr u64 kProbeIdBase = 18'480'000;
        constexpr Ledger::BookKey kBook{ 1, 1 };

        u32 ReadUnsigned(const Json& values, const char* key, u32 minimum, u32 maximum)
        {
            const auto& value = values.at(key);
            if (!value.is_number_unsigned() || value.get<u64>() < minimum || value.get<u64>() > maximum)
                throw std::invalid_argument(std::string(key) + " is outside its supported integer range");
            return value.get<u32>();
        }

        void Prepare(Scene& scene, const Json& fixture, const Json& config, u64 seed)
        {
            if (fixture.at("id") != "kestrel.cp0.probes" || fixture.at("version") != 1)
                throw std::invalid_argument("unsupported KESTREL fixture id or version");
            const auto& data = fixture.at("data");
            if (data.size() != 2 || config.size() != 2)
                throw std::invalid_argument("unexpected fields in the KESTREL fixture or configuration");
            const u32 openingCapital = ReadUnsigned(data, "opening_capital_minor", 1, 1'000'000'000);
            const u32 clockRate = ReadUnsigned(data, "clock_rate", 60, 3'600);
            const u32 population = ReadUnsigned(config, "population", 1, 200'000);
            const auto rateScale = static_cast<f32>(ReadUnsigned(config, "probe_rate_percent", 0, 1000)) / 100.0f;

            Entity world = scene.CreateEntityWithUUID(UUID(Simulation::kSimulationEntityId), "Fixture World");
            world.AddComponent<KestrelSimulationComponent>().WorldSeed = seed;
            auto& clock = world.AddComponent<KestrelClockComponent>();
            clock.Speed1Rate = clockRate;
            clock.StepBudgetMicroseconds = 0; // the deterministic instant limit still applies
            clock.DriveTimeOfDay = false;
            Clock::Schedule(clock.State, clock.TickSeconds, ClockEventClass::Scheduled, 1);

            auto& ledger = world.AddComponent<KestrelLedgerComponent>();
            if (const auto posting = Ledger::OpenBook(ledger, kBook, { clock.StartYear, clock.StartMonth }, openingCapital);
                posting != Ledger::PostingError::None)
                throw std::runtime_error(std::string(Ledger::Describe(posting)));

            (void)Simulation::Ensure(scene);
            auto& guests = Simulation::Rng(scene, RngDomain::Guests);
            for (u32 i = 0; i < population; ++i)
            {
                Entity entity = scene.CreateEntityWithUUID(UUID(kProbeIdBase + i), "Fixture Probe");
                auto& probe = entity.AddComponent<KestrelProbeComponent>();
                // One draw per probe, independent of the rate configuration. An
                // overlapping probe id gets the same draw even at another rung.
                probe.Rate = (1.0f + guests.UniformFloat01()) * rateScale;
            }
        }

        GameFixtureWork ReadWork(const Scene& scene)
        {
            if (const auto* clock = Clock::Find(scene))
            {
                const u64 events = std::accumulate(clock->State.Delivered.begin(), clock->State.Delivered.end(), u64{ 0 });
                return { clock->State.Now, clock->State.Now / clock->TickSeconds, events };
            }
            return {};
        }

        void Inspect(const Scene& scene, Json& metrics, Json& invariants)
        {
            const auto* clock = Clock::Find(scene);
            const auto* ledger = Ledger::Find(scene);
            const auto* simulation = Simulation::Find(scene);

            u64 probeCount = 0;
            u64 probeUpdates = 0;
            bool probesValid = true;
            const auto probes = scene.GetAllEntitiesWith<KestrelProbeComponent>();
            for (const auto entity : probes)
            {
                const auto& probe = probes.get<KestrelProbeComponent>(entity);
                ++probeCount;
                probeUpdates += probe.Ticks;
                probesValid = probesValid && probe.Ticks == scene.GetSimulationTick() && std::isfinite(probe.Accumulated);
            }
            const auto ledgerIssue = ledger ? Ledger::CheckInvariants(*ledger) : "fixture ledger missing";
            const bool clockValid = clock && !clock->Rate.ConfigErrorReported && !clock->Rate.Saturated &&
                                    clock->State.Delivered[static_cast<sizet>(ClockEventClass::Scheduled)] ==
                                        static_cast<u64>(clock->State.Now >= clock->TickSeconds);
            invariants["ledger_balanced"] = ledgerIssue.empty() ? Json(nullptr) : Json(ledgerIssue);
            invariants["clock_delivery"] = clockValid ? Json(nullptr) : Json("clock invalid, saturated or scheduled event count differs");
            invariants["probe_steps"] = probesValid && probeCount > 0 ? Json(nullptr) : Json("probes are absent, non-finite or missed steps");

            metrics["probe_count"] = probeCount;
            metrics["probe_updates"] = probeUpdates;
            metrics["ledger_postings"] = ledger ? Json(ledger->PostingCount) : Json(nullptr);
            metrics["guest_rng_state"] = simulation ? Json(std::to_string(Simulation::EffectiveRng(*simulation, RngDomain::Guests).State)) : Json(nullptr);
        }
    } // namespace

    void RegisterFixture(GameModuleRegistry& registry)
    {
        registry.SetFixtureHooks({ &Prepare, &ReadWork, &Inspect });
    }
} // namespace Kestrel
