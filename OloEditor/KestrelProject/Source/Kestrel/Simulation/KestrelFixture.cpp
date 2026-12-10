#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelFixture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Probe/KestrelProbeSystem.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReferenceComponent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <array>
#include <cstddef>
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
        constexpr u64 kPlacementTerrainId = kProbeIdBase - 2;
        constexpr u64 kPlacementSiteId = kProbeIdBase - 1;
        constexpr Ledger::BookKey kBook{ 1, 1 };
        constexpr char kWeatherFixture[] = "kestrel.cp0.weather";

        u32 ReadUnsigned(const Json& values, const char* key, u32 minimum, u32 maximum)
        {
            const auto& value = values.at(key);
            if (!value.is_number_unsigned() || value.get<u64>() < minimum || value.get<u64>() > maximum)
                throw std::invalid_argument(std::string(key) + " is outside its supported integer range");
            return value.get<u32>();
        }

        constexpr u32 kNetworkColumns = 24;
        constexpr u32 kNetworkRows = 16;
        constexpr u32 kNetworkNodes = kNetworkColumns * kNetworkRows;

        PisteNetwork::Id NodeId(u32 column, u32 row)
        {
            return 1 + row * kNetworkColumns + column;
        }

        PisteNetwork::Point Position(u32 column, u32 row)
        {
            return { static_cast<i32>(column * 10'000), static_cast<i32>(row * 10'000) };
        }

        template<typename T>
        void ApplyNetworkEdit(Scene& scene, std::string_view command, const T& edit)
        {
            auto& queue = scene.GetGameState().Commands;
            const auto receipt = queue.Submit(scene, command, edit);
            if (!receipt.Accepted)
                throw std::runtime_error(receipt.Reason);
            queue.ApplyPending(scene);
            if (const auto outcome = queue.GetOutcome(receipt.Id); outcome.Status != GameCommandStatus::Applied)
                throw std::runtime_error(outcome.Reason);
        }

        void PrepareNetwork(Scene& scene)
        {
            using namespace PisteNetwork;
            for (u32 row = 0; row < kNetworkRows; ++row)
            {
                const auto kind = row == 0 || row == kNetworkRows - 1 ? NodeKind::LiftStation : NodeKind::Junction;
                for (u32 column = 0; column < kNetworkColumns; ++column)
                    ApplyNetworkEdit(scene, kEditNode, Node{ NodeId(column, row), Position(column, row), kind });
            }

            Id segment = 1;
            for (u32 row = 0; row + 1 < kNetworkRows; ++row)
            {
                for (u32 column = 0; column < kNetworkColumns; ++column)
                {
                    const u32 neighbour = row % 2 == 0 ? column + 1 : (column > 0 ? column - 1 : kNetworkColumns);
                    for (const u32 next : { column, neighbour })
                    {
                        if (next >= kNetworkColumns)
                            continue;
                        CorridorEdit corridor;
                        corridor.Edge = { segment++, NodeId(column, row), NodeId(next, row + 1), next == column ? 12u : 18u, 32 };
                        corridor.SampleCount = 2;
                        corridor.Samples[0] = { Position(column, row), static_cast<i32>((kNetworkRows - row) * 2'000), 2'000 };
                        corridor.Samples[1] = { Position(next, row + 1), corridor.Samples[0].Height - 2'000, 1'600 };
                        ApplyNetworkEdit(scene, kEditCorridor, corridor);
                    }
                }
            }

            for (u32 column = 0; column < kNetworkColumns; ++column)
                ApplyNetworkEdit(scene, kEditLift, Link{ segment++, NodeId(column, kNetworkRows - 1), NodeId(column, 0), 180, 90 });
        }

        bool CheckPath(const PisteNetwork::Network& network, const PisteNetwork::RouteRequest& request,
                       const PisteNetwork::AvailabilityProvider& availability)
        {
            const auto arrival = network.FindArrival(request, availability);
            const auto path = network.FindPath(request, availability);
            if (!arrival || !path || path->Arrival != *arrival)
                return false;

            auto from = request.From;
            u64 time = request.Departure;
            const auto& segments = network.GetGraph().Segments;
            for (const auto id : path->Segments)
            {
                const auto segment = segments.find(id);
                if (segment == segments.end() || segment->second.From != from)
                    return false;
                from = segment->second.To;
                time += segment->second.TravelSeconds;
            }
            return from == request.To && time == *arrival;
        }

        void InspectNetwork(const Scene& scene, const PisteNetwork::Network& network, u64 population, Json& metrics, Json& invariants)
        {
            using Clock = std::chrono::steady_clock;
            const auto request = [](u64 guest) -> PisteNetwork::RouteRequest
            {
                // All pairs have a path. Vary start, destination and trip
                // length while issuing the same requests in both workloads.
                const u64 from = 1 + (guest * 71) % kNetworkNodes;
                const u64 to = 1 + (guest * 139 + guest / kNetworkNodes) % kNetworkNodes;
                return { from, to, 0 };
            };
            const PisteNetwork::AvailabilityProvider operatingHours = [](PisteNetwork::ElementKind kind, PisteNetwork::Id id)
            {
                using namespace PisteNetwork;
                if (kind == ElementKind::Segment && id == 2)
                    return OperatingWindow{ Availability::Closed };
                return OperatingWindow{ Availability::Open, 28'800 };
            };
            const auto availability = PisteNetwork::MakeAvailabilitySnapshot(scene, network, operatingHours);
            PisteNetwork::QueryWork routeWork;
            const auto routeStart = Clock::now();
            u64 arrivals = 0;
            u64 arrivalSum = 0;
            for (u64 guest = 0; guest < population; ++guest)
            {
                if (const auto arrival = network.FindArrival(request(guest), availability, &routeWork))
                {
                    ++arrivals;
                    arrivalSum += *arrival;
                }
            }
            const auto routeEnd = Clock::now();
            PisteNetwork::QueryWork pathWork;
            u64 paths = 0;
            u64 pathSum = 0;
            u64 traversals = 0;
            for (u64 guest = 0; guest < population; ++guest)
            {
                if (const auto path = network.FindPath(request(guest), availability, &pathWork))
                {
                    ++paths;
                    pathSum += path->Arrival;
                    traversals += static_cast<u64>(path->Segments.Num());
                }
            }
            const auto pathEnd = Clock::now();
            const auto routeSeconds = std::chrono::duration<f64>(routeEnd - routeStart).count();
            const auto pathSeconds = std::chrono::duration<f64>(pathEnd - routeEnd).count();
            const auto& graph = network.GetGraph();
            metrics["piste_network"] = {
                { "nodes", graph.Nodes.size() },
                { "ski_segments", network.GetCorridors().size() },
                { "lifts", graph.Segments.size() - network.GetCorridors().size() },
                { "route_queries", arrivals },
                { "path_queries", paths },
                { "route_queries_per_second", routeSeconds > 0 ? static_cast<f64>(arrivals) / routeSeconds : 0.0 },
                { "path_queries_per_second", pathSeconds > 0 ? static_cast<f64>(paths) / pathSeconds : 0.0 },
                { "route_seconds", routeSeconds },
                { "path_seconds", pathSeconds },
                { "path_segments_returned", traversals },
                { "route_nodes_settled", routeWork.SettledNodes },
                { "route_edges_examined", routeWork.ExaminedEdges },
                { "slowest_query_workload", pathSeconds >= routeSeconds ? "path" : "arrival" },
            };
            bool valid = arrivals == population && paths == population && arrivalSum == pathSum &&
                         routeWork.SettledNodes == pathWork.SettledNodes && routeWork.ExaminedEdges == pathWork.ExaminedEdges;
            // Keep verification out of the measured passes. A same-node request
            // has a valid empty path and still agrees with its arrival query.
            for (u64 guest = 0; guest < population && valid; ++guest)
                valid = CheckPath(network, request(guest), availability);
            invariants["piste_paths_agree"] = valid ? Json(true) : Json("network routes or paths are missing or disagree");
        }

        template<sizet Size>
        std::array<std::byte, Size> DecodePayload(const Json& encoded, const char* name)
        {
            std::array<std::byte, Size> payload{};
            if (!encoded.is_array() || encoded.size() != payload.size())
                throw std::invalid_argument(std::string(name) + " must contain the command's bytes");
            for (sizet index = 0; index < payload.size(); ++index)
            {
                const auto& byte = encoded[index];
                if (!byte.is_number_unsigned() || byte.get<u64>() > 255)
                    throw std::invalid_argument(std::string(name) + " contains a value outside the byte range");
                payload[index] = static_cast<std::byte>(byte.get<u8>());
            }
            return payload;
        }

        // An advance the HUD recorded (#1995): OloServer runs the same command bytes.
        void PrepareAdvance(Scene& scene, const Json& encoded)
        {
            const auto payload = DecodePayload<sizeof(AdvanceToCommand)>(encoded, "advance_payload");
            const auto receipt = scene.GetGameState().Commands.SubmitBytes(scene, Clock::kAdvanceToCommand, payload);
            if (!receipt.Accepted)
                throw std::runtime_error("recorded advance refused: " + receipt.Reason);
        }

        void PreparePlacement(Scene& scene, const Json& encoded)
        {
            const auto payload = DecodePayload<sizeof(Construction::PlacementCommand)>(encoded, "placement_payload");
            scene.CreateEntityWithUUID(UUID(kPlacementTerrainId), "Fixture terrain").AddComponent<TerrainComponent>();
            auto& site = scene.CreateEntityWithUUID(UUID(kPlacementSiteId), "Fixture site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kPlacementTerrainId;
            Construction::InitializeParcel(scene, site);
            const auto receipt = scene.GetGameState().Commands.SubmitBytes(scene, Construction::kPlace, payload);
            if (!receipt.Accepted)
                throw std::runtime_error("recorded placement refused: " + receipt.Reason);
        }

        void Prepare(Scene& scene, const Json& fixture, const Json& config, u64 seed)
        {
            const bool network = fixture.at("id") == "kestrel.cp0.piste-network";
            const bool weather = fixture.at("id") == kWeatherFixture;
            if ((!network && !weather && fixture.at("id") != "kestrel.cp0.probes") || fixture.at("version") != 1)
                throw std::invalid_argument("unsupported KESTREL fixture id or version");
            const auto& data = fixture.at("data");
            const auto placement = config.find("placement_payload");
            const bool replayPlacement = !network && placement != config.end();
            const auto advance = config.find("advance_payload");
            const bool replayAdvance = !network && advance != config.end();
            if (data.size() != 2 || config.size() != 2u + (replayPlacement ? 1u : 0u) + (replayAdvance ? 1u : 0u))
                throw std::invalid_argument("unexpected fields in the KESTREL fixture or configuration");
            const u32 openingCapital = ReadUnsigned(data, "opening_capital_minor", 1, 1'000'000'000);
            const u32 clockRate = ReadUnsigned(data, "clock_rate", 60, 3'600);
            const u32 population = ReadUnsigned(config, "population", 1, 200'000);
            const auto rateScale = static_cast<f32>(ReadUnsigned(config, "probe_rate_percent", 0, 1000)) / 100.0f;

            Entity world = scene.CreateEntityWithUUID(UUID(Simulation::kSimulationEntityId), "Fixture World");
            world.AddComponent<KestrelSimulationComponent>().WorldSeed = seed;
            auto& clock = world.AddComponent<KestrelClockComponent>();
            clock.Speed1Rate = weather ? 60 * kSecondsPerDay : clockRate;
            if (weather)
            {
                // A flat reference fixture isolates the regional fit. The
                // authored heightfield has its own integration coverage.
                world.AddComponent<KestrelGeoReferenceComponent>();
                world.AddComponent<KestrelWeatherComponent>();
                clock.StartMonth = Weather::kClimateYearStartMonth;
            }
            clock.StepBudgetMicroseconds = 0; // the deterministic instant limit still applies
            clock.DriveTimeOfDay = false;
            Clock::Schedule(clock.State, clock.TickSeconds, ClockEventClass::Scheduled, 1);

            auto& ledger = world.AddComponent<KestrelLedgerComponent>();
            if (const auto posting = Ledger::OpenBook(ledger, kBook, { clock.StartYear, clock.StartMonth }, openingCapital);
                posting != Ledger::PostingError::None)
                throw std::runtime_error(std::string(Ledger::Describe(posting)));

            if (network)
                PrepareNetwork(scene);
            if (replayPlacement)
                PreparePlacement(scene, *placement);
            if (replayAdvance)
                PrepareAdvance(scene, *advance);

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

        void Observe(const Scene& scene, const Json& fixture, Json& metrics)
        {
            if (fixture.at("id") != kWeatherFixture)
                return;
            const auto* weather = Weather::Find(scene);
            const auto* clock = Clock::Find(scene);
            if (!weather || !clock || weather->DayStart == kNoWeatherDay)
                return;
            const auto date = Calendar::DateOf(weather->DayStart, Clock::ConfigOf(*clock));
            if (date.Month >= 5 && date.Month <= 9)
                return;
            auto& winter = metrics["weather"];
            if (winter.is_null())
                winter = { { "last_day", kNoWeatherDay }, { "days", 0 }, { "valley_temperature_sum_c", 0.0 }, { "summit_temperature_sum_c", 0.0 }, { "valley_snowfall_mm_swe", 0.0 }, { "summit_snowfall_mm_swe", 0.0 } };
            if (winter.at("last_day") == weather->DayStart)
                return;
            const auto valley = Weather::Sample(scene, { 0.0f, Weather::kValleyFloorMetres, 0.0f });
            const auto summit = Weather::Sample(scene, { 0.0f, 2244.0f, 0.0f });
            if (!valley || !summit)
                return;
            winter["last_day"] = weather->DayStart;
            winter["days"] = winter.at("days").get<u32>() + 1;
            winter["valley_temperature_sum_c"] = winter.at("valley_temperature_sum_c").get<f64>() + valley->TemperatureC;
            winter["summit_temperature_sum_c"] = winter.at("summit_temperature_sum_c").get<f64>() + summit->TemperatureC;
            if (Climate::Kind(*valley) == Climate::Precipitation::Snow)
                winter["valley_snowfall_mm_swe"] = winter.at("valley_snowfall_mm_swe").get<f64>() + valley->PrecipitationMm;
            if (Climate::Kind(*summit) == Climate::Precipitation::Snow)
                winter["summit_snowfall_mm_swe"] = winter.at("summit_snowfall_mm_swe").get<f64>() + summit->PrecipitationMm;
        }

        void Inspect(const Scene& scene, Json& metrics, Json& invariants)
        {
            const auto* clock = Clock::Find(scene);
            const auto* ledger = Ledger::Find(scene);
            const auto* simulation = Simulation::Find(scene);
            if (Weather::Find(scene))
            {
                const bool present = metrics.contains("weather");
                const u32 days = present ? metrics.at("weather").at("days").get<u32>() : 0;
                invariants["complete_weather_season"] = days == 212 ? Json(true) : Json("expected all 212 dates from October 1950 to April 1951");
                if (days > 0)
                {
                    auto& winter = metrics.at("weather");
                    winter["valley_temperature_mean_c"] = winter.at("valley_temperature_sum_c").get<f64>() / days;
                    winter["summit_temperature_mean_c"] = winter.at("summit_temperature_sum_c").get<f64>() / days;
                    winter.erase("last_day");
                    winter.erase("valley_temperature_sum_c");
                    winter.erase("summit_temperature_sum_c");
                }
            }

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
            invariants["ledger_balanced"] = ledgerIssue.empty() ? Json(true) : Json(ledgerIssue);
            invariants["clock_delivery"] = clockValid ? Json(true) : Json("clock invalid, saturated or scheduled event count differs");
            invariants["probe_steps"] = probesValid && probeCount > 0 ? Json(true) : Json("probes are absent, non-finite or missed steps");

            if (const auto* network = PisteNetwork::Find(scene))
                InspectNetwork(scene, *network, probeCount, metrics, invariants);

            if (const auto* site = Construction::Find(scene))
            {
                const bool applied = site->Buildings.Num() == 1 && site->Buildings[0].Present;
                invariants["placement_applied"] = applied ? Json(true) : Json("recorded placement did not apply to a present building");
                metrics["placed_buildings"] = site->Buildings.Num();
            }

            // A replayed advance (#1995): where and why it stopped.
            if (clock && (clock->Pacing.Advancing || clock->Pacing.LastStop.Reason != ClockStopReason::None))
            {
                const auto& stop = clock->Pacing.LastStop;
                const bool stopped = !clock->Pacing.Advancing && stop.Reason != ClockStopReason::None;
                invariants["advance_stopped"] = stopped ? Json(true) : Json("the recorded advance was still running after the last step");
                metrics["advance_stop_at"] = stop.At;
                metrics["advance_stop_reason"] = static_cast<u32>(stop.Reason);
                metrics["advance_stop_class"] = static_cast<u32>(stop.EventClass);
            }

            metrics["probe_count"] = probeCount;
            metrics["probe_updates"] = probeUpdates;
            metrics["ledger_postings"] = ledger ? Json(ledger->PostingCount) : Json(nullptr);
            metrics["guest_rng_state"] = simulation ? Json(std::to_string(Simulation::EffectiveRng(*simulation, RngDomain::Guests).State)) : Json(nullptr);
        }
    } // namespace

    void RegisterFixture(GameModuleRegistry& registry)
    {
        registry.SetFixtureHooks({ &Prepare, &ReadWork, &Inspect, &Observe });
    }
} // namespace Kestrel
