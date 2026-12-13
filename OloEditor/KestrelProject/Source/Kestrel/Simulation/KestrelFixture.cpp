#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelFixture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Probe/KestrelProbeSystem.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReferenceComponent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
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
        constexpr char kStartFixture[] = "kestrel.cp0.start";
        constexpr char kLiftsFixture[] = "kestrel.cp1.lifts";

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

        // A flat parcel and its site on fixed ids, for a fixture whose commands
        // build (configuration "construction_site": true). The opening book is
        // NewWorld's.
        void PrepareConstructionSite(Scene& scene, f32 worldSize = 256.0f)
        {
            auto& terrain = scene.CreateEntityWithUUID(UUID(kPlacementTerrainId), "Fixture terrain").AddComponent<TerrainComponent>();
            terrain.m_WorldSizeX = worldSize;
            terrain.m_WorldSizeZ = worldSize;
            auto& site = scene.CreateEntityWithUUID(UUID(kPlacementSiteId), "Fixture site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kPlacementTerrainId;
            Construction::InitializeParcel(scene, site);
        }

        // ── The lift fixture (#1743, AUD-21 scale evidence) ─────────────────

        constexpr u32 kMaxFixtureLifts = 96;
        constexpr u64 kLiftSegmentBase = 1'000;
        // Every 1950-65 lift type, in the order the fixture's lifts cycle through.
        constexpr std::array<std::string_view, 4> kFixtureLiftTypes = { "kestrel.lift.rope_tow", "kestrel.lift.t_bar",
                                                                        "kestrel.lift.single_chair", "kestrel.lift.double_chair" };
        constexpr std::array<std::string_view, 3> kFixtureLiftTech = { "kestrel.tech.t_bar", "kestrel.tech.chairlift",
                                                                       "kestrel.tech.double_chairlift" };

        // The fixture's i-th lift's length in metres.
        u32 FixtureLiftLength(u32 i)
        {
            return 600 + 100 * (i % 10);
        }

        i64 ContentInteger(std::string_view id, std::string_view field)
        {
            const auto content = GameModuleHost::GetActiveContent();
            const auto* definition = content && content->Database ? content->Database->Find(id) : nullptr;
            const auto value = definition ? definition->GetInteger(field) : std::nullopt;
            if (!value)
                throw std::runtime_error(std::string(id) + " has no " + std::string(field) + " in the active content");
            return *value;
        }

        // `lifts` lifts of every 1950-65 type, each on its own line in the piste
        // network and its own green construction object (a hut stands in for the
        // station building until the lift tool, #1741, builds lifts), with the
        // test-only staffing fixture policy and the test rider source at
        // `demand_percent` of each lift's rated capacity. Everything goes through
        // the game's commands: the stations at second 0, the lifts once their
        // test runs end.
        void PrepareLifts(Scene& scene, const Json& fixture, const Json& config)
        {
            if (fixture.at("version") != 1)
                throw std::invalid_argument("unsupported version of the KESTREL lift fixture");
            const auto& data = fixture.at("data");
            if (data.size() != 4u || config.size() != 4u)
                throw std::invalid_argument("unexpected fields in the KESTREL lift fixture or configuration");
            (void)ReadUnsigned(data, "opening_capital_minor", 1, 1'000'000'000);
            (void)ReadUnsigned(data, "clock_rate", 60, 10'000'000);
            (void)ReadUnsigned(data, "clock_start_year", 1958, 1965);
            const u32 month = ReadUnsigned(data, "clock_start_month", 1, 12);
            if (month > 3)
                throw std::invalid_argument("the lift fixture starts in January, February or March: inside the ski season");
            const u32 count = ReadUnsigned(config, "lifts", 1, kMaxFixtureLifts);
            const u32 demandPercent = ReadUnsigned(config, "demand_percent", 0, 1'000);
            const u32 beginners = ReadUnsigned(config, "beginner_percent", 0, 100);
            const u32 intermediates = ReadUnsigned(config, "intermediate_percent", 0, 100 - beginners);

            auto* clock = Clock::Find(scene);
            if (!clock || !Ledger::Find(scene) || !Ledger::FindBook(*Ledger::Find(scene), kBook))
                throw std::runtime_error("NewWorld did not prepare the fixture's clock and opening book");
            clock->StepBudgetMicroseconds = 0; // the deterministic instant limit still applies
            clock->DriveTimeOfDay = false;

            // Flat and 4 km square: room for every lift's whole line.
            PrepareConstructionSite(scene, 4'096.0f);

            for (const std::string_view tech : kFixtureLiftTech)
                ApplyNetworkEdit(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId(tech), ContentInteger(tech, "ResearchCost") });
            ApplyNetworkEdit(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });

            // Every station built and its test run started at second 0.
            using namespace PisteNetwork;
            TArray<u64> objects;
            for (u32 i = 0; i < count; ++i)
            {
                const Id bottom = 1 + 2 * i;
                const i32 x = static_cast<i32>(i) * 2'000;
                ApplyNetworkEdit(scene, kEditNode, Node{ bottom, { x, 0 }, NodeKind::LiftStation });
                ApplyNetworkEdit(scene, kEditNode, Node{ bottom + 1, { x, 100'000 }, NodeKind::LiftStation });
                // The lift's construction record (#1990): its whole line, of the
                // lift's own type and length, 12 m from its neighbour on the flat
                // parcel, priced through the command's quote.
                const f32 lineX = 20.0f + 12.0f * static_cast<f32>(i);
                const std::array<glm::vec2, 2> line{ glm::vec2{ lineX, 20.0f }, glm::vec2{ lineX, 20.0f + static_cast<f32>(FixtureLiftLength(i)) } };
                auto construction = Construction::ShapeAt(Construction::Kind::Lift, ContentRef::FromId(kFixtureLiftTypes[i % kFixtureLiftTypes.size()]),
                                                          0, line, 0.5f);
                construction.QuotedCost = Construction::QuotePlacement(scene, construction).Cost;
                ApplyNetworkEdit(scene, Construction::kPlace, construction);
                objects.Add(Construction::Find(scene)->Records.Last().Id);
                ApplyNetworkEdit(scene, Construction::kTest, Construction::ObjectCommand{ objects.Last() });
                ApplyNetworkEdit(scene, kEditLift, Link{ kLiftSegmentBase + i, bottom, bottom + 1, 300, 200, objects.Last() });
            }

            // The test runs end: the clock's own advance, as its system makes it,
            // to the end of the site's test duration.
            {
                const CalendarConfig config = Clock::ConfigOf(*clock);
                Clock::SceneListeners listeners(scene, config, Clock::ListenerRegistry());
                listeners.Prepare(clock->State);
                AdvanceRequest request;
                request.Target = Construction::Find(scene)->TestDurationSeconds;
                (void)Clock::Advance(clock->State, config, request, &listeners);
            }

            for (u32 i = 0; i < count; ++i)
            {
                ApplyNetworkEdit(scene, Construction::kOpen, Construction::ObjectCommand{ objects[static_cast<i32>(i)] });
                const std::string_view type = kFixtureLiftTypes[i % kFixtureLiftTypes.size()];
                const u32 length = FixtureLiftLength(i);
                Lifts::RegisterLiftCommand lift;
                lift.Segment = kLiftSegmentBase + i;
                lift.Type = ContentRef::FromId(type);
                lift.Construction = objects[static_cast<i32>(i)];
                lift.LengthMetres = length;
                lift.RiseMetres = 0; // the record's line on flat ground
                ApplyNetworkEdit(scene, Lifts::kRegisterCommand, lift);
                const auto rated = static_cast<u64>(ContentInteger(type, "RatedCapacity"));
                ApplyNetworkEdit(scene, Lifts::kSetDemandCommand,
                                 Lifts::SetDemandCommand{ lift.Segment, static_cast<u32>(rated * demandPercent / 100), static_cast<u16>(beginners),
                                                          static_cast<u16>(intermediates) });
            }
        }

        // Riders are neither made nor lost, within one operating day (the day's
        // figures reset at midnight): every rider the source made is boarded,
        // queuing or turned away, and every boarded rider arrived or is on the line.
        void InspectLifts(const Scene& scene, Json& metrics, Json& invariants)
        {
            const auto* lifts = Lifts::Find(scene);
            if (!lifts)
            {
                invariants["lift_riders_conserved"] = "the fixture has no lifts";
                return;
            }
            u64 boarded = 0, delivered = 0, queuing = 0, onLine = 0, turnedAway = 0, offered = 0, missed = 0, waits = 0;
            i64 cost = 0;
            for (const Lifts::Lift& lift : lifts->Operated)
            {
                boarded += lift.BoardedToday;
                delivered += lift.DeliveredToday;
                queuing += lift.QueueLength();
                onLine += lift.OnLine();
                turnedAway += lift.TurnedAwayToday;
                offered += lift.SeatsOfferedToday;
                missed += lift.SeatsMissedToday;
                waits += lift.WaitSecondsToday;
                cost += lift.CostToday;
            }
            const u64 made = lifts->NextTestRider - 1;
            const bool conserved = made == boarded + queuing + turnedAway && boarded == delivered + onLine;
            // The day's figures reset at midnight, the source's rider count does not:
            // a run past its first day cannot be judged by these sums. The check is
            // then left out (a null invariant fails the run) and the report says so.
            const auto* clock = Clock::Find(scene);
            const bool firstDay = clock && clock->State.Now < kSecondsPerDay;
            if (firstDay)
                invariants["lift_riders_conserved"] = conserved ? Json(true) : Json("riders made, boarded, queuing, turned away, delivered and on the line do not add up");
            invariants["lift_costs_posted"] = lifts->UnpostedEnergy == 0 && lifts->UnpostedMaintenance == 0 ? Json(true) : Json("the ledger refused running costs");
            metrics["lifts"] = {
                { "lifts", lifts->Operated.Num() },
                { "riders_made", made },
                { "boarded", boarded },
                { "delivered", delivered },
                { "queuing", queuing },
                { "on_line", onLine },
                { "turned_away", turnedAway },
                { "seats_offered", offered },
                { "seats_missed", missed },
                { "average_wait_seconds", boarded > 0 ? static_cast<f64>(waits) / static_cast<f64>(boarded) : 0.0 },
                { "running_cost_minor", cost },
                { "riders_conserved_checked", firstDay },
            };
        }

        // The start scene as the editor and a new game open it: the fixture names
        // the scene, and NewWorld (which already ran) is the whole preparation.
        void PrepareStart(const Json& fixture, const Json& config)
        {
            if (fixture.at("version") != 1 || !fixture.contains("scene") || !fixture.at("data").empty() || !config.empty())
                throw std::invalid_argument("the KESTREL start fixture names a scene and has empty data and configuration data");
        }

        void Prepare(Scene& scene, const Json& fixture, const Json& config, u64)
        {
            const auto& id = fixture.at("id");
            if (id == kStartFixture)
                return PrepareStart(fixture, config);
            if (id == kLiftsFixture)
                return PrepareLifts(scene, fixture, config);
            const bool network = id == "kestrel.cp0.piste-network";
            const bool weather = id == kWeatherFixture;
            const u64 version = weather ? 2 : 1;
            if ((!network && !weather && id != "kestrel.cp0.probes") || fixture.at("version") != version)
                throw std::invalid_argument("unsupported KESTREL fixture id or version");
            const auto& data = fixture.at("data");
            const bool site = !network && config.contains("construction_site");
            if (site && !config.at("construction_site").is_boolean())
                throw std::invalid_argument("construction_site is true or false");
            const bool withSite = site && config.at("construction_site").get<bool>();
            if (data.size() != (weather ? 3u : 2u) || config.size() != 2u + (site ? 1u : 0u))
                throw std::invalid_argument("unexpected fields in the KESTREL fixture or configuration");
            // NewWorld read these; they are checked here so a fixture states them.
            (void)ReadUnsigned(data, "opening_capital_minor", 1, 1'000'000'000);
            (void)ReadUnsigned(data, "clock_rate", 60, 3'600);
            if (weather && ReadUnsigned(data, "clock_start_month", 1, 12) != Weather::kClimateYearStartMonth)
                throw std::invalid_argument("the weather fixture starts its clock in the climate year's first month");
            const u32 population = ReadUnsigned(config, "population", 1, 200'000);
            const auto rateScale = static_cast<f32>(ReadUnsigned(config, "probe_rate_percent", 0, 1000)) / 100.0f;

            Entity world = Simulation::WorldEntity(scene);
            auto* clock = Clock::Find(scene);
            if (!clock || !Ledger::Find(scene) || !Ledger::FindBook(*Ledger::Find(scene), kBook))
                throw std::runtime_error("NewWorld did not prepare the fixture's clock and opening book");
            if (weather)
            {
                // A flat reference fixture isolates the regional fit. The
                // authored heightfield has its own integration coverage.
                world.AddComponent<KestrelGeoReferenceComponent>();
                world.AddComponent<KestrelWeatherComponent>();
                clock->Speed1Rate = 60 * kSecondsPerDay;
            }
            clock->StepBudgetMicroseconds = 0; // the deterministic instant limit still applies
            clock->DriveTimeOfDay = false;
            Clock::Schedule(clock->State, clock->TickSeconds, ClockEventClass::Scheduled, 1);

            if (network)
                PrepareNetwork(scene);
            if (withSite)
                PrepareConstructionSite(scene);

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

        void Inspect(const Scene& scene, const Json& fixture, const Json& config, Json& metrics, Json& invariants)
        {
            const bool weatherFixture = fixture.at("id") == kWeatherFixture;
            const bool siteFixture = config.contains("construction_site") && config.at("construction_site") == true;
            const auto* clock = Clock::Find(scene);
            const auto* ledger = Ledger::Find(scene);
            const auto* simulation = Simulation::Find(scene);
            if (weatherFixture && Weather::Find(scene))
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
                // Every probe is as old as the world: one tick of its clock per tick.
                probesValid = probesValid && clock && probe.Ticks == clock->State.Now / clock->TickSeconds && std::isfinite(probe.Accumulated);
            }
            const auto ledgerIssue = ledger ? Ledger::CheckInvariants(*ledger) : "fixture ledger missing";
            // The probe fixtures queue one Scheduled event, due after the first tick.
            const bool scheduled = clock && clock->State.NextSequence > 1;
            const bool clockValid = clock && !clock->Rate.ConfigErrorReported && !clock->Rate.Saturated &&
                                    (!scheduled || clock->State.Delivered[static_cast<sizet>(ClockEventClass::Scheduled)] ==
                                                       static_cast<u64>(clock->State.Now >= clock->TickSeconds));
            invariants["ledger_balanced"] = ledgerIssue.empty() ? Json(true) : Json(ledgerIssue);
            invariants["clock_delivery"] = clockValid ? Json(true) : Json("clock invalid, saturated or scheduled event count differs");
            if (fixture.at("id") == kLiftsFixture)
                InspectLifts(scene, metrics, invariants);
            else if (fixture.at("id") != kStartFixture)
                invariants["probe_steps"] = probesValid && probeCount > 0 ? Json(true) : Json("probes are absent, non-finite or missed clock ticks");

            if (const auto* network = PisteNetwork::Find(scene))
                InspectNetwork(scene, *network, probeCount, metrics, invariants);

            if (const auto* site = Construction::Find(scene); site && siteFixture)
            {
                const bool applied = site->Records.Num() == 1 && site->Records[0].Present;
                invariants["placement_applied"] = applied ? Json(true) : Json("recorded placement did not apply to a present record");
                metrics["placed_buildings"] = site->Records.Num();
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
