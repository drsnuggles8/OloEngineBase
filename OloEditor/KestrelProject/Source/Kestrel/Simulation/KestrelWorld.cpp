#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelWorld.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Guests/KestrelFootLinks.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/FirstDescent.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace Kestrel::World
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;

        std::optional<u64> ReadOptional(const Json& data, const char* key, u64 minimum, u64 maximum)
        {
            const auto found = data.find(key);
            if (found == data.end())
                return std::nullopt;
            // Whole numbers only; nlohmann stores a non-negative value built in code
            // as a signed integer, which is the same number.
            const bool whole = found->is_number_unsigned() || (found->is_number_integer() && found->get<i64>() >= 0);
            if (!whole || found->get<u64>() < minimum || found->get<u64>() > maximum)
                throw std::invalid_argument(std::string("new-world parameter ") + key + " is outside its supported integer range");
            return found->get<u64>();
        }

        // The simulation component with the given seed, before anything draws from
        // it. A given seed (a fixture's sample seed: the experiment's variable)
        // replaces the scene's authored WorldSeed; without one the authored seed
        // stands. A component whose domains are already seeded (a restored save)
        // is never reseeded here.
        void PrepareSimulation(Scene& scene, std::optional<u64> seed)
        {
            if (seed)
            {
                KestrelSimulationComponent* simulation = Simulation::Find(scene);
                if (!simulation)
                {
                    auto existing = scene.TryGetEntityWithUUID(UUID(Simulation::kSimulationEntityId));
                    Entity entity = existing ? *existing : scene.CreateEntityWithUUID(UUID(Simulation::kSimulationEntityId), std::string(Simulation::kSimulationEntityName));
                    simulation = &entity.AddComponent<KestrelSimulationComponent>();
                }
                if (!simulation->RngSeeded)
                    simulation->WorldSeed = *seed;
            }
            (void)Simulation::Ensure(scene);
        }

        void OpenBook(Scene& scene, const KestrelClockComponent& clock, std::optional<u64> minor)
        {
            if (const auto* ledger = Ledger::Find(scene); ledger && Ledger::FindBook(*ledger, Construction::kBook))
                return;
            std::optional<Ledger::Money> capital;
            if (minor)
                capital = static_cast<Ledger::Money>(*minor);
            else if (const auto* site = Construction::Find(scene); site && site->Parcel)
                capital = Ledger::ToMinorUnits(site->OpeningCapital);
            if (!capital)
                return;
            const Ledger::LedgerMonth month{ clock.StartYear, clock.StartMonth };
            if (const auto error = Ledger::OpenBook(Ledger::Ensure(scene), Construction::kBook, month, *capital); error != Ledger::PostingError::None)
                OLO_ERROR("[Kestrel] The new world's opening book could not be opened: {}", Ledger::Describe(error));
        }

        void SetDrive(Scene& scene, const GameReplayDrive& drive)
        {
            KestrelClockComponent* clock = Clock::Find(scene);
            if (!clock)
            {
                if (drive.IsDefault())
                    return;
                clock = &Clock::Ensure(scene);
            }
            clock->Rate.DriveLimit = drive.Limit.value_or(AdvanceRequest::kUnlimited);
            switch (drive.Pace)
            {
                case GameReplayPace::Own:
                    clock->Rate.DrivePace = kDriveOwnPace;
                    break;
                case GameReplayPace::AsFastAsPossible:
                    clock->Rate.DrivePace = kDriveFastPace;
                    break;
                case GameReplayPace::Level:
                    clock->Rate.DrivePace = kDriveLevelPace;
                    break;
            }
            if (drive.Pace == GameReplayPace::Level && (drive.Level == 0 || drive.Level > Clock::kWatchSpeed))
                OLO_ERROR("[Kestrel] A drive at speed {} is outside speeds 1 to {}; the clock runs at speed {}.", drive.Level, Clock::kWatchSpeed,
                          std::clamp(drive.Level, 1u, Clock::kWatchSpeed));
            clock->Rate.DriveLevel = std::clamp(drive.Level, 1u, Clock::kWatchSpeed);
        }

        Json DescribePacing(const Scene& scene)
        {
            const KestrelClockComponent* found = Clock::Find(scene);
            const KestrelClockComponent defaults;
            const KestrelClockComponent& clock = found ? *found : defaults;
            static constexpr const char* kPaces[] = { "own", "as_fast_as_possible", "level" };
            return {
                { "tick_seconds", clock.TickSeconds },
                { "speed_rates", { clock.Speed1Rate, clock.Speed2Rate, clock.Speed3Rate, clock.Speed4Rate, clock.Speed5Rate } },
                { "start_speed", clock.StartSpeed },
                { "max_instants_per_step", clock.MaxInstantsPerStep },
                { "step_budget_microseconds", clock.StepBudgetMicroseconds },
                { "elementary_ticks", clock.ElementaryTicks },
                { "speed", clock.Pacing.Speed },
                { "advancing", clock.Pacing.Advancing },
                { "drive",
                  { { "limit", clock.Rate.DriveLimit == AdvanceRequest::kUnlimited ? Json(nullptr) : Json(std::to_string(clock.Rate.DriveLimit)) },
                    { "pace", kPaces[std::min<u32>(clock.Rate.DrivePace, 2)] },
                    { "level", clock.Rate.DriveLevel } } },
            };
        }

        bool IsReturnHome(const PisteNetwork::Network& network, const Arrival::Valley* valley, PisteNetwork::Id base, PisteNetwork::Id node)
        {
            if (node == base)
                return true;
            // Another lift's station that guests walk to. A run's end in a meadow leads home, not back to a lift.
            const auto& place = network.GetNodes().at(node);
            return valley && FirstDescent::IsValleyStation(network, place) && Arrival::OnFoot(*valley, network, place);
        }

        // A junction can be reached both via the selected piste and via a
        // bypass. Keep those visits distinct, even when the bypass is shorter.
        // `onFoot`: the ways guests walk from one lift or piste to the next (Guests::FootLinksOf), with `snow` only
        // those whose snow there is not too deep now.
        bool HasReturn(const PisteNetwork::Network& network, const Arrival::Valley* valley, const TArray<Guests::FootLink>& onFoot, const PisteNetwork::Segment& line, u64 requiredTrail,
                       const PisteNetwork::AvailabilityProvider& availability = {}, const Scene* snow = nullptr)
        {
            using namespace PisteNetwork;
            const auto& graph = network.GetGraph();
            const auto open = [&](ElementKind kind, Id id)
            { return !availability || availability(kind, id).State == Availability::Open; };
            // The selected lift closes its stations during testing. The panel
            // answers whether the return itself is ready, independently of it.
            // Not a std::pair: a TArray needs a trivially relocatable element, which a pair is not on Linux.
            struct Visit
            {
                Id Node{};
                bool Included = false;
            };
            TArray<Visit> pending;
            pending.Add({ line.To, requiredTrail == 0 });
            std::set<std::pair<Id, bool>> seen;
            for (i32 i = 0; i < pending.Num(); ++i)
            {
                const auto [node, included] = pending[i];
                if (!seen.emplace(node, included).second)
                    continue;
                if (IsReturnHome(network, valley, line.From, node))
                {
                    if (included)
                        return true;
                    continue;
                }
                for (Id id : graph.Nodes.at(node).Outgoing)
                {
                    const auto& edge = graph.Segments.at(id);
                    if (edge.Kind == SegmentKind::Ski && open(ElementKind::Segment, id) && (edge.To == line.From || open(ElementKind::Node, edge.To)))
                        pending.Add({ edge.To, included || edge.ConstructionObject == requiredTrail });
                }
                for (const auto& link : Guests::LinksFrom(onFoot, node))
                {
                    if ((link.To == line.From || open(ElementKind::Node, link.To)) && !(snow && Guests::IsTooDeep(*snow, link)))
                        pending.Add({ link.To, included });
                }
            }
            return false;
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        // Follow only downhill edges on a complete return path. On a
        // multi-piste descent the next click opens the next closed section.
        u64 ClosedReturn(u64 object)
        {
            using namespace PisteNetwork;
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* network = scene ? Find(*scene) : nullptr;
            if (!network)
                return 0;
            const auto& graph = network->GetGraph();
            const auto* valley = Arrival::Of(*scene);
            const auto available = MakeAvailabilitySnapshot(*scene, *network);
            TArray<Guests::FootLink> own;
            const auto& onFoot = Guests::WaysOnFoot(*scene, *network, own);
            for (const auto& [key, line] : graph.Segments)
            {
                if (line.Kind != SegmentKind::Lift || line.ConstructionObject != object)
                    continue;
                if (HasReturn(*network, valley, onFoot, line, 0, available, scene))
                    return 0;
                // A junction can belong to a third piste. Opening that owner
                // makes the node usable even if neither branch runs along it.
                const auto canOpen = [&](u64 owner)
                {
                    const auto state = Construction::QueryAvailability(*scene, owner);
                    return state && state->Kind == Construction::Kind::Trail && !state->Closures &&
                           state->Status == Construction::Lifecycle::Red;
                };
                struct Step
                {
                    Id Node{};
                    u64 First = 0;
                };
                TArray<Step> pending;
                pending.Add({ line.To, 0 });
                std::set<Id> visited;
                for (i32 i = 0; i < pending.Num(); ++i)
                {
                    const auto [node, first] = pending[i];
                    if (!visited.insert(node).second)
                        continue;
                    if (IsReturnHome(*network, valley, line.From, node))
                        return first;
                    for (const Id id : graph.Nodes.at(node).Outgoing)
                    {
                        const auto& edge = graph.Segments.at(id);
                        if (edge.Kind != SegmentKind::Ski)
                            continue;
                        u64 next = first;
                        if (available(ElementKind::Segment, id).State != Availability::Open)
                        {
                            if (!canOpen(edge.ConstructionObject))
                                continue;
                            if (!next)
                                next = edge.ConstructionObject;
                        }
                        if (edge.To != line.From && available(ElementKind::Node, edge.To).State != Availability::Open)
                        {
                            const auto owner = network->GetNodes().at(edge.To).ConstructionObject;
                            if (owner != edge.ConstructionObject && !canOpen(owner))
                                continue;
                            if (!next)
                                next = owner;
                        }
                        pending.Add({ edge.To, next });
                    }
                    for (const auto& link : Guests::LinksFrom(onFoot, node))
                    {
                        if ((link.To == line.From || available(ElementKind::Node, link.To).State == Availability::Open) && !Guests::IsTooDeep(*scene, link))
                            pending.Add({ link.To, first });
                    }
                }
            }
            return 0;
        }

        // One read for the selected construction. Test readiness and access
        // come from the same clock, records and station IDs used by the guests.
        u32 ReadOperation(u64 id, u64* remaining, u32* cause, u32* committed, i64* testCost)
        {
            *remaining = 0;
            *cause = 0;
            *committed = 0;
            *testCost = 0;
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* site = scene ? Construction::Find(*scene) : nullptr;
            if (!site || !id)
                return 0;
            const auto at = Clock::Now(*scene);
            const auto found = std::ranges::find(site->Records, id, &Construction::Record::Id);
            if (found == site->Records.end() || !found->Present)
                return 0;
            *committed = Construction::CanStillUndoExtension(*scene, *found) ? 2u : Construction::GivesMoneyBack(*scene, *found) ? 0u
                                                                                                                                 : 1u;
            *testCost = found->Kind == Construction::Kind::Lift ? Ledger::ToMinorUnits(site->TestCost) : 0;
            if (found->TestReadyAt > at)
                *remaining = found->TestReadyAt - at;
            const bool trail = found->Trail.Piste != 0;
            if (!trail && found->Kind != Construction::Kind::Lift)
                return 0;
            if (const auto result = ReturnOf(*scene, *found, at))
            {
                *cause = static_cast<u32>(result->Cause);
                return static_cast<u32>(result->State);
            }
            const auto built = LiftTool::FindBuilt(*scene, trail ? found->Trail.FromOwner : id);
            if (!built)
                return 1; // no lift at the head of the run
            const auto* lifts = Lifts::Find(*scene);
            const auto* lift = lifts ? Lifts::FindLift(*lifts, built->Segment) : nullptr;
            *cause = static_cast<u32>(lift ? Lifts::StatusAt(*scene, *lift, at).Cause : Lifts::StopCause::NotInNetwork);
            return 0;
        }

        // How long a lift's test run lasts: the site's TestDurationSeconds, the span
        // TestReadyAt was set from. The HUD shows test progress against it.
        u32 ReadTestDuration()
        {
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* site = scene ? Construction::Find(*scene) : nullptr;
            return site ? site->TestDurationSeconds : 0u;
        }

        f32 ReadTestProgress(u64 id)
        {
            const auto* scene = ScriptEngine::GetSceneContext();
            return scene ? TestProgress(*scene, id) : 0.0f;
        }

        // The size UIRenderer draws an authored font size at, after the player's UI
        // text scale and minimum size, so a script can lay labels out at that size.
        f32 ResolveUiFontSize(f32 authoredFontSize)
        {
            return OloEngine::Accessibility::ResolveFontSize(authoredFontSize);
        }

        // The longest wait at a lift that guests accept, for the panel's limit sign.
        u32 ReadToleratedWaitMinutes()
        {
            return Guests::Tuning::kToleratedWaitSeconds / 60;
        }

        // Where a restaurant or hut at an absolute X/Z point finds its guests, as
        // Guests::FoodStopState. The build tool and the building panel ask before the
        // player pays.
        u32 ReadFoodStop(f32 x, f32 z, f32* metres, u32* walk)
        {
            *metres = 0.0f;
            *walk = Guests::Tuning::kWalkMetres;
            const auto* scene = ScriptEngine::GetSceneContext();
            if (!scene || !std::isfinite(x) || !std::isfinite(z))
                return 0;
            const auto stop = Guests::FindFoodStop(*scene, x, z);
            *metres = stop.Metres;
            return static_cast<u32>(stop.State);
        }

        // What a food stop at this spot would have (#2318): hours of sun on its terrace today, its view
        // from 0 to 100, and how often guests came past. False where the ground is not known.
        bool ReadFoodSpot(f32 x, f32 floor, f32 z, f32 heading, u32* sunHours, u32* view, u64* passes)
        {
            *sunHours = 0;
            *view = 0;
            *passes = 0;
            const auto* scene = ScriptEngine::GetSceneContext();
            if (!scene || !std::isfinite(x) || !std::isfinite(floor) || !std::isfinite(z) || !std::isfinite(heading))
                return false;
            const auto spot = Guests::LookAtSpot(*scene, x, z, heading, floor);
            if (!spot)
                return false;
            *sunHours = spot->SunHours();
            *view = spot->View;
            *passes = Guests::PassesNear(*scene, x, z);
            return true;
        }

        // The seats of a restaurant or hut now and its meals today (#2318); false for any other building.
        bool ReadSeating(u64 building, u32* insideTaken, u32* inside, u32* terraceTaken, u32* terrace, u32* outdoors, u32* meals, i64* income)
        {
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto seating = scene ? Guests::SeatingOf(*scene, building) : std::nullopt;
            const auto now = seating.value_or(Guests::Seating{});
            *insideTaken = now.InsideTaken;
            *inside = now.Inside;
            *terraceTaken = now.TerraceTaken;
            *terrace = now.Terrace;
            *outdoors = static_cast<u32>(now.Outdoors);
            *meals = now.Meals;
            *income = now.Meals * Guests::Tuning::kMealPrice;
            return seating.has_value();
        }

        // How guests come to a station at an absolute X/Z point: 0 where they have no coach to
        // come by, 1 on foot, 2 too far on foot, 3 nobody walks there. The build tool says the
        // minutes; a lift may stand anywhere.
        u32 ReadWalk(f32 x, f32 z, u32* seconds)
        {
            *seconds = 0;
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* valley = scene ? Arrival::Of(*scene) : nullptr;
            constexpr f32 kFar = 1.0e6f;
            if (!valley || !std::isfinite(x) || !std::isfinite(z) || std::abs(x) > kFar || std::abs(z) > kFar)
                return 0;
            const auto walk = Arrival::WalkSeconds(*valley, Arrival::Places::kStop,
                                                   { static_cast<i32>(std::lround(x * 100.0f)), static_cast<i32>(std::lround(z * 100.0f)) });
            *seconds = walk.value_or(0);
            return !walk ? 3u : *walk <= Arrival::Tuning::kWalkLimitSeconds ? 1u
                                                                            : 2u;
        }

        // Where the first lift is best started, and where the coaches stop.
        bool ReadBase(glm::vec2* center, glm::vec2* stop)
        {
            *center = FirstDescent::Metres(FirstDescent::kBase);
            *stop = FirstDescent::Metres(Arrival::Places::kStop);
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* site = scene ? Construction::Find(*scene) : nullptr;
            return site && site->Parcel == FirstDescent::kParcel;
        }
#endif

        Json DescribeSeeds(const Scene& scene)
        {
            const KestrelSimulationComponent* found = Simulation::Find(scene);
            const KestrelSimulationComponent defaults;
            const KestrelSimulationComponent& simulation = found ? *found : defaults;
            Json domains = Json::object();
            for (sizet i = 0; i < kRngDomainCount; ++i)
            {
                const auto domain = static_cast<RngDomain>(i);
                const KestrelRng rng = Simulation::EffectiveRng(simulation, domain);
                domains[std::string(RngDomainName(domain))] = { { "state", std::to_string(rng.State) }, { "increment", std::to_string(rng.Increment) } };
            }
            return { { "world_seed", std::to_string(simulation.WorldSeed) }, { "rng_seeded", simulation.RngSeeded }, { "domains", domains } };
        }
    } // namespace

    f32 TestProgress(const Scene& scene, u64 recordId)
    {
        const auto* site = Construction::Find(scene);
        if (!site || !recordId)
            return 0.0f;
        const auto found = std::ranges::find(site->Records, recordId, &Construction::Record::Id);
        if (found == site->Records.end() || !found->Present || found->Status != Construction::Lifecycle::Yellow)
            return 0.0f;
        const auto* clock = Clock::Find(scene);
        f64 now = static_cast<f64>(Clock::Now(scene));
        if (clock)
        {
            const u64 tickMicros = static_cast<u64>(Clock::ConfigOf(*clock).TickSeconds) * 1'000'000ull;
            const f64 owed = static_cast<f64>(std::min(clock->Pacing.OwedMicroseconds, tickMicros)) / 1'000'000.0;
            now += owed;
        }
        const f64 remaining = std::max(0.0, static_cast<f64>(found->TestReadyAt) - now);
        if (site->TestDurationSeconds == 0)
            return remaining <= 0.0 ? 1.0f : 0.0f;
        return static_cast<f32>(std::clamp(1.0 - remaining / static_cast<f64>(site->TestDurationSeconds), 0.0, 1.0));
    }

    static_assert(ReturnStatus{ Link::Closed }.BetterThan({ Link::Closed, Lifts::StopCause::UnderConstruction }));
    static_assert(!ReturnStatus{ Link::Closed, Lifts::StopCause::UnderConstruction }.BetterThan({ Link::Closed }));

    std::optional<ReturnStatus> ReturnOf(const Scene& scene, const Construction::Record& selected, u64 at)
    {
        const auto* site = Construction::Find(scene);
        if (!site || site->Parcel != FirstDescent::kParcel || (!selected.Trail.Piste && selected.Kind != Construction::Kind::Lift))
            return std::nullopt;
        const auto* network = PisteNetwork::Find(scene);
        if (!network)
            return ReturnStatus{};
        const auto& graph = network->GetGraph();
        const auto* valley = Arrival::Of(scene);
        const auto availability = PisteNetwork::MakeAvailabilitySnapshot(scene, *network);
        // What the player has opened, whether or not it has snow.
        const PisteNetwork::AvailabilityProvider opened = [&](PisteNetwork::ElementKind kind, PisteNetwork::Id id)
        {
            const u64 owner = kind == PisteNetwork::ElementKind::Node ? network->GetNodes().at(id).ConstructionObject : graph.Segments.at(id).ConstructionObject;
            PisteNetwork::OperatingWindow window;
            if (owner != 0)
            {
                const auto status = Construction::QueryAvailability(scene, owner);
                window.State = status && status->AcceptsOrdinaryGuests() ? PisteNetwork::Availability::Open : PisteNetwork::Availability::Closed;
            }
            return window;
        };
        TArray<Guests::FootLink> own;
        const auto& onFoot = Guests::WaysOnFoot(scene, *network, own);
        const auto* lifts = Lifts::Find(scene);
        const u64 requiredTrail = selected.Trail.Piste ? selected.Id : 0;
        ReturnStatus best;
        for (const auto& [id, line] : graph.Segments)
        {
            if (line.Kind != PisteNetwork::SegmentKind::Lift || !line.ConstructionObject ||
                (!requiredTrail && line.ConstructionObject != selected.Id))
                continue;
            const auto& bottom = network->GetNodes().at(line.From);
            if (bottom.ConstructionObject != line.ConstructionObject || network->GetNodes().at(line.To).ConstructionObject != line.ConstructionObject)
                continue;
            const bool access = valley && Arrival::OnFoot(*valley, *network, bottom);
            if (!access && !requiredTrail)
                return ReturnStatus{ Link::NoAccess };
            const bool connected = access && HasReturn(*network, valley, onFoot, line, requiredTrail, availability, &scene);
            if (!connected && !HasReturn(*network, valley, onFoot, line, requiredTrail))
                continue;

            const auto* lift = lifts ? Lifts::FindLift(*lifts, id) : nullptr;
            ReturnStatus candidate;
            candidate.State = access ? Link::Closed : Link::NoAccess;
            if (connected)
                candidate.State = Link::Connected;
            candidate.TooDeep = candidate.State == Link::Closed && HasReturn(*network, valley, onFoot, line, requiredTrail, availability);
            candidate.LacksSnow = candidate.State == Link::Closed && !candidate.TooDeep && HasReturn(*network, valley, onFoot, line, requiredTrail, opened);
            candidate.Cause = lift ? Lifts::StatusAt(scene, *lift, at).Cause : Lifts::StopCause::NotInNetwork;
            if (connected && candidate.Cause == Lifts::StopCause::None)
                return candidate;
            if (candidate.BetterThan(best))
                best = candidate;
        }
        return best;
    }

    Json MidwinterStart()
    {
        return { { "clock_start_month", 1 }, { "snow_from_month", 10 } };
    }

    void NewWorld(Scene& scene, const GameNewWorldParams& params)
    {
        const Json& data = params.Data.is_object() ? params.Data : Json::object();
        // Every parameter is checked before anything is created: a refused call
        // leaves the scene as it found it.
        const auto rate = ReadOptional(data, "clock_rate", 1, 10'000'000);
        const auto month = ReadOptional(data, "clock_start_month", 1, 12);
        const auto year = ReadOptional(data, "clock_start_year", 1900, 2100);
        const auto capital = ReadOptional(data, "opening_capital_minor", 0, 1'000'000'000);
        // 1 switches the resort's reputation (#1860) or its ski patrol, with the automatic
        // crew (#1857), on; without it the scene decides.
        const auto reputation = ReadOptional(data, "reputation", 0, 1);
        const auto patrol = ReadOptional(data, "patrol", 0, 1);
        const auto snowFrom = ReadOptional(data, "snow_from_month", 0, 12);
        if (const auto* existing = Clock::Find(scene); (month || year || snowFrom) && existing && (existing->State.Now != 0 || existing->State.StartDelivered))
            throw std::invalid_argument("clock_start_month, clock_start_year and snow_from_month apply to a clock that has not started");
        KestrelWeatherComponent* weather = Weather::Find(scene);
        if (snowFrom.value_or(0) != 0 && !weather)
            throw std::invalid_argument("snow_from_month needs a scene with KESTREL weather");
        if (month || year)
        {
            // The authored day with the new month and year must be a date (29 February
            // 2000 moved to 2001 is not): refused here, before anything is created.
            const auto* existing = Clock::Find(scene);
            KestrelClockComponent candidate = existing ? *existing : KestrelClockComponent{};
            if (month)
                candidate.StartMonth = static_cast<u32>(*month);
            if (year)
                candidate.StartYear = static_cast<i32>(*year);
            std::string errors;
            (void)Clock::ConfigOf(candidate, errors);
            if (!errors.empty())
                throw std::invalid_argument("clock_start_month and clock_start_year give an unusable calendar: " + errors);
        }

        PrepareSimulation(scene, params.Seed);
        KestrelClockComponent& clock = Clock::Ensure(scene);
        if (rate)
            clock.Speed1Rate = static_cast<u32>(*rate);
        if (month)
            clock.StartMonth = static_cast<u32>(*month);
        if (year)
            clock.StartYear = static_cast<i32>(*year);
        if (snowFrom && weather)
            weather->SnowFromMonth = static_cast<u32>(*snowFrom);

        OpenBook(scene, clock, capital);
        // The research record exists from the first instant, empty (#1752).
        (void)Research::Ensure(scene);
        if (reputation == 1)
            (void)Reputation::Ensure(scene);
        if (patrol == 1)
            (void)Patrol::Ensure(scene);
        // So are the operated lifts, with no lift and the staffing policy the
        // game requires (#1743).
        (void)Lifts::Ensure(scene);
        // And the ski schools, with no school built and no pupil (#1859).
        (void)SkiSchool::Ensure(scene);
        // The site's ground is read at world start (the module's StartWorld, right
        // after this in Scene::OnRuntimeStart), once the scene's terrain is ready.
    }

    void OpenResort(Scene& scene)
    {
        (void)Reputation::Ensure(scene);
        (void)Patrol::Ensure(scene);
    }

    bool IsOpenResort(const Scene& scene)
    {
        return Reputation::Find(scene) && Patrol::Find(scene);
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetNewWorld(&NewWorld);
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetClosedReturn", reinterpret_cast<const void*>(&ClosedReturn));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetOperation", reinterpret_cast<const void*>(&ReadOperation));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetBase", reinterpret_cast<const void*>(&ReadBase));
        registry.AddScriptBinding("Kestrel.InternalCalls::Guests_GetFoodStop", reinterpret_cast<const void*>(&ReadFoodStop));
        registry.AddScriptBinding("Kestrel.InternalCalls::Guests_GetFoodSpot", reinterpret_cast<const void*>(&ReadFoodSpot));
        registry.AddScriptBinding("Kestrel.InternalCalls::Guests_GetSeating", reinterpret_cast<const void*>(&ReadSeating));
        registry.AddScriptBinding("Kestrel.InternalCalls::Guests_GetWalk", reinterpret_cast<const void*>(&ReadWalk));
        registry.AddScriptBinding("Kestrel.InternalCalls::Guests_GetToleratedWaitMinutes", reinterpret_cast<const void*>(&ReadToleratedWaitMinutes));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetTestDuration", reinterpret_cast<const void*>(&ReadTestDuration));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetTestProgress", reinterpret_cast<const void*>(&ReadTestProgress));
        registry.AddScriptBinding("Kestrel.InternalCalls::Ui_GetRenderedFontSize", reinterpret_cast<const void*>(&ResolveUiFontSize));
#endif
        GameReplayHooks hooks;
        hooks.Instant = [](const Scene& scene)
        { return Clock::Now(scene); };
        // A world's first instant is the one KESTREL processes without time
        // moving: its start events are delivered by the first step at second 0.
        hooks.Phase = [](const Scene& scene) -> u32
        {
            const auto* clock = Clock::Find(scene);
            return clock && (clock->State.StartDelivered || clock->State.Now > 0) ? 1u : 0u;
        };
        hooks.SetDrive = &SetDrive;
        hooks.CheckpointInterval = kCheckpointInterval;
        hooks.MaxPaceLevel = Clock::kWatchSpeed;
        hooks.DescribePacing = &DescribePacing;
        hooks.DescribeSeeds = &DescribeSeeds;
        hooks.DigestParts = &StateDigest::ComputeParts;
        registry.SetReplayHooks(std::move(hooks));
    }
} // namespace Kestrel::World
