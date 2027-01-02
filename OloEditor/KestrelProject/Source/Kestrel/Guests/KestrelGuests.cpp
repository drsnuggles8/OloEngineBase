#include "OloEnginePCH.h"

#include "Kestrel/Guests/KestrelGuests.h"
#include "OloEngine/Core/PerformanceProfiler.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelEnergy.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Lifts/KestrelLiftWind.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Reputation/KestrelReputationInputs.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <format>
#include <functional>
#include <limits>
#include <mutex>
#include <numeric>
#include <optional>
#include <queue>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace Kestrel::Guests
{
    using namespace OloEngine;

    u32 CrashRisk(u32 skill, u32 rank, Snow::Quality surface, u32 speed)
    {
        // EXP-05. The advertised rank limits choices, but cannot make a
        // mislabelled descent safer. Faster travel compounds the other risks.
        const u32 challenge = Tuning::kRankChallenge[std::min(rank, 3u)];
        const u32 mismatch = challenge - std::min(skill, challenge);
        return (Tuning::kFallsPerKilometre + Tuning::kFallsPerMismatch * mismatch) * Tuning::kSurfaceRisk[static_cast<u8>(surface)] * std::clamp(speed, 500u, 2'000u) / 1'000;
    }

    bool Crashes(u32 skill, u32 rank, Snow::Quality surface, u32 speed, u32 metres, u32 roll)
    {
        return roll < static_cast<u64>(CrashRisk(skill, rank, surface, speed)) * metres / 1'000;
    }

    u32 ExposureRate(f32 temperature, f32 wind, f32 precipitation)
    {
        return 1u + (temperature < -8.0f ? 1u : 0u) + (wind > 8.0f ? 1u : 0u) + (precipitation > 0.1f ? 1u : 0u);
    }

    TerraceState TerraceIn(f32 temperature, f32 wind, f32 precipitation, f32 cloud, f32 radiation)
    {
        if (precipitation > Tuning::kTerraceWet)
            return TerraceState::Wet;
        if (wind > Tuning::kTerraceWind)
            return TerraceState::Windy;
        if (temperature < Tuning::kTerraceCold)
            return TerraceState::Cold;
        return cloud > Tuning::kTerraceCloud || radiation <= 0.0f ? TerraceState::NoSun : TerraceState::Open;
    }

    namespace
    {
        using Verdict = GameCommandVerdict;
        using Component = KestrelGuestsComponent;

        // 1: the policy, the arrival sources, every guest on the mountain (#1745).
        // 2: needs, breaks, incidents, daily satisfaction and meal sales (#1746).
        // 3: the way in and out and the coaches' runs (#2209).
        // 4: why a guest stands about, and its breaks because of a queue (#2293).
        // 5: who sits on a terrace or found every place full, and which place was (#2318).
        // 6: a guest's strength (#2358).
        // 7: what each of them served, and how often guests came to a stop (#2318).
        constexpr u32 kSaveVersion = 7;
        // What SerializeGuest writes for one guest.
        constexpr u32 kGuestBytes = 7 * 8 + 2 * 8 + 8 + 2 * 4 + 7 * 2 + 4 + 3 + 8 + 3 * 8 + 3 * 4 + 2 + 2 + 2 + 2 + 8 + 4;
        constexpr u32 kFoodPlaceBytes = 8 + 3 * 4;
        constexpr u32 kMaxFoodPlaces = 1u << 16;
        constexpr u32 kPassesBytes = 8 + 2 * 4;
        constexpr u32 kMaxPasses = 1u << 20;
        constexpr u32 kSourceBytes = 8 + 3 * 4 + 8;
        constexpr u32 kCoachRunBytes = 8 + 3 * 4;
        // More runs than two days have: nobody waits for one farther ahead.
        constexpr u32 kMaxCoachRuns = 128;

        // ── Weighted choice ─────────────────────────────────────────────────

        // kWeight[d]: 2^16 x 2^(-d/8), the weight of an option d points below the
        // best, by integer steps only (bit-identical on every compiler; D-2).
        // Never 0, so every safe option keeps a chance.
        constexpr u32 kMaxPointGap = 127;
        constexpr std::array<u32, kMaxPointGap + 1> MakeWeights()
        {
            // round(2^(-1/8) x 2^32)
            constexpr u64 kStep = 3'938'502'377ull;
            std::array<u32, kMaxPointGap + 1> weights{};
            u64 weight = 1ull << 32;
            for (u32 gap = 0; gap <= kMaxPointGap; ++gap)
            {
                weights[gap] = static_cast<u32>(std::max<u64>(1, weight >> 16));
                weight = (weight * kStep) >> 32;
            }
            return weights;
        }
        constexpr auto kWeight = MakeWeights();
        static_assert(kWeight[0] == 1u << 16 && kWeight[8] == 1u << 15, "eight points halve the weight");

        // One draw from the Guests domain: the index of the option chosen, each
        // weighted by its utility. `utilities` is not empty.
        u32 Choose(KestrelRng& rng, const TArray<i32>& utilities)
        {
            const i32 best = *std::max_element(utilities.begin(), utilities.end());
            u64 total = 0;
            for (const i32 utility : utilities)
                total += kWeight[std::min<u32>(static_cast<u32>(best - utility), kMaxPointGap)];
            // At most 2^16 options of at most 2^16 each: the sum fits a draw.
            u32 pick = rng.UniformU32(static_cast<u32>(std::min<u64>(total, std::numeric_limits<u32>::max())));
            for (i32 i = 0; i < utilities.Num(); ++i)
            {
                const u32 weight = kWeight[std::min<u32>(static_cast<u32>(best - utilities[i]), kMaxPointGap)];
                if (pick < weight)
                    return static_cast<u32>(i);
                pick -= weight;
            }
            return static_cast<u32>(utilities.Num() - 1);
        }

        // ── The guest's arithmetic ──────────────────────────────────────────

        u64 SpeedTravel(const Guest& guest, u64 travel)
        {
            const u64 factor = Tuning::kSlowest - static_cast<u64>(guest.Skill) * Tuning::kSpeedSlope / 1'000;
            return std::max<u64>(1, travel * factor / 1'000);
        }

        // How long the guest takes over a run or a way on foot. On foot all are equally fast.
        u64 SecondsOn(const Guest& guest, const RoutingSegment& segment)
        {
            return segment.Walk ? segment.Travel : SpeedTravel(guest, segment.Travel);
        }

        // How long the guest takes from `node` to the bottom of lift `lift`, with `via` before it: what a clock asks.
        // What it weighs instead (SkiToLift) has the reluctance to carry the skis in it.
        u64 SecondsToLift(const Guest& guest, const RoutingCache& cache, u32 tier, u32 lift, u32 node, const RoutingSegment* via = nullptr)
        {
            const FootShare onFoot = FootToLift(cache, tier, lift, node);
            const u64 walks = static_cast<u64>(onFoot.Seconds) + (via && via->Walk ? via->Travel : 0);
            const u64 skis = static_cast<u64>(SkiToLift(cache, tier, lift, node)) - onFoot.Seconds - static_cast<u64>(onFoot.Carried) * Tuning::kFootReluctance +
                             (via && !via->Walk ? via->Travel : 0);
            return walks + (skis > 0 || walks == 0 ? SpeedTravel(guest, skis) : 0);
        }

        i32 TravelPoints(u64 seconds)
        {
            return static_cast<i32>(std::min<u64>(seconds * Tuning::kTravelPointsPerMinute / 60, 1'000));
        }

        i32 WaitPoints(const Guest& guest, u64 seconds)
        {
            return static_cast<i32>(std::min<u64>(seconds * guest.Patience / Tuning::kPatienceSeconds, 1'000));
        }

        // The best of the terrain `lift` leads to: what its own top serves, or what lies beyond other lifts, less
        // the way there.
        i32 TerrainFit(const Guest& guest, const RoutingLift& lift, u32 tier)
        {
            i32 best = std::numeric_limits<i32>::min() / 2;
            for (u32 rank = 1; rank <= 3; ++rank)
            {
                if (const u32 way = lift.Beyond[tier - 1][rank]; way != kUnreachable)
                    best = std::max(best, FitPoints(guest, rank) - TravelPoints(way));
            }
            return best;
        }

        // A run's effect on mood: up to kRunJoy less one per fit point. A run easier
        // than the guest wants is dull at worst; only one harder than it wants costs
        // mood, down to kRunMisery.
        i32 RunMood(const Guest& guest, u32 rank)
        {
            const i32 wanted = static_cast<i32>(guest.Skill) + guest.Challenge;
            const bool harder = static_cast<i32>(Tuning::kRankChallenge[std::min<u32>(rank, 3)]) > wanted;
            return std::clamp(Tuning::kRunJoy + FitPoints(guest, rank), harder ? Tuning::kRunMisery : 0, Tuning::kRunJoy);
        }

        void AddMood(Component& guests, Guest& guest, i32 delta)
        {
            const u16 before = guest.Mood;
            guest.Mood = static_cast<u16>(std::clamp<i32>(static_cast<i32>(guest.Mood) + delta, 0, 1'000));
            if (guest.Act != Activity::Departed)
                guests.MoodSum = guests.MoodSum - before + guest.Mood;
        }

        void Complain(Component& guests, Guest& guest, Reason reason, i32 loss)
        {
            if (!(guest.Day.Complaints & ReasonBit(reason)))
            {
                guest.Day.Complaints |= ReasonBit(reason);
                ++guests.Day.Complaints[static_cast<u32>(reason)];
            }
            AddMood(guests, guest, -loss);
        }

        // Moves a guest to `next`, keeping the derived counts (Census) current.
        void SetActivity(Component& guests, Guest& guest, Activity next)
        {
            if (guest.Act == next)
                return;
            if (guest.Act != Activity::Departed)
                --guests.Active[static_cast<u32>(guest.Act)];
            if (next != Activity::Departed)
                ++guests.Active[static_cast<u32>(next)];
            else
            {
                guests.MoodSum -= guest.Mood;
                ++guests.Departed;
            }
            guest.Act = next;
        }

        // ── Seats (#2318) ───────────────────────────────────────────────────

        FoodPlace& PlaceIn(Component& guests, u64 building)
        {
            const auto place = std::lower_bound(guests.FoodPlaces.begin(), guests.FoodPlaces.end(), building, [](const FoodPlace& known, u64 key)
                                                { return known.Building < key; });
            const auto index = static_cast<i32>(place - guests.FoodPlaces.begin());
            if (place == guests.FoodPlaces.end() || place->Building != building)
                guests.FoodPlaces.Insert(FoodPlace{ building }, index);
            return guests.FoodPlaces[index];
        }

        const FoodPlace* FindPlace(const Component& guests, u64 building)
        {
            const auto place = std::lower_bound(guests.FoodPlaces.begin(), guests.FoodPlaces.end(), building, [](const FoodPlace& known, u64 key)
                                                { return known.Building < key; });
            return place != guests.FoodPlaces.end() && place->Building == building ? &*place : nullptr;
        }

        // Whether the day's figures of a place are worth keeping: who sits there now follows from the guests.
        bool IsState(const FoodPlace& place)
        {
            return place.Missed > 0 || place.Meals > 0;
        }

        // A guest came to the stop `node`.
        void CountPass(Component& guests, u64 node)
        {
            if (!node)
                return;
            const auto stop = std::lower_bound(guests.Passes.begin(), guests.Passes.end(), node, [](const StopPasses& known, u64 key)
                                               { return known.Node < key; });
            const auto index = static_cast<i32>(stop - guests.Passes.begin());
            if (stop == guests.Passes.end() || stop->Node != node)
                guests.Passes.Insert(StopPasses{ node }, index);
            ++guests.Passes[index].Today;
        }

        u32& TakenBy(Component& guests, const Guest& guest)
        {
            FoodPlace& place = PlaceIn(guests, guest.Day.Facility);
            return guest.Day.Outside ? place.Terrace : place.Inside;
        }

        // Up from its seat, or out of its lesson.
        void LeaveFacility(Component& guests, Guest& guest)
        {
            if (guest.Act == Activity::Resting)
                --TakenBy(guests, guest);
            guest.Day.Facility = 0;
            guest.Day.Outside = 0;
        }

        bool Recently(const Guest& guest, u64 lift)
        {
            return guest.Recent[0] == lift || guest.Recent[1] == lift;
        }

        // ── The tick's context ──────────────────────────────────────────────

        struct Context
        {
            Scene& World;
            Component& Guests;
            KestrelLiftsComponent* LiftsState = nullptr;
            const PisteNetwork::Network* Network = nullptr;
            const CalendarConfig& Config;
            KestrelRng& Rng;
            TArray<i32>& Utilities; // scratch, kept in the component
            TArray<u32>& Options;
            Snow::Field* Snowpack = Snow::Find(World);
            const KestrelWeatherComponent* Climate = Weather::Find(World);
            const Arrival::Valley* Valley = Arrival::Of(std::as_const(World)); // null where guests have no place to come from
            // What the resort's reputation counts (#1860), null without one. Write-only here.
            Reputation::Inputs* Reported = Reputation::FindInputs(World);
            const KestrelPatrolComponent* Watch = Patrol::Find(std::as_const(World)); // null without a ski patrol
            std::array<u32, 24> Exposure{};                                           // shared hourly weather, lazy within the tick
            // Each terrace (by RoutingCache::SeatStops) in the hour it was last asked for.
            struct Outdoors
            {
                u64 Building = 0;
                u32 Hour = 0;
                TerraceState State = TerraceState::Open;
            };
            TArray<Outdoors> Terraces;
        };

        // The terrace of `building` now: the weather, and whether mountain or trees hide the sun.
        // Without weather it is always fine.
        TerraceState TerraceOf(const Scene& scene, u64 building, u32 hour, const FoodSpot* spot)
        {
            const auto* site = Construction::Find(scene);
            if (!site)
                return TerraceState::Open;
            const auto record = std::ranges::find(site->Records, building, &Construction::Record::Id);
            const auto sample = record != site->Records.end() ? Weather::AtHour(scene, scene.AbsoluteToRebased(record->Center), hour) : std::nullopt;
            if (!sample)
                return TerraceState::Open;
            const auto weather = TerraceIn(sample->Weather.TemperatureC, sample->Weather.WindMetresPerSecond, sample->Weather.PrecipitationMm,
                                           sample->Weather.CloudFraction, sample->SolarRadiationFraction);
            return weather == TerraceState::Open && spot && (spot->ShadedHours >> hour & 1u) ? TerraceState::NoSun : weather;
        }

        // What the ground gives `building` today, for the panels: nobody has looked yet after a load, nor at a closed one.
        const FoodSpot* ShownSpotOf(const Scene& scene, const Construction::Record& record)
        {
            const auto* guests = Find(scene);
            if (!guests)
                return nullptr;
            const RoutingCache& cache = guests->Routing;
            if (const FoodSpot* spot = SpotOf(cache, record.Id))
                return spot;
            const u64 day = Clock::Now(scene) / kSecondsPerDay, revision = Construction::Find(scene)->Revision;
            if (cache.ShownSpotsRevision != revision || cache.ShownSpotsDay != day)
            {
                cache.ShownSpots.Reset();
                cache.ShownSpotsRevision = revision;
                cache.ShownSpotsDay = day;
            }
            if (const auto known = std::ranges::find(cache.ShownSpots, record.Id, &KnownSpot::Building); known != cache.ShownSpots.end())
                return &known->Spot;
            const auto spot = LookAtSpot(scene, record.Center.x, record.Center.z, record.TargetHeight);
            if (!spot)
                return nullptr;
            cache.ShownSpots.Add({ record.Id, *spot });
            return &cache.ShownSpots.Last().Spot;
        }

        TerraceState TerraceOf(Context& context, u64 building, u64 at)
        {
            const auto hour = static_cast<u32>(at % kSecondsPerDay / 3'600);
            const auto look = [&]
            { return TerraceOf(context.World, building, hour, SpotOf(context.Guests.Routing, building)); };
            for (auto& known : context.Terraces)
            {
                if (known.Building != building)
                    continue;
                if (known.Hour != hour)
                    known = { building, hour, look() };
                return known.State;
            }
            context.Terraces.Add({ building, hour, look() });
            return context.Terraces.Last().State;
        }

        struct Seat
        {
            u64 Building = 0;
            bool Outside = false;
        };

        // Whether `stop` has a free seat, on its terrace or inside. `idle`: see FreeSeat.
        bool HasFree(Context& context, const SeatStop& stop, bool outside, u64 at, bool idle)
        {
            const FoodPlace* place = FindPlace(context.Guests, stop.Building);
            const u32 seats = outside ? stop.Terrace : stop.Inside;
            const u32 taken = !place ? 0u : outside ? place->Terrace
                                                    : place->Inside;
            return taken < (idle ? seats * (Tuning::kSeatsKept - 1) / Tuning::kSeatsKept : seats) &&
                   (!outside || TerraceOf(context, stop.Building, at) == TerraceState::Open);
        }

        // A free seat in a place guests at `node` walk to, the first built first. In good weather
        // people sit outside, but for the cold ones; when that is full, wherever there is room.
        // `idle`: it needs nothing, and takes no seat others may need.
        std::optional<Seat> FreeSeat(Context& context, u32 node, u64 at, bool cold, bool idle = false)
        {
            for (const bool outside : { !cold, cold })
            {
                for (const SeatStop& stop : context.Guests.Routing.SeatStops)
                {
                    if (stop.Node == node && HasFree(context, stop, outside, at, idle))
                        return Seat{ stop.Building, outside };
                }
            }
            return std::nullopt;
        }

        // How long a breather beside the run lasts (#2358): longer the more tired it is, per mille of its strength, and the worse it skis.
        u64 BreatherSeconds(const Guest& guest, u32 tired)
        {
            return 25u + BreatherPermille(guest) % 55u + (tired + 1'000u - std::min<u32>(guest.Skill, 1'000u)) * 45u / 2'000u;
        }

        // What `seconds` of what the guest does take from its energy, or give back (KestrelEnergy.h). A ride is not in it: see
        // TakeHandoffs.
        void SpendEnergy(const Context& context, Guest& guest, u32 seconds)
        {
            auto& day = guest.Day;
            const bool stands = day.Standing == Halt::Looking || day.Standing == Halt::Queue || day.Standing == Halt::Breather;
            if (guest.Act == Activity::Skiing && !stands)
            {
                const auto& segments = context.Guests.Routing.Segments;
                const auto run = std::ranges::lower_bound(segments, guest.Where, {}, &RoutingSegment::Id);
                const u32 rank = run != segments.end() && run->Id == guest.Where && run->AssessedRank ? std::min<u32>(run->AssessedRank, 3) : Tuning::kUnratedRank;
                day.Fatigue += seconds * Energy::kDaySkiing;
                day.Spent = static_cast<u16>(Energy::Load(day.Spent, Energy::RunLevel(guest.Skill, Tuning::kRankChallenge[rank]), seconds));
                return;
            }
            day.Fatigue += stands ? 0u : seconds * Energy::kDayStanding;
            day.Spent = static_cast<u16>(Energy::Rest(day.Spent, Energy::Floor(day.Fatigue, guest.StaminaSeconds), seconds, stands ? Energy::kStandHalf : Energy::kMoveHalf));
        }

        // The ride it got off from: held on to, or sat in.
        void RideLift(const Lifts::Lift& lift, Guest& guest, u32 seconds)
        {
            const auto* effort = Energy::EffortOf(lift.Type.ToView());
            if (!effort)
            {
                static std::once_flag said;
                std::call_once(said, [&]
                               { OLO_ERROR("[Kestrel.Guests] Nobody knows what a ride on a lift of type {} takes from a guest: it takes nothing. Give it a row in Energy::kLifts", lift.Type.ToView()); });
                return;
            }
            auto& day = guest.Day;
            day.Fatigue += effort->RestHalfSeconds ? 0u : seconds * Energy::kDayHolding;
            day.Spent = static_cast<u16>(Energy::Ride(*effort, day.Spent, Energy::Floor(day.Fatigue, guest.StaminaSeconds), guest.Skill, lift.LengthMetres, lift.RiseMetres, seconds));
        }

        // Accrue the interval exactly once, including waits. A sheltered
        // break advances the wake clock without accruing outdoor exposure.
        // `active`: how much of the interval SpendEnergy is asked for, all of it unless part was a ride.
        void AccrueNeeds(Context& context, Guest& guest, u64 at, u32 active = std::numeric_limits<u32>::max())
        {
            auto& day = guest.Day;
            const auto seconds = static_cast<u32>(std::min<u64>(at - std::min(at, guest.Since), kSecondsPerDay));
            day.Hunger += seconds;
            SpendEnergy(context, guest, std::min(seconds, active));
            const u32 before = day.Cold;
            for (u64 from = at - seconds; from < at;)
            {
                const auto hour = static_cast<u32>((from % kSecondsPerDay) / 3'600);
                u32& rate = context.Exposure[hour];
                if (!rate)
                {
                    rate = 1;
                    // Sample the resort at a fixed absolute location, independent
                    // of camera and world-origin shifts.
                    if (const auto sample = Weather::AtHour(context.World, context.World.AbsoluteToRebased(glm::vec3{ 0.0f }), hour))
                    {
                        const auto& weather = sample->Weather;
                        rate = ExposureRate(weather.TemperatureC, weather.WindMetresPerSecond, weather.PrecipitationMm);
                    }
                }
                const auto span = static_cast<u32>(std::min<u64>(at - from, 3'600 - from % 3'600));
                day.Cold += span * rate;
                from += span;
            }
            if (day.Cold - before > seconds && !(day.Complaints & ReasonBit(Reason::Weather)))
                Complain(context.Guests, guest, Reason::Weather, 35);
        }

        Component* FindWritable(Scene& scene)
        {
            return const_cast<Component*>(Find(std::as_const(scene)));
        }

        Guest* FindWritableGuest(Component& guests, u64 id)
        {
            return const_cast<Guest*>(FindGuest(guests, id));
        }

        void PushWake(Component& guests, const Guest& guest)
        {
            guests.Wakes.Add(Wake{ guest.WakeAt, guest.Id });
            std::push_heap(guests.Wakes.begin(), guests.Wakes.end(), [](const Wake& a, const Wake& b)
                           { return a.At != b.At ? a.At > b.At : a.Id > b.Id; });
        }

        Wake PopWake(Component& guests)
        {
            std::pop_heap(guests.Wakes.begin(), guests.Wakes.end(), [](const Wake& a, const Wake& b)
                          { return a.At != b.At ? a.At > b.At : a.Id > b.Id; });
            const Wake wake = guests.Wakes.Last();
            guests.Wakes.Pop(EAllowShrinking::No);
            return wake;
        }

        u64 CloseOf(const CalendarConfig& config, u64 at)
        {
            return at - at % kSecondsPerDay + config.LiftsCloseSecond;
        }

        void Depart(Component& guests, Guest& guest, Departure reason)
        {
            SetActivity(guests, guest, Activity::Departed);
            guest.Leaving = reason;
            guests.Day.DepartedMood += guest.Mood;
            ++guests.LeftToday[static_cast<u32>(reason)];
        }

        void Depart(Context& context, Guest& guest, Departure reason)
        {
            Depart(context.Guests, guest, reason);
        }

        void LeaveRun(Component& guests, u64 segment)
        {
            auto occupied = guests.Occupancy.find(segment);
            if (occupied != guests.Occupancy.end() && --occupied->second == 0)
                guests.Occupancy.erase(occupied);
        }

        // ── The way in and out (#2209) ──────────────────────────────────────
        //
        // In the start valley a guest comes over the edge of the map in a coach, or out of
        // a house of the village, and leaves the same way; nobody's record begins or ends
        // anywhere else. Every other network has no places (Context::Valley is null):
        // there a guest begins and ends its day at its access node.

        bool OnTheWay(Activity act)
        {
            return act == Activity::Travelling || act == Activity::Walking || act == Activity::Waiting || act == Activity::Brought;
        }

        void Set(Guest& guest, u64 from, u64 to, u64 at, u64 until, Errand about)
        {
            guest.Where = from;
            guest.Destination = to;
            guest.Since = at;
            guest.WakeAt = std::max(until, at + 1);
            guest.About = about;
        }

        void StartWay(Component& guests, Guest& guest, Activity act, u64 from, u64 to, u64 at, u64 until, Errand about)
        {
            SetActivity(guests, guest, act);
            guest.Day.Standing = Halt::None;
            Set(guest, from, to, at, until, about);
            PushWake(guests, guest);
        }

        void StartWay(Context& context, Guest& guest, Activity act, u64 from, u64 to, u64 at, u64 until, Errand about)
        {
            StartWay(context.Guests, guest, act, from, to, at, until, about);
        }

        const PisteNetwork::Point* PlaceOf(const PisteNetwork::Network* network, u64 node)
        {
            if (!network)
                return nullptr;
            const auto found = network->GetNodes().find(node);
            return found != network->GetNodes().end() ? &found->second.Position : nullptr;
        }

        constexpr u64 kStopPlace = Arrival::Pack(Arrival::Places::kStop);

        // Seconds on foot. Where nobody walks (a lift built away under a guest), as the crow flies.
        u64 OnFootSeconds(const Arrival::Valley& valley, u64 from, u64 to)
        {
            const auto a = Arrival::Unpack(from), b = Arrival::Unpack(to);
            return Arrival::WalkSeconds(valley, a, b).value_or(4 * Arrival::SledSeconds(a, b));
        }

        // The first leg from `from` to the guest's station: past the ticket office when one is
        // on the way and it still needs a pass.
        std::pair<u64, Errand> NextLeg(const Scene& scene, const Arrival::Valley& valley, const Guest& guest, u64 from, PisteNetwork::Point station)
        {
            if (!guest.HoldsPass)
            {
                if (const auto office = Arrival::OfficeOnTheWay(scene, valley, Arrival::Unpack(from), station))
                    return { Arrival::Pack(*office), Errand::Office };
            }
            return { Arrival::Pack(station), Errand::Station };
        }

        CoachRun& RunOf(Component& guests, u64 at)
        {
            auto run = std::lower_bound(guests.Coaches.begin(), guests.Coaches.end(), at, [](const CoachRun& known, u64 key)
                                        { return known.At < key; });
            const auto index = static_cast<i32>(run - guests.Coaches.begin());
            if (run == guests.Coaches.end() || run->At != at)
                guests.Coaches.Insert(CoachRun{ at }, index);
            return guests.Coaches[index];
        }

        // A run that is on the map already came with one coach, unless somebody had to do with it.
        CoachRun& RunSeenAt(Component& guests, const Arrival::Run& run, u64 now)
        {
            CoachRun& known = RunOf(guests, run.At);
            if (known.Coaches == 0 && run.Enters() <= now)
                known.Coaches = 1;
            return known;
        }

        // Down from the station it came to, with nothing left to do on the mountain.
        void SetOffHome(Context& context, Guest& guest, u64 at)
        {
            if (!context.Valley)
            {
                Depart(context, guest, guest.Leaving);
                return;
            }
            const u64 home = guest.FromVillage ? Arrival::Pack(Arrival::HouseOf(guest.Id).At) : kStopPlace;
            StartWay(context, guest, Activity::Walking, guest.Spot, home, at, at + OnFootSeconds(*context.Valley, guest.Spot, home), Errand::Home);
        }

        // Staff bring it down whatever it can pay (G-14): from its Spot to its station, and on to the stop.
        void Bring(Component& guests, const Arrival::Valley* valley, const PisteNetwork::Network* network, Guest& guest, u64 at, Departure reason)
        {
            guest.Leaving = reason;
            guest.Target = 0;
            if (!valley || guest.Spot == 0)
            {
                Depart(guests, guest, reason);
                return;
            }
            const auto* station = PlaceOf(network, guest.Home);
            const u64 to = station ? Arrival::Pack(*station) : kStopPlace;
            const u64 down = Arrival::SledSeconds(Arrival::Unpack(guest.Spot), Arrival::Unpack(to));
            const u64 on = to == kStopPlace ? 0 : OnFootSeconds(*valley, to, kStopPlace) / 2;
            StartWay(guests, guest, Activity::Brought, guest.Spot, to, at, at + down + on, Errand::Home);
        }

        void Bring(Context& context, Guest& guest, u64 at, Departure reason)
        {
            Bring(context.Guests, context.Valley, context.Network, guest, at, reason);
        }

        // At the coach stop: the next run with a seat left. One that is not on the map yet
        // brings as many coaches as it needs.
        void WaitForCoach(Context& context, Guest& guest, u64 at)
        {
            u64 from = at + Arrival::Tuning::kBoardSeconds;
            while (const auto run = Arrival::NextLeaving(from, context.Config))
            {
                CoachRun& known = RunSeenAt(context.Guests, *run, at);
                if (known.Coaches == 0 || known.Out < known.Coaches * Arrival::Tuning::kCoachSeats)
                {
                    ++known.Out;
                    StartWay(context, guest, Activity::Waiting, kStopPlace, run->At, at, run->Leaves, Errand::Coach);
                    return;
                }
                from = run->Leaves + 1;
            }
            Depart(context, guest, guest.Leaving); // a calendar whose days have no room for a run
        }

        void Decide(Context& context, Guest& guest, u64 at);

        void EnterMountain(Context& context, Guest& guest, u64 at)
        {
            SetActivity(context.Guests, guest, Activity::Deciding);
            Set(guest, guest.Home, 0, at, at, Errand::None);
            Decide(context, guest, at);
        }

        void GoToStation(Context& context, Guest& guest, u64 at, u64 from)
        {
            guest.Spot = from;
            if (const auto* station = PlaceOf(context.Network, guest.Home))
            {
                const auto [to, about] = NextLeg(context.World, *context.Valley, guest, from, *station);
                StartWay(context, guest, Activity::Walking, from, to, at, at + OnFootSeconds(*context.Valley, from, to), about);
                return;
            }
            // Its lift was built away while it was on the way: it turns back.
            guest.Leaving = Departure::NoTerrain;
            SetOffHome(context, guest, at);
        }

        // Across to the lift or piste beside this one, skis on the shoulder or still on (FootLink).
        void GoAcross(Context& context, Guest& guest, const RoutingSegment& walk, u64 at)
        {
            const auto& nodes = context.Guests.Routing.NodeIds;
            const auto* from = PlaceOf(context.Network, nodes[static_cast<i32>(walk.From)]);
            const auto* to = PlaceOf(context.Network, nodes[static_cast<i32>(walk.To)]);
            guest.Spot = Arrival::Pack(*to);
            StartWay(context, guest, Activity::Walking, Arrival::Pack(*from), guest.Spot, at, at + walk.Travel, Errand::Across);
        }

        // It is there, and goes on as from any other place.
        void EndAcross(Context& context, Guest& guest, u64 at)
        {
            if (guest.Leaving == Departure::None)
                AccrueNeeds(context, guest, at);
            u64 node = 0;
            if (context.Network)
            {
                const auto there = Arrival::Unpack(guest.Destination);
                const auto& nodes = context.Network->GetNodes();
                const auto found = std::ranges::find_if(nodes, [there](const auto& entry)
                                                        { return entry.second.Position == there; });
                node = found != nodes.end() ? found->first : 0;
            }
            if (node == 0)
            {
                // It was built away while the guest walked there.
                Bring(context, guest, at, Departure::Recovered);
                return;
            }
            CountPass(context.Guests, node);
            SetActivity(context.Guests, guest, Activity::Deciding);
            Set(guest, node, 0, at, at, Errand::None);
            Decide(context, guest, at);
        }

        // One leg of the way is over.
        void EndWay(Context& context, Guest& guest, u64 at)
        {
            using namespace Arrival::Tuning;
            if (guest.About == Errand::Across)
            {
                EndAcross(context, guest, at);
                return;
            }
            if (!context.Valley)
            {
                Depart(context, guest, guest.Leaving != Departure::None ? guest.Leaving : Departure::NoTerrain);
                return;
            }
            const bool rode = guest.Act == Activity::Travelling;
            if (guest.Leaving == Departure::None && !rode)
                AccrueNeeds(context, guest, at);
            switch (guest.About)
            {
                case Errand::Skis:
                    if (rode)
                        StartWay(context, guest, Activity::Waiting, kStopPlace, 0, at, at + kSkisSeconds, Errand::Skis);
                    else
                        GoToStation(context, guest, at, kStopPlace);
                    return;
                case Errand::Office:
                    guest.Spot = guest.Destination;
                    StartWay(context, guest, Activity::Waiting, guest.Spot, 0, at, at + kPaySeconds, Errand::Paying);
                    return;
                case Errand::Paying:
                    guest.HoldsPass = 1; // for today
                    GoToStation(context, guest, at, guest.Where);
                    return;
                case Errand::Station:
                case Errand::Opening:
                {
                    if (guest.About == Errand::Station)
                        guest.Spot = guest.Destination;
                    if (!PlaceOf(context.Network, guest.Home))
                    {
                        // Its lift was built away while it walked there, or waited for the opening.
                        guest.Leaving = Departure::NoTerrain;
                        SetOffHome(context, guest, at);
                        return;
                    }
                    const u64 open = at - at % kSecondsPerDay + context.Config.LiftsOpenSecond;
                    if (at < open)
                        StartWay(context, guest, Activity::Waiting, guest.Spot, 0, at, open, Errand::Opening);
                    else
                        EnterMountain(context, guest, at);
                    return;
                }
                case Errand::Home:
                    // Hurt or fetched, it goes with the coach wherever it lives.
                    if (guest.Act == Activity::Brought || guest.Destination == kStopPlace)
                        WaitForCoach(context, guest, at);
                    else
                        Depart(context, guest, guest.Leaving);
                    return;
                case Errand::Coach:
                    if (const auto run = rode ? std::nullopt : Arrival::RunAt(guest.Destination, context.Config))
                        StartWay(context, guest, Activity::Travelling, run->At, 0, at, run->Gone(), Errand::Coach);
                    else
                        Depart(context, guest, guest.Leaving);
                    return;
                case Errand::Across:
                case Errand::None:
                case Errand::Count:
                    break;
            }
            Depart(context, guest, Departure::NoTerrain);
        }

        // How many coaches come over the edge of the map in this tick: enough for those who
        // sit in them and for those who will want to leave with them. The evening run and
        // those after it take everybody who came by coach and is not in one yet.
        void SendCoaches(Context& context, u64 start, u64 end)
        {
            Component& guests = context.Guests;
            for (auto run = Arrival::NextEntering(start, context.Config); run && run->Enters() < end; run = Arrival::NextEntering(run->Enters() + 1, context.Config))
            {
                if (const u32 coaches = CoachesNeeded(guests, context.Config, *run); coaches > 0)
                    RunOf(guests, run->At).Coaches = coaches;
            }
            i32 gone = 0;
            while (gone < guests.Coaches.Num())
            {
                const auto run = Arrival::RunAt(guests.Coaches[gone].At, context.Config);
                if (run && run->Gone() > start)
                    break;
                ++gone;
            }
            if (gone > 0)
                guests.Coaches.RemoveAt(0, gone, EAllowShrinking::No);
        }

        // The second of the day staff fetch whoever is still on the mountain.
        constexpr u64 kFetchSecond = kSecondsPerDay - Arrival::Tuning::kFetchBefore;

        void FetchStragglers(Context& context, u64 at)
        {
            u32 fetched = 0;
            // By index: SetActivity and PushWake leave the array alone.
            for (Guest& guest : context.Guests.Present)
            {
                // Who walks from one lift to the next is on the mountain, too.
                if (guest.Act == Activity::Departed || (OnTheWay(guest.Act) && guest.About != Errand::Across))
                    continue;
                if (guest.Act == Activity::WithLift)
                    (void)Lifts::Release(context.World, guest.Where, guest.Id);
                if (guest.Act == Activity::Skiing)
                    LeaveRun(context.Guests, guest.Where);
                LeaveFacility(context.Guests, guest);
                guest.Day.Injured = 0;
                Bring(context, guest, at, Departure::Recovered);
                if (context.Guests.RecordActs)
                    context.Guests.Acts.Add({ at, guest });
                ++fetched;
            }
            if (fetched > 0)
                OLO_WARN("[Kestrel.Guests] {} guests were still on the mountain late at night and were fetched by staff.", fetched);
        }

        // The abstract recovery of a world without a ski patrol. A future lift fall
        // (#2015) can use it too once the passenger is clear of the line. No bill.
        void RecoverInjury(Context& context, Guest& guest, u64 at)
        {
            guest.Day.Injured = 0;
            Bring(context, guest, at, Departure::Injured);
        }

        // `passes`: the guest skis over it now, which wears it.
        Snow::Quality SkiSurface(Context& context, const RoutingSegment& segment, u64 guestId, bool passes = true)
        {
            // Flat headless networks need no terrain or snow field. A real
            // bare cell is a distinct quality, even at the edge of the map.
            if (!context.Snowpack || !context.Climate || !context.Climate->Microclimate)
                return Snow::Quality::Packed;
            const auto uv = Weather::TerrainUV(*context.Climate->Microclimate, { segment.SnowX, segment.SnowZ });
            if (!uv)
                return Snow::Quality::Packed;
            const auto cell = [](f32 fraction)
            { return std::min(static_cast<i32>(fraction * Snow::kResolution), Snow::kResolution - 1); };
            const auto& field = *context.Snowpack;
            const i32 index = field.Grid.Index(cell(uv->x), cell(uv->y));
            const auto surface = Snow::Classify(field.Grid[index].Snow, field.Wear[index]);
            // One pass at the same sample the guest judged. Alternate banks
            // by stable identity without consuming any route or incident draws.
            if (passes)
                Snow::RecordTraffic(*context.Snowpack, { cell(uv->x), cell(uv->y), 1, segment.SnowWidthMetres, (guestId & 1) ? 1 : -1 });
            return surface;
        }

        // Each time down, a guest judges a piste once, at a place drawn over its whole length, and
        // that is where it may fall too. A long segment is drawn more often than a short one, and
        // into how many of them a piste is split makes no difference. The place stays the same
        // from segment to segment, as the guest takes no lift in between.
        bool IsJudgedHere(const Guest& guest, const RoutingSegment& segment)
        {
            if (segment.Piste == 0)
                return true;
            auto place = KestrelRng::FromSeed(guest.Id ^ (static_cast<u64>(guest.Rides) << 48u), segment.Piste);
            const u32 drawn = place.UniformU32(kWholePiste);
            return drawn >= segment.PartFrom && drawn < segment.PartTo;
        }

        // Somebody lies hurt on the run with nobody there yet: whoever comes by first speaks of it, once for each
        // accident. Not everybody who skis past: one broken leg would spoil the day of half the mountain.
        void SeeCasualties(Context& context, Guest& guest, u64 segment, u64 at)
        {
            if (!context.Watch || (guest.Day.Complaints & ReasonBit(Reason::Crash)) != 0)
                return;
            for (const auto& task : context.Watch->Tasks)
            {
                if (task.Segment != segment || !Patrol::IsUnattended(task, at))
                    continue;
                Guest* casualty = FindWritableGuest(context.Guests, task.Subject);
                if (!casualty || casualty->Day.Injured != kDown || casualty->Committed != 0)
                    continue;
                casualty->Committed = 1; // of somebody who lies there: it has been seen
                Complain(context.Guests, guest, Reason::Crash, Tuning::kUnattendedMood);
                return;
            }
        }

        // Takes a run or a way on foot.
        void StartSkiing(Context& context, Guest& guest, const RoutingSegment& segment, u64 at)
        {
            if (segment.Walk)
            {
                GoAcross(context, guest, segment, at);
                return;
            }
            SetActivity(context.Guests, guest, Activity::Skiing);
            guest.Where = segment.Id;
            // The run ends where it ended when the guest set off, even if the
            // corridor is edited under it.
            guest.Destination = context.Guests.Routing.NodeIds[static_cast<i32>(segment.To)];
            if (const auto* end = context.Valley ? PlaceOf(context.Network, guest.Destination) : nullptr)
                guest.Spot = Arrival::Pack(*end);
            guest.Since = at;
            guest.Day.Standing = Halt::None;
            const Snow::Quality surface = SkiSurface(context, segment, guest.Id);
            const auto snow = static_cast<sizet>(surface);
            const u64 runSeconds = std::max<u64>(1, SpeedTravel(guest, segment.Travel) * Tuning::kSurfaceTravel[snow] / 1'000);
            guest.WakeAt = at + runSeconds;
            const u32 occupancy = ++context.Guests.Occupancy[segment.Id];
            SeeCasualties(context, guest, segment.Id, at);
            if (!IsJudgedHere(guest, segment))
            {
                PushWake(context.Guests, guest);
                return;
            }
            const i32 fit = RunMood(guest, segment.AssessedRank);
            // To the nearest point, the same way up and down.
            const i32 used = Tuning::kRunsToGetUsed + guest.Runs;
            const i32 felt = (fit + Tuning::kSurfaceMood[snow]) * Tuning::kRunsToGetUsed;
            const i32 quality = fit + Tuning::kSurfaceMood[snow];
            const i32 effect = (std::abs(felt) + used / 2) / used;
            if (quality < 0)
            {
                guest.Day.PoorRun = segment.Id;
                Complain(context.Guests, guest, Reason::Run, effect);
            }
            else
                AddMood(context.Guests, guest, effect);
            guest.Runs = static_cast<u16>(std::min<u32>(guest.Runs + 1u, 0xFFFF));
            const bool crowded = segment.Capacity && occupancy > segment.Capacity;
            if (crowded)
                Complain(context.Guests, guest, Reason::Crowding, 6);
            Reputation::CountRun(context.Reported, surface, fit < 0, crowded);
            const auto speed = static_cast<u32>(1'000ull * segment.Travel / (guest.WakeAt - at));
            // Derive a local PCG from the Guests domain. Sampling risk
            // must not spend the next visitor's arrival or route draw.
            auto incident = KestrelRng::FromSeed(context.Rng.State ^ guest.Id, at ^ segment.Id);
            u32 roll = incident.UniformU32(Tuning::kRiskScale);
            if (context.Watch && Patrol::IsUnswept(*context.Watch, segment.Id))
                roll = roll * Tuning::kUnsweptRollNumerator / Tuning::kUnsweptRollDenominator;
            if (Crashes(guest.Skill, segment.AssessedRank, surface, speed, segment.WholeMetres, roll))
            {
                ++context.Guests.Day.Crashes;
                Complain(context.Guests, guest, Reason::Crash, 100);
                guest.Day.Injured = incident.UniformU32(10) == 0 ? kInjuredAtRunEnd : 0;
                if (guest.Day.Injured && context.Watch)
                {
                    // The patrol comes to where it falls, so it falls there.
                    guest.Day.Injured = kFallsAtWake;
                    guest.WakeAt = at + std::max<u64>(1, (guest.WakeAt - at) * FallPermille(guest) / 1'000);
                }
            }
            // Mid-run breather (#2358 point 2): tired and less-skilled guests stop at the edge of long/steep
            // runs; strong skiers rarely, and nobody stops on a very short run or on the way to a hut.
            if (guest.Day.Injured == 0 && guest.Leaving == Departure::None && guest.Day.SentOn == 0 && segment.Travel >= 20)
            {
                // As much of its strength as will be gone at the place where it would stop.
                const u32 place = BreatherPermille(guest);
                const u32 tired = Energy::Load(guest.Day.Spent, Energy::RunLevel(guest.Skill, Tuning::kRankChallenge[std::clamp<u32>(segment.AssessedRank, 1, 3)]), runSeconds * place / 1'000u) / (Energy::kFull / 1'000);
                const u32 weakness = 1'000u - std::min<u32>(guest.Skill, 1'000u);
                const u32 weakCurve = weakness * weakness / 1'000u; // experts stop rarely; beginners/intermediates stop clearly more often
                const u32 lengthFactor = std::min<u32>(1'000u, (segment.Travel - 15u) * 1'000u / 60u);
                const u32 steepPercent = segment.AssessedRank >= 3 ? 130u : segment.AssessedRank == 2 ? 100u
                                                                                                      : 75u;
                const u32 rawChance = (20u + tired * 260u / 1'000u + weakCurve * 340u / 1'000u) * lengthFactor / 1'000u * steepPercent / 100u;
                const u32 chance = std::min<u32>(450u, guest.Skill >= 650u && tired < 500u ? rawChance / 3u : rawChance);
                auto breatherRng = KestrelRng::FromSeed(context.Rng.State ^ guest.Id, at ^ segment.Id ^ 0xB4EA7E4ull);
                if (breatherRng.UniformU32(1'000u) < chance)
                {
                    // Only where there is room to stand, and if it still gets home from the end of the run.
                    const u64 down = at + runSeconds + BreatherSeconds(guest, tired), close = CloseOf(context.Config, at);
                    const RoutingCache& cache = context.Guests.Routing;
                    const u32 homeNode = NodeIndex(cache, guest.Home);
                    const u32 home = homeNode == kUnreachable && !cache.SharedHome ? kUnreachable : HomeSlot(cache, homeNode);
                    const auto& corridors = context.Network->GetCorridors();
                    const auto corridor = corridors.find(segment.Id);
                    if (down + Tuning::kReturnMarginSeconds < close && corridor != corridors.end() && HasRoomToStop(corridor->second, place) &&
                        home != kUnreachable && GetsHome(cache, TierOf(guest.Skill), home, segment.To, down, close, Tuning::kReturnMarginSeconds))
                    {
                        // Mark with Halt::OffLift while skiing leg 1 toward the breather spot.
                        guest.Day.Standing = Halt::OffLift;
                        guest.WakeAt = at + std::max<u64>(1, runSeconds * place / 1'000u);
                    }
                }
            }
            PushWake(context.Guests, guest);
        }

        bool Join(Context& context, Guest& guest, u64 lift, u64 at)
        {
            if (!Lifts::JoinAt(context.World, lift, guest.Id, LiftSkillOf(guest.Skill), at))
                return false;
            SetActivity(context.Guests, guest, Activity::WithLift);
            guest.Where = lift;
            guest.Target = lift;
            guest.Since = at;
            guest.WakeAt = 0;
            return true;
        }

        const Lifts::Lift* LiftRecord(const Context& context, u64 id)
        {
            return context.LiftsState ? Lifts::FindLift(*context.LiftsState, id) : nullptr;
        }

        // Destination routing home (G-06, G-14): the option with the shortest way
        // home, lifts included while they take riders; none means stranded.
        void HeadHome(Context& context, Guest& guest, u64 at, u32 node, u32 home, u32 homeNode)
        {
            const RoutingCache& cache = context.Guests.Routing;
            if (cache.SharedHome ? IsHomeNode(cache, node) : node == homeNode)
            {
                guest.Home = cache.NodeIds[static_cast<i32>(node)];
                SetOffHome(context, guest, at);
                return;
            }
            const u32 tier = TierOf(guest.Skill);
            const u64 close = CloseOf(context.Config, at);
            // Destination routing with progress: down safe runs whenever the guest can
            // ski home from here, each run shortening the ski-only way home; otherwise
            // among the ways that still get it home with every lift boarded before
            // closing, each step lowering the latest-departure slack (which falls along
            // every such way, so no working way is dropped), the shortest first. Each
            // measure falls with every step and the guest only moves from the lift
            // measure to the ski one, so it never goes round in circles.
            const bool skiing = HomeBySkiing(cache, tier, home, node) != kUnreachable;
            const auto distance = [&](u32 to)
            { return skiing ? HomeBySkiing(cache, tier, home, to) : HomeByAny(cache, tier, home, to); };
            const u32 here = distance(node);
            const i64 slackHere = HomeSlackOf(cache, tier, home, node);
            context.Options.Reset();
            for (u32 i = cache.OutStart[static_cast<i32>(node)]; i < cache.OutStart[static_cast<i32>(node) + 1]; ++i)
            {
                const RoutingSegment& segment = cache.Segments[static_cast<i32>(cache.OutSegments[static_cast<i32>(i)])];
                if ((segment.Ski && segment.Rank > tier) || (skiing && !segment.Ski))
                    continue;
                const u32 onward = distance(segment.To);
                if (onward == kUnreachable)
                    continue;
                if (skiing && onward >= here)
                    continue;
                // With lifts, only a way that gets it home, its lifts boarded before they
                // close; a lift here counts the queue the guest can see at it.
                u64 queue = 0;
                if (!segment.Ski)
                {
                    const Lifts::Lift* record = LiftRecord(context, segment.Id);
                    queue = record ? Lifts::WaitEstimateSeconds(context.World, *record) : 0;
                }
                const u64 reached = at + (segment.Ski ? SecondsOn(guest, segment) : queue + segment.Travel);
                if (!skiing && (HomeSlackOf(cache, tier, home, segment.To) >= slackHere || !GetsHome(cache, tier, home, segment.To, reached, close)))
                    continue;
                context.Options.Add(cache.OutSegments[static_cast<i32>(i)]);
            }
            // The shortest way home first; equal ways in segment-ID order (the CSR's order).
            std::stable_sort(context.Options.begin(), context.Options.end(), [&](u32 a, u32 b)
                             {
                                 const RoutingSegment& left = cache.Segments[static_cast<i32>(a)];
                                 const RoutingSegment& right = cache.Segments[static_cast<i32>(b)];
                                 return static_cast<u64>(left.Travel) + left.Reluctance + distance(left.To) < static_cast<u64>(right.Travel) + right.Reluctance + distance(right.To); });
            for (const u32 option : context.Options)
            {
                const RoutingSegment& segment = cache.Segments[static_cast<i32>(option)];
                if (segment.Ski)
                {
                    StartSkiing(context, guest, segment, at);
                    return;
                }
                if (Join(context, guest, segment.Id, at))
                    return;
            }
            // Stranded: no ordinary way home. Recovery is independent of payment (G-14).
            Bring(context, guest, at, Departure::Recovered);
        }

        // Whether a guest at the top of `lift` can still get home: down a run it
        // may ski, or by lifts that still take riders (G-05, G-14).
        bool ReturnsFrom(const RoutingCache& cache, u32 tier, u32 home, const RoutingLift& lift, u64 atTop, u64 close)
        {
            return GetsHome(cache, tier, home, lift.Top, atTop, close, Tuning::kReturnMarginSeconds);
        }

        // Stays where it is for `seconds`, if it can still go on and get home after that.
        bool StandAbout(Context& context, Guest& guest, u64 at, u32 node, u32 home, Halt why, u64 seconds)
        {
            const u64 close = CloseOf(context.Config, at);
            if (at + seconds >= close || !GetsHome(context.Guests.Routing, TierOf(guest.Skill), home, node, at + seconds, close, Tuning::kReturnMarginSeconds))
                return false;
            SetActivity(context.Guests, guest, Activity::Deciding);
            guest.Day.Standing = why;
            guest.Since = at;
            guest.WakeAt = at + seconds;
            PushWake(context.Guests, guest);
            return true;
        }

        void Serve(Context& context, Guest& guest, Seat seat, u64 at, bool buy);

        // Just off a lift: most ski off at once. How many stop, and for how long, goes by the strength they have left
        // (#2358): nearly nobody is out of breath from a chair, most are from a long steep T-bar.
        bool LookRound(Context& context, Guest& guest, u64 at, u32 node, u32 home)
        {
            if (context.Rng.UniformU32(1'000u) >= Energy::StopPermille(guest.Day.Spent))
                return false;
            const u32 seconds = Energy::StopSeconds(guest.Day.Spent, 50 + context.Rng.UniformU32(101));
            const bool inside = context.Rng.UniformU32(100) < Energy::kStopInside;
            const u64 done = at + Tuning::kBreak, close = CloseOf(context.Config, at);
            if (inside && done < close && GetsHome(context.Guests.Routing, TierOf(guest.Skill), home, node, done, close, Tuning::kReturnMarginSeconds))
            {
                // Where a hut stands there and has a seat to spare. Shelter only: nobody is sold a meal for being tired.
                if (const auto seat = FreeSeat(context, node, at, false, true))
                {
                    guest.Day.Standing = Halt::Looking;
                    Serve(context, guest, *seat, at, false);
                    return true;
                }
            }
            return StandAbout(context, guest, at, node, home, Halt::Looking, seconds);
        }

        // The queue at `lift` is longer than the guest waits, and no other lift will do: a break,
        // inside where a restaurant or hut by the station has a seat, and in the end home (#2293).
        void AvoidQueue(Context& context, Guest& guest, u64 at, u32 node, u32 home, u32 homeNode, u64 lift, u64 wait)
        {
            guest.Day.QueueLift = lift;
            guest.Target = 0;
            guest.Committed = 0;
            if (guest.Day.QueueBreaks < Tuning::kQueueBreaks)
            {
                const RoutingCache& cache = context.Guests.Routing;
                const u32 tier = TierOf(guest.Skill);
                const u64 close = CloseOf(context.Config, at);
                const u64 inside = at + Tuning::kBreak;
                const bool inTime = inside < close && GetsHome(cache, tier, home, node, inside, close, Tuning::kReturnMarginSeconds);
                const auto seat = inTime ? FreeSeat(context, node, at, false, true) : std::nullopt;
                bool rests = false;
                if (seat)
                {
                    // Shelter only: a queue never sells a meal. Whoever is due one has been served before.
                    guest.Day.Standing = Halt::Queue;
                    Serve(context, guest, *seat, at, false);
                    rests = true;
                }
                else
                    rests = StandAbout(context, guest, at, node, home, Halt::Queue,
                                       Tuning::kQueueBreakMin + context.Rng.UniformU32(Tuning::kQueueBreakMax - Tuning::kQueueBreakMin + 1));
                if (rests)
                {
                    ++guest.Day.QueueBreaks;
                    ++context.Guests.QueueBreaksToday;
                    Complain(context.Guests, guest, Reason::Queue, Tuning::kQueueBreakMood);
                    return;
                }
            }
            Complain(context.Guests, guest, Reason::Queue, Tuning::kQueueLeaveMood);
            Reputation::CountWait(context.Reported, wait);
            guest.Leaving = Departure::Queue;
            HeadHome(context, guest, at, node, home, homeNode);
        }

        // The recreational choice at `node`: which lift next, then which run toward it.
        void Recreate(Context& context, Guest& guest, u64 at, u32 node, u32 home, u32 homeNode)
        {
            const RoutingCache& cache = context.Guests.Routing;
            const u32 tier = TierOf(guest.Skill);
            const u32 nodes = static_cast<u32>(cache.NodeIds.Num());
            const u64 close = CloseOf(context.Config, at);
            const u64 patience = QueueLimitSeconds(guest);
            const auto* stands = PlaceOf(context.Network, guest.Where);
            // Whether the queue at `lift` is in sight from here.
            const auto sees = [&](const RoutingLift& lift)
            {
                if (lift.Bottom == node)
                    return true;
                if (!stands)
                    return false;
                const i64 x = static_cast<i64>(lift.BottomX) - stands->X, z = static_cast<i64>(lift.BottomZ) - stands->Z;
                return x * x + z * z <= Tuning::kSeenQueueCentimetres * Tuning::kSeenQueueCentimetres;
            };
            std::array<u64, 2> refused{};
            for (u32 attempt = 0; attempt < 3; ++attempt)
            {
                // The target stays chosen while it runs and can be reached. At its
                // bottom station the guest sees the real queue, and chooses again only
                // when it is worse than the wait the lift posts (a diversion, G-08).
                const auto known = std::lower_bound(cache.Lifts.begin(), cache.Lifts.end(), guest.Target, [](const RoutingLift& lift, u64 key)
                                                    { return lift.Id < key; });
                i32 target = known != cache.Lifts.end() && known->Id == guest.Target ? static_cast<i32>(known - cache.Lifts.begin()) : -1;
                // Whether lift `index` is still worth heading for: reached before the
                // lifts close, and home again from its top (G-05, G-14). `wait` is
                // what the guest expects there (G-08).
                const auto feasible = [&](u32 index, u64& wait, bool emptyQueue = false)
                {
                    const RoutingLift& lift = cache.Lifts[static_cast<i32>(index)];
                    const Lifts::Lift* record = LiftRecord(context, lift.Id);
                    const u32 ski = SkiToLift(cache, tier, index, node);
                    if (!record || ski == kUnreachable || lift.TopRanks[tier - 1] == 0)
                        return false;
                    const u64 arrive = at + SecondsToLift(guest, cache, tier, index, node);
                    wait = emptyQueue   ? 0
                           : sees(lift) ? Lifts::WaitEstimateSeconds(context.World, *record)
                                        : Lifts::AverageWaitSecondsToday(*record);
                    return arrive < close && ReturnsFrom(cache, tier, home, lift, arrive + wait + lift.Ride, close);
                };
                // What lift `index` is worth to the guest from here.
                const auto worth = [&](u32 index, u64 wait)
                {
                    const RoutingLift& lift = cache.Lifts[static_cast<i32>(index)];
                    return TerrainFit(guest, lift, tier) - TravelPoints(SpeedTravel(guest, SkiToLift(cache, tier, index, node))) - WaitPoints(guest, wait) +
                           (Recently(guest, lift.Id) ? 0 : static_cast<i32>(guest.Variety));
                };
                const auto first = static_cast<i32>(cache.ReachStart[static_cast<i32>((tier - 1) * nodes + node)]);
                const auto last = static_cast<i32>(cache.ReachStart[static_cast<i32>((tier - 1) * nodes + node) + 1]);
                u64 expected = 0;
                const bool available = target >= 0 && guest.Target != refused[0] && guest.Target != refused[1];
                // Standing at its target's bottom, whether or not the queue there
                // still leaves it a way home: choosing again here is a diversion.
                const bool atTarget = available && cache.Lifts[target].Bottom == node;
                bool keep = available && feasible(static_cast<u32>(target), expected);
                // At the target's bottom, the queue it sees is the cause of a new choice
                // when the lift would do with an empty queue but not with this one, or
                // when this queue is a surprise. Only that is a diversion.
                bool queueCaused = false;
                // A queue longer than it waits, at a lift that would do otherwise.
                u64 tooLong = 0, tooLongWait = 0;
                if (atTarget)
                {
                    u64 none = 0;
                    const bool withoutQueue = feasible(static_cast<u32>(target), none, true);
                    if (keep && guest.Committed == 0)
                    {
                        const Lifts::Lift* record = LiftRecord(context, guest.Target);
                        keep = expected <= static_cast<u64>(Lifts::AverageWaitSecondsToday(*record)) + Tuning::kSurpriseSeconds;
                        // Or a lift in sight is clearly the better one, now that it sees both queues.
                        if (keep && expected > Tuning::kShortQueueSeconds)
                        {
                            const i32 here = worth(static_cast<u32>(target), expected);
                            for (i32 i = first; i < last && keep; ++i)
                            {
                                const u32 index = cache.ReachLifts[i];
                                u64 wait = 0;
                                keep = static_cast<i32>(index) == target || !sees(cache.Lifts[static_cast<i32>(index)]) || !feasible(index, wait) || wait > patience ||
                                       worth(index, wait) < here + Tuning::kWorthChanging;
                            }
                        }
                    }
                    if (keep && expected > patience)
                    {
                        keep = false;
                        tooLong = guest.Target;
                        tooLongWait = expected;
                    }
                    queueCaused = !keep && withoutQueue;
                    // A guest that already diverted once does not change queues
                    // again: if this queue alone leaves it no way home, it goes home.
                    if (queueCaused && guest.Committed != 0)
                    {
                        if (tooLong != 0)
                        {
                            AvoidQueue(context, guest, at, node, home, homeNode, tooLong, tooLongWait);
                            return;
                        }
                        guest.Leaving = at >= close ? Departure::Closing : Departure::NoTerrain;
                        HeadHome(context, guest, at, node, home, homeNode);
                        return;
                    }
                }
                if (!keep)
                {
                    context.Utilities.Reset();
                    context.Options.Reset();
                    i32 bestOnSkis = std::numeric_limits<i32>::min();
                    for (i32 i = first; i < last; ++i)
                    {
                        const u32 index = cache.ReachLifts[i];
                        const RoutingLift& lift = cache.Lifts[static_cast<i32>(index)];
                        u64 wait = 0;
                        if (lift.Id == refused[0] || lift.Id == refused[1] || !feasible(index, wait))
                            continue;
                        if (wait > patience && sees(lift))
                        {
                            if (tooLong == 0)
                            {
                                tooLong = lift.Id;
                                tooLongWait = wait;
                            }
                            continue;
                        }
                        context.Utilities.Add(worth(index, wait));
                        context.Options.Add(index);
                        if (FootToLift(cache, tier, index, node).Carried == 0)
                            bestOnSkis = std::max(bestOnSkis, context.Utilities.Last());
                    }
                    // Nobody carries the skis for a change, only to something better than all there is without.
                    for (i32 i = context.Options.Num() - 1; i >= 0; --i)
                    {
                        if (context.Utilities[i] <= bestOnSkis && FootToLift(cache, tier, context.Options[i], node).Carried > 0)
                        {
                            context.Utilities.RemoveAt(i);
                            context.Options.RemoveAt(i);
                        }
                    }
                    if (context.Options.IsEmpty() && tooLong != 0)
                    {
                        AvoidQueue(context, guest, at, node, home, homeNode, tooLong, tooLongWait);
                        return;
                    }
                    if (context.Options.IsEmpty())
                    {
                        // Nothing it can and wants to ride: it leaves.
                        guest.Leaving = at >= close ? Departure::Closing : Departure::NoTerrain;
                        HeadHome(context, guest, at, node, home, homeNode);
                        return;
                    }
                    const u32 chosen = context.Options[static_cast<i32>(Choose(context.Rng, context.Utilities))];
                    const u64 chosenId = cache.Lifts[static_cast<i32>(chosen)].Id;
                    if (guest.Target != 0 && guest.Target != chosenId)
                    {
                        if (queueCaused && guest.Committed == 0)
                        {
                            ++context.Guests.DivertedToday;
                            guest.Committed = 1;
                        }
                        else if (atTarget)
                            ++context.Guests.ReroutedToday;
                        else if (guest.Target != refused[0] && guest.Target != refused[1])
                            ++context.Guests.ReroutedToday;
                    }
                    guest.Target = chosenId;
                    target = static_cast<i32>(chosen);
                }

                const RoutingLift& lift = cache.Lifts[target];
                if (lift.Bottom == node)
                {
                    if (Join(context, guest, lift.Id, at))
                        return;
                    // Refused (it closed or its queue is full): choose again without it.
                    refused[attempt % 2] = lift.Id;
                    continue;
                }

                // Which run toward it: skill fit, the detour, crowding (G-06, G-07).
                // Only runs that bring the guest closer to its target are options, so
                // a guest never wanders away from it or loops.
                context.Utilities.Reset();
                context.Options.Reset();
                const u32 here = SkiToLift(cache, tier, static_cast<u32>(target), node);
                const Lifts::Lift* targetRecord = LiftRecord(context, lift.Id);
                const u64 posted = !targetRecord ? 0
                                   : sees(lift)  ? Lifts::WaitEstimateSeconds(context.World, *targetRecord)
                                                 : Lifts::AverageWaitSecondsToday(*targetRecord);
                for (u32 i = cache.OutStart[static_cast<i32>(node)]; i < cache.OutStart[static_cast<i32>(node) + 1]; ++i)
                {
                    const RoutingSegment& segment = cache.Segments[static_cast<i32>(cache.OutSegments[static_cast<i32>(i)])];
                    if (!segment.Ski || segment.Rank > tier)
                        continue;
                    const u32 onward = SkiToLift(cache, tier, static_cast<u32>(target), segment.To);
                    if (onward == kUnreachable || onward >= here)
                        continue;
                    // This run's own timing must still reach the lift before it closes
                    // and leave a way home from its top: a longer run can miss both.
                    const u64 arrive = at + SecondsToLift(guest, cache, tier, static_cast<u32>(target), segment.To, &segment);
                    if (arrive >= close || !ReturnsFrom(cache, tier, home, lift, arrive + posted + lift.Ride, close))
                        continue;
                    const u64 weighs = static_cast<u64>(segment.Travel) + segment.Reluctance + onward, detour = weighs - std::min<u64>(here, weighs);
                    if (segment.Walk)
                    {
                        // On foot only where that is the quickest, and rather on skis.
                        if (detour == 0)
                        {
                            context.Utilities.Add(-Tuning::kOnFootPoints);
                            context.Options.Add(cache.OutSegments[static_cast<i32>(i)]);
                        }
                        continue;
                    }
                    const auto occupied = context.Guests.Occupancy.find(segment.Id);
                    const bool crowded = segment.Capacity > 0 && occupied != context.Guests.Occupancy.end() && occupied->second >= segment.Capacity;
                    context.Utilities.Add(FitPoints(guest, segment.Rank) - TravelPoints(SpeedTravel(guest, detour)) -
                                          (crowded ? static_cast<i32>(Tuning::kCrowdedPoints) : 0));
                    context.Options.Add(cache.OutSegments[static_cast<i32>(i)]);
                }
                if (context.Options.IsEmpty())
                {
                    // No run toward it still works: choose again without it.
                    refused[attempt % 2] = lift.Id;
                    continue;
                }
                StartSkiing(context, guest, cache.Segments[static_cast<i32>(context.Options[static_cast<i32>(Choose(context.Rng, context.Utilities))])], at);
                return;
            }
            guest.Leaving = at >= close ? Departure::Closing : Departure::NoTerrain;
            HeadHome(context, guest, at, node, home, homeNode);
        }

        // What sun and view do for a guest who sits down (#2318): a better mood, and how many seconds longer it
        // stays on the terrace, none when that would keep it from getting home. Inside nobody stays longer: one
        // hut must be enough for the first weekend. The mood comes with a meal (`buy`), so once a day: a guest who
        // sits down after every tiring lift (#2358) would else gather it all day.
        u32 Enjoy(Context& context, Guest& guest, Seat seat, u64 at, bool buy)
        {
            const RoutingCache& cache = context.Guests.Routing;
            const FoodSpot* spot = SpotOf(cache, seat.Building);
            if (!spot)
                return 0;
            // Nobody sits outside without the sun (TerraceState::NoSun).
            if (buy)
                AddMood(context.Guests, guest, (seat.Outside ? Tuning::kSunMood : 0) + Tuning::kViewMood * static_cast<i32>(spot->View) / 100);
            if (!seat.Outside)
                return 0;
            const u32 longer = Tuning::kSunBreak + Tuning::kViewBreak * spot->View / 100;
            const u32 node = NodeIndex(cache, guest.Where), homeNode = NodeIndex(cache, guest.Home);
            const u32 home = homeNode == kUnreachable && !cache.SharedHome ? kUnreachable : HomeSlot(cache, homeNode);
            const u64 close = CloseOf(context.Config, at), until = at + Tuning::kBreak + longer;
            const bool returns = until < close && node != kUnreachable && home != kUnreachable &&
                                 GetsHome(cache, TierOf(guest.Skill), home, node, until, close, Tuning::kReturnMarginSeconds);
            return returns ? longer : 0;
        }

        void Serve(Context& context, Guest& guest, Seat seat, u64 at, bool buy)
        {
            // Service is delivered on entry. A closure during a break
            // cannot charge again or undo a served meal.
            auto& day = guest.Day;
            if (buy)
            {
                day.Ate = 1;
                day.Hunger = 0;
                guest.Budget -= Tuning::kMealPrice;
                ++context.Guests.Day.Meals;
                context.Guests.Day.FoodRevenue += Tuning::kMealPrice;
                context.Guests.UnpostedFood += Tuning::kMealPrice;
                ++PlaceIn(context.Guests, seat.Building).Meals;
                AddMood(context.Guests, guest, 60);
            }
            day.Facility = seat.Building;
            day.Outside = seat.Outside ? 1 : 0;
            ++TakenBy(context.Guests, guest);
            day.SeekSeatAt = 0;
            day.FullLooks = 0;
            day.SentOn = 0;
            day.Cold = 0;
            const u32 stay = Tuning::kBreak + Enjoy(context, guest, seat, at, buy);
            // Without a meal a break brings less of the day back (an estimate): sitting alone does not fill anybody up.
            day.Fatigue = buy ? day.Fatigue / 2 : day.Fatigue * 3 / 4;
            day.Spent = static_cast<u16>(Energy::Rest(day.Spent, Energy::Floor(day.Fatigue, guest.StaminaSeconds), stay, Energy::kInsideHalf));
            guest.Since = at;
            guest.WakeAt = at + stay;
            SetActivity(context.Guests, guest, Activity::Resting);
            PushWake(context.Guests, guest);
        }

        // When `guest`, at the start of `segment` at `when`, is at its end, and how long of that it queues; nothing when
        // it cannot take it before `close`. Where it stands now (`first`) it sees the queue, elsewhere it expects the day's.
        struct Leg
        {
            u64 Arrived = 0;
            u64 Waited = 0;
        };
        std::optional<Leg> TakeLeg(const Context& context, const Guest& guest, const RoutingSegment& segment, u64 when, bool first, u64 close)
        {
            if (segment.Ski)
                return Leg{ when + SecondsOn(guest, segment), 0 };
            const Lifts::Lift* lift = LiftRecord(context, segment.Id);
            if (!lift || (first && lift->QueueLength() >= Lifts::kMaxQueue))
                return std::nullopt;
            const u64 wait = first ? Lifts::WaitEstimateSeconds(context.World, *lift) : Lifts::AverageWaitSecondsToday(*lift);
            if (when + wait >= close)
                return std::nullopt;
            return Leg{ when + wait + segment.Travel, wait };
        }

        // The known shortest way of `routes` from `node` to its stop, checked leg by leg as AlternativeStop checks its own:
        // nothing when this guest does not get there, and home after `stay` seconds, in time.
        struct KnownWay
        {
            const RoutingSegment* First = nullptr;
            u32 Stop = 0;
            u64 Waited = 0;
        };
        std::optional<KnownWay> FollowKnownWay(const Context& context, const TArray<ServiceRoute>& routes, u32 stay, const Guest& guest, u32 node, u32 home,
                                               u64 at, u64 close)
        {
            if (routes.IsEmpty())
                return std::nullopt;
            const RoutingCache& cache = context.Guests.Routing;
            const u32 tier = TierOf(guest.Skill), nodes = static_cast<u32>(cache.NodeIds.Num());
            KnownWay way;
            u64 when = at;
            u32 here = node;
            // Every leg leads nearer to the stop, so there are fewer legs than nodes.
            for (u32 legs = 0; legs < nodes; ++legs)
            {
                const ServiceRoute& route = routes[static_cast<i32>((tier - 1) * nodes + here)];
                if (route.Building == 0)
                    return std::nullopt;
                if (route.Travel == 0)
                {
                    way.Stop = here;
                    return way.First && GetsHome(cache, tier, home, here, when + stay, close, Tuning::kReturnMarginSeconds) ? std::optional(way) : std::nullopt;
                }
                const auto& segment = cache.Segments[static_cast<i32>(route.Next)];
                const auto leg = TakeLeg(context, guest, segment, when, here == node, close);
                if (!leg || leg->Arrived + stay >= close || !GetsHome(cache, tier, home, segment.To, leg->Arrived, close, Tuning::kReturnMarginSeconds))
                    return std::nullopt;
                if (!way.First)
                    way.First = &segment;
                way.Waited += leg->Waited;
                when = leg->Arrived;
                here = segment.To;
            }
            return std::nullopt;
        }

        // The shared shortest route can end beyond this guest's last
        // lift home, or have no seat left. Only then search the other safe branches for a node
        // `serves` admits, to spend `stay` seconds at. With `allowLifts`, guests may also ride
        // running lifts to reach a food stop on another lift area. The first feasible stop popped
        // is the earliest one at this skier's speed.
        template<typename Serves>
        const RoutingSegment* AlternativeStop(Context& context, Serves&& serves, u32 stay, const Guest& guest, u32 node, u32 home, u64 at, u64 close,
                                              bool allowLifts = false)
        {
            ++context.Guests.Routing.Searches;
            const RoutingCache& cache = context.Guests.Routing;
            const u32 tier = TierOf(guest.Skill);
            TArray<u64> best(cache.NodeIds.Num(), close);
            using Visit = std::tuple<u64, u32, u32>; // arrival second, node, first segment
            std::priority_queue<Visit, std::vector<Visit>, std::greater<>> pending;
            best[static_cast<i32>(node)] = at;
            pending.emplace(at, node, kUnreachable);
            while (!pending.empty())
            {
                const auto [when, here, first] = pending.top();
                pending.pop();
                if (best[static_cast<i32>(here)] != when)
                    continue;
                if (first != kUnreachable && GetsHome(cache, tier, home, here, when + stay, close, Tuning::kReturnMarginSeconds) && serves(here))
                    return &cache.Segments[static_cast<i32>(first)];
                for (u32 i = cache.OutStart[static_cast<i32>(here)]; i < cache.OutStart[static_cast<i32>(here) + 1]; ++i)
                {
                    const u32 index = cache.OutSegments[static_cast<i32>(i)];
                    const auto& segment = cache.Segments[static_cast<i32>(index)];
                    if (segment.Ski ? segment.Rank > tier : !allowLifts)
                        continue;
                    const auto leg = TakeLeg(context, guest, segment, when, here == node, close);
                    if (!leg)
                        continue;
                    const u64 arrived = leg->Arrived;
                    auto& earliest = best[static_cast<i32>(segment.To)];
                    if (arrived >= earliest || arrived + stay >= close ||
                        !GetsHome(cache, tier, home, segment.To, arrived, close, Tuning::kReturnMarginSeconds))
                        continue;
                    earliest = arrived;
                    pending.emplace(arrived, segment.To, first == kUnreachable ? index : first);
                }
            }
            return nullptr;
        }

        // Every place is full: it skis on and looks again later. Once a day it counts, at the nearest of them.
        void FindNoSeat(Context& context, Guest& guest, u64 at, u32 stop)
        {
            auto& day = guest.Day;
            day.SeekSeatAt = at + Tuning::kFullPause;
            day.FullLooks = static_cast<u8>(std::min<u32>(day.FullLooks + 1u, Tuning::kFullLooks));
            day.SentOn = 0;
            if (std::exchange(day.MissedToday, u8{ 1 }) != 0)
                return;
            for (const SeatStop& place : context.Guests.Routing.SeatStops)
            {
                if (place.Node != stop)
                    continue;
                FoodPlace& full = PlaceIn(context.Guests, place.Building);
                ++full.Missed;
                const u64 second = at % kSecondsPerDay;
                full.AtNoon += second >= Tuning::kNoonFrom && second < Tuning::kNoonTo ? 1u : 0u;
            }
        }

        // To the nearest place with a free seat that the guest reaches and gets home from (#2318),
        // skiing directly when possible and riding lifts + pistes to another area otherwise. The
        // boards say where there is room, and it can be gone on arrival: then it goes on to one more
        // place, and not to a third. Nobody goes to and fro between full huts.
        bool SeekService(Context& context, Guest& guest, u64 at, u32 node, u32 home, bool buy)
        {
            const auto& cache = context.Guests.Routing;
            const u32 tier = TierOf(guest.Skill);
            const i32 cell = static_cast<i32>((tier - 1) * static_cast<u32>(cache.NodeIds.Num()) + node);
            const auto& route = cache.Service[cell];
            const auto& anyRoute = cache.ServiceAny.IsEmpty() ? route : cache.ServiceAny[cell];
            const u64 close = CloseOf(context.Config, at);
            if ((!route.Building && !anyRoute.Building) || at + Tuning::kBreak >= close)
                return false;
            const bool cold = guest.Day.Cold >= Tuning::kChilled;
            const bool here = route.Building != 0 && route.Travel == 0 &&
                              GetsHome(cache, tier, home, node, at + Tuning::kBreak, close, Tuning::kReturnMarginSeconds);
            if (here)
            {
                if (const auto seat = FreeSeat(context, node, at, cold))
                {
                    Serve(context, guest, *seat, at, buy);
                    return true;
                }
            }
            // It looked a short while ago, and found this one full now.
            if (at < guest.Day.SeekSeatAt)
                return false;
            if (here && guest.Day.SentOn)
            {
                FindNoSeat(context, guest, at, node);
                return false;
            }
            u32 full = here ? node : kUnreachable; // the nearest place without a seat
            const auto hasSeat = [&](u32 stop)
            {
                if (!std::ranges::contains(cache.SeatStops, stop, &SeatStop::Node))
                    return false;
                if (FreeSeat(context, stop, at, cold))
                    return true;
                if (full == kUnreachable)
                    full = stop;
                return false;
            };
            const RoutingSegment* way = nullptr;
            if (route.Building != 0 && route.Travel != 0)
            {
                // Rounding down per leg can save seconds, but the one-second
                // minimum can cost a fast skier seconds on short connectors.
                // Nominal travel bounds the fast case. Check exact times below
                // whenever the conservative estimate misses a deadline.
                const u64 finish = at + Tuning::kBreak + std::max<u64>(route.Travel, SpeedTravel(guest, route.Travel));
                const auto& next = cache.Segments[static_cast<i32>(route.Next)];
                // A closure en route must still leave a way home.
                if (finish < close && GetsHome(cache, tier, home, route.Stop, finish, close, Tuning::kReturnMarginSeconds) &&
                    GetsHome(cache, tier, home, next.To, at + SecondsOn(guest, next), close, Tuning::kReturnMarginSeconds) && hasSeat(route.Stop))
                    way = &next;
            }
            const bool room = way || std::ranges::any_of(cache.SeatStops, [&](const SeatStop& stop)
                                                         { return HasFree(context, stop, false, at, false) || HasFree(context, stop, true, at, false); });
            if (!room)
            {
                // No seat is left on the mountain, so there is no way to look for: only which place it misses.
                for (const auto* routes : { &cache.Service, &cache.ServiceAny })
                {
                    if (full != kUnreachable)
                        break;
                    if (const auto known = FollowKnownWay(context, *routes, Tuning::kBreak, guest, node, home, at, close))
                        full = known->Stop;
                }
            }
            else
            {
                if (!way && route.Building != 0)
                    way = AlternativeStop(context, hasSeat, Tuning::kBreak, guest, node, home, at, close, false);
                if (!way)
                {
                    const auto known = FollowKnownWay(context, cache.ServiceAny, Tuning::kBreak, guest, node, home, at, close);
                    if (known && known->Waited <= Tuning::kQueueForFood && hasSeat(known->Stop))
                        way = known->First;
                }
                if (!way && anyRoute.Building != 0 && anyRoute.Travel != 0)
                    way = AlternativeStop(context, hasSeat, Tuning::kBreak, guest, node, home, at, close, true);
            }
            if (way)
            {
                if (here)
                    guest.Day.SentOn = 1;
                if (way->Ski)
                {
                    StartSkiing(context, guest, *way, at);
                    return true;
                }
                if (Join(context, guest, way->Id, at))
                    return true;
            }
            if (full != kUnreachable)
                FindNoSeat(context, guest, at, full);
            return false;
        }

        bool TakeBreak(Context& context, Guest& guest, u64 at, u32 node, u32 home)
        {
            const Experience& day = guest.Day;
            const bool buy = !day.Ate && day.Hunger >= Tuning::kLunch && guest.Budget >= Tuning::kMealPrice;
            bool cold = day.Cold >= Tuning::kChilled;
            bool tired = day.Fatigue >= 6ull * guest.StaminaSeconds;
            if ((buy || cold || tired) && !context.Guests.Routing.Service.IsEmpty() && SeekService(context, guest, at, node, home, buy))
                return true;
            // Every place was full a short while ago, and somebody gets up soon: it holds out, wherever it is by
            // now, and once more as long for the way back up to a place no run leads to from here.
            if (at < day.SeekSeatAt + (day.FullLooks > 0 ? Tuning::kFullPause : 0u) && day.FullLooks < Tuning::kFullLooks)
                cold = tired = false;
            if (day.Hunger >= Tuning::kHungry)
            {
                Complain(context.Guests, guest, Reason::Hunger, 240);
                guest.Leaving = Departure::Unhappy;
            }
            if (cold)
            {
                Complain(context.Guests, guest, Reason::Cold, 120);
                guest.Leaving = Departure::Unhappy;
            }
            if (tired)
            {
                Complain(context.Guests, guest, Reason::Fatigue, 60);
                if (guest.Leaving == Departure::None)
                    guest.Leaving = Departure::Tired;
            }
            return false;
        }

        // The ski school (#1859): a guest who wants a lesson goes to the nearest one it gets
        // home from and joins a class. One turned away because every place was taken skis on, and joins
        // later only at a school it happens to pass. False when it does something else.
        bool TakeLesson(Context& context, Guest& guest, u64 at, u32 node, u32 home)
        {
            const RoutingCache& cache = context.Guests.Routing;
            if (cache.LessonStops.IsEmpty())
                return false;
            KestrelSkiSchoolComponent& office = SkiSchool::Ensure(context.World);
            if (!SkiSchool::Wants(context.World, office, guest))
                return false;
            const u32 tier = TierOf(guest.Skill);
            const u64 close = CloseOf(context.Config, at);
            const SkiSchool::Terms& terms = *SkiSchool::DeskOf(context.World, office).Rules;
            // Over in time for the lifts, with a way home (G-05, G-14).
            const auto endsInTime = [&](u32 where, u64 start)
            { return start + terms.Seconds < close && GetsHome(cache, tier, home, where, start + terms.Seconds, close, Tuning::kReturnMarginSeconds); };
            u64 full = 0;
            for (const LessonStop& stop : cache.LessonStops)
            {
                if (stop.Node != node || !endsInTime(node, at))
                    continue;
                const auto answer = SkiSchool::Book(context.World, office, guest, stop.School, at);
                if (answer == SkiSchool::Answer::Booked)
                {
                    guest.Day.Facility = stop.School;
                    guest.Since = at;
                    guest.WakeAt = at + terms.Seconds;
                    SetActivity(context.Guests, guest, Activity::Learning);
                    PushWake(context.Guests, guest);
                    return true;
                }
                if (answer == SkiSchool::Answer::NoPlace && full == 0)
                    full = stop.School;
            }
            if (full != 0)
                SkiSchool::TurnAway(context.World, office, guest, full);
            if (SkiSchool::FindPupil(office, guest.Id))
                return false;
            const ServiceRoute& route = cache.Lesson[static_cast<i32>((tier - 1) * static_cast<u32>(cache.NodeIds.Num()) + node)];
            if (route.Building == 0 || route.Travel == 0 || at + terms.Seconds >= close)
                return false;
            const RoutingSegment* next = &cache.Segments[static_cast<i32>(route.Next)];
            // A closure on the way must still leave a way home.
            if (!endsInTime(route.Stop, at + std::max<u64>(route.Travel, SpeedTravel(guest, route.Travel))) ||
                !GetsHome(cache, tier, home, next->To, at + SecondsOn(guest, *next), close, Tuning::kReturnMarginSeconds))
                next = AlternativeStop(context, [&](u32 where)
                                       { return std::ranges::contains(cache.LessonStops, where, &LessonStop::Node); }, terms.Seconds, guest, node, home, at, close);
            if (!next)
                return false;
            StartSkiing(context, guest, *next, at);
            return true;
        }

        // The lesson is over: the guest skis better, and chooses its next lift afresh.
        void FinishLesson(Context& context, Guest& guest, u64 at)
        {
            KestrelSkiSchoolComponent& office = SkiSchool::Ensure(context.World);
            AccrueNeeds(context, guest, at);
            const u32 gain = SkiSchool::Finish(context.World, office, guest);
            guest.Skill = static_cast<u16>(std::min(guest.Skill + gain, 1'000u));
            if (const auto& rules = SkiSchool::DeskOf(context.World, office).Rules; rules && gain > 0)
                AddMood(context.Guests, guest, static_cast<i32>(rules->MoodGain));
            guest.Target = 0;
            guest.Committed = 0;
        }

        // The guest at node `guest.Where` acts at `at`.
        void Decide(Context& context, Guest& guest, u64 at)
        {
            const bool offLift = std::exchange(guest.Day.Standing, Halt::None) == Halt::OffLift;
            // The lifts can open or close inside a tick whose hours are off its grid:
            // a decision in another phase than the tables were built in sees the
            // lifts as they are at its own second. So does one in other gusts (#1864).
            if (static_cast<u8>(Calendar::PhaseAt(at, context.Config)) != context.Guests.Routing.Phase ||
                at / LiftWind::kStepSeconds != context.Guests.Routing.WindStep)
                RefreshRouting(context.World, context.Guests.Routing, at);
            const RoutingCache& cache = context.Guests.Routing;
            if (const auto* here = context.Valley ? PlaceOf(context.Network, guest.Where) : nullptr)
                guest.Spot = Arrival::Pack(*here);
            const u32 node = NodeIndex(cache, guest.Where);
            const u32 homeNode = NodeIndex(cache, guest.Home);
            const u32 home = homeNode == kUnreachable && !cache.SharedHome ? kUnreachable : HomeSlot(cache, homeNode);
            if (node == kUnreachable || home == kUnreachable)
            {
                // Its node or its way out was removed from the network under it.
                Bring(context, guest, at, Departure::Recovered);
                return;
            }
            if (guest.Leaving == Departure::None)
            {
                if (guest.Mood < Tuning::kUnhappyMood)
                    guest.Leaving = Departure::Unhappy;
                else if (at >= CloseOf(context.Config, at) || Calendar::PhaseAt(at, context.Config) != OperatingPhase::LiftsOpen)
                    guest.Leaving = Departure::Closing;
                else if (TakeBreak(context, guest, at, node, home))
                    return;
                else if (guest.Leaving == Departure::None && TakeLesson(context, guest, at, node, home))
                    return;
                else if (guest.Leaving == Departure::None && offLift && LookRound(context, guest, at, node, home))
                    return;
            }
            if (guest.Leaving != Departure::None)
                HeadHome(context, guest, at, node, home, homeNode);
            else
                Recreate(context, guest, at, node, home, homeNode);
        }

        // The network's segment `id`, or null.
        const PisteNetwork::Segment* SegmentOf(const Context& context, u64 id)
        {
            if (!context.Network)
                return nullptr;
            const auto& segments = context.Network->GetGraph().Segments;
            const auto found = segments.find(id);
            return found != segments.end() ? &found->second : nullptr;
        }

        // Whether the piste that segment `id` is a part of goes no further than that segment. A segment
        // that no construction owns is a piste of its own.
        bool EndsPiste(const Context& context, u64 id)
        {
            const auto* segment = SegmentOf(context, id);
            if (!segment || segment->ConstructionObject == 0)
                return true;
            const auto& nodes = context.Network->GetGraph().Nodes;
            const auto end = nodes.find(segment->To);
            return end == nodes.end() || std::ranges::none_of(end->second.Outgoing, [&](u64 next)
                                                              {
                const auto* onward = SegmentOf(context, next);
                return onward && onward->Kind == PisteNetwork::SegmentKind::Ski && onward->ConstructionObject == segment->ConstructionObject; });
        }

        // Seconds down the whole of the segment it is on, without a stop.
        u64 WholeRun(Context& context, const Guest& guest)
        {
            const auto* segment = SegmentOf(context, guest.Where);
            const auto open = std::ranges::find(context.Guests.Routing.Segments, guest.Where, &RoutingSegment::Id);
            const u64 slower = open != context.Guests.Routing.Segments.end()
                                   ? Tuning::kSurfaceTravel[static_cast<sizet>(SkiSurface(context, *open, guest.Id, false))]
                                   : 1'000;
            return segment ? SpeedTravel(guest, segment->TravelSeconds) * slower / 1'000 : 30;
        }

        // Seconds from where it takes a breather to the end of its run, at the pace it came down to there.
        u64 AfterBreather(Context& context, const Guest& guest)
        {
            return std::max<u64>(1, WholeRun(context, guest) * (1'000 - BreatherPermille(guest)) / 1'000);
        }

        // What AccrueNeeds counted from `since` to guest.Since while it skied, taken back: that part is in its run again.
        void TakeBackNeeds(Context& context, Guest& guest, u64 since)
        {
            Guest again = guest;
            again.Since = since;
            again.Day.Complaints |= ReasonBit(Reason::Weather); // it only measures
            AccrueNeeds(context, again, guest.Since);
            auto& day = guest.Day;
            const auto less = [](u32& value, u32 more)
            { value -= std::min(value, more - value); };
            less(day.Hunger, again.Day.Hunger);
            less(day.Fatigue, again.Day.Fatigue);
            less(day.Cold, again.Day.Cold);
            // The load of a run is a curve (Energy::Load): the most it can have been before, to be where it is now.
            const auto seconds = static_cast<u32>(std::min<u64>(guest.Since - since, kSecondsPerDay));
            u32 low = 0, high = day.Spent;
            while (low < high)
            {
                const u32 middle = (low + high + 1) / 2;
                again.Day.Spent = static_cast<u16>(middle);
                SpendEnergy(context, again, seconds);
                (again.Day.Spent <= day.Spent ? low : high) = again.Day.Spent <= day.Spent ? middle : middle - 1;
            }
            day.Spent = static_cast<u16>(low);
        }

        // A run's end (or mid-run breather transition): the guest is on the segment and acts.
        void FinishRun(Context& context, Guest& guest, u64 at)
        {
            AccrueNeeds(context, guest, at);
            if (guest.Day.Injured == 0 && (guest.Day.Standing == Halt::OffLift || guest.Day.Standing == Halt::Breather))
            {
                const auto openSeg = std::ranges::find(context.Guests.Routing.Segments, guest.Where, &RoutingSegment::Id);
                const bool stillOpen = openSeg != context.Guests.Routing.Segments.end();
                if (guest.Day.Standing == Halt::OffLift)
                {
                    // Reached the breather spot: pause at the edge of the run while staying in its occupancy
                    // (skip the pause if the run closed while the skier was on it).
                    guest.SkiedSeconds += static_cast<u32>(std::min<u64>(guest.WakeAt - guest.Since, std::numeric_limits<u32>::max() - guest.SkiedSeconds));
                    if (stillOpen)
                    {
                        const u64 pause = BreatherSeconds(guest, guest.Day.Spent / (Energy::kFull / 1'000));
                        guest.Day.Standing = Halt::Breather;
                        guest.Since = at;
                        guest.WakeAt = at + pause;
                        PushWake(context.Guests, guest);
                        return;
                    }
                    // Closed mid-run: it skis on without stopping.
                    guest.Day.Standing = Halt::AfterBreather;
                    const u64 rem = AfterBreather(context, guest);
                    guest.Since = at;
                    guest.WakeAt = at + rem;
                    PushWake(context.Guests, guest);
                    return;
                }
                if (guest.Day.Standing == Halt::Breather)
                {
                    // Breather finished: resume skiing the remainder of the segment.
                    guest.Day.Standing = Halt::AfterBreather;
                    const u64 rem = AfterBreather(context, guest);
                    guest.Since = at;
                    guest.WakeAt = at + rem;
                    PushWake(context.Guests, guest);
                    return;
                }
            }
            guest.Day.Standing = Halt::None;
            if (guest.Day.Injured == kFallsAtWake &&
                Patrol::ReportCrash(context.World, { guest.Id, guest.Where, FallPermille(guest), guest.Destination, at }))
            {
                // It stays on the run, and in its occupancy, until EvacuateInjured.
                guest.Day.Injured = kDown;
                guest.Committed = 0; // nobody has come by yet (SeeCasualties)
                return;
            }
            LeaveRun(context.Guests, guest.Where);
            if (guest.Day.Injured)
            {
                RecoverInjury(context, guest, at);
                return;
            }
            guest.SkiedSeconds += static_cast<u32>(std::min<u64>(guest.WakeAt - guest.Since, std::numeric_limits<u32>::max() - guest.SkiedSeconds));
            if (EndsPiste(context, guest.Where))
                ++context.Guests.RunsToday;
            SetActivity(context.Guests, guest, Activity::Deciding);
            guest.Where = guest.Destination;
            CountPass(context.Guests, guest.Where);
            guest.Destination = 0;
            guest.Since = at;
            Decide(context, guest, at);
        }

        // ── The lift hand-off ───────────────────────────────────────────────

        void TakeHandoffs(Context& context)
        {
            if (!context.LiftsState)
                return;
            TArray<Lifts::Handoff>& handoffs = context.LiftsState->GuestHandoffs;
            for (const Lifts::Handoff& handoff : handoffs)
            {
                Guest* guest = FindWritableGuest(context.Guests, handoff.Rider);
                if (!guest || guest->Act != Activity::WithLift)
                    continue;
                const PisteNetwork::Segment* line = SegmentOf(context, handoff.Lift);
                const u64 joined = guest->Since;
                const u64 boarded = handoff.Kind == Lifts::HandoffKind::Delivered ? std::clamp(handoff.Boarded, std::min(joined, handoff.At), handoff.At) : handoff.At;
                AccrueNeeds(context, *guest, handoff.At, static_cast<u32>(std::min<u64>(boarded - std::min(boarded, joined), kSecondsPerDay)));
                if (const Lifts::Lift* record = boarded < handoff.At ? LiftRecord(context, handoff.Lift) : nullptr)
                    RideLift(*record, *guest, static_cast<u32>(std::min<u64>(handoff.At - boarded, kSecondsPerDay)));
                SetActivity(context.Guests, *guest, Activity::Deciding);
                guest->Since = handoff.At;
                guest->WakeAt = handoff.At;
                switch (handoff.Kind)
                {
                    case Lifts::HandoffKind::Delivered:
                    {
                        guest->Where = line ? line->To : 0;
                        CountPass(context.Guests, guest->Where);
                        guest->Rides = static_cast<u16>(std::min<u32>(guest->Rides + 1u, 0xFFFF));
                        ++context.Guests.RidesToday;
                        guest->Recent = { handoff.Lift, guest->Recent[0] };
                        guest->Target = 0;
                        guest->Committed = 0;
                        guest->Day.Standing = Halt::OffLift;
                        const u64 wait = handoff.Boarded - std::min(handoff.Boarded, joined);
                        if (wait > Tuning::kToleratedWaitSeconds)
                        {
                            guest->Day.QueueLift = handoff.Lift;
                            Complain(context.Guests, *guest, Reason::Queue, static_cast<i32>(std::min<u64>(1 + (wait - Tuning::kToleratedWaitSeconds) * guest->Patience / 1'200, 1'000)));
                        }
                        break;
                    }
                    case Lifts::HandoffKind::TurnedAway:
                        guest->Where = line ? line->From : 0;
                        ++context.Guests.TurnedAwayToday;
                        Reputation::CountTurnedAway(context.Reported);
                        guest->Day.QueueLift = handoff.Lift;
                        Complain(context.Guests, *guest, Reason::Queue, static_cast<i32>(Tuning::kTurnedAwayMood));
                        break;
                    case Lifts::HandoffKind::Fell:
                        // #2015 (D-19): a fallen rider is back at the bottom station,
                        // and what it does next is its own choice, made here.
                        guest->Where = line ? line->From : 0;
                        break;
                }
                PushWake(context.Guests, *guest);
            }
            handoffs.Reset();
        }

        // ── Arrivals ────────────────────────────────────────────────────────

        // Day visitors owed for [start, start + seconds): the sources' arrival
        // windows run from the opening for kArrivalWindowSeconds.
        void Arrive(Context& context, u64 start, u32 seconds)
        {
            Component& guests = context.Guests;
            // Any open second of the tick counts: the opening need not lie on the tick grid.
            if (guests.Sources.IsEmpty() || Calendar::PhaseSecondsBetween(start, start + seconds, context.Config).LiftsOpen == 0)
                return;
            const u64 day = start - start % kSecondsPerDay;
            const u64 open = day + context.Config.LiftsOpenSecond;
            const u64 windowEnd = std::min(open + Tuning::kArrivalWindowSeconds, day + context.Config.LiftsCloseSecond);
            const u64 from = std::max(start, open);
            const u64 to = std::min(start + seconds, windowEnd);
            if (from >= to)
                return;
            const u64 inWindow = to - from;
            for (ArrivalSource& source : guests.Sources)
            {
                // A source whose access node was removed from the network sells nothing:
                // nobody could enter there. Said once; it is removed by setting 0 visitors.
                const u32 entrance = NodeIndex(guests.Routing, source.Node);
                if (entrance == kUnreachable || !IsHomeNode(guests.Routing, entrance))
                {
                    if (!std::exchange(guests.StaleSourceReported, true))
                        OLO_WARN("[Kestrel.Guests] Arrival source at node {} is not an access node of the piste network: no visitors arrive there.",
                                 source.Node);
                    continue;
                }
                source.Credit += static_cast<u64>(source.VisitorsPerDay) * inWindow;
                const u64 visitors = source.Credit / Tuning::kArrivalWindowSeconds;
                source.Credit %= Tuning::kArrivalWindowSeconds;
                for (u64 i = 0; i < visitors; ++i)
                {
                    KestrelRng& rng = context.Rng;
                    // A fixed sequence of draws per visitor, whatever the price.
                    const u32 roll = rng.UniformU32(100);
                    const u32 band = roll < source.BeginnerPercent ? 0u : roll < source.BeginnerPercent + source.IntermediatePercent ? 1u
                                                                                                                                     : 2u;
                    Guest guest;
                    guest.Skill = static_cast<u16>(Tuning::kSkillBands[band] + rng.UniformU32(Tuning::kSkillBands[band + 1] - Tuning::kSkillBands[band]));
                    guest.Challenge = static_cast<i16>(static_cast<i32>(rng.UniformU32(2 * Tuning::kChallengeSpread + 1)) - Tuning::kChallengeSpread);
                    guest.Patience = static_cast<u16>(Tuning::kPatienceMin + rng.UniformU32(Tuning::kPatienceMax - Tuning::kPatienceMin + 1));
                    guest.Variety = static_cast<u16>(rng.UniformU32(Tuning::kVarietyMax + 1));
                    guest.StaminaSeconds = Tuning::kStaminaMin + rng.UniformU32(Tuning::kStaminaMax - Tuning::kStaminaMin + 1);
                    guest.Mood = static_cast<u16>(Tuning::kMoodMin + rng.UniformU32(Tuning::kMoodMax - Tuning::kMoodMin + 1));
                    guest.Budget = Tuning::kBudgetMin + rng.UniformU32(Tuning::kBudgetMax - Tuning::kBudgetMin + 1);
                    guest.Lateral = static_cast<i8>(static_cast<i32>(rng.UniformU32(256)) - 128);
                    const u64 at = from + rng.UniformU32(static_cast<u32>(inWindow));
                    // G-03's no-visit alternative: a pass above the budget, or a
                    // world already holding the most guests it can.
                    if (guest.Budget < guests.DayPassPrice || static_cast<u32>(guests.Present.Num()) - guests.Departed >= kMaxGuests)
                    {
                        ++guests.DeclinedToday;
                        continue;
                    }
                    guest.Budget -= guests.DayPassPrice;
                    guests.RevenueToday += guests.DayPassPrice;
                    guests.UnpostedRevenue += guests.DayPassPrice;
                    guest.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
                    guest.Home = source.Node;
                    guest.Where = source.Node;
                    CountPass(context.Guests, guest.Where);
                    guest.Since = at;
                    guest.WakeAt = at;
                    if (guest.Budget < guests.DayPassPrice)
                    {
                        // The pass took more than half this visitor's budget.
                        guest.Day.Complaints = ReasonBit(Reason::Price);
                        ++guests.Day.Complaints[static_cast<u32>(Reason::Price)];
                        guest.Mood -= 40;
                    }
                    guests.Present.Add(guest);
                    ++guests.Active[static_cast<u32>(Activity::Deciding)];
                    guests.MoodSum += guest.Mood;
                    ++guests.ArrivedToday;
                    PushWake(guests, guest);
                }
            }
        }

        // ── Derived state ───────────────────────────────────────────────────

        // Drops departed records and rebuilds the wake heap and the occupancy from
        // the guests that remain (a load, a compaction).
        void Rebuild(Component& guests)
        {
            i32 kept = 0;
            for (i32 i = 0; i < guests.Present.Num(); ++i)
            {
                if (guests.Present[i].Act != Activity::Departed)
                    guests.Present[kept++] = guests.Present[i];
            }
            guests.Present.SetNum(kept, EAllowShrinking::No);
            Recount(guests);
            guests.Wakes.Reset();
            guests.Occupancy.clear();
            guests.FoodPlaces.RemoveAll([](const FoodPlace& place)
                                        { return !IsState(place); });
            for (FoodPlace& place : guests.FoodPlaces)
                place.Inside = place.Terrace = 0;
            for (const Guest& guest : guests.Present)
            {
                if (guest.Act == Activity::Resting)
                    ++TakenBy(guests, guest);
                if (guest.Act != Activity::WithLift && guest.Day.Injured != kDown)
                    PushWake(guests, guest);
                if (guest.Act == Activity::Skiing)
                    ++guests.Occupancy[guest.Where];
            }
        }

        // ── The clock listener ──────────────────────────────────────────────

        u64 NextTick(const Scene& scene, const CalendarConfig& config, const ClockState&, u64 from)
        {
            // The lifts opened this tick, and it is run through and ended here.
            const auto* lifts = Lifts::Find(scene);
            if (lifts && Lifts::InTick(*lifts))
                return from;
            const Component* guests = Find(scene);
            if (!guests)
                return Clock::kNever;
            if ((lifts && !lifts->GuestHandoffs.IsEmpty()) || guests->UnpostedRevenue > 0 || guests->UnpostedFood > 0)
                return from;
            u64 next = Clock::kNever;
            const auto noLaterThan = [&](u64 at)
            { next = std::min(next, std::max(from, at - at % config.TickSeconds)); };
            if (!guests->Wakes.IsEmpty())
                noLaterThan(guests->Wakes[0].At);
            const bool anybody = static_cast<u32>(guests->Present.Num()) > guests->Departed;
            if ((anybody || !guests->Coaches.IsEmpty()) && Arrival::Of(scene))
            {
                if (const auto run = Arrival::NextEntering(from, config))
                    noLaterThan(run->Enters());
                if (const u64 fetch = from - from % kSecondsPerDay + kFetchSecond; anybody && from <= fetch)
                    noLaterThan(fetch);
            }
            const bool arriving = std::ranges::any_of(guests->Sources, [](const ArrivalSource& source)
                                                      { return source.VisitorsPerDay > 0; });
            if (arriving)
            {
                const u64 day = from - from % kSecondsPerDay;
                const u64 open = day + config.LiftsOpenSecond;
                const u64 windowEnd = std::min<u64>(open + Tuning::kArrivalWindowSeconds, day + config.LiftsCloseSecond);
                const u64 opening = from < windowEnd ? open : open + kSecondsPerDay;
                next = std::min(next, std::max(from, opening - opening % config.TickSeconds));
            }
            return next;
        }

        // Takes the earliest wake and lets its guest act, at its second or `floor`.
        void WakeOne(Context& context, u64 floor)
        {
            const Wake wake = PopWake(context.Guests);
            Guest* guest = FindWritableGuest(context.Guests, wake.Id);
            // A stale entry: the guest moved on or left since it was queued.
            if (!guest || guest->WakeAt != wake.At || guest->Act == Activity::WithLift || guest->Act == Activity::Departed)
                return;
            const u64 at = std::max(wake.At, floor);
            if (guest->Act == Activity::Skiing)
                FinishRun(context, *guest, at);
            else if (OnTheWay(guest->Act))
                EndWay(context, *guest, at);
            else
            {
                if (guest->Act == Activity::Learning)
                    FinishLesson(context, *guest, at);
                if (guest->Act == Activity::Resting || guest->Act == Activity::Learning)
                {
                    LeaveFacility(context.Guests, *guest);
                    guest->Since = at;
                    SetActivity(context.Guests, *guest, Activity::Deciding);
                }
                else if (guest->Day.Standing == Halt::Looking || guest->Day.Standing == Halt::Queue)
                {
                    // Outdoors it gets hungry and cold as before.
                    AccrueNeeds(context, *guest, at);
                    guest->Since = at;
                }
                Decide(context, *guest, at);
            }
            if (context.Guests.RecordActs)
                context.Guests.Acts.Add({ at, *guest });
        }

        void Tick(Scene& scene, const CalendarConfig& config, ClockState&, u64 start, u32 seconds)
        {
            const auto tick = OloEngine::ScopedHeadlessProfiler::Zone("Guests::Tick");
            Component* guests = FindWritable(scene);
            if (!guests)
            {
                Lifts::FinishTick(scene, config);
                return;
            }
            Arrival::Prepare(scene);
            {
                const auto routing = OloEngine::ScopedHeadlessProfiler::Zone("Guests::RefreshRouting");
                RefreshRouting(scene, guests->Routing, start);
            }
            Context context{ scene, *guests, const_cast<KestrelLiftsComponent*>(Lifts::Find(scene)), PisteNetwork::Find(scene), config, Simulation::Rng(scene, RngDomain::Guests), guests->ScratchUtilities,
                             guests->ScratchOptions };
            if (context.Valley)
                SendCoaches(context, start, start + seconds);
            // The guests admitted this tick are on the mountain from their own
            // arrival second, which their first wake marks: the peak is taken in
            // time order, arrivals and departures as they happen.
            const u64 firstNew = guests->FirstNewThisTick != 0 ? std::exchange(guests->FirstNewThisTick, 0) : guests->NextSerial;
            Arrive(context, start, seconds);
            TArray<u8>& arrived = guests->ScratchArrived;
            arrived.Reset();
            arrived.SetNumZeroed(static_cast<i32>(guests->NextSerial - firstNew));
            u32 pending = static_cast<u32>(arrived.Num());
            // Lifts and guests in the order of the seconds (#2191): the lifts run up to a
            // second, then whoever acts in it does, with the queues and the riders as they
            // are then. Somebody who joins an empty lift has the next carrier, not the
            // first of the next tick.
            const u64 end = start + seconds;
            const u64 fetch = context.Valley ? start - start % kSecondsPerDay + kFetchSecond : end;
            for (u64 at = start; at < end;)
            {
                if (context.LiftsState)
                    Lifts::RunTo(scene, *context.LiftsState, config, at);
                TakeHandoffs(context);
                if (at == fetch)
                    FetchStragglers(context, at);
                while (!guests->Wakes.IsEmpty() && guests->Wakes[0].At <= at)
                {
                    const u64 serial = guests->Wakes[0].Id & ~Lifts::kGuestRiderBit;
                    if (serial >= firstNew && !arrived[static_cast<i32>(serial - firstNew)])
                    {
                        arrived[static_cast<i32>(serial - firstNew)] = 1;
                        --pending;
                        const u32 out = std::accumulate(guests->Active.begin(), guests->Active.end(), 0u) - pending;
                        guests->PeakToday = std::max(guests->PeakToday, out);
                    }
                    WakeOne(context, at);
                }
                // A lift can hand somebody back at any second. Without a guest in its
                // hands nothing happens before the next one acts.
                const bool withLifts = context.LiftsState && Lifts::ServesNow(*context.LiftsState) &&
                                       guests->Active[static_cast<u32>(Activity::WithLift)] > 0;
                u64 next = withLifts ? at + 1 : guests->Wakes.IsEmpty() ? end
                                                                        : std::max(at + 1, guests->Wakes[0].At);
                if (at < fetch)
                    next = std::min(next, fetch);
                at = next;
            }
            // Whoever comes off at the tick's very end acts in the next one.
            Lifts::FinishTick(scene, config);
            TakeHandoffs(context);
            const CalendarDate date = Calendar::DateOf(start, config);
            const Ledger::LedgerMonth month{ date.Year, date.Month };
            (void)Ledger::PostOwed(scene, Construction::kBook, month, Ledger::RevenueCategory::PassSales, guests->UnpostedRevenue, guests->RevenueErrorReported, "the guests'");
            (void)Ledger::PostOwed(scene, Construction::kBook, month, Ledger::RevenueCategory::FoodAndBeverage, guests->UnpostedFood, guests->FoodErrorReported, "the guests'");
            const u32 present = static_cast<u32>(guests->Present.Num()) - guests->Departed;
            guests->PeakToday = std::max(guests->PeakToday, present);
            if (guests->Departed > 1'024 && guests->Departed * 4 > static_cast<u32>(guests->Present.Num()))
                Rebuild(*guests);
            ++guests->Revision;
        }

        struct DayEndEntry
        {
            u64 Handle = 0;
            const Scene* Target = nullptr;
            DayEndObserver Callback;
        };

        std::mutex s_DayEndMutex;
        std::vector<DayEndEntry> s_DayEndObservers;
        u64 s_NextDayEndHandle = 1;

        void NotifyDayEnd(const Scene& scene, u64 midnight, u64 recoveredAtMidnight)
        {
            std::vector<DayEndObserver> callbacks;
            {
                std::lock_guard lock(s_DayEndMutex);
                for (const auto& entry : s_DayEndObservers)
                {
                    if (entry.Target == &scene && entry.Callback)
                        callbacks.push_back(entry.Callback);
                }
            }
            for (const auto& callback : callbacks)
                callback(scene, midnight, recoveredAtMidnight);
        }

        void OnEvent(Scene& scene, const CalendarConfig& config, ClockState& state, const ClockEvent& event)
        {
            if (event.Class != ClockEventClass::Day || event.Sequence != 0)
                return;
            Component* guests = FindWritable(scene);
            if (!guests)
            {
                NotifyDayEnd(scene, state.Now, 0);
                return;
            }
            // A run or a decision due at midnight itself happens first: the tick
            // that ended at midnight took only what came before it. A recovery it
            // makes (a run whose end node is gone) counts with the night's.
            const u64 recoveredBefore = guests->LeftToday[static_cast<u32>(Departure::Recovered)];
            if (!guests->Wakes.IsEmpty() && guests->Wakes[0].At <= state.Now)
            {
                RefreshRouting(scene, guests->Routing, state.Now);
                Context context{ scene, *guests, const_cast<KestrelLiftsComponent*>(Lifts::Find(scene)), PisteNetwork::Find(scene), config,
                                 Simulation::Rng(scene, RngDomain::Guests), guests->ScratchUtilities, guests->ScratchOptions };
                while (!guests->Wakes.IsEmpty() && guests->Wakes[0].At <= state.Now)
                    WakeOne(context, state.Now);
            }
            // Whoever still stands in a queue has waited until now: that queue ends here too.
            if (auto* reported = Reputation::FindInputs(scene))
            {
                if (const auto* lifts = Lifts::Find(scene))
                {
                    for (const Lifts::Lift& lift : lifts->Operated)
                    {
                        for (i32 i = static_cast<i32>(lift.QueueHead); i < lift.Queue.Num(); ++i)
                        {
                            const Lifts::Rider& rider = lift.Queue[i];
                            if ((rider.Id & Lifts::kGuestRiderBit) != 0)
                                Reputation::CountWait(reported, state.Now - std::min(state.Now, rider.Since));
                        }
                    }
                }
            }
            // Everything the day held has happened, and nothing of it is reset yet (#1860).
            Reputation::CloseDay(scene, state.Now);
            // Day visitors do not stay the night: anyone still out at midnight
            // (stranded with no way home) is brought back by staff (G-14).
            // A guest still queuing or riding at midnight (a queue its lift could not
            // clear by then) is taken off the lift without a hand-off and recovered too.
            u64 recoveredAtMidnight = 0;
            for (Guest& guest : guests->Present)
            {
                if (guest.Act == Activity::Departed)
                    continue;
                if (guest.Act == Activity::WithLift)
                    (void)Lifts::Release(scene, guest.Where, guest.Id);
                guest.Act = Activity::Departed;
                guest.Leaving = Departure::Recovered;
                ++recoveredAtMidnight;
            }
            const u64 recovered = (guests->LeftToday[static_cast<u32>(Departure::Recovered)] - recoveredBefore) + recoveredAtMidnight;
            // Kept past the reset of the day's figures, for the day that just ended.
            guests->RecoveredOvernight = recovered;
            if (recovered > 0)
                OLO_WARN("[Kestrel.Guests] {} guests were still out at midnight and were brought back by staff.", recovered);
            NotifyDayEnd(scene, state.Now, recoveredAtMidnight);
            guests->Day = {};
            guests->FoodPlaces.Reset();
            guests->Passes.RemoveAll([](const StopPasses& stop)
                                     { return stop.Today == 0; });
            for (StopPasses& stop : guests->Passes)
                stop = { stop.Node, 0, stop.Today };
            guests->ArrivedToday = 0;
            guests->DeclinedToday = 0;
            guests->LeftToday = {};
            guests->RunsToday = 0;
            guests->RidesToday = 0;
            guests->DivertedToday = 0;
            guests->ReroutedToday = 0;
            guests->TurnedAwayToday = 0;
            guests->QueueBreaksToday = 0;
            guests->RevenueToday = 0;
            Rebuild(*guests);
            guests->PeakToday = static_cast<u32>(guests->Present.Num());
            ++guests->Revision;
        }

        // ── Commands ────────────────────────────────────────────────────────

        Verdict ValidatePrice(const Scene& scene, const SetDayPassPriceCommand& command)
        {
            static_assert(kMaxDayPassPrice == Economy::kMaxPassPrice, "day pass price limits stay aligned");
            const Component* existing = Find(scene);
            if (Economy::Find(scene) && (!existing || existing->Sources.IsEmpty()))
                return Economy::ValidateLegacyDayPassPrice(scene, command.Price);
            return command.Price >= 0 && command.Price <= kMaxDayPassPrice
                       ? Verdict::Accept()
                       : Verdict::Refuse(std::format("A day pass costs 0 to {} minor units.", kMaxDayPassPrice));
        }

        Verdict ValidateArrivals(const Scene& scene, const SetArrivalsCommand& command)
        {
            // Removing a source needs only the source: its node may be gone already.
            const Component* existing = Find(scene);
            if (command.VisitorsPerDay == 0 && existing && std::ranges::any_of(existing->Sources, [&](const ArrivalSource& source)
                                                                               { return source.Node == command.Node; }))
                return Verdict::Accept();
            const auto* network = PisteNetwork::Find(scene);
            const auto node = network ? network->GetNodes().find(command.Node) : decltype(network->GetNodes().end()){};
            const auto* valley = Arrival::Of(scene);
            const bool comes = network && node != network->GetNodes().end() &&
                               (valley ? Arrival::OnFoot(*valley, *network, node->second) : node->second.Kind == PisteNetwork::NodeKind::Access);
            if (!comes)
                return Verdict::Refuse("Guests arrive at an access node of the piste network, or in the start valley at a station they can walk to.");
            if (command.VisitorsPerDay > kMaxVisitorsPerDay || command.BeginnerPercent + command.IntermediatePercent > 100)
                return Verdict::Refuse(std::format("At most {} visitors a day, and the beginner and intermediate shares add up to at most 100 %.",
                                                   kMaxVisitorsPerDay));
            const Component* guests = Find(scene);
            if (guests && command.VisitorsPerDay > 0 && guests->Sources.Num() >= static_cast<i32>(kMaxSources) &&
                !std::ranges::any_of(guests->Sources, [&](const ArrivalSource& source)
                                     { return source.Node == command.Node; }))
                return Verdict::Refuse(std::format("A world has at most {} arrival sources.", kMaxSources));
            return Verdict::Accept();
        }

        void ApplyArrivals(Scene& scene, const SetArrivalsCommand& command)
        {
            if (!ValidateArrivals(scene, command).Accepted)
                return;
            Component& guests = Ensure(scene);
            auto at = std::lower_bound(guests.Sources.begin(), guests.Sources.end(), command.Node, [](const ArrivalSource& source, u64 key)
                                       { return source.Node < key; });
            const i32 index = static_cast<i32>(at - guests.Sources.begin());
            const bool exists = at != guests.Sources.end() && at->Node == command.Node;
            if (command.VisitorsPerDay == 0)
            {
                if (exists)
                    guests.Sources.RemoveAt(index);
            }
            else
            {
                ArrivalSource source{ command.Node, command.VisitorsPerDay, command.BeginnerPercent, command.IntermediatePercent, 0 };
                if (exists)
                {
                    source.Credit = guests.Sources[index].Credit;
                    guests.Sources[index] = source;
                }
                else
                    guests.Sources.Insert(source, index);
            }
            ++guests.Revision;
        }

        // The guest Kestrel.Test.InjureSkier picks, or null.
        const Guest* SkierOn(const Scene& scene, u64 segment)
        {
            const Component* guests = Find(scene);
            if (!guests)
                return nullptr;
            const u64 now = Clock::Now(scene);
            const auto it = std::ranges::find_if(guests->Present, [&](const Guest& guest)
                                                 { return guest.Act == Activity::Skiing && guest.Where == segment && guest.Day.Injured == 0 && guest.WakeAt > now; });
            return it != guests->Present.end() ? &*it : nullptr;
        }

        Verdict ValidateInjure(const Scene& scene, const InjureSkierCommand& command)
        {
            return SkierOn(scene, command.Segment) ? Verdict::Accept() : Verdict::Refuse("No uninjured guest is skiing this run.");
        }

        Verdict ApplyInjure(Scene& scene, const InjureSkierCommand& command)
        {
            if (auto verdict = ValidateInjure(scene, command); !verdict.Accepted)
                return verdict;
            Component& guests = *FindWritable(scene);
            Guest& guest = *FindWritableGuest(guests, SkierOn(scene, command.Segment)->Id);
            ++guests.Day.Crashes;
            Complain(guests, guest, Reason::Crash, 100);
            guest.Day.Injured = kInjuredAtRunEnd;
            if (Patrol::Find(std::as_const(scene)))
            {
                guest.Day.Injured = kFallsAtWake;
                // Its entry in the wake heap no longer matches and is dropped there, unless its
                // run ended in that very second: then that entry is the fall's.
                if (const u64 falls = std::max(Clock::Now(scene), guest.Since) + 1; guest.WakeAt != falls)
                {
                    guest.WakeAt = falls;
                    PushWake(guests, guest);
                }
            }
            ++guests.Revision;
            return Verdict::Accept();
        }

        // ── Save ────────────────────────────────────────────────────────────

        void SerializeGuest(FArchive& ar, Guest& guest)
        {
            u8 act = static_cast<u8>(guest.Act);
            u8 leaving = static_cast<u8>(guest.Leaving);
            ar << guest.Id << guest.Home << guest.Where << guest.Destination << guest.Target << guest.Since << guest.WakeAt;
            ar << guest.Recent[0] << guest.Recent[1] << guest.Budget << guest.SkiedSeconds << guest.StaminaSeconds;
            ar << guest.Skill << guest.Challenge << guest.Patience << guest.Variety << guest.Mood << guest.Runs << guest.Rides;
            ar << guest.Lateral << act << leaving << guest.Committed;
            u8 about = static_cast<u8>(guest.About);
            ar << about << guest.FromVillage << guest.HoldsPass << guest.Spot;
            auto& day = guest.Day;
            ar << day.QueueLift << day.PoorRun << day.Facility << day.Hunger << day.Cold << day.Fatigue << day.Complaints << day.Ate << day.Injured << day.Spent;
            u8 standing = static_cast<u8>(day.Standing);
            ar << standing << day.QueueBreaks << day.SeekSeatAt << day.Outside << day.FullLooks << day.SentOn << day.MissedToday;
            if (ar.IsLoading())
            {
                day.Standing = static_cast<Halt>(standing);
                guest.Act = static_cast<Activity>(act);
                guest.Leaving = static_cast<Departure>(leaving);
                guest.About = static_cast<Errand>(about);
            }
        }

        // Why a loaded guest could not have been produced by this module, or empty.
        std::string CheckLoaded(const Guest& guest, const Guest* previous, u64 nextSerial)
        {
            if (previous && previous->Id >= guest.Id)
                return "guests are not in ID order";
            if ((guest.Id & Lifts::kGuestRiderBit) == 0 || (guest.Id & ~Lifts::kGuestRiderBit) == 0 || (guest.Id & ~Lifts::kGuestRiderBit) >= nextSerial)
                return "a guest's ID is not one this world gave";
            if (static_cast<u8>(guest.Act) >= static_cast<u8>(Activity::Departed) || static_cast<u8>(guest.Leaving) >= kDepartureCount ||
                ((guest.Leaving == Departure::Recovered || guest.Leaving == Departure::Injured) && !OnTheWay(guest.Act)))
                return "a guest's activity or departure is out of range";
            if (static_cast<u8>(guest.About) >= static_cast<u8>(Errand::Count) || guest.FromVillage > 1 || guest.HoldsPass > 1 ||
                OnTheWay(guest.Act) != (guest.About != Errand::None))
                return "a guest's errand is out of range";
            if (OnTheWay(guest.Act))
            {
                const bool out = guest.About == Errand::Home || guest.About == Errand::Coach;
                const bool goes = guest.Act == Activity::Walking || guest.Act == Activity::Brought;
                const bool across = guest.About == Errand::Across; // also on the way home
                if (guest.WakeAt <= guest.Since || guest.WakeAt - guest.Since > kSecondsPerDay || (!across && out != (guest.Leaving != Departure::None)) ||
                    (across && guest.Act != Activity::Walking) ||
                    guest.Day.Standing != Halt::None ||
                    (goes && guest.Destination == 0))
                    return "a guest's way in or out is inconsistent";
            }
            if (guest.Home == 0 || guest.Where == 0 || guest.Skill > 1'000 || guest.Mood > 1'000 || guest.Budget < 0 || guest.StaminaSeconds == 0)
                return "a guest's characteristics are out of range";
            const auto& day = guest.Day;
            if (day.Hunger > kSecondsPerDay || day.Cold > 4 * kSecondsPerDay || day.Fatigue > 5 * kSecondsPerDay || day.Spent > Energy::kFull ||
                day.Complaints >= (1u << kReasons) || day.Ate > 1 || day.Injured > kDown || (day.Injured && guest.Act != Activity::Skiing))
                return "a guest's needs, reasons or injury are out of range";
            if (static_cast<u8>(day.Standing) >= static_cast<u8>(Halt::Count) || day.QueueBreaks > Tuning::kQueueBreaks)
                return "a guest's breaks are out of range";
            if (day.Outside > 1 || (day.Outside && guest.Act != Activity::Resting) || day.FullLooks > Tuning::kFullLooks || day.SentOn > 1 ||
                day.MissedToday > 1 || (day.SeekSeatAt != 0) != (day.FullLooks != 0))
                return "a guest's search for a seat is out of range";
            const bool stopped = guest.Act == Activity::Resting || guest.Act == Activity::Learning;
            if ((day.Facility != 0) != stopped || (stopped && guest.WakeAt <= guest.Since) ||
                (guest.Act == Activity::Resting &&
                 (guest.WakeAt - guest.Since < Tuning::kBreak || guest.WakeAt - guest.Since > Tuning::kBreak + Tuning::kSunBreak + Tuning::kViewBreak)) ||
                (guest.Act == Activity::Learning && guest.WakeAt - guest.Since > kSecondsPerDay))
                return "a guest's rest stop or lesson is inconsistent";
            if (guest.Committed > 1)
                return "a guest's commitment flag is out of range";
            if (guest.Act == Activity::Skiing && (guest.WakeAt < guest.Since || guest.Destination == 0))
                return "a guest's run ends before it started or nowhere";
            return {};
        }

        bool ConsistentReport(const Component& guests)
        {
            u64 departed = 0;
            for (const u64 count : guests.LeftToday)
            {
                if (count > guests.ArrivedToday - departed)
                    return false;
                departed += count;
            }
            if (guests.LeftToday[0] || guests.ArrivedToday - departed != static_cast<u64>(guests.Present.Num()) ||
                guests.Day.DepartedMood > departed * 1'000)
                return false;
            u64 meals = 0;
            std::array<u64, kReasons> active{};
            for (const auto& guest : guests.Present)
            {
                meals += guest.Day.Ate;
                for (u32 i = 0; i < kReasons; ++i)
                    active[i] += (guest.Day.Complaints >> i) & 1u;
            }
            for (u32 i = 0; i < kReasons; ++i)
            {
                const u64 count = guests.Day.Complaints[i];
                if (count < active[i] || count > active[i] + departed)
                    return false;
            }
            return guests.Day.Meals >= meals && guests.Day.Meals <= meals + departed;
        }

        void SerializeSave(FArchive& ar, Component& guests)
        {
            u32 version = kSaveVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveVersion)
            {
                OLO_ERROR("[Kestrel.Guests] The save's guests are format {}; this build reads format {}. The load is refused rather than "
                          "misreading the guests on the mountain: load a save made by this build, or start a new game.",
                          version, kSaveVersion);
                guests = {};
                ar.SetError();
                return;
            }
            ar << guests.DayPassPrice << guests.NextSerial << guests.UnpostedRevenue;
            ar << guests.ArrivedToday << guests.DeclinedToday;
            for (u64& left : guests.LeftToday)
                ar << left;
            ar << guests.RunsToday << guests.RidesToday << guests.DivertedToday << guests.ReroutedToday << guests.TurnedAwayToday
               << guests.QueueBreaksToday << guests.RevenueToday << guests.PeakToday << guests.RecoveredOvernight;
            ar << guests.UnpostedFood << guests.Day.DepartedMood << guests.Day.Crashes << guests.Day.Meals << guests.Day.FoodRevenue;
            for (auto& count : guests.Day.Complaints)
                ar << count;
            u32 sources = static_cast<u32>(guests.Sources.Num());
            ar << sources;
            if (ar.IsLoading())
            {
                if (ar.IsError() || sources > kMaxSources || !CountFitsRemainingBytes(ar, static_cast<u64>(sources) * kSourceBytes))
                {
                    OLO_ERROR("[Kestrel.Guests] The save's guest block is truncated or out of range ({} arrival sources); the load is refused.", sources);
                    guests = {};
                    ar.SetError();
                    return;
                }
                guests.Sources.Reset();
                guests.Sources.SetNum(static_cast<i32>(sources));
            }
            for (ArrivalSource& source : guests.Sources)
                ar << source.Node << source.VisitorsPerDay << source.BeginnerPercent << source.IntermediatePercent << source.Credit;
            u32 runs = static_cast<u32>(guests.Coaches.Num());
            ar << runs;
            if (ar.IsLoading())
            {
                if (ar.IsError() || runs > kMaxCoachRuns || !CountFitsRemainingBytes(ar, static_cast<u64>(runs) * kCoachRunBytes))
                {
                    OLO_ERROR("[Kestrel.Guests] The save's guest block is truncated or out of range ({} coach runs); the load is refused.", runs);
                    guests = {};
                    ar.SetError();
                    return;
                }
                guests.Coaches.Reset();
                guests.Coaches.SetNum(static_cast<i32>(runs));
            }
            for (CoachRun& run : guests.Coaches)
                ar << run.At << run.In << run.Out << run.Coaches;
            u32 places = static_cast<u32>(std::ranges::count_if(guests.FoodPlaces, IsState));
            ar << places;
            if (ar.IsLoading())
            {
                if (ar.IsError() || places > kMaxFoodPlaces || !CountFitsRemainingBytes(ar, static_cast<u64>(places) * kFoodPlaceBytes))
                {
                    OLO_ERROR("[Kestrel.Guests] The save's guest block is truncated or out of range ({} full places); the load is refused.", places);
                    guests = {};
                    ar.SetError();
                    return;
                }
                guests.FoodPlaces.Reset();
                guests.FoodPlaces.SetNum(static_cast<i32>(places));
            }
            for (FoodPlace& place : guests.FoodPlaces)
            {
                if (ar.IsLoading() || IsState(place))
                {
                    ar << place.Building << place.Missed << place.AtNoon << place.Meals;
                }
            }
            u32 passed = static_cast<u32>(guests.Passes.Num());
            ar << passed;
            if (ar.IsLoading())
            {
                if (ar.IsError() || passed > kMaxPasses || !CountFitsRemainingBytes(ar, static_cast<u64>(passed) * kPassesBytes))
                {
                    OLO_ERROR("[Kestrel.Guests] The save's guest block is truncated or out of range ({} stops guests came to); the load is refused.", passed);
                    guests = {};
                    ar.SetError();
                    return;
                }
                guests.Passes.Reset();
                guests.Passes.SetNum(static_cast<i32>(passed));
            }
            for (StopPasses& stop : guests.Passes)
                ar << stop.Node << stop.Today << stop.Yesterday;
            // Departed records are not state: only the guests still out are written.
            u32 count = static_cast<u32>(guests.Present.Num()) - (ar.IsLoading() ? 0 : guests.Departed);
            ar << count;
            if (ar.IsLoading())
            {
                if (ar.IsError() || count > kMaxGuests || !CountFitsRemainingBytes(ar, static_cast<u64>(count) * kGuestBytes))
                {
                    OLO_ERROR("[Kestrel.Guests] The save's guest block is truncated or out of range ({} guests); the load is refused.", count);
                    guests = {};
                    ar.SetError();
                    return;
                }
                guests.Present.Reset();
                guests.Present.SetNum(static_cast<i32>(count));
                for (Guest& guest : guests.Present)
                {
                    SerializeGuest(ar, guest);
                    if (ar.IsError())
                        break;
                }
            }
            else
            {
                const i64 from = ar.Tell();
                for (Guest& guest : guests.Present)
                {
                    if (guest.Act != Activity::Departed)
                        SerializeGuest(ar, guest);
                }
                if (const i64 wrote = ar.Tell() - from; from != INDEX_NONE && static_cast<u64>(wrote) != static_cast<u64>(count) * kGuestBytes)
                {
                    OLO_ERROR("[Kestrel.Guests] {} guests took {} bytes of the save and not {}: kGuestBytes does not say what SerializeGuest writes. The save is refused.",
                              count, wrote, static_cast<u64>(count) * kGuestBytes);
                    ar.SetError();
                }
            }
            if (!ar.IsLoading())
                return;
            if (ar.IsError())
            {
                OLO_ERROR("[Kestrel.Guests] The save's guest block is truncated or malformed; the load is refused.");
                guests = {};
                return;
            }
            std::string problem;
            if (guests.NextSerial == 0 || guests.UnpostedRevenue < 0 || guests.DayPassPrice < 0 || guests.DayPassPrice > kMaxDayPassPrice)
                problem = "the guest policy is out of range";
            const u64 maxArrivals = static_cast<u64>(kMaxSources) * kMaxVisitorsPerDay;
            if (guests.ArrivedToday > maxArrivals || guests.Day.Meals > guests.ArrivedToday ||
                guests.Day.FoodRevenue != static_cast<i64>(guests.Day.Meals) * Tuning::kMealPrice ||
                guests.UnpostedFood < 0 || guests.UnpostedFood > std::numeric_limits<i64>::max() - static_cast<i64>(maxArrivals) * Tuning::kMealPrice ||
                !ConsistentReport(guests))
                problem = "the daily satisfaction or food totals are inconsistent";
            for (i32 i = 0; problem.empty() && i < guests.Sources.Num(); ++i)
            {
                const ArrivalSource& source = guests.Sources[i];
                if ((i > 0 && guests.Sources[i - 1].Node >= source.Node) || source.Node == 0 || source.VisitorsPerDay == 0 ||
                    source.VisitorsPerDay > kMaxVisitorsPerDay || static_cast<u64>(source.BeginnerPercent) + source.IntermediatePercent > 100 ||
                    source.Credit >= Tuning::kArrivalWindowSeconds)
                    problem = std::format("arrival source {} is out of range", i);
            }
            for (i32 i = 0; problem.empty() && i < guests.Coaches.Num(); ++i)
            {
                const CoachRun& run = guests.Coaches[i];
                if ((i > 0 && guests.Coaches[i - 1].At >= run.At) || run.In > kMaxGuests || run.Out > kMaxGuests || run.Coaches > kMaxGuests)
                    problem = std::format("coach run {} is out of range", i);
            }
            for (i32 i = 0; problem.empty() && i < guests.FoodPlaces.Num(); ++i)
            {
                const FoodPlace& place = guests.FoodPlaces[i];
                if (place.Building == 0 || (i > 0 && guests.FoodPlaces[i - 1].Building >= place.Building) ||
                    !IsState(place) || place.Missed > guests.ArrivedToday ||
                    place.AtNoon > place.Missed || place.Meals > guests.Day.Meals)
                    problem = std::format("food place {} is out of range", i);
            }
            for (i32 i = 0; problem.empty() && i < guests.Passes.Num(); ++i)
            {
                if (guests.Passes[i].Node == 0 || (i > 0 && guests.Passes[i - 1].Node >= guests.Passes[i].Node))
                    problem = std::format("stop {} guests came to is out of order", i);
            }
            for (i32 i = 0; problem.empty() && i < guests.Present.Num(); ++i)
            {
                if (auto issue = CheckLoaded(guests.Present[i], i > 0 ? &guests.Present[i - 1] : nullptr, guests.NextSerial); !issue.empty())
                    problem = std::format("guest {}: {}", i, issue);
            }
            if (!problem.empty())
            {
                OLO_ERROR("[Kestrel.Guests] The save's guests are inconsistent ({}); the load is refused.", problem);
                guests = {};
                ar.SetError();
                return;
            }
            guests.Routing = {};
            Rebuild(guests);
            ++guests.Revision;
        }

        // ── View ────────────────────────────────────────────────────────────

        // Whether the published Kestrel.Guests row is the one a world without
        // guests publishes. Only these columns can differ when nobody is out and
        // nobody arrived today: the rest follow from them.
        template<typename Views>
        bool PublishedIsDefault(const Views& views, i64 expectedDayPassPrice)
        {
            if (views.template GetColumn<u32>(kView, "Present").size() != 1)
                return false;
            return views.template GetColumn<u32>(kView, "Present")[0] == 0 && views.template GetColumn<u64>(kView, "ArrivedToday")[0] == 0 &&
                   views.template GetColumn<u64>(kView, "DeclinedToday")[0] == 0 &&
                   views.template GetColumn<u64>(kView, "RecoveredLastNight")[0] == 0 &&
                   views.template GetColumn<i64>(kView, "DayPassPrice")[0] == expectedDayPassPrice &&
                   views.template GetColumn<i64>(kView, "UnpostedFood")[0] == 0 &&
                   views.template GetColumn<i64>(kView, "UnpostedRevenue")[0] == 0;
        }

        void Publish(Scene& scene, Timestep)
        {
            Component* found = FindWritable(scene);
            auto& views = scene.GetGameState().Views;
            // A world without guests has none: the view says 0, not unavailable.
            static Component s_None;
            Component& guests = found ? *found : s_None;
            i64 effectiveDayPassPrice = guests.DayPassPrice;
            if (Economy::Find(scene) && (!found || found->Sources.IsEmpty()))
            {
                if (const auto economyPrice = Economy::PrimaryDayPassPrice(scene))
                    effectiveDayPassPrice = *economyPrice;
            }
            const auto publishedPrice = views.GetColumn<i64>(kView, "DayPassPrice");
            const bool priceMatches = publishedPrice.size() == 1 && publishedPrice[0] == effectiveDayPassPrice;
            if (found && guests.PublishedRevision == guests.Revision && views.GetVersion(kView) != 0 && priceMatches)
                return;
            // Without a component the row is the default one: skip only when every
            // column already holds it (the row may be what a removed component left).
            if (!found && views.GetVersion(kView) != 0 && PublishedIsDefault(views, effectiveDayPassPrice))
                return;
            auto row = views.BeginPublish(kView, 1);
            if (!row.IsValid())
            {
                if (found && !std::exchange(guests.ViewErrorReported, true))
                    OLO_ERROR("[Kestrel.Guests] The active module does not declare the {} view; guests cannot be shown.", kView);
                return;
            }
            const Census census = CensusOf(guests);
            row.Column<u32>("Present")[0] = census.Present;
            row.Column<u32>("PeakToday")[0] = std::max(guests.PeakToday, census.Present);
            row.Column<u32>("Deciding")[0] = census.Deciding;
            row.Column<u32>("Skiing")[0] = census.Skiing;
            row.Column<u32>("WithLifts")[0] = census.WithLifts;
            row.Column<u64>("ArrivedToday")[0] = guests.ArrivedToday;
            row.Column<u64>("DeclinedToday")[0] = guests.DeclinedToday;
            row.Column<u64>("LeftTiredToday")[0] = guests.LeftToday[static_cast<u32>(Departure::Tired)];
            row.Column<u64>("LeftUnhappyToday")[0] = guests.LeftToday[static_cast<u32>(Departure::Unhappy)];
            row.Column<u64>("LeftClosingToday")[0] = guests.LeftToday[static_cast<u32>(Departure::Closing)];
            row.Column<u64>("LeftNoTerrainToday")[0] = guests.LeftToday[static_cast<u32>(Departure::NoTerrain)];
            row.Column<u64>("RecoveredToday")[0] = guests.LeftToday[static_cast<u32>(Departure::Recovered)];
            row.Column<u64>("RunsToday")[0] = guests.RunsToday;
            row.Column<u64>("RidesToday")[0] = guests.RidesToday;
            row.Column<u64>("DivertedToday")[0] = guests.DivertedToday;
            row.Column<u64>("ReroutedToday")[0] = guests.ReroutedToday;
            row.Column<u64>("TurnedAwayToday")[0] = guests.TurnedAwayToday;
            row.Column<u32>("AverageMood")[0] = census.Present > 0 ? static_cast<u32>(census.MoodSum / census.Present) : 0;
            row.Column<i64>("DayPassPrice")[0] = effectiveDayPassPrice;
            row.Column<i64>("RevenueToday")[0] = guests.RevenueToday;
            row.Column<i64>("UnpostedRevenue")[0] = guests.UnpostedRevenue;
            row.Column<u64>("RecoveredLastNight")[0] = guests.RecoveredOvernight;
            row.Column<u32>("Resting")[0] = census.Resting;
            row.Column<u32>("Learning")[0] = census.Learning;
            row.Column<u32>("OnTheWay")[0] = census.OnTheWay;
            row.Column<u64>("MealsToday")[0] = guests.Day.Meals;
            row.Column<i64>("FoodRevenueToday")[0] = guests.Day.FoodRevenue;
            row.Column<i64>("UnpostedFood")[0] = guests.UnpostedFood;
            row.Column<u64>("CrashesToday")[0] = guests.Day.Crashes;
            row.Column<u64>("InjuriesRecoveredToday")[0] = guests.LeftToday[static_cast<u32>(Departure::Injured)];
            row.Column<u32>("Satisfaction")[0] = Satisfaction(guests);
            row.Column<u64>("QueueComplaints")[0] = guests.Day.Complaints[static_cast<u32>(Reason::Queue)];
            row.Column<u64>("RunComplaints")[0] = guests.Day.Complaints[static_cast<u32>(Reason::Run)];
            row.Column<u64>("CrowdingComplaints")[0] = guests.Day.Complaints[static_cast<u32>(Reason::Crowding)];
            row.Column<u64>("CrashComplaints")[0] = guests.Day.Complaints[static_cast<u32>(Reason::Crash)];
            row.Column<u64>("PriceComplaints")[0] = guests.Day.Complaints[static_cast<u32>(Reason::Price)];
            row.Column<u64>("WeatherComplaints")[0] = guests.Day.Complaints[static_cast<u32>(Reason::Weather)];
            row.Column<u64>("HungerComplaints")[0] = guests.Day.Complaints[static_cast<u32>(Reason::Hunger)];
            row.Column<u64>("ColdComplaints")[0] = guests.Day.Complaints[static_cast<u32>(Reason::Cold)];
            row.Column<u64>("FatigueComplaints")[0] = guests.Day.Complaints[static_cast<u32>(Reason::Fatigue)];
            row.Column<u64>("LeftQueueToday")[0] = guests.LeftToday[static_cast<u32>(Departure::Queue)];
            row.Column<u64>("QueueBreaksToday")[0] = guests.QueueBreaksToday;
            guests.PublishedRevision = guests.Revision;
        }

        void DigestGuest(CanonicalHasher& hasher, const Guest& guest)
        {
            hasher.WriteU64(guest.Id);
            hasher.WriteU64(guest.Home);
            hasher.WriteU64(guest.Where);
            hasher.WriteU64(guest.Destination);
            hasher.WriteU64(guest.Target);
            hasher.WriteU64(guest.Since);
            hasher.WriteU64(guest.WakeAt);
            hasher.WriteU64(guest.Recent[0]);
            hasher.WriteU64(guest.Recent[1]);
            hasher.WriteI64(guest.Budget);
            hasher.WriteU32(guest.SkiedSeconds);
            hasher.WriteU32(guest.StaminaSeconds);
            hasher.WriteU16(guest.Skill);
            hasher.WriteU16(static_cast<u16>(guest.Challenge));
            hasher.WriteU16(guest.Patience);
            hasher.WriteU16(guest.Variety);
            hasher.WriteU16(guest.Mood);
            hasher.WriteU16(guest.Runs);
            hasher.WriteU16(guest.Rides);
            hasher.WriteU8(static_cast<u8>(guest.Lateral));
            hasher.WriteU8(static_cast<u8>(guest.Act));
            hasher.WriteU8(static_cast<u8>(guest.Leaving));
            hasher.WriteU8(guest.Committed);
            hasher.WriteU8(static_cast<u8>(guest.About));
            hasher.WriteU8(guest.FromVillage);
            hasher.WriteU8(guest.HoldsPass);
            hasher.WriteU64(guest.Spot);
            const auto& day = guest.Day;
            hasher.WriteU64(day.QueueLift);
            hasher.WriteU64(day.PoorRun);
            hasher.WriteU64(day.Facility);
            hasher.WriteU32(day.Hunger);
            hasher.WriteU32(day.Cold);
            hasher.WriteU32(day.Fatigue);
            hasher.WriteU16(day.Spent);
            hasher.WriteU16(day.Complaints);
            hasher.WriteU8(day.Ate);
            hasher.WriteU8(day.Injured);
            hasher.WriteU8(static_cast<u8>(day.Standing));
            hasher.WriteU8(day.QueueBreaks);
            hasher.WriteU64(day.SeekSeatAt);
            hasher.WriteU8(day.Outside);
            hasher.WriteU8(day.FullLooks);
            hasher.WriteU8(day.SentOn);
            hasher.WriteU8(day.MissedToday);
        }
    } // namespace

    u32 TierOf(u32 skill)
    {
        u32 tier = 1;
        for (u32 rank = 2; rank <= 3; ++rank)
        {
            if (Tuning::kRankChallenge[rank] <= skill + Tuning::kSafetyMargin)
                tier = rank;
        }
        return tier;
    }

    Lifts::Skill LiftSkillOf(u32 skill)
    {
        if (skill < Tuning::kSkillBands[1])
            return Lifts::Skill::Beginner;
        return skill < Tuning::kSkillBands[2] ? Lifts::Skill::Intermediate : Lifts::Skill::Expert;
    }

    i32 FitPoints(const Guest& guest, u32 rank)
    {
        const i32 wanted = std::max(0, static_cast<i32>(guest.Skill) + guest.Challenge);
        const i32 challenge = static_cast<i32>(Tuning::kRankChallenge[std::min<u32>(rank, 3)]);
        return -std::abs(challenge - wanted) / static_cast<i32>(Tuning::kFitStep);
    }

    u32 QueueLimitSeconds(const Guest& guest)
    {
        // Patience counts the points a queue costs: the most is the least patient.
        const u32 calm = Tuning::kPatienceMax - std::clamp<u32>(guest.Patience, Tuning::kPatienceMin, Tuning::kPatienceMax);
        return Tuning::kQueueLimitMin + (Tuning::kQueueLimitMax - Tuning::kQueueLimitMin) * calm / (Tuning::kPatienceMax - Tuning::kPatienceMin);
    }

    u32 GuestsADay(const Lifts::Machine& machine, u32 lengthMetres, const std::array<u32, 3>& sharesPercent)
    {
        // Hundredths of a seat that a hundred riders of this mix take, missed ones included (G-07).
        u64 seats = 0;
        for (sizet skill = 0; skill < sharesPercent.size(); ++skill)
            seats += static_cast<u64>(sharesPercent[skill]) * 10'000 / std::max(machine.LoadingPercent[skill], 1u);
        if (seats == 0)
            return 0;
        const u64 ridersPerHour = static_cast<u64>(Lifts::MachineCapacityPerHour(machine)) * 10'000 / seats;
        const u64 round = Tuning::kShortQueueSeconds + Lifts::RideSeconds(machine, lengthMetres) + Tuning::kMeanStopSeconds +
                          lengthMetres / Tuning::kLineMetresPerSecond;
        return static_cast<u32>(std::min<u64>(ridersPerHour * round / 3'600, std::numeric_limits<u32>::max()));
    }

    u32 FallPermille(const Guest& guest)
    {
        // Between 30 and 70 % of the way, fixed by the guest and the run it began.
        // SplitMix64's finaliser, no draw: nothing else in the world shifts.
        u64 value = (guest.Id ^ guest.Since) + 0x9E3779B97F4A7C15ull;
        value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
        value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
        return 300 + static_cast<u32>((value ^ (value >> 31)) % 401);
    }

    u32 BreatherPermille(const Guest& guest)
    {
        // Between 25 and 75 % of the way, fixed by the guest, segment and run count.
        u64 value = (guest.Id ^ (guest.Where * 0xD6E8FEB86659FD93ull) ^ (static_cast<u64>(guest.Runs) << 32)) + 0x9E3779B97F4A7C15ull;
        value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
        value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
        return 250u + static_cast<u32>((value ^ (value >> 31)) % 501u);
    }

    bool HasRoomToStop(const PisteNetwork::Corridor& corridor, u32 permille)
    {
        const auto& samples = corridor.Samples;
        const auto piece = [&](i32 i)
        {
            const auto &a = samples[i - 1].Position, &b = samples[i].Position;
            return 0.01f * std::hypot(static_cast<f32>(b.X - a.X), static_cast<f32>(b.Z - a.Z));
        };
        f32 length = 0.0f;
        for (i32 i = 1; i < samples.Num(); ++i)
            length += piece(i);
        const f32 ends = std::min(Tuning::kBreatherClearOfEnds, 0.2f * length);
        const f32 wanted = std::clamp(length * static_cast<f32>(permille) / 1'000.0f, ends, length - ends);
        const f32 first = std::max(wanted - Tuning::kBreatherReach, ends), last = std::min(wanted + Tuning::kBreatherReach, length - ends);
        f32 along = 0.0f;
        for (i32 i = 1; i < samples.Num(); ++i)
        {
            const f32 metres = piece(i), from = std::max(first - along, 0.0f), to = std::min(last - along, metres);
            along += metres;
            if (metres < 1e-3f || from > to)
                continue;
            for (const f32 at : { from, to })
            {
                if (0.005f * glm::mix(static_cast<f32>(samples[i - 1].Width), static_cast<f32>(samples[i].Width), at / metres) >= Tuning::kBreatherHalfWidth)
                    return true;
            }
        }
        return false;
    }

    bool EvacuateInjured(Scene& scene, u64 id, u64 waited, u64 at)
    {
        Component* guests = FindWritable(scene);
        Guest* guest = guests ? FindWritableGuest(*guests, id) : nullptr;
        if (!guest || guest->Act != Activity::Skiing || guest->Day.Injured != kDown)
            return false;
        LeaveRun(*guests, guest->Where);
        guest->Day.Injured = 0;
        if (waited > Tuning::kToleratedHelpSeconds)
            Complain(*guests, *guest, Reason::Crash,
                     static_cast<i32>(std::min<u64>((waited - Tuning::kToleratedHelpSeconds) / Tuning::kWaitSecondsPerPoint, Tuning::kWaitLossMax)));
        // At the end of the run it fell on: that is its Spot.
        Bring(*guests, Arrival::Of(std::as_const(scene)), PisteNetwork::Find(scene), *guest, at, Departure::Injured);
        if (guests->RecordActs)
            guests->Acts.Add({ at, *guest });
        ++guests->Revision;
        return true;
    }

    u32 CoachesNeeded(const KestrelGuestsComponent& guests, const CalendarConfig& config, const Arrival::Run& run)
    {
        const bool last = run.At >= CloseOf(config, run.At);
        u32 owed = 0;
        for (const Guest& guest : guests.Present)
        {
            const bool byCoach = !guest.FromVillage || guest.Act == Activity::Brought;
            if (guest.Act != Activity::Departed && byCoach && guest.About != Errand::Coach && (last || guest.About == Errand::Home))
                ++owed;
        }
        const auto known = std::ranges::find(guests.Coaches, run.At, &CoachRun::At);
        if (known == guests.Coaches.end() && owed == 0)
            return 0;
        const CoachRun sent = known != guests.Coaches.end() ? *known : CoachRun{ run.At };
        const auto coaches = [](u32 people)
        { return (people + Arrival::Tuning::kCoachSeats - 1) / Arrival::Tuning::kCoachSeats; };
        return std::max({ 1u, coaches(sent.In), coaches(sent.Out + owed) });
    }

    Census CountGuests(const KestrelGuestsComponent& guests)
    {
        Census census;
        for (const Guest& guest : guests.Present)
        {
            switch (guest.Act)
            {
                case Activity::Deciding:
                    ++census.Deciding;
                    break;
                case Activity::Skiing:
                    ++census.Skiing;
                    break;
                case Activity::WithLift:
                    ++census.WithLifts;
                    break;
                case Activity::Resting:
                    ++census.Resting;
                    break;
                case Activity::Learning:
                    ++census.Learning;
                    break;
                case Activity::Travelling:
                case Activity::Walking:
                case Activity::Waiting:
                case Activity::Brought:
                    ++census.OnTheWay;
                    break;
                case Activity::Departed:
                    continue;
            }
            ++census.Present;
            census.MoodSum += guest.Mood;
        }
        return census;
    }

    Census CensusOf(const KestrelGuestsComponent& guests)
    {
        Census census;
        census.Deciding = guests.Active[static_cast<u32>(Activity::Deciding)];
        census.Skiing = guests.Active[static_cast<u32>(Activity::Skiing)];
        census.WithLifts = guests.Active[static_cast<u32>(Activity::WithLift)];
        census.Resting = guests.Active[static_cast<u32>(Activity::Resting)];
        census.Learning = guests.Active[static_cast<u32>(Activity::Learning)];
        for (const Activity act : { Activity::Travelling, Activity::Walking, Activity::Waiting, Activity::Brought })
            census.OnTheWay += guests.Active[static_cast<u32>(act)];
        census.Present = census.Deciding + census.Skiing + census.WithLifts + census.Resting + census.Learning + census.OnTheWay;
        census.MoodSum = guests.MoodSum;
        return census;
    }

    u32 Satisfaction(const KestrelGuestsComponent& guests)
    {
        return guests.ArrivedToday ? static_cast<u32>((guests.Day.DepartedMood + guests.MoodSum) / guests.ArrivedToday) : 0;
    }

    std::optional<Seating> SeatingOf(const Scene& scene, u64 building)
    {
        const auto* site = Construction::Find(scene);
        if (!site)
            return std::nullopt;
        const auto record = std::ranges::find(site->Records, building, &Construction::Record::Id);
        const auto content = Content::ForScene(scene);
        if (record == site->Records.end() || !content || !ServesFood(record->Definition.ToView()))
            return std::nullopt;
        const auto* definition = content->Find(record->Definition.ToView());
        if (!definition)
            return std::nullopt;
        Seating seating;
        seating.Inside = static_cast<u32>(definition->GetInteger(record->Extended ? "ExtendedSeatsInside" : "SeatsInside").value_or(0));
        seating.Terrace = static_cast<u32>(definition->GetInteger("SeatsTerrace").value_or(0));
        seating.Outdoors = TerraceOf(scene, building, static_cast<u32>(Clock::Now(scene) % kSecondsPerDay / 3'600), ShownSpotOf(scene, *record));
        const auto* guests = Find(scene);
        if (const FoodPlace* place = guests ? FindPlace(*guests, building) : nullptr)
        {
            seating.InsideTaken = place->Inside;
            seating.TerraceTaken = place->Terrace;
            seating.Missed = place->Missed;
            seating.AtNoon = place->AtNoon;
            seating.Meals = place->Meals;
        }
        return seating;
    }

    void Recount(KestrelGuestsComponent& guests)
    {
        const Census census = CountGuests(guests);
        guests.Active = {};
        for (const Guest& guest : guests.Present)
        {
            if (guest.Act != Activity::Departed)
                ++guests.Active[static_cast<u32>(guest.Act)];
        }
        guests.MoodSum = census.MoodSum;
        guests.Departed = static_cast<u32>(guests.Present.Num()) - census.Present;
    }

    namespace
    {
        // The valley station a guest makes for: what the lifts there offer it, as at any
        // node, minus the walk from the coach stop. A draw only when it has a choice.
        u64 ChooseStation(const Scene& scene, Component& guests, const Arrival::Valley& valley, const DemandArrivalBatch& batch, KestrelRng& rng,
                          const Guest& guest, u64 at)
        {
            const auto* network = PisteNetwork::Find(scene);
            const auto* lifts = Lifts::Find(scene);
            if (!batch.Stations || !network || !lifts)
                return batch.AccessNode;
            const RoutingCache& cache = *batch.Stations;
            const u32 tier = TierOf(guest.Skill);
            const auto nodes = static_cast<u32>(cache.NodeIds.Num());
            const u64 close = at - at % kSecondsPerDay + (Clock::Find(scene) ? Clock::ConfigOf(*Clock::Find(scene)) : CalendarConfig{}).LiftsCloseSecond;
            guests.ScratchUtilities.Reset();
            guests.ScratchOptions.Reset();
            const Arrival::Point origin = guest.FromVillage ? Arrival::HouseOf(guest.Id).At : Arrival::Places::kStop;
            for (const u32 station : cache.Homes)
            {
                const auto* place = PlaceOf(network, cache.NodeIds[static_cast<i32>(station)]);
                const auto walk = place ? Arrival::WalkSeconds(valley, origin, *place) : std::nullopt;
                if (!walk)
                    continue;
                std::optional<i32> best;
                const auto row = static_cast<i32>((tier - 1) * nodes + station);
                for (u32 i = cache.ReachStart[row]; i < cache.ReachStart[row + 1]; ++i)
                {
                    const u32 index = cache.ReachLifts[static_cast<i32>(i)];
                    const RoutingLift& lift = cache.Lifts[static_cast<i32>(index)];
                    const Lifts::Lift* record = Lifts::FindLift(*lifts, lift.Id);
                    if (!record || lift.TopRanks[tier - 1] == 0)
                        continue;
                    const u64 skiing = SpeedTravel(guest, SkiToLift(cache, tier, index, station));
                    const u64 wait = Lifts::AverageWaitSecondsToday(*record);
                    const u64 top = at + Arrival::LongestWayIn(*walk) + SecondsToLift(guest, cache, tier, index, station) + wait + lift.Ride;
                    if (!GetsHome(cache, tier, 0, lift.Top, top, close, Tuning::kReturnMarginSeconds))
                        continue;
                    const i32 utility = TerrainFit(guest, lift, tier) - TravelPoints(skiing) - WaitPoints(guest, wait);
                    best = best ? std::max(*best, utility) : utility;
                }
                if (!best)
                    continue;
                guests.ScratchUtilities.Add(*best - TravelPoints(*walk));
                guests.ScratchOptions.Add(station);
            }
            if (guests.ScratchOptions.IsEmpty())
                return batch.AccessNode;
            const u32 chosen = guests.ScratchOptions.Num() == 1 ? 0 : Choose(rng, guests.ScratchUtilities);
            return cache.NodeIds[static_cast<i32>(guests.ScratchOptions[static_cast<i32>(chosen)])];
        }

        // A guest who decided at `guest.Since` to come: with the next coach, or out of a house.
        void SetOff(const Scene& scene, Component& guests, const Arrival::Valley& valley, const DemandArrivalBatch& batch, KestrelRng& rng,
                    const CalendarConfig& config, Guest& guest)
        {
            const u64 at = guest.Since;
            guest.HoldsPass = batch.SeasonPassHolder ? 1 : 0;
            guest.FromVillage = rng.UniformU32(100) < Arrival::Tuning::kVillagePercent ? 1 : 0;
            guest.Home = ChooseStation(scene, guests, valley, batch, rng, guest, at);
            const auto* station = PlaceOf(PisteNetwork::Find(scene), guest.Home);
            const u64 house = Arrival::Pack(Arrival::HouseOf(guest.Id).At);
            if (guest.FromVillage && station && !Arrival::WalkSeconds(valley, Arrival::Unpack(house), *station))
                guest.FromVillage = 0;
            // Not one that enters in this very second: how many coaches it has is settled.
            const auto run = guest.FromVillage ? std::nullopt : Arrival::NextEntering(at + 1, config);
            // Its own few seconds: people do not leave a coach or their houses all at once.
            const u64 own = (guest.Id * 0x9E3779B97F4A7C15ull) >> 40;
            if (run)
            {
                ++RunOf(guests, run->At).In;
                guest.Act = Activity::Travelling;
                Set(guest, run->At, 0, run->Enters(), run->At + 5 + own % (Arrival::Tuning::kAlightSeconds - 5), Errand::Skis);
                guest.Spot = kStopPlace;
                return;
            }
            guest.FromVillage = 1;
            const u64 open = at - at % kSecondsPerDay + config.LiftsOpenSecond;
            const u64 earliest = open - std::min<u64>(open % kSecondsPerDay, Arrival::Tuning::kEarliestWalkBefore);
            // Time to put the boots on, which also makes the walk known before it begins.
            const u64 leaves = std::max(at + 120, earliest + own % 600);
            const auto [to, about] = station ? NextLeg(scene, valley, guest, house, *station) : std::pair{ kStopPlace, Errand::Station };
            guest.Act = Activity::Walking;
            Set(guest, house, to, leaves, leaves + OnFootSeconds(valley, house, to), about);
            guest.Spot = house;
        }
    } // namespace

    DemandArrivalResult AdmitDemandVisitors(Scene& scene, KestrelRng& rng, const DemandArrivalBatch& batch)
    {
        DemandArrivalResult result;
        if (batch.Count == 0 || batch.WindowFrom >= batch.WindowTo)
            return result;
        Component& guests = Ensure(scene);
        if (!batch.SeasonPassHolder)
            guests.DayPassPrice = batch.DayPassPrice;
        const u32 presentCount = static_cast<u32>(guests.Present.Num());
        const u32 activeBefore = presentCount > guests.Departed ? presentCount - guests.Departed : 0u;
        const u32 capacityLimit = std::min(batch.MaxActiveGuests, kMaxGuests);
        const u32 remainingCapacity = activeBefore < capacityLimit ? capacityLimit - activeBefore : 0u;
        if (remainingCapacity == 0)
        {
            // Capacity fast-path: once no guest slots remain, decline the full batch
            // without allocating, constructing guests, or advancing the guest RNG.
            guests.DeclinedToday += batch.Count;
            ++guests.Revision;
            return result;
        }
        if (!batch.SeasonPassHolder && batch.DayPassPrice > Tuning::kBudgetMax)
        {
            // No budget covers the price, so no slot ever fills and the loop below would
            // run to the end of the batch: decline it whole, without the guest RNG.
            guests.DeclinedToday += batch.Count;
            result.DeclinedBudget = batch.Count;
            ++guests.Revision;
            return result;
        }
        const u32 inWindow = static_cast<u32>(batch.WindowTo - batch.WindowFrom);
        const u32 tier = std::clamp(batch.Tier, 1u, 3u);
        if (guests.FirstNewThisTick == 0)
            guests.FirstNewThisTick = guests.NextSerial;

        // Partition each ability band's skill interval to the exact sub-interval that
        // routes at `tier` under TierOf(skill), weighted by the configured ability mix.
        std::array<u32, 3> subLo{};
        std::array<u32, 3> subHi{};
        std::array<u64, 3> bandWidths{};
        for (u32 b = 0; b < 3; ++b)
        {
            const u32 lo = Tuning::kSkillBands[b];
            const u32 hi = Tuning::kSkillBands[b + 1];
            bandWidths[b] = hi - lo;
            u32 first = hi;
            u32 last = lo;
            for (u32 s = lo; s < hi; ++s)
            {
                if (TierOf(s) == tier)
                {
                    if (first == hi)
                        first = s;
                    last = s + 1;
                }
            }
            if (first < last)
            {
                subLo[b] = first;
                subHi[b] = last;
            }
        }
        std::array<u64, 3> subWeights{};
        for (u32 b = 0; b < 3; ++b)
        {
            const u64 count = subHi[b] > subLo[b] ? static_cast<u64>(subHi[b] - subLo[b]) : 0;
            if (count == 0 || batch.BandSharesPercent[b] == 0)
                continue;
            u64 w = static_cast<u64>(batch.BandSharesPercent[b]) * count;
            for (u32 other = 0; other < 3; ++other)
            {
                if (other != b)
                    w *= bandWidths[other];
            }
            subWeights[b] = w;
        }
        u64 totalSubWeight = subWeights[0] + subWeights[1] + subWeights[2];
        if (totalSubWeight == 0)
        {
            for (u32 b = 0; b < 3; ++b)
            {
                subWeights[b] = subHi[b] > subLo[b] ? static_cast<u64>(subHi[b] - subLo[b]) : 0;
                totalSubWeight += subWeights[b];
            }
        }
        if (const u64 g = std::gcd(subWeights[0], std::gcd(subWeights[1], subWeights[2])); g > 1)
        {
            for (u64& w : subWeights)
                w /= g;
            totalSubWeight /= g;
        }
        u32 activeSubBands = 0;
        u32 singleSubBand = 0;
        for (u32 b = 0; b < 3; ++b)
        {
            if (subWeights[b] > 0)
            {
                ++activeSubBands;
                singleSubBand = b;
            }
        }

        const auto drawTierSkill = [&]() -> u16
        {
            u32 chosenBand = singleSubBand;
            if (activeSubBands > 1)
            {
                u64 pick = rng.UniformU32(static_cast<u32>(totalSubWeight));
                for (u32 b = 0; b < 3; ++b)
                {
                    if (pick < subWeights[b])
                    {
                        chosenBand = b;
                        break;
                    }
                    pick -= subWeights[b];
                }
            }
            const u32 lo = subLo[chosenBand];
            const u32 span = subHi[chosenBand] - lo;
            return static_cast<u16>(lo + rng.UniformU32(span));
        };

        std::vector<Guest> pending;
        pending.reserve(static_cast<sizet>(std::min<u64>(batch.Count, remainingCapacity)));

        for (u64 i = 0; i < batch.Count; ++i)
        {
            if (static_cast<u32>(pending.size()) >= remainingCapacity)
            {
                // Capacity fast-path: once all remaining guest slots are filled, decline
                // the rest of the batch in O(1) without constructing guests or advancing
                // the guest RNG (deterministic because tick order and active counts are fixed).
                guests.DeclinedToday += batch.Count - i;
                break;
            }

            Guest guest;
            guest.Skill = drawTierSkill();
            guest.Challenge = static_cast<i16>(static_cast<i32>(rng.UniformU32(2 * Tuning::kChallengeSpread + 1)) - Tuning::kChallengeSpread);
            guest.Patience = static_cast<u16>(Tuning::kPatienceMin + rng.UniformU32(Tuning::kPatienceMax - Tuning::kPatienceMin + 1));
            guest.Variety = static_cast<u16>(rng.UniformU32(Tuning::kVarietyMax + 1));
            guest.StaminaSeconds = Tuning::kStaminaMin + rng.UniformU32(Tuning::kStaminaMax - Tuning::kStaminaMin + 1);
            guest.Mood = static_cast<u16>(Tuning::kMoodMin + rng.UniformU32(Tuning::kMoodMax - Tuning::kMoodMin + 1));
            guest.Budget = Tuning::kBudgetMin + rng.UniformU32(Tuning::kBudgetMax - Tuning::kBudgetMin + 1);
            guest.Lateral = static_cast<i8>(static_cast<i32>(rng.UniformU32(256)) - 128);
            const u64 at = batch.WindowFrom + rng.UniformU32(inWindow);

            if (!batch.SeasonPassHolder && guest.Budget < batch.DayPassPrice)
            {
                ++guests.DeclinedToday;
                ++result.DeclinedBudget;
                continue;
            }

            if (!batch.SeasonPassHolder)
            {
                const i64 originalBudget = guest.Budget;
                guest.Budget -= batch.DayPassPrice;

                i32 priceLoss = 0;
                if (guest.Budget < batch.DayPassPrice)
                {
                    priceLoss += 40 + static_cast<i32>(80 * (batch.DayPassPrice - guest.Budget) / std::max<i64>(1, originalBudget));
                }
                if (batch.DayPassPrice > batch.ReferenceDayPrice && batch.PriceMoodPenaltyPerReference > 0)
                {
                    const i64 markup = batch.DayPassPrice - batch.ReferenceDayPrice;
                    const i64 ref = std::max<i64>(1, batch.ReferenceDayPrice);
                    const i64 loss = markup * static_cast<i64>(batch.PriceMoodPenaltyPerReference) / ref;
                    priceLoss += static_cast<i32>(std::min<i64>(loss, 500));
                }
                if (priceLoss > 0)
                {
                    guest.Day.Complaints = ReasonBit(Reason::Price);
                    guest.Mood = static_cast<u16>(std::max<i32>(0, static_cast<i32>(guest.Mood) - priceLoss));
                }
            }

            guest.Home = batch.AccessNode;
            guest.Where = batch.AccessNode;
            CountPass(guests, guest.Where);
            guest.Since = at;
            guest.WakeAt = at;
            pending.push_back(guest);
        }

        // Post demand-driven day-pass revenue directly into its accounting month before
        // committing paid admissions so a refused posting can never spill into a later month.
        u32 commitCount = static_cast<u32>(pending.size());
        if (!batch.SeasonPassHolder && batch.DayPassPrice > 0 && commitCount > 0)
        {
            Ledger::LedgerMonth accountingMonth;
            if (batch.AccountingMonthIndex >= 0)
            {
                accountingMonth = Ledger::LedgerMonth::FromIndex(batch.AccountingMonthIndex);
            }
            else
            {
                const auto* clock = Clock::Find(scene);
                const CalendarDate date = Calendar::DateOf(batch.WindowFrom, clock ? Clock::ConfigOf(*clock) : CalendarConfig{});
                accountingMonth = { date.Year, date.Month };
            }
            auto* ledger = Ledger::Find(scene);
            if (!ledger || !accountingMonth.IsValid())
            {
                if (!std::exchange(guests.RevenueErrorReported, true))
                {
                    OLO_ERROR("[Kestrel.Guests] The ledger could not record day-pass revenue; {} paid admission(s) were not committed.",
                              commitCount);
                }
                guests.DeclinedToday += commitCount;
                commitCount = 0;
            }
            else
            {
                const bool fitsMoney = commitCount <= static_cast<u64>(std::numeric_limits<Ledger::Money>::max() / batch.DayPassPrice);
                const Ledger::PostingError batchError =
                    fitsMoney ? Ledger::RecordRevenue(*ledger, Construction::kBook, accountingMonth,
                                                      Ledger::RevenueCategory::PassSales,
                                                      static_cast<Ledger::Money>(commitCount) * batch.DayPassPrice)
                              : Ledger::PostingError::Overflow;
                if (batchError == Ledger::PostingError::None)
                {
                    guests.RevenueErrorReported = false;
                }
                else
                {
                    u32 posted = 0;
                    Ledger::PostingError lastError = batchError;
                    for (; posted < commitCount; ++posted)
                    {
                        const auto error = Ledger::RecordRevenue(*ledger, Construction::kBook, accountingMonth,
                                                                 Ledger::RevenueCategory::PassSales, batch.DayPassPrice);
                        if (error != Ledger::PostingError::None)
                        {
                            lastError = error;
                            break;
                        }
                    }
                    if (posted < commitCount)
                    {
                        const u32 refused = commitCount - posted;
                        guests.DeclinedToday += refused;
                        if (!std::exchange(guests.RevenueErrorReported, true))
                        {
                            OLO_ERROR("[Kestrel.Guests] The ledger refused day-pass revenue for {:04}-{:02} ({}); {} paid admission(s) were not committed.",
                                      accountingMonth.Year, accountingMonth.Month, Ledger::Describe(lastError), refused);
                        }
                    }
                    commitCount = posted;
                }
            }
        }

        const auto* valley = Arrival::Of(std::as_const(scene));
        const auto* clock = Clock::Find(scene);
        const CalendarConfig config = clock ? Clock::ConfigOf(*clock) : CalendarConfig{};
        for (u32 k = 0; k < commitCount; ++k)
        {
            Guest& guest = pending[k];
            if (!batch.SeasonPassHolder)
            {
                guests.RevenueToday += batch.DayPassPrice;
                result.Revenue += batch.DayPassPrice;
                if ((guest.Day.Complaints & ReasonBit(Reason::Price)) != 0)
                    ++guests.Day.Complaints[static_cast<u32>(Reason::Price)];
            }
            guest.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
            if (valley)
                SetOff(scene, guests, *valley, batch, rng, config, guest);
            guests.Present.Add(guest);
            ++guests.Active[static_cast<u32>(guest.Act)];
            guests.MoodSum += guest.Mood;
            ++guests.ArrivedToday;
            ++result.Admitted;
            PushWake(guests, guest);
        }
        if (result.Revenue > 0)
            Economy::RefreshDistressRecovery(scene);
        ++guests.Revision;
        return result;
    }

    const KestrelGuestsComponent* Find(const Scene& scene)
    {
        const Component* found = nullptr;
        u64 foundId = 0;
        auto view = scene.GetAllEntitiesWith<IDComponent, Component>();
        for (const auto entity : view)
        {
            const auto id = static_cast<u64>(view.get<IDComponent>(entity).ID);
            if (!found || id < foundId)
            {
                found = &view.get<Component>(entity);
                foundId = id;
            }
        }
        return found;
    }

    KestrelGuestsComponent& Ensure(Scene& scene)
    {
        if (Component* existing = FindWritable(scene))
            return *existing;
        return Simulation::WorldEntity(scene).AddComponent<Component>();
    }

    const Guest* FindGuest(const KestrelGuestsComponent& guests, u64 id)
    {
        // Until compaction, serials are contiguous. Verify the candidate
        // before falling back to binary search across gaps after a load.
        if (!guests.Present.IsEmpty())
        {
            const u64 offset = id - guests.Present[0].Id;
            if (offset < static_cast<u64>(guests.Present.Num()) && guests.Present[static_cast<i32>(offset)].Id == id)
                return &guests.Present[static_cast<i32>(offset)];
        }
        const auto it = std::lower_bound(guests.Present.begin(), guests.Present.end(), id, [](const Guest& guest, u64 key)
                                         { return guest.Id < key; });
        return it != guests.Present.end() && it->Id == id ? &*it : nullptr;
    }

    void Digest(const Scene& scene, CanonicalHasher& hasher)
    {
        const Component* found = Find(scene);
        const Component empty;
        const Component& guests = found ? *found : empty;
        hasher.WriteI64(guests.DayPassPrice);
        hasher.WriteU64(guests.NextSerial);
        hasher.WriteI64(guests.UnpostedRevenue);
        hasher.WriteU64(guests.ArrivedToday);
        hasher.WriteU64(guests.DeclinedToday);
        for (const u64 left : guests.LeftToday)
            hasher.WriteU64(left);
        hasher.WriteU64(guests.RunsToday);
        hasher.WriteU64(guests.RidesToday);
        hasher.WriteU64(guests.DivertedToday);
        hasher.WriteU64(guests.ReroutedToday);
        hasher.WriteU64(guests.TurnedAwayToday);
        hasher.WriteU64(guests.QueueBreaksToday);
        hasher.WriteI64(guests.RevenueToday);
        hasher.WriteU32(guests.PeakToday);
        hasher.WriteU64(guests.RecoveredOvernight);
        hasher.WriteI64(guests.UnpostedFood);
        hasher.WriteU64(guests.Day.DepartedMood);
        hasher.WriteU64(guests.Day.Crashes);
        hasher.WriteU64(guests.Day.Meals);
        hasher.WriteI64(guests.Day.FoodRevenue);
        for (const u64 count : guests.Day.Complaints)
            hasher.WriteU64(count);
        hasher.WriteU64(static_cast<u64>(guests.Sources.Num()));
        for (const ArrivalSource& source : guests.Sources)
        {
            hasher.WriteU64(source.Node);
            hasher.WriteU32(source.VisitorsPerDay);
            hasher.WriteU32(source.BeginnerPercent);
            hasher.WriteU32(source.IntermediatePercent);
            hasher.WriteU64(source.Credit);
        }
        hasher.WriteU64(static_cast<u64>(guests.Coaches.Num()));
        for (const CoachRun& run : guests.Coaches)
        {
            hasher.WriteU64(run.At);
            hasher.WriteU32(run.In);
            hasher.WriteU32(run.Out);
            hasher.WriteU32(run.Coaches);
        }
        hasher.WriteU64(static_cast<u64>(std::ranges::count_if(guests.FoodPlaces, IsState)));
        for (const FoodPlace& place : guests.FoodPlaces)
        {
            if (!IsState(place))
                continue;
            hasher.WriteU64(place.Building);
            hasher.WriteU32(place.Missed);
            hasher.WriteU32(place.AtNoon);
            hasher.WriteU32(place.Meals);
        }
        hasher.WriteU64(static_cast<u64>(guests.Passes.Num()));
        for (const StopPasses& stop : guests.Passes)
        {
            hasher.WriteU64(stop.Node);
            hasher.WriteU32(stop.Today);
            hasher.WriteU32(stop.Yesterday);
        }
        hasher.WriteU64(static_cast<u64>(guests.Present.Num()) - guests.Departed);
        for (const Guest& guest : guests.Present)
        {
            if (guest.Act != Activity::Departed)
                DigestGuest(hasher, guest);
        }
    }

    Clock::SceneListener ClockListener()
    {
        // Joining a queue writes the lifts' channel, a lesson the ski school's, a crash the
        // ski patrol's, pass/food revenue the ledger's, and revenue recovery refreshes the
        // economy's; all five are already declared on the clock system by their listeners.
        // A run and the day's end are counted in the reputation's, which has no listener.
        static constexpr std::array writes{ kStateChannel, Reputation::kStateChannel };
        static constexpr std::array domains{ RngDomain::Guests };
        return {
            .Name = "Guests",
            .Writes = writes,
            .RngDomains = domains,
            .Prepare = [](Scene& scene, const CalendarConfig&, const ClockState&)
            { Arrival::PrepareIfReadable(scene); }, // or the coaches are not due in the first step after a load
            .NextTick = &NextTick,
            .Tick = &Tick,
            .Event = &OnEvent,
        };
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Component>(&SerializeSave);
        registry.AddSystem(std::string(kPublishSystem), &Publish)
            .Before("Scripts") // The managed HUD reads the guests published for this tick.
            .Reads(kStateChannel)
            .Reads(Economy::kStateChannel)
            .Reads(Clock::kClockChannel)
            .Writes("Kestrel.GuestsView");
        registry.AddCommand<SetDayPassPriceCommand>(std::string(kSetDayPassPriceCommand), &ValidatePrice, [](Scene& scene, const SetDayPassPriceCommand& command)
                                                    {
                                                        if (!ValidatePrice(scene, command).Accepted)
                                                            return;
                                                        const Component* existing = Find(scene);
                                                        if (Economy::Find(scene) && (!existing || existing->Sources.IsEmpty()))
                                                        {
                                                            (void)Economy::ApplyLegacyDayPassPrice(scene, command.Price);
                                                            return;
                                                        }
                                                        Component& guests = Ensure(scene);
                                                        guests.DayPassPrice = command.Price;
                                                        ++guests.Revision; });
        registry.AddCommand<SetArrivalsCommand>(std::string(kSetArrivalsCommand), &ValidateArrivals, &ApplyArrivals);
        registry.AddCommand<InjureSkierCommand>(std::string(kInjureSkierCommand), &ValidateInjure, &ApplyInjure);
        registry.AddStateView({ std::string(kView),
                                { { "Present", GameViewColumnType::U32 },
                                  { "PeakToday", GameViewColumnType::U32 },
                                  { "Deciding", GameViewColumnType::U32 },
                                  { "Skiing", GameViewColumnType::U32 },
                                  { "WithLifts", GameViewColumnType::U32 },
                                  { "ArrivedToday", GameViewColumnType::U64 },
                                  { "DeclinedToday", GameViewColumnType::U64 },
                                  { "LeftTiredToday", GameViewColumnType::U64 },
                                  { "LeftUnhappyToday", GameViewColumnType::U64 },
                                  { "LeftClosingToday", GameViewColumnType::U64 },
                                  { "LeftNoTerrainToday", GameViewColumnType::U64 },
                                  { "RecoveredToday", GameViewColumnType::U64 },
                                  { "RunsToday", GameViewColumnType::U64 },
                                  { "RidesToday", GameViewColumnType::U64 },
                                  { "DivertedToday", GameViewColumnType::U64 },
                                  { "ReroutedToday", GameViewColumnType::U64 },
                                  { "TurnedAwayToday", GameViewColumnType::U64 },
                                  { "AverageMood", GameViewColumnType::U32 },
                                  { "DayPassPrice", GameViewColumnType::I64 },
                                  { "RevenueToday", GameViewColumnType::I64 },
                                  { "UnpostedRevenue", GameViewColumnType::I64 },
                                  { "Resting", GameViewColumnType::U32 },
                                  { "Learning", GameViewColumnType::U32 },
                                  { "MealsToday", GameViewColumnType::U64 },
                                  { "FoodRevenueToday", GameViewColumnType::I64 },
                                  { "UnpostedFood", GameViewColumnType::I64 },
                                  { "CrashesToday", GameViewColumnType::U64 },
                                  { "InjuriesRecoveredToday", GameViewColumnType::U64 },
                                  { "Satisfaction", GameViewColumnType::U32 },
                                  { "QueueComplaints", GameViewColumnType::U64 },
                                  { "RunComplaints", GameViewColumnType::U64 },
                                  { "CrowdingComplaints", GameViewColumnType::U64 },
                                  { "CrashComplaints", GameViewColumnType::U64 },
                                  { "PriceComplaints", GameViewColumnType::U64 },
                                  { "WeatherComplaints", GameViewColumnType::U64 },
                                  { "HungerComplaints", GameViewColumnType::U64 },
                                  { "ColdComplaints", GameViewColumnType::U64 },
                                  { "FatigueComplaints", GameViewColumnType::U64 },
                                  { "LeftQueueToday", GameViewColumnType::U64 },
                                  { "QueueBreaksToday", GameViewColumnType::U64 },
                                  { "RecoveredLastNight", GameViewColumnType::U64 },
                                  { "OnTheWay", GameViewColumnType::U32 } } });
    }

    u64 AddDayEndObserver(const Scene& scene, DayEndObserver observer)
    {
        if (!observer)
            return 0;
        std::lock_guard lock(s_DayEndMutex);
        const u64 handle = s_NextDayEndHandle++;
        s_DayEndObservers.push_back({ handle, &scene, std::move(observer) });
        return handle;
    }

    void RemoveDayEndObserver(u64 handle)
    {
        if (handle == 0)
            return;
        std::lock_guard lock(s_DayEndMutex);
        std::erase_if(s_DayEndObservers, [handle](const DayEndEntry& entry)
                      { return entry.Handle == handle; });
    }

    void FollowPiste(Scene& scene, const TArray<PisteNetwork::Stretch>& before, const TArray<PisteNetwork::Stretch>& after)
    {
        Component* guests = FindWritable(scene);
        if (!guests || after.IsEmpty())
            return;
        const u64 now = Clock::Now(scene);
        const CalendarConfig config{}; // no need asks for it
        Context context{ scene, *guests, const_cast<KestrelLiftsComponent*>(Lifts::Find(scene)), PisteNetwork::Find(scene), config, Simulation::Rng(scene, RngDomain::Guests),
                         guests->ScratchUtilities, guests->ScratchOptions };
        bool moved = false, routed = false;
        for (Guest& guest : guests->Present)
        {
            // One that lies there keeps its segment: nobody splits that one (TrailDraft).
            if (guest.Act != Activity::Skiing || guest.Day.Injured == kDown)
                continue;
            const auto was = std::ranges::find(before, guest.Where, &PisteNetwork::Stretch::Segment);
            if (was == before.end() || was->To <= was->From)
                continue;
            // The parts there are now, and after a load any at all.
            if (!std::exchange(routed, true))
                RefreshRouting(scene, guests->Routing, now);
            // What of the run it does from Since to WakeAt: all of it, or a part of it before or after a breather.
            const f64 breather = was->From + (was->To - was->From) * BreatherPermille(guest) / 1'000.0;
            const Halt halt = guest.Day.Standing;
            const f64 from = halt == Halt::Breather || halt == Halt::AfterBreather ? breather : was->From;
            const f64 to = halt == Halt::Breather || halt == Halt::OffLift ? breather : was->To;
            f64 seconds = static_cast<f64>(guest.WakeAt - guest.Since);
            if (guest.Day.Injured == kFallsAtWake)
                seconds = seconds * 1'000.0 / FallPermille(guest);
            const f64 gone = now > guest.Since ? static_cast<f64>(now - guest.Since) : 0.0;
            f64 pace = (to - from) / std::max(seconds, 1.0);
            const auto& is = PisteNetwork::StretchAt(after, std::min(from + pace * gone, to));
            if (PisteNetwork::SameStretch(is, *was))
                continue; // the junction is on another part of the piste
            // The place of its breather was a share of the old segment: it skis on from where it is, to the end of this one.
            if (halt == Halt::Breather)
            {
                AccrueNeeds(context, guest, now);
                guest.Since = now;
                Guest onward = guest;
                onward.Where = is.Segment;
                pace = (is.To - is.From) / static_cast<f64>(std::max<u64>(WholeRun(context, onward), 1));
            }
            const auto at = [&](f64 share)
            { return std::llround((share - from) / pace); };
            const i64 later = std::max<i64>(at(is.From), -static_cast<i64>(guest.Since));
            guest.WakeAt = std::max<u64>(guest.Since + static_cast<u64>(std::max<i64>(at(is.To), 0)), now + 1);
            // Its needs are counted from Since when the run ends: what it skied of a first part is counted now, and what was
            // counted of a part that is in its run again is taken back.
            const u64 since = guest.Since + static_cast<u64>(later);
            guest.Day.Standing = Halt::None;
            guest.Where = is.Segment;
            if (later > 0)
                AccrueNeeds(context, guest, since);
            else if (later < 0)
                TakeBackNeeds(context, guest, since);
            guest.Since = since;
            // What it has skied of the first segment is not in the time of the second.
            guest.SkiedSeconds = static_cast<u32>(std::max<i64>(static_cast<i64>(guest.SkiedSeconds) + later, 0));
            guest.Destination = is.End;
            // The place of its fall was a share of the old segment: it is hurt at the end of this one.
            if (guest.Day.Injured == kFallsAtWake)
                guest.Day.Injured = kInjuredAtRunEnd;
            moved = true;
        }
        // The command that builds is not committed yet: the next tick reads its records.
        if (routed)
            guests->Routing.Valid = false;
        if (!moved)
            return;
        Rebuild(*guests);
        ++guests->Revision;
    }
} // namespace Kestrel::Guests
