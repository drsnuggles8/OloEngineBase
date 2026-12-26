#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelFixture.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelBusinessAudit.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Probe/KestrelProbeSystem.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Reputation/KestrelReputationAudit.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelSkiSchoolLab.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Simulation/KestrelWinterAudit.h"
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

#include <algorithm>
#include <chrono>
#include <cmath>
#include <array>
#include <cstddef>
#include <format>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_set>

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
        constexpr char kFirstDescent[] = "kestrel.cp1.first-descent";
        constexpr char kGuestsFixture[] = "kestrel.cp1.guests";
        constexpr char kFirstBusiness[] = "kestrel.cp2.first-business";
        constexpr char kBusinessRegion[] = "kestrel.cp2.region";
        constexpr char kSkiSchoolLab[] = "kestrel.cp5.ski-school";
        constexpr char kFirstWinter[] = "kestrel.cp2.first-winter";

        u32 ReadUnsigned(const Json& values, const char* key, u32 minimum, u32 maximum)
        {
            const auto& value = values.at(key);
            if (!value.is_number_unsigned() || value.get<u64>() < minimum || value.get<u64>() > maximum)
                throw std::invalid_argument(std::string(key) + " is outside its supported integer range");
            return value.get<u32>();
        }

        // The day a fixture on the start scene plays (NewWorld read it). Absent, the
        // scene's own: the start scene's is the day a player's new game starts.
        // Returns how many of the fixture's data fields it is.
        sizet CheckStart(const Json& data)
        {
            sizet fields = 0;
            if (data.contains("clock_start_month"))
            {
                (void)ReadUnsigned(data, "clock_start_month", 1, 12);
                ++fields;
            }
            if (data.contains("snow_from_month"))
            {
                (void)ReadUnsigned(data, "snow_from_month", 0, 12);
                ++fields;
            }
            return fields;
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
        // Every lift type's corridor fits in it (CorridorHalfWidthMetres, #1741).
        constexpr f32 kFixtureLiftCorridor = 3.5f;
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
                                                          0, line, kFixtureLiftCorridor);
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
        // `testRiders`: the riders are the test source's, so their count is checked.
        // Guest riders are the guests' to account for (InspectGuests).
        void InspectLifts(const Scene& scene, Json& metrics, Json& invariants, bool testRiders = true)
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
            if (firstDay && testRiders)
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
                { "riders_conserved_checked", firstDay && testRiders },
            };
        }

        // ── The guest fixture (#1745, AUD-21 scale evidence) ────────────────

        // Two lifts a group, each on its own lift record: 1,280 lines fit the 4 km
        // parcel at 330 a row.
        constexpr u32 kMaxGuestGroups = 640;
        constexpr u32 kGuestLinesPerRow = 330;
        constexpr PisteNetwork::Id kGuestAccessNode = 1;
        constexpr PisteNetwork::Id kGuestNodeBase = 1'000;
        constexpr PisteNetwork::Id kGuestLiftBase = 100'000;
        constexpr PisteNetwork::Id kGuestRunBase = 200'000;
        constexpr std::array<std::string_view, 4> kGuestRatings = { "", "kestrel.piste_rule.eu_blue", "kestrel.piste_rule.eu_red",
                                                                    "kestrel.piste_rule.eu_black" };

        template<sizet N>
        void CopyText(std::array<char, N>& target, std::string_view text)
        {
            target.fill('\0');
            std::copy_n(text.data(), std::min(text.size(), N - 1), target.data());
        }

        // One ski segment, its own named piste of `rank`.
        void AddRun(Scene& scene, PisteNetwork::Id id, PisteNetwork::Id from, PisteNetwork::Point a, i32 heightA, PisteNetwork::Id to,
                    PisteNetwork::Point b, i32 heightB, u32 travel, u32 rank, i32 bend, u32 width = 3'000)
        {
            using namespace PisteNetwork;
            CorridorEdit corridor;
            corridor.Edge = { id, from, to, travel, 200 };
            corridor.SampleCount = 3;
            corridor.Samples[0] = { a, heightA, width };
            // Parallel runs between the same stations bend apart in the middle.
            corridor.Samples[1] = { { (a.X + b.X) / 2 + bend, (a.Z + b.Z) / 2 }, (heightA + heightB) / 2, width };
            corridor.Samples[2] = { b, heightB, width };
            ApplyNetworkEdit(scene, kEditCorridor, corridor);
            PisteEdit piste;
            piste.Key = id;
            piste.SegmentCount = 1;
            piste.Segments[0] = id;
            CopyText(piste.Name, std::format("Run {}", id));
            CopyText(piste.Assessed, kGuestRatings[rank]);
            CopyText(piste.Advertised, kGuestRatings[rank]);
            CopyText(piste.Current, kGuestRatings[rank]);
            ApplyNetworkEdit(scene, kEditPiste, piste);
        }

        void AdvanceLab(Scene& scene, u64 target)
        {
            auto& clock = Clock::Ensure(scene);
            const auto calendar = Clock::ConfigOf(clock);
            Clock::SceneListeners listeners(scene, calendar, Clock::ListenerRegistry());
            listeners.Prepare(clock.State);
            AdvanceRequest request;
            request.Target = target;
            (void)Clock::Advance(clock.State, calendar, request, &listeners);
            if (clock.State.Now != target)
                throw std::runtime_error("The guest fixture failed to reach its requested starting instant.");
        }

        // Prepare the identical busy instant outside the measured interval.
        // An explicit zero runs the pause control. An omitted speed retains
        // the fixture's day-long, one-minute-per-step workload.
        void PrepareRate(Scene& scene, u32 speed, u32 minute)
        {
            AdvanceLab(scene, static_cast<u64>(minute) * 60);
            auto& clock = Clock::Ensure(scene);
            const KestrelClockComponent defaults;
            clock.Speed1Rate = defaults.Speed1Rate;
            clock.StepBudgetMicroseconds = defaults.StepBudgetMicroseconds;
            clock.Pacing.Speed = speed;
        }

        // The valley tow and its piste, built, tested and open by 08:26 on the
        // first morning. Without `testStaffing` the resort hires its operator.
        void BuildFirstDescent(Scene& scene, bool testStaffing)
        {
            auto& clock = Clock::Ensure(scene);
            clock.StepBudgetMicroseconds = 0;
            Construction::StartWorld(scene);
            const auto* site = Construction::Find(scene);
            if (!site || site->Parcel != FirstDescent::kParcel || !site->TerrainFingerprint || !site->Records.IsEmpty())
                throw std::runtime_error("First Descent requires an empty, readable Slice Valley parcel.");

            if (testStaffing)
                ApplyNetworkEdit(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
            AdvanceLab(scene, FirstDescent::kMorning);
            ApplyNetworkEdit(scene, LiftTool::kBuildCommand, FirstDescent::Tow(scene));
            const auto built = LiftTool::FindBuilt(scene, site->Records.Last().Id);
            if (!built)
                throw std::runtime_error("The First Descent tow has no stations.");
            ApplyNetworkEdit(scene, PisteNetwork::kBuildTrail, FirstDescent::Run(scene, *built));
            const std::array objects{ built->Record, site->Records.Last().Id };
            ApplyNetworkEdit(scene, Construction::kTest, Construction::ObjectCommand{ built->Record });
            AdvanceLab(scene, Clock::Now(scene) + site->TestDurationSeconds);
            for (const u64 object : objects)
                ApplyNetworkEdit(scene, Construction::kOpen, Construction::ObjectCommand{ object });
        }

        void PrepareFirstDescent(Scene& scene, const Json& fixture, const Json& config)
        {
            if (fixture.at("version") != 1 || fixture.at("scene") != "Scenes/KestrelStart.olo" ||
                fixture.at("data").size() != 1 + CheckStart(fixture.at("data")) ||
                (!config.empty() && config.size() != 2))
                throw std::invalid_argument("First Descent requires the playable start scene and a day or speed configuration.");
            (void)ReadUnsigned(fixture.at("data"), "clock_rate", 3600, 3600);
            const bool rate = !config.empty();
            const u32 speed = rate ? ReadUnsigned(config, "speed", 0, Clock::kMaxSpeed) : 0;
            const u32 minute = rate ? ReadUnsigned(config, "warm_to_minute", 511, 1'439) : 0;
            BuildFirstDescent(scene, /*testStaffing=*/true);
            // No SetGuestArrivals here. The morning offer has to earn demand.
            if (rate)
                PrepareRate(scene, speed, minute);
        }

        // A representative busy region: one base area (the access node) and
        // `groups` lift groups. Each group has a base lift to a mid station and an
        // upper lift to a summit, blue, red and black runs from the summit to the
        // upper lift and from the mid station to the base lift, short connectors,
        // and a red run across to the next group's base lift. The lifts cycle
        // through the four 1950-65 types, each built on its own lift construction
        // record of its type and length (#1990), on the flat parcel.
        struct Region
        {
            u32 Groups = 1;
            // The first groups get a restaurant beside their base lift, at most
            // kMaxRegionRestaurants: the parcel ends there.
            u32 Restaurants = 0;
            // And a ski school beside it (#1859), as many at most.
            u32 Schools = 0;
            // Test operators, or the resort's own at their wage.
            bool TestStaffing = true;
            // Optional, for looking at the region (#1863): every height on one plane
            // rising this many percent along +Z, so a drawn slope can lie under the
            // runs. Zero keeps the ladder's own heights, and its digests.
            u32 SlopePercent = 0;
        };
        constexpr u32 kMaxRegionRestaurants = 10;

        void BuildRegion(Scene& scene, const Region& region)
        {
            const u32 groups = region.Groups;
            const u32 slope = region.SlopePercent;
            const auto height = [slope](PisteNetwork::Point at, i32 authored)
            { return slope > 0 ? static_cast<i32>(static_cast<i64>(at.Z) * slope / 100) : authored; };

            auto* clock = Clock::Find(scene);
            if (!clock || !Ledger::Find(scene) || !Ledger::FindBook(*Ledger::Find(scene), kBook))
                throw std::runtime_error("NewWorld did not prepare the fixture's clock and opening book");
            clock->StepBudgetMicroseconds = 0;
            clock->DriveTimeOfDay = false;

            PrepareConstructionSite(scene, 4'096.0f);
            for (const std::string_view tech : kFixtureLiftTech)
                ApplyNetworkEdit(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId(tech), ContentInteger(tech, "ResearchCost") });
            if (region.TestStaffing)
                ApplyNetworkEdit(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });

            // Lift i: the base lift of group i / 2 (800 m) or its upper lift (600 m),
            // of the i-th type in the cycle.
            const auto liftType = [](u32 i)
            { return kFixtureLiftTypes[i % kFixtureLiftTypes.size()]; };
            const auto liftLength = [](u32 i)
            { return i % 2 == 0 ? 800u : 600u; };
            TArray<u64> objects;
            for (u32 i = 0; i < 2 * groups; ++i)
            {
                const f32 x = 20.0f + 12.0f * static_cast<f32>(i % kGuestLinesPerRow);
                const f32 z = 22.0f + 850.0f * static_cast<f32>(i / kGuestLinesPerRow);
                const std::array<glm::vec2, 2> line{ glm::vec2{ x, z }, glm::vec2{ x, z + static_cast<f32>(liftLength(i)) } };
                auto construction = Construction::ShapeAt(Construction::Kind::Lift, ContentRef::FromId(liftType(i)), 0, line, kFixtureLiftCorridor);
                construction.QuotedCost = Construction::QuotePlacement(scene, construction).Cost;
                ApplyNetworkEdit(scene, Construction::kPlace, construction);
                objects.Add(Construction::Find(scene)->Records.Last().Id);
                ApplyNetworkEdit(scene, Construction::kTest, Construction::ObjectCommand{ objects.Last() });
            }

            // Lunch near a group's base lift (#1746), at the same load. The
            // 20 x 16 m restaurant and its metre of level ground reach from the parcel's
            // edge to z = 18, clear of the lifts' corridors (kFixtureLiftCorridor past
            // their stations at z = 22), and the groups' base stations stand 400 m apart.
            const auto serve = [&](std::string_view building, u32 count, f32 besideStation)
            {
                for (u32 g = 0; g < std::min(count, groups); ++g)
                {
                    auto service = Construction::BuildingAt(ContentRef::FromId(building), 0, besideStation + 400.0f * static_cast<f32>(g), 9.0f);
                    service.QuotedCost = Construction::QuotePlacement(scene, service).Cost;
                    ApplyNetworkEdit(scene, Construction::kPlace, service);
                    objects.Add(Construction::Find(scene)->Records.Last().Id);
                    ApplyNetworkEdit(scene, Construction::kTest, Construction::ObjectCommand{ objects.Last() });
                }
            };
            serve("kestrel.building.restaurant", region.Restaurants, 40.0f);
            // The 15 x 11 m school stands past the restaurant, still a short walk away.
            if (region.Schools > 0)
                ApplyNetworkEdit(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId("kestrel.tech.ski_school"), ContentInteger("kestrel.tech.ski_school", "ResearchCost") });
            serve(SkiSchool::kBuilding, region.Schools, 62.0f);

            using namespace PisteNetwork;
            // On the slope the access node stands level with the first base station
            // and each upper lift's bottom level with its mid station, so the walks
            // between them are flat instead of uphill runs.
            const Point accessAt = slope > 0 ? Point{ -5'000, 0 } : Point{ 0, -50'000 };
            const i32 upperBottomZ = slope > 0 ? 150'000 : 155'000;
            ApplyNetworkEdit(scene, kEditNode, Node{ kGuestAccessNode, accessAt, NodeKind::Access });
            const auto bottom = [](u32 group)
            { return kGuestNodeBase + 10 * static_cast<Id>(group); };
            for (u32 g = 0; g < groups; ++g)
            {
                const i32 x = static_cast<i32>(g) * 40'000;
                const Id base = bottom(g);
                ApplyNetworkEdit(scene, kEditNode, Node{ base, { x, 0 }, NodeKind::LiftStation });
                ApplyNetworkEdit(scene, kEditNode, Node{ base + 1, { x, 150'000 }, NodeKind::LiftStation });
                ApplyNetworkEdit(scene, kEditNode, Node{ base + 2, { x + 5'000, upperBottomZ }, NodeKind::LiftStation });
                ApplyNetworkEdit(scene, kEditNode, Node{ base + 3, { x + 5'000, 300'000 }, NodeKind::LiftStation });
            }
            for (u32 g = 0; g < groups; ++g)
            {
                const i32 x = static_cast<i32>(g) * 40'000;
                const Id base = bottom(g);
                ApplyNetworkEdit(scene, kEditLift, Link{ kGuestLiftBase + 2 * g, base, base + 1, 360, 200, objects[static_cast<i32>(2 * g)] });
                ApplyNetworkEdit(scene, kEditLift, Link{ kGuestLiftBase + 2 * g + 1, base + 2, base + 3, 300, 200, objects[static_cast<i32>(2 * g + 1)] });
                const Id run = kGuestRunBase + 16 * static_cast<Id>(g);
                const Point access = accessAt, b{ x, 0 }, m{ x, 150'000 }, u{ x + 5'000, upperBottomZ }, top{ x + 5'000, 300'000 };
                const Point nextBase{ static_cast<i32>((g + 1) % groups) * 40'000, 0 };
                // On the slope the walks run along it: narrow, so a guest off their
                // centre line is not far above or below the slope.
                const u32 walk = slope > 0 ? 600u : 3'000u;
                AddRun(scene, run + 0, kGuestAccessNode, access, height(access, 10'000), base, b, height(b, 9'000), 60, 1, 0, walk);
                AddRun(scene, run + 1, base, b, height(b, 9'000), kGuestAccessNode, access, height(access, 8'000), 60, 1, 2'000, walk);
                AddRun(scene, run + 2, base + 1, m, height(m, 60'000), base + 2, u, height(u, 59'000), 30, 1, 0, walk);
                AddRun(scene, run + 3, base + 2, u, height(u, 59'000), base + 1, m, height(m, 58'000), 30, 1, 1'000, walk);
                AddRun(scene, run + 4, base + 3, top, height(top, 110'000), base + 2, u, height(u, 59'000), 420, 1, -4'000);
                AddRun(scene, run + 5, base + 3, top, height(top, 110'000), base + 2, u, height(u, 59'000), 300, 2, 0);
                AddRun(scene, run + 6, base + 3, top, height(top, 110'000), base + 2, u, height(u, 59'000), 200, 3, 4'000);
                AddRun(scene, run + 7, base + 1, m, height(m, 60'000), base, b, height(b, 9'000), 480, 1, -6'000);
                AddRun(scene, run + 8, base + 1, m, height(m, 60'000), base, b, height(b, 9'000), 360, 2, -2'000);
                AddRun(scene, run + 9, base + 1, m, height(m, 60'000), base, b, height(b, 9'000), 240, 3, 2'000);
                if (groups > 1)
                {
                    const u32 next = (g + 1) % groups;
                    AddRun(scene, run + 10, base + 1, m, height(m, 60'000), bottom(next), nextBase, height(nextBase, 9'000), 420, 2, 6'000);
                }
            }

            // The test runs end, then everything opens and the lifts register.
            {
                const CalendarConfig calendar = Clock::ConfigOf(*clock);
                Clock::SceneListeners listeners(scene, calendar, Clock::ListenerRegistry());
                listeners.Prepare(clock->State);
                AdvanceRequest request;
                request.Target = Construction::Find(scene)->TestDurationSeconds;
                (void)Clock::Advance(clock->State, calendar, request, &listeners);
            }
            for (const u64 object : objects)
                ApplyNetworkEdit(scene, Construction::kOpen, Construction::ObjectCommand{ object });
            for (u32 i = 0; i < 2 * groups; ++i)
            {
                Lifts::RegisterLiftCommand lift;
                lift.Segment = kGuestLiftBase + i;
                lift.Type = ContentRef::FromId(liftType(i));
                lift.Construction = objects[static_cast<i32>(i)];
                lift.LengthMetres = liftLength(i);
                lift.RiseMetres = 0; // the record's line on flat ground
                ApplyNetworkEdit(scene, Lifts::kRegisterCommand, lift);
            }
        }

        // The ski patrol of a lab (#1857): "patrol" 1 switches it on, with the automatic
        // crew or exactly "patrollers". Empty without one.
        std::optional<Patrol::SetPatrolCommand> ReadPatrol(const Json& config)
        {
            const bool wanted = config.contains("patrol") && ReadUnsigned(config, "patrol", 0, 1) != 0;
            const bool counted = config.contains("patrollers");
            if (counted && !wanted)
                throw std::invalid_argument("A number of patrollers needs \"patrol\": 1.");
            if (!wanted)
                return std::nullopt;
            return Patrol::SetPatrolCommand{ counted ? 0u : 1u, counted ? ReadUnsigned(config, "patrollers", 0, Patrol::kMaxPatrollers) : 0, 0, 0 };
        }

        // Day visitors arrive at the base area over the arrival window.
        void PrepareGuests(Scene& scene, const Json& fixture, const Json& config)
        {
            if (fixture.at("version") != 1)
                throw std::invalid_argument("unsupported version of the KESTREL guest fixture");
            const auto& data = fixture.at("data");
            if (data.size() != 4u)
                throw std::invalid_argument("unexpected fields in the KESTREL guest fixture");
            (void)ReadUnsigned(data, "opening_capital_minor", 1, 1'000'000'000);
            (void)ReadUnsigned(data, "clock_rate", 60, 10'000'000);
            (void)ReadUnsigned(data, "clock_start_year", 1958, 1965);
            if (ReadUnsigned(data, "clock_start_month", 1, 12) > 3)
                throw std::invalid_argument("the guest fixture starts in January, February or March: inside the ski season");
            for (const auto& [key, value] : config.items())
            {
                if (key != "visitors" && key != "groups" && key != "beginner_percent" && key != "intermediate_percent" && key != "min_peak" &&
                    key != "speed" && key != "warm_to_minute" && key != "restaurant" && key != "slope_percent" &&
                    key != "patrol" && key != "patrollers")
                    throw std::invalid_argument("unexpected field in the KESTREL guest configuration: " + key);
            }
            const u32 visitors = ReadUnsigned(config, "visitors", 1, Guests::kMaxVisitorsPerDay);
            const u32 groups = ReadUnsigned(config, "groups", 1, kMaxGuestGroups);
            const u32 beginners = ReadUnsigned(config, "beginner_percent", 0, 100);
            const u32 intermediates = ReadUnsigned(config, "intermediate_percent", 0, 100 - beginners);
            const u32 speed = config.contains("speed") ? ReadUnsigned(config, "speed", 0, Clock::kMaxSpeed) : 0;
            if (config.contains("speed") != config.contains("warm_to_minute"))
                throw std::invalid_argument("A guest rate sample needs both a speed and a starting minute.");
            const auto patrol = ReadPatrol(config);
            const u32 warmTo = config.contains("warm_to_minute") ? ReadUnsigned(config, "warm_to_minute", 1, 1'439) : 0;
            BuildRegion(scene, { .Groups = groups,
                                 .Restaurants = config.contains("restaurant") ? ReadUnsigned(config, "restaurant", 0, 1) : 0,
                                 .TestStaffing = true,
                                 .SlopePercent = config.contains("slope_percent") ? ReadUnsigned(config, "slope_percent", 1, 100) : 0 });
            if (patrol)
                ApplyNetworkEdit(scene, Patrol::kSetPatrolCommand, *patrol);
            ApplyNetworkEdit(scene, Guests::kSetArrivalsCommand,
                             Guests::SetArrivalsCommand{ kGuestAccessNode, visitors, static_cast<u16>(beginners), static_cast<u16>(intermediates) });

            if (config.contains("speed"))
                PrepareRate(scene, speed, warmTo);
        }

        // ── The First Business lab (#1866) ──────────────────────────────────

        void SetPassPrice(Scene& scene, std::string_view product, u32 price)
        {
            ApplyNetworkEdit(scene, Economy::kSetPassPriceCommand, Economy::SetPassPriceCommand{ ContentRef::FromId(product), static_cast<i64>(price) });
        }

        // Prices and the market, the part both loads share. Visitors come from the
        // resort's own offer: no test arrival source and no test staffing.
        void ReadBusiness(Scene& scene, const Json& fixture, const Json& config, std::initializer_list<std::string_view> extra)
        {
            if (fixture.at("version") != 1)
                throw std::invalid_argument("unsupported version of the First Business fixture");
            for (const auto& [key, value] : config.items())
            {
                if (key != "day_pass_price" && key != "season_pass_price" && key != "min_peak" && key != "season" && key != "reputation" &&
                    key != "patrol" && key != "patrollers" && std::ranges::find(extra, key) == extra.end())
                    throw std::invalid_argument("unexpected field in the First Business configuration: " + key);
            }
            (void)ReadUnsigned(config, "season", 0, 1);
            if (config.contains("min_peak"))
                (void)ReadUnsigned(config, "min_peak", 1, Guests::kMaxGuests);
            // Off unless asked for, so the CP2 loads run as they always have (#1860, #1857).
            if (config.contains("reputation") && ReadUnsigned(config, "reputation", 0, 1) == 1)
                (void)Reputation::Ensure(scene);
            if (const auto patrol = ReadPatrol(config))
                ApplyNetworkEdit(scene, Patrol::kSetPatrolCommand, *patrol);
            auto& economy = Economy::Ensure(scene);
            if (config.contains("market_percent"))
                economy.MarketPercent = ReadUnsigned(config, "market_percent", 1, Economy::kMaxMarketPercent);
            SetPassPrice(scene, "kestrel.pass.day_pass", ReadUnsigned(config, "day_pass_price", 0, 1'000'000));
            if (config.contains("season_pass_price"))
                SetPassPrice(scene, "kestrel.pass.season_pass", ReadUnsigned(config, "season_pass_price", 0, 10'000'000));
        }

        // The playable valley: the First Descent tow and piste with a hired operator,
        // and on the morning of `restaurant_day` the one investment, a restaurant at
        // the bottom station.
        void PrepareFirstBusiness(Scene& scene, const Json& fixture, const Json& config)
        {
            if (fixture.at("scene") != "Scenes/KestrelStart.olo" || fixture.at("data").size() != 1 + CheckStart(fixture.at("data")))
                throw std::invalid_argument("First Business requires the playable start scene.");
            (void)ReadUnsigned(fixture.at("data"), "clock_rate", 3600, 10'000'000);
            const u32 restaurantDay = ReadUnsigned(config, "restaurant_day", 0, 100);
            if (config.contains("compare_day"))
                (void)ReadUnsigned(config, "compare_day", 14, 100);
            BuildFirstDescent(scene, /*testStaffing=*/false);
            ReadBusiness(scene, fixture, config, { "restaurant_day", "compare_day", "market_percent" });
            if (restaurantDay == 0)
                return;
            AdvanceLab(scene, restaurantDay * kSecondsPerDay + FirstDescent::kMorning);
            ApplyNetworkEdit(scene, Construction::kPlace, FirstDescent::Restaurant(scene));
            const auto* site = Construction::Find(scene);
            const u64 restaurant = site->Records.Last().Id;
            ApplyNetworkEdit(scene, Construction::kTest, Construction::ObjectCommand{ restaurant });
            AdvanceLab(scene, Clock::Now(scene) + site->TestDurationSeconds);
            ApplyNetworkEdit(scene, Construction::kOpen, Construction::ObjectCommand{ restaurant });
        }

        // A new game's first winter (#2169): the start scene on its own start date, the
        // First Descent tow and piste built and opened on the first morning, and no
        // player after that. The lifts open with the season whatever the snow, which is
        // the dearest thing a player can do in a late winter. `loan` draws that many
        // whole units of the bank's credit line on the first morning, unspent.
        void PrepareFirstWinter(Scene& scene, const Json& fixture, const Json& config)
        {
            if (fixture.at("scene") != "Scenes/KestrelStart.olo" || fixture.at("data").size() != 1 + CheckStart(fixture.at("data")))
                throw std::invalid_argument("First Winter requires the playable start scene.");
            (void)ReadUnsigned(fixture.at("data"), "clock_rate", 3600, 10'000'000);
            const u32 loan = ReadUnsigned(config, "loan", 0, 1'000'000);
            BuildFirstDescent(scene, /*testStaffing=*/false);
            ReadBusiness(scene, fixture, config, { "loan" });
            if (loan > 0)
                ApplyNetworkEdit(scene, Economy::kDrawLoanCommand,
                                 Economy::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), Ledger::ToMinorUnits(loan) });
        }

        // The representative region of the guest ladder, run as a business: demand
        // decides who comes, and every lift has a paid operator.
        void PrepareBusinessRegion(Scene& scene, const Json& fixture, const Json& config)
        {
            const auto& data = fixture.at("data");
            if (data.size() != 4u)
                throw std::invalid_argument("unexpected fields in the First Business region fixture");
            (void)ReadUnsigned(data, "opening_capital_minor", 1, 1'000'000'000);
            (void)ReadUnsigned(data, "clock_rate", 60, 10'000'000);
            (void)ReadUnsigned(data, "clock_start_year", 1958, 1965);
            (void)ReadUnsigned(data, "clock_start_month", 1, 12);
            // Before the clock's first instant, so the business days start at day 0.
            (void)Economy::Ensure(scene);
            BuildRegion(scene, { .Groups = ReadUnsigned(config, "groups", 1, kMaxGuestGroups),
                                 .Restaurants = ReadUnsigned(config, "restaurants", 0, kMaxRegionRestaurants),
                                 .Schools = config.contains("schools") ? ReadUnsigned(config, "schools", 0, kMaxRegionRestaurants) : 0,
                                 .TestStaffing = false });
            ReadBusiness(scene, fixture, config, { "groups", "restaurants", "schools", "market_percent" });
        }

        // ── The ski school lab (#1859) ──────────────────────────────────────

        // The guest ladder's day with ski schools at its first base stations. The same
        // visitors come whatever `schools` is, so a run with 0 is the control.
        void PrepareSkiSchool(Scene& scene, const Json& fixture, const Json& config)
        {
            if (fixture.at("version") != 1 || fixture.at("data").size() != 4u)
                throw std::invalid_argument("unsupported version or unexpected fields in the KESTREL ski school fixture");
            const auto& data = fixture.at("data");
            (void)ReadUnsigned(data, "opening_capital_minor", 1, 1'000'000'000);
            (void)ReadUnsigned(data, "clock_rate", 60, 10'000'000);
            (void)ReadUnsigned(data, "clock_start_year", 1958, 1965);
            if (ReadUnsigned(data, "clock_start_month", 1, 12) > 3)
                throw std::invalid_argument("the ski school fixture starts in January, February or March: inside the ski season");
            for (const auto& [key, value] : config.items())
            {
                if (key != "visitors" && key != "groups" && key != "beginner_percent" && key != "intermediate_percent" && key != "min_peak" &&
                    key != "schools" && key != "instructors" && key != "lesson_price")
                    throw std::invalid_argument("unexpected field in the KESTREL ski school configuration: " + key);
            }
            const u32 visitors = ReadUnsigned(config, "visitors", 1, Guests::kMaxVisitorsPerDay);
            const u32 groups = ReadUnsigned(config, "groups", 1, kMaxGuestGroups);
            const u32 beginners = ReadUnsigned(config, "beginner_percent", 0, 100);
            const u32 intermediates = ReadUnsigned(config, "intermediate_percent", 0, 100 - beginners);
            const u32 schools = ReadUnsigned(config, "schools", 0, std::min(groups, kMaxRegionRestaurants));
            const u32 instructors = ReadUnsigned(config, "instructors", 0, SkiSchool::kMaxInstructors);
            const u32 price = ReadUnsigned(config, "lesson_price", 0, static_cast<u32>(SkiSchool::kMaxLessonPrice));
            BuildRegion(scene, { .Groups = groups, .Schools = schools });
            ApplyNetworkEdit(scene, SkiSchool::kSetLessonPriceCommand, SkiSchool::SetLessonPriceCommand{ static_cast<i64>(price) });
            TArray<u64> ids;
            for (const SkiSchool::School& school : SkiSchool::SchoolsOf(scene))
                ids.Add(school.Id);
            for (const u64 id : ids)
                ApplyNetworkEdit(scene, SkiSchool::kSetInstructorsCommand, SkiSchool::SetInstructorsCommand{ id, instructors, 0 });
            ApplyNetworkEdit(scene, Guests::kSetArrivalsCommand,
                             Guests::SetArrivalsCommand{ kGuestAccessNode, visitors, static_cast<u16>(beginners), static_cast<u16>(intermediates) });
        }

        // Guests are neither made nor lost: within the first day every arrival is
        // on the mountain or has left for a counted reason, every guest with a lift
        // is in exactly that lift's queue or line, and the pass revenue is in the
        // ledger.
        void InspectGuests(const Scene& scene, const Json& config, Json& metrics, Json& invariants)
        {
            const auto* guests = Guests::Find(scene);
            if (!guests)
            {
                invariants["guests_conserved"] = "the fixture has no guests";
                return;
            }
            const auto census = Guests::CensusOf(*guests);
            u64 left = 0;
            for (const u64 count : guests->LeftToday)
                left += count;
            const auto* clock = Clock::Find(scene);
            const bool firstDay = clock && clock->State.Now < kSecondsPerDay;
            if (firstDay)
                invariants["guests_conserved"] = guests->ArrivedToday == census.Present + left ? Json(true)
                                                                                               : Json("arrivals, guests present and departures do not add up");
            u64 riders = 0;
            bool placed = true;
            // Each guest rider once across every queue and line: a duplicate would
            // hide a missing one from the total.
            std::unordered_set<u64> seen;
            if (const auto* lifts = Lifts::Find(scene))
            {
                for (const Lifts::Lift& lift : lifts->Operated)
                {
                    for (const auto* riderList : { &lift.Queue, &lift.Line })
                    {
                        const u32 head = riderList == &lift.Queue ? lift.QueueHead : lift.LineHead;
                        for (u32 i = head; i < static_cast<u32>(riderList->Num()); ++i)
                        {
                            const u64 id = (*riderList)[static_cast<i32>(i)].Id;
                            if ((id & Lifts::kGuestRiderBit) == 0)
                                continue;
                            ++riders;
                            placed = placed && seen.insert(id).second;
                            const auto* guest = Guests::FindGuest(*guests, id);
                            placed = placed && guest && guest->Act == Guests::Activity::WithLift && guest->Where == lift.Id;
                        }
                    }
                }
            }
            const auto counted = Guests::CountGuests(*guests);
            invariants["guest_counts_consistent"] = counted.Present == census.Present && counted.Deciding == census.Deciding &&
                                                            counted.Skiing == census.Skiing && counted.WithLifts == census.WithLifts && counted.Resting == census.Resting && counted.Learning == census.Learning && counted.OnTheWay == census.OnTheWay &&
                                                            counted.MoodSum == census.MoodSum
                                                        ? Json(true)
                                                        : Json("the kept guest counts differ from the records");
            invariants["guests_with_lifts_placed"] = placed && riders == census.WithLifts
                                                         ? Json(true)
                                                         : Json("a guest rider is missing from its lift, held twice, or a lift holds a guest that is elsewhere");
            const auto* ledger = Ledger::Find(scene);
            const auto* book = ledger ? Ledger::FindBook(*ledger, kBook) : nullptr;
            const i64 passSales = book ? Ledger::Balance(*book, Ledger::Account::PassSales) : -1;
            // The economy sells season passes independently of day visitors.
            // Count each product's posted revenue once, never a holder's visit.
            const auto* economy = Economy::Find(scene);
            i64 seasonSales = 0;
            if (const auto content = Content::ForScene(scene); economy && content)
            {
                for (const auto& pass : economy->Passes)
                {
                    const auto* definition = content->Find(pass.ProductId.ToView());
                    if (definition && definition->GetString("Kind").value_or("Day") == "Season")
                        seasonSales += pass.RevenueToday;
                }
            }
            if (firstDay)
                invariants["guest_revenue_posted"] = guests->UnpostedRevenue == 0 && (!economy || economy->UnpostedSeasonRevenue == 0) &&
                                                             passSales == guests->RevenueToday + seasonSales
                                                         ? Json(true)
                                                         : Json("day and season revenue do not reconcile to PassSales");
            if (firstDay)
            {
                const auto food = book ? Ledger::Balance(*book, Ledger::Account::FoodAndBeverage) : -1;
                invariants["guest_meals_posted"] = guests->UnpostedFood == 0 && food == guests->Day.FoodRevenue &&
                                                           guests->Day.Meals <= guests->ArrivedToday && food == static_cast<i64>(guests->Day.Meals) * Guests::Tuning::kMealPrice
                                                       ? Json(true)
                                                       : Json("meal count, revenue and FoodAndBeverage do not reconcile");
            }
            if (const auto* patrol = Patrol::Find(scene))
            {
                u32 waiting = 0;
                for (const auto& task : patrol->Tasks)
                    waiting += task.State != Patrol::TaskState::Working ? 1u : 0u;
                const auto& today = patrol->Today;
                // Gone home, or on the way to the coach that takes it there (#2209).
                const u64 home = guests->LeftToday[static_cast<u32>(Guests::Departure::Injured)] +
                                 static_cast<u64>(std::ranges::count_if(guests->Present, [](const Guests::Guest& guest)
                                                                        { return guest.Act != Guests::Activity::Departed && guest.Leaving == Guests::Departure::Injured; }));
                if (firstDay)
                    invariants["injured_guests_reached"] = today.Reached == home + static_cast<u64>(patrol->Tasks.Num()) - waiting &&
                                                                   today.WorstSeconds <= Patrol::Tuning::kOutsideHelpSeconds
                                                               ? Json(true)
                                                               : Json("an injured guest was lost, or waited longer than outside help takes");
                metrics["patrol"] = {
                    { "hired", Patrol::CrewFor(*patrol) },
                    { "on_duty", patrol->Crew.Num() },
                    { "reached", today.Reached },
                    { "outside_help", today.OutsideHelp },
                    { "average_response_seconds", today.AverageSeconds() },
                    { "worst_response_seconds", today.WorstSeconds },
                    { "waiting", waiting },
                    { "wages_minor", patrol->WagesToday },
                    { "runs_swept", std::ranges::count(patrol->Runs, Patrol::SweepState::Swept, &Patrol::RunSweep::State) },
                    { "runs", patrol->Runs.Num() },
                };
            }
            const u32 minPeak = config.contains("min_peak") ? config.at("min_peak").get<u32>() : 0;
            if (minPeak > 0)
                invariants["guest_peak_reached"] = guests->PeakToday >= minPeak
                                                       ? Json(true)
                                                       : Json(std::format("peak {} concurrent guests, below {}", guests->PeakToday, minPeak));
            const auto* network = PisteNetwork::Find(scene);
            metrics["guests"] = {
                { "present", census.Present },
                { "peak_present", guests->PeakToday },
                { "deciding", census.Deciding },
                { "skiing", census.Skiing },
                { "with_lifts", census.WithLifts },
                { "resting", census.Resting },
                { "learning", census.Learning },
                { "crashes", guests->Day.Crashes },
                { "injuries_recovered", guests->LeftToday[static_cast<u32>(Guests::Departure::Injured)] },
                { "meals", guests->Day.Meals },
                { "food_revenue_minor", guests->Day.FoodRevenue },
                { "satisfaction", Guests::Satisfaction(*guests) },
                { "arrived", guests->ArrivedToday },
                { "declined", guests->DeclinedToday },
                { "left_tired", guests->LeftToday[static_cast<u32>(Guests::Departure::Tired)] },
                { "left_unhappy", guests->LeftToday[static_cast<u32>(Guests::Departure::Unhappy)] },
                { "left_closing", guests->LeftToday[static_cast<u32>(Guests::Departure::Closing)] },
                { "left_no_terrain", guests->LeftToday[static_cast<u32>(Guests::Departure::NoTerrain)] },
                { "recovered", guests->LeftToday[static_cast<u32>(Guests::Departure::Recovered)] },
                { "recovered_last_night", guests->RecoveredOvernight },
                { "runs", guests->RunsToday },
                { "rides", guests->RidesToday },
                { "diverted", guests->DivertedToday },
                { "rerouted", guests->ReroutedToday },
                { "turned_away", guests->TurnedAwayToday },
                { "queue_breaks", guests->QueueBreaksToday },
                { "left_queue", guests->LeftToday[static_cast<u32>(Guests::Departure::Queue)] },
                { "revenue_minor", guests->RevenueToday },
                { "season_sales_minor", seasonSales },
                { "pass_sales_minor", passSales },
                { "average_mood", census.Present > 0 ? static_cast<f64>(census.MoodSum) / census.Present : 0.0 },
                { "lifts", Lifts::Find(scene) ? Lifts::Find(scene)->Operated.Num() : 0 },
                { "network_nodes", network ? network->GetNodes().size() : 0 },
                { "network_segments", network ? network->GetGraph().Segments.size() : 0 },
            };
            if (clock && config.contains("speed"))
            {
                const u64 start = config.at("warm_to_minute").get<u64>() * 60;
                const bool paused = config.at("speed") == 0;
                invariants["rate_window"] = clock->Pacing.Speed == config.at("speed").get<u32>() &&
                                                    (paused ? clock->State.Now == start : clock->Rate.LastRealMicroseconds >= 1'000'000)
                                                ? Json(true)
                                                : Json("speed differs, pause advanced or rate window incomplete");
                metrics["guests"]["rate"] = {
                    { "speed", clock->Pacing.Speed },
                    { "target_rate", paused ? 0u : clock->Rate.LastTargetRate },
                    { "start_second", start },
                    { "end_second", clock->State.Now },
                    { "window_us", clock->Rate.LastRealMicroseconds },
                    { "step_budget_us", clock->StepBudgetMicroseconds },
                    // No complete rate window yet is no measurement, not a rate of zero.
                    { "achieved_rate", clock->Rate.LastRealMicroseconds > 0
                                           ? Json(static_cast<f64>(clock->Rate.LastSimulatedSeconds) * 1e6 / static_cast<f64>(clock->Rate.LastRealMicroseconds))
                                           : Json(nullptr) },
                    { "rate_status", paused ? "paused" : clock->Rate.LastRealMicroseconds > 0 ? "measured"
                                                                                              : "unavailable: no complete rate window" },
                    { "saturated", clock->Rate.Saturated },
                    { "saturated_windows", clock->Rate.SaturatedWindows },
                };
            }
        }

        // The guests on the mountain at each full hour of the run.
        void ObserveGuests(const Scene& scene, Json& metrics)
        {
            const auto* guests = Guests::Find(scene);
            const auto* clock = Clock::Find(scene);
            if (!guests || !clock)
                return;
            const u64 hour = clock->State.Now / 3'600;
            auto& series = metrics["guests_by_hour"];
            if (series.is_null())
                series = Json::object();
            const std::string key = std::format("{:02}:00", hour % 24);
            if (!series.contains(key))
                series[key] = Guests::CensusOf(*guests).Present;
        }

        // The start scene as the editor and a new game open it, or on the day the
        // fixture states: the fixture names the scene, and NewWorld (which already
        // ran) is the whole preparation.
        void PrepareStart(const Json& fixture, const Json& config)
        {
            if (fixture.at("version") != 1 || !fixture.contains("scene") || fixture.at("data").size() != CheckStart(fixture.at("data")) || !config.empty())
                throw std::invalid_argument("the KESTREL start fixture names a scene, states at most its start day and has empty configuration data");
        }

        void Prepare(Scene& scene, const Json& fixture, const Json& config, u64)
        {
            const auto& id = fixture.at("id");
            if (id == kStartFixture)
                return PrepareStart(fixture, config);
            if (id == kLiftsFixture)
                return PrepareLifts(scene, fixture, config);
            if (id == kFirstDescent)
                return PrepareFirstDescent(scene, fixture, config);
            if (id == kGuestsFixture)
                return PrepareGuests(scene, fixture, config);
            if (id == kFirstBusiness)
                return PrepareFirstBusiness(scene, fixture, config);
            if (id == kBusinessRegion)
                return PrepareBusinessRegion(scene, fixture, config);
            if (id == kSkiSchoolLab)
                return PrepareSkiSchool(scene, fixture, config);
            if (id == kFirstWinter)
                return PrepareFirstWinter(scene, fixture, config);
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
            if (fixture.at("id") == kGuestsFixture || fixture.at("id") == kFirstDescent)
                return ObserveGuests(scene, metrics);
            if (fixture.at("id") == kFirstWinter)
                WinterAudit::Observe(scene, metrics);
            if (fixture.at("id") == kFirstBusiness || fixture.at("id") == kBusinessRegion || fixture.at("id") == kFirstWinter)
                return BusinessAudit::Observe(scene, metrics);
            if (fixture.at("id") == kSkiSchoolLab)
            {
                ObserveGuests(scene, metrics);
                return SkiSchoolLab::Observe(scene, metrics);
            }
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
            // The economy schedules its own, such as a warning before bankruptcy.
            const bool scheduled = clock && probeCount > 0 && clock->State.NextSequence > 1;
            const bool clockValid = clock && !clock->Rate.ConfigErrorReported && (config.contains("speed") || !clock->Rate.Saturated) &&
                                    (!scheduled || clock->State.Delivered[static_cast<sizet>(ClockEventClass::Scheduled)] ==
                                                       static_cast<u64>(clock->State.Now >= clock->TickSeconds));
            invariants["ledger_balanced"] = ledgerIssue.empty() ? Json(true) : Json(ledgerIssue);
            invariants["clock_delivery"] = clockValid ? Json(true) : Json("clock invalid, saturated or scheduled event count differs");
            if (fixture.at("id") == kLiftsFixture)
                InspectLifts(scene, metrics, invariants);
            else if (fixture.at("id") == kGuestsFixture || fixture.at("id") == kFirstDescent)
            {
                InspectLifts(scene, metrics, invariants, false);
                InspectGuests(scene, config, metrics, invariants);
                if (fixture.at("id") == kFirstDescent)
                {
                    const auto* guests = Guests::Find(scene);
                    invariants["first_descent"] = guests && guests->Sources.IsEmpty() && guests->RidesToday && guests->RunsToday
                                                      ? Json(true)
                                                      : Json("no completed ride and descent from native demand");
                }
            }
            else if (fixture.at("id") == kFirstBusiness || fixture.at("id") == kBusinessRegion || fixture.at("id") == kFirstWinter)
            {
                InspectLifts(scene, metrics, invariants, false);
                InspectGuests(scene, Json::object(), metrics, invariants);
                BusinessAudit::Inspect(scene, config, metrics, invariants);
                ReputationAudit::Inspect(scene, metrics, invariants);
                if (fixture.at("id") == kFirstWinter)
                    WinterAudit::Inspect(scene, metrics, invariants);
                const auto* guests = Guests::Find(scene);
                // The first guest makes the guest state. A winter whose run never had the
                // snow to open has none, and that is an answer, not a fault (#2169).
                const bool closedAllWinter = !guests && fixture.at("id") == kFirstWinter && WinterAudit::NoRunEverOpened(metrics);
                if (closedAllWinter)
                    invariants["guests_conserved"] = true;
                invariants["native_demand"] = closedAllWinter || (guests && guests->Sources.IsEmpty()) ? Json(true) : Json("a test arrival source replaced the resort's own demand");
                const auto* lifts = Lifts::Find(scene);
                invariants["paid_operators"] = lifts && lifts->Staffing == Lifts::StaffingPolicy::Required ? Json(true) : Json("test staffing replaced paid operators");
            }
            else if (fixture.at("id") == kSkiSchoolLab)
            {
                InspectLifts(scene, metrics, invariants, false);
                InspectGuests(scene, config, metrics, invariants);
                SkiSchoolLab::Inspect(scene, config, metrics, invariants);
            }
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
