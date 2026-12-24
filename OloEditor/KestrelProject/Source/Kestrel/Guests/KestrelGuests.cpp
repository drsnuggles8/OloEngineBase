#include "OloEnginePCH.h"

#include "Kestrel/Guests/KestrelGuests.h"
#include "OloEngine/Core/PerformanceProfiler.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/FunAreas/KestrelFunRuns.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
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
        return (500 + 8 * mismatch) * Tuning::kSurfaceRisk[static_cast<u8>(surface)] * std::clamp(speed, 500u, 2'000u) / 1'000;
    }

    bool Crashes(u32 skill, u32 rank, Snow::Quality surface, u32 speed, u32 roll)
    {
        return roll < CrashRisk(skill, rank, surface, speed);
    }

    u32 ExposureRate(f32 temperature, f32 wind, f32 precipitation)
    {
        return 1u + (temperature < -8.0f ? 1u : 0u) + (wind > 8.0f ? 1u : 0u) + (precipitation > 0.1f ? 1u : 0u);
    }

    namespace
    {
        using Verdict = GameCommandVerdict;
        using Component = KestrelGuestsComponent;

        // 1: the policy, the arrival sources, every guest on the mountain (#1745).
        // 2: needs, breaks, incidents, daily satisfaction and meal sales (#1746).
        // 3: the way in and out and the coaches' runs (#2209).
        // 4: people who come to sled, and the toboggan runs' wear and riders (#2185).
        constexpr u32 kSaveVersion = 4;
        constexpr u32 kGuestBytes = 7 * 8 + 2 * 8 + 8 + 2 * 4 + 7 * 2 + 4 + 3 + 8 + 3 * 8 + 3 * 4 + 2 + 2 + 3 * 8 + 2 * 2 + 4;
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

        i32 TravelPoints(u64 seconds)
        {
            return static_cast<i32>(std::min<u64>(seconds * Tuning::kTravelPointsPerMinute / 60, 1'000));
        }

        i32 WaitPoints(const Guest& guest, u64 seconds)
        {
            return static_cast<i32>(std::min<u64>(seconds * guest.Patience / 600, 1'000));
        }

        // The best fit among the ranks in `mask` (bit r for rank r).
        i32 TerrainFit(const Guest& guest, u8 mask)
        {
            i32 best = std::numeric_limits<i32>::min();
            for (u32 rank = 1; rank <= 3; ++rank)
            {
                if ((mask & (1u << rank)) != 0)
                    best = std::max(best, FitPoints(guest, rank));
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
        };

        // Accrue the interval exactly once, including waits. A sheltered
        // break advances the wake clock without accruing outdoor exposure.
        void AccrueNeeds(Context& context, Guest& guest, u64 at)
        {
            auto& day = guest.Day;
            const auto seconds = static_cast<u32>(std::min<u64>(at - std::min(at, guest.Since), kSecondsPerDay));
            day.Hunger += seconds;
            day.Fatigue += seconds * (guest.Act == Activity::Skiing ? 5u : guest.About == Errand::Climb ? 3u
                                                                                                        : 1u);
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

        // Where a guest is bound for on its way in, and is brought to when hurt: its valley
        // station, or the finish of the run it came to sled on. Nothing when that is gone.
        std::optional<PisteNetwork::Point> MeetingPlace(const Scene& scene, const Guest& guest)
        {
            if (guest.Trip.Run != 0)
            {
                const auto* run = FunRuns::Find(scene, guest.Trip.Run);
                return run ? std::optional(FunRuns::FootOf(*run)) : std::nullopt;
            }
            const auto* station = PlaceOf(PisteNetwork::Find(scene), guest.Home);
            return station ? std::optional(*station) : std::nullopt;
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
        void Bring(Component& guests, const Scene& scene, const Arrival::Valley* valley, Guest& guest, u64 at, Departure reason)
        {
            guest.Leaving = reason;
            guest.Target = 0;
            if (!valley || guest.Spot == 0)
            {
                Depart(guests, guest, reason);
                return;
            }
            const auto station = MeetingPlace(scene, guest);
            const u64 to = station ? Arrival::Pack(*station) : kStopPlace;
            const u64 down = Arrival::SledSeconds(Arrival::Unpack(guest.Spot), Arrival::Unpack(to));
            const u64 on = to == kStopPlace ? 0 : OnFootSeconds(*valley, to, kStopPlace) / 2;
            StartWay(guests, guest, Activity::Brought, guest.Spot, to, at, at + down + on, Errand::Home);
        }

        void Bring(Context& context, Guest& guest, u64 at, Departure reason)
        {
            Bring(context.Guests, context.World, context.Valley, guest, at, reason);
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
            if (const auto station = MeetingPlace(context.World, guest))
            {
                const auto [to, about] = NextLeg(context.World, *context.Valley, guest, from, *station);
                StartWay(context, guest, Activity::Walking, from, to, at, at + OnFootSeconds(*context.Valley, from, to), about);
                return;
            }
            // Its lift was built away while it was on the way: it turns back.
            guest.Leaving = Departure::NoTerrain;
            SetOffHome(context, guest, at);
        }

        // One leg of the way is over.
        void EndWay(Context& context, Guest& guest, u64 at)
        {
            using namespace Arrival::Tuning;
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
                {
                    guest.Spot = guest.Destination;
                    if (!MeetingPlace(context.World, guest))
                    {
                        // Its lift was built away while it walked there.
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
                case Errand::Opening:
                    EnterMountain(context, guest, at);
                    return;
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
                case Errand::None:
                case Errand::Hire: // at a toboggan run: ActAtRun
                case Errand::Meet:
                case Errand::Climb:
                case Errand::ToLift:
                case Errand::ToStart:
                case Errand::Down:
                case Errand::Partner:
                case Errand::Start:
                case Errand::Ride:
                case Errand::Count:
                    break;
            }
            Depart(context, guest, Departure::NoTerrain);
        }

        // ── On a toboggan run (#2185) ───────────────────────────────────────
        //
        // Somebody who came to sled walks to the finish of its run, gets a sled there and goes
        // round: up beside the run or by a lift that takes sleds, down on the sled, and again
        // until it has had enough, is hungry or cold, or the lifts close. Two on one sled go
        // round together: the one that leads decides, the other does the same in the same second.

        void Serve(Context& context, Guest& guest, u64 building, u64 at, bool buy);
        void RecoverInjury(Context& context, Guest& guest, u64 at);
        bool Join(Context& context, Guest& guest, u64 lift, u64 at);
        const Lifts::Lift* LiftRecord(const Context& context, u64 id);

        void StartAtRun(Context& context, Guest& guest, Activity act, u64 at, u64 until, Errand about)
        {
            StartWay(context, guest, act, guest.Trip.Run, 0, at, until, about);
        }

        // The other one on the sled while it is still out here, or null: then they are two no more.
        Guest* PartnerOf(Context& context, Guest& guest)
        {
            if (guest.Trip.With == 0)
                return nullptr;
            Guest* partner = FindWritableGuest(context.Guests, guest.Trip.With);
            if (partner && partner->Act != Activity::Departed && partner->Leaving == Departure::None && partner->Trip.With == guest.Id)
                return partner;
            guest.Trip.With = 0;
            guest.Trip.Leads = 0;
            return nullptr;
        }

        void Part(Guest& guest, Guest& partner)
        {
            guest.Trip.With = partner.Trip.With = 0;
            guest.Trip.Leads = partner.Trip.Leads = 0;
            guest.Trip.Waited = partner.Trip.Waited = 0;
        }

        void LeaveRun(Context& context, Guest& guest, u64 at, Departure reason)
        {
            guest.Leaving = reason;
            guest.Trip.Lift = 0;
            guest.Trip.Fall = 0;
            guest.Trip.Waited = 0;
            SetOffHome(context, guest, at);
        }

        // Looks again in a moment whether the other one is there. False: it has waited long enough.
        bool LookOut(Context& context, Guest& guest, u64 at, Errand about)
        {
            if (++guest.Trip.Waited > Tuning::kLooks)
                return false;
            StartAtRun(context, guest, Activity::AtRun, at, at + Tuning::kLookSeconds, about);
            return true;
        }

        void ClimbRun(Context& context, Guest& guest, const Construction::Record& run, u64 at)
        {
            guest.Trip.Lift = 0;
            StartAtRun(context, guest, Activity::OnFoot, at, at + FunRuns::ClimbSecondsOf(run), Errand::Climb);
        }

        // Up again: by the quickest lift that takes sleds, or on foot when that is not much slower.
        void GoUp(Context& context, Guest& guest, const Construction::Record& run, u64 at)
        {
            const u64 close = CloseOf(context.Config, at);
            const u64 climb = FunRuns::ClimbSecondsOf(run);
            TArray<FunRuns::LiftWay> ways;
            FunRuns::LiftWaysOf(context.World, run, ways);
            const RoutingCache& cache = context.Guests.Routing;
            const FunRuns::LiftWay* best = nullptr;
            u64 quickest = climb * Tuning::kLiftWorthPercent / 100;
            for (const FunRuns::LiftWay& way : ways)
            {
                const auto running = std::ranges::find(cache.Lifts, way.Lift, &RoutingLift::Id);
                const Lifts::Lift* record = LiftRecord(context, way.Lift);
                if (running == cache.Lifts.end() || !record)
                    continue;
                const u64 boards = way.ToSeconds + Lifts::WaitEstimateSeconds(context.World, *record);
                const u64 whole = boards + running->Ride + way.FromSeconds;
                if (at + boards < close && whole < quickest)
                {
                    quickest = whole;
                    best = &way;
                }
            }
            if (best)
            {
                guest.Trip.Lift = best->Lift;
                StartAtRun(context, guest, Activity::OnFoot, at, at + best->ToSeconds, Errand::ToLift);
            }
            else if (at + climb < close)
                ClimbRun(context, guest, run, at);
            else
                LeaveRun(context, guest, at, Departure::Closing);
        }

        // At the finish: a sled first, then up again, into the hut, or home.
        void DecideAtFoot(Context& context, Guest& guest, u64 at)
        {
            const auto* run = FunRuns::Find(context.World, guest.Trip.Run);
            guest.Trip.AtTop = 0;
            if (!run)
            {
                LeaveRun(context, guest, at, Departure::NoTerrain);
                return;
            }
            guest.Spot = Arrival::Pack(FunRuns::FootOf(*run));
            // They came together and go home together, also when one of them is hurt.
            if (const Guest* other = guest.Trip.With ? FindGuest(context.Guests, guest.Trip.With) : nullptr; other && other->Leaving != Departure::None)
            {
                const bool fetched = other->Leaving == Departure::Injured || other->Leaving == Departure::Recovered;
                LeaveRun(context, guest, at, fetched ? Departure::Tired : other->Leaving);
                return;
            }
            if (guest.Trip.Sled == 0)
            {
                Guest* partner = PartnerOf(context, guest);
                const auto kind = FunRuns::KindOf(context.World, *run);
                const i64 price = kind ? kind->HirePrice : 0;
                guest.Trip.Sled = 1;
                // One sled for the two of them. Who has none and cannot pay has borrowed one.
                const bool brings = (guest.Id * 0xBF58476D1CE4E5B9ull >> 33) % 100 < Tuning::kOwnSledPercent;
                if ((!partner || guest.Trip.Leads) && !brings && price > 0 && guest.Budget >= price)
                {
                    guest.Trip.Sled = 2;
                    guest.Budget -= price;
                    context.Guests.UnpostedHire += price;
                    context.Guests.HireRevenueToday += price;
                }
                StartAtRun(context, guest, Activity::AtRun, at, at + Tuning::kHireSeconds, Errand::Hire);
                return;
            }
            Guest* partner = PartnerOf(context, guest);
            if (partner && !guest.Trip.Leads)
            {
                // The one that leads acted a moment ago: the same.
                const bool same = partner->Since == at;
                if (same && partner->Act == Activity::Resting)
                {
                    guest.Trip.Waited = 0;
                    guest.About = Errand::None;
                    Serve(context, guest, run->Id, at, !guest.Day.Ate && guest.Budget >= Tuning::kMealPrice);
                    return;
                }
                if (same && partner->Act == Activity::OnFoot && (partner->About == Errand::Climb || partner->About == Errand::ToLift))
                {
                    guest.Trip.Waited = 0;
                    guest.Trip.Lift = partner->Trip.Lift;
                    StartAtRun(context, guest, Activity::OnFoot, at, partner->WakeAt, partner->About);
                    return;
                }
                if ((OnTheWay(partner->Act) || partner->About == Errand::Hire || partner->About == Errand::Meet) && LookOut(context, guest, at, Errand::Meet))
                    return;
            }
            else if (partner && partner->WakeAt > at && (OnTheWay(partner->Act) || partner->About == Errand::Hire) && LookOut(context, guest, at, Errand::Meet))
                return;
            guest.Trip.Waited = 0;
            const u64 close = CloseOf(context.Config, at);
            const auto snow = FunRuns::SnowOn(context.World, { run->Run.Line.GetData(), static_cast<sizet>(run->Run.Line.Num()) });
            if (guest.Mood < Tuning::kUnhappyMood)
                LeaveRun(context, guest, at, Departure::Unhappy);
            else if (at >= close || Calendar::PhaseAt(at, context.Config) != OperatingPhase::LiftsOpen)
                LeaveRun(context, guest, at, Departure::Closing);
            else if (!FunRuns::IsRideable(*run, snow))
                LeaveRun(context, guest, at, Departure::NoTerrain);
            else if (guest.Trip.Rides >= Tuning::kRidesLeast + guest.StaminaSeconds / 3'600)
                LeaveRun(context, guest, at, Departure::Tired);
            else if (const bool buy = !guest.Day.Ate && guest.Day.Hunger >= Tuning::kLunch && guest.Budget >= Tuning::kMealPrice;
                     (buy || guest.Day.Cold >= Tuning::kChilled) && at + Tuning::kBreak < close)
            {
                guest.About = Errand::None;
                Serve(context, guest, run->Id, at, buy);
            }
            else
                GoUp(context, guest, *run, at);
        }

        // Its turn at the start: the next sled starts a little after the one before.
        void TakeTurn(Context& context, Guest& guest, Guest* partner, const Construction::Record& run, u64 at)
        {
            FunRuns::RunState& state = FunRuns::Touch(context.Guests, run);
            const u64 turn = std::max(at + 1, state.NextStart);
            state.NextStart = turn + FunRuns::Tuning::kGapSeconds;
            for (Guest* rider : { &guest, partner })
            {
                if (!rider)
                    continue;
                rider->Trip.Waited = 0;
                if (turn - at > Tuning::kToleratedWaitSeconds)
                    Complain(context.Guests, *rider, Reason::Queue, static_cast<i32>((turn - at - Tuning::kToleratedWaitSeconds) * rider->Patience / 1'200) + 1);
                StartAtRun(context, *rider, Activity::AtRun, at, turn, Errand::Start);
            }
        }

        void ArriveAtStart(Context& context, Guest& guest, u64 at)
        {
            const auto* run = FunRuns::Find(context.World, guest.Trip.Run);
            if (!run)
            {
                LeaveRun(context, guest, at, Departure::NoTerrain);
                return;
            }
            guest.Spot = Arrival::Pack(FunRuns::HeadOf(*run));
            guest.Trip.AtTop = 0;
            Guest* partner = PartnerOf(context, guest);
            if (partner && !(guest.Trip.Leads && partner->About == Errand::Partner))
            {
                // Not both here yet, or the one that leads will say when.
                if (LookOut(context, guest, at, Errand::Partner))
                    return;
                Part(guest, *partner);
                partner = nullptr;
            }
            TakeTurn(context, guest, partner, *run, at);
        }

        void RideRun(Context& context, Guest& guest, u64 at)
        {
            const auto* run = FunRuns::Find(context.World, guest.Trip.Run);
            if (!run)
            {
                LeaveRun(context, guest, at, Departure::NoTerrain);
                return;
            }
            const auto snow = FunRuns::SnowOn(context.World, { run->Run.Line.GetData(), static_cast<sizet>(run->Run.Line.Num()) });
            Guest* partner = PartnerOf(context, guest);
            if (partner && (partner->About != Errand::Start || partner->Act != Activity::AtRun))
                partner = nullptr;
            if (!FunRuns::IsRideable(*run, snow))
            {
                // Closed while they stood up here: down on foot.
                for (Guest* rider : { &guest, partner })
                {
                    if (rider)
                        StartAtRun(context, *rider, Activity::OnFoot, at, at + FunRuns::ClimbSecondsOf(*run) * 2 / 3, Errand::Down);
                }
                return;
            }
            FunRuns::RunState& state = FunRuns::Touch(context.Guests, *run);
            // Their own judgement this time. A local stream, so nobody else's draws shift.
            auto luck = KestrelRng::FromSeed(context.Rng.State ^ guest.Id, at ^ run->Id);
            constexpr u32 kSpan = static_cast<u32>(Tuning::kErrorMost - Tuning::kErrorLeast) + 1;
            FunRuns::Rider rider;
            rider.Error = Tuning::kErrorLeast + static_cast<i32>((luck.UniformU32(kSpan) + luck.UniformU32(kSpan)) / 2);
            // Two go as fast as the more careful one likes.
            rider.Nerve = std::min(guest.Skill, partner ? partner->Skill : guest.Skill);
            const FunRuns::Ride ride = FunRuns::RideDown(FunRuns::CourseOf(run->Run, snow, &state), snow.Bed, rider);
            FunRuns::Wear(state, run->Run, snow);
            state.TopSpeed = std::max(state.TopSpeed, static_cast<u32>(ride.TopSpeed));
            const u64 until = at + std::max<u32>((ride.Milliseconds + 999) / 1'000, 1);
            const bool hurt = ride.Fell() && luck.UniformU32(100) < Tuning::kHurtPercent;
            for (Guest* one : { &guest, partner })
            {
                if (!one)
                    continue;
                Outing& trip = one->Trip;
                ++trip.Rides;
                trip.Fall = ride.Fell() ? static_cast<u16>(std::clamp(ride.FallStep * 1'000 / std::max(run->Run.Line.Num() - 1, 1), 1, 1'000)) : 0;
                ++state.Rides;
                ++state.RidesEver;
                state.Riders += trip.Rides == 1 ? 1 : 0;
                state.Again += trip.Rides == 2 ? 1 : 0;
                state.Falls += ride.Fell() ? 1 : 0;
                state.FunSum += static_cast<u64>(ride.Fun);
                // The same run is less of an adventure every time.
                AddMood(context.Guests, *one, (ride.Fun - Tuning::kDullFun) / 4 - 2 * (trip.Rides - 1));
                if (hurt)
                {
                    ++context.Guests.Day.Crashes;
                    Complain(context.Guests, *one, Reason::Crash, 100);
                    one->Day.Injured = one == &guest ? 1 : 0;
                }
                StartAtRun(context, *one, Activity::Sledding, at, until, Errand::Ride);
            }
        }

        // One leg, wait or ride at a toboggan run is over.
        void ActAtRun(Context& context, Guest& guest, u64 at)
        {
            AccrueNeeds(context, guest, at);
            // Which lifts run, as Decide reads it.
            if (static_cast<u8>(Calendar::PhaseAt(at, context.Config)) != context.Guests.Routing.Phase)
                RefreshRouting(context.World, context.Guests.Routing, at);
            switch (guest.About)
            {
                case Errand::Climb:
                case Errand::ToStart:
                case Errand::Partner:
                    ArriveAtStart(context, guest, at);
                    return;
                case Errand::Start:
                    RideRun(context, guest, at);
                    return;
                case Errand::ToLift:
                    if (!Join(context, guest, guest.Trip.Lift, at))
                    {
                        // It stopped, or its queue is full: on foot after all.
                        if (const auto* run = FunRuns::Find(context.World, guest.Trip.Run))
                            ClimbRun(context, guest, *run, at);
                        else
                            LeaveRun(context, guest, at, Departure::NoTerrain);
                        return;
                    }
                    guest.About = Errand::None;
                    return;
                case Errand::Ride:
                    if (guest.Day.Injured)
                    {
                        RecoverInjury(context, guest, at);
                        return;
                    }
                    guest.Trip.Fall = 0;
                    break;
                default:
                    break;
            }
            DecideAtFoot(context, guest, at);
        }

        // Off a lift, back from its queue, or after a break in the hut.
        void DecideOnTrip(Context& context, Guest& guest, u64 at)
        {
            const auto* run = guest.Trip.AtTop ? FunRuns::Find(context.World, guest.Trip.Run) : nullptr;
            if (!run)
            {
                DecideAtFoot(context, guest, at);
                return;
            }
            TArray<FunRuns::LiftWay> ways;
            FunRuns::LiftWaysOf(context.World, *run, ways);
            const auto way = std::ranges::find(ways, guest.Trip.Lift, &FunRuns::LiftWay::Lift);
            guest.Trip.AtTop = 0;
            StartAtRun(context, guest, Activity::OnFoot, at, at + (way != ways.end() ? way->FromSeconds : 60), Errand::ToStart);
        }

        // How many coaches come over the edge of the map in this tick: enough for those who
        // sit in them and for those who will want to leave with them. The evening run and
        // those after it take everybody who came by coach and is not in one yet.
        void SendCoaches(Context& context, u64 start, u64 end)
        {
            Component& guests = context.Guests;
            for (auto run = Arrival::NextEntering(start, context.Config); run && run->Enters() < end; run = Arrival::NextEntering(run->Enters() + 1, context.Config))
            {
                const bool last = run->At >= CloseOf(context.Config, run->At);
                u32 owed = 0;
                for (const Guest& guest : guests.Present)
                {
                    const bool byCoach = !guest.FromVillage || guest.Act == Activity::Brought;
                    if (guest.Act != Activity::Departed && byCoach && guest.About != Errand::Coach && (last || guest.About == Errand::Home))
                        ++owed;
                }
                const auto known = std::ranges::find(guests.Coaches, run->At, &CoachRun::At);
                if (known == guests.Coaches.end() && owed == 0)
                    continue; // the one coach that always comes
                CoachRun& sent = RunOf(guests, run->At);
                const auto coaches = [](u32 people)
                { return (people + Arrival::Tuning::kCoachSeats - 1) / Arrival::Tuning::kCoachSeats; };
                sent.Coaches = std::max({ 1u, coaches(sent.In), coaches(sent.Out + owed) });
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
                if (guest.Act == Activity::Departed || OnTheWay(guest.Act))
                    continue;
                if (guest.Act == Activity::WithLift)
                    (void)Lifts::Release(context.World, guest.Where, guest.Id);
                if (guest.Act == Activity::Skiing)
                    LeaveRun(context.Guests, guest.Where);
                guest.Day.Facility = 0;
                guest.Day.Injured = 0;
                Bring(context, guest, at, Departure::Recovered);
                if (context.Guests.RecordActs)
                    context.Guests.Acts.Add({ at, guest });
                ++fetched;
            }
            if (fetched > 0)
                OLO_WARN("[Kestrel.Guests] {} guests were still on the mountain late at night and were fetched by staff.", fetched);
        }

        // Where it fell: its Spot, on the middle of the run it skis.
        u64 FallSpot(const Context& context, const Guest& guest)
        {
            if (guest.Trip.Run != 0)
            {
                const auto* run = FunRuns::Find(context.World, guest.Trip.Run);
                return run ? Arrival::Pack(FunRuns::PlaceOn(*run, guest.Trip.Fall)) : guest.Spot;
            }
            if (!context.Network)
                return guest.Spot;
            const auto corridor = context.Network->GetCorridors().find(guest.Where);
            if (corridor == context.Network->GetCorridors().end() || corridor->second.Samples.Num() < 2)
                return guest.Spot;
            const auto& samples = corridor->second.Samples;
            const auto span = [&](i32 i)
            {
                const f64 x = static_cast<f64>(samples[i].Position.X) - samples[i - 1].Position.X;
                const f64 z = static_cast<f64>(samples[i].Position.Z) - samples[i - 1].Position.Z;
                return std::sqrt(x * x + z * z);
            };
            f64 length = 0.0;
            for (i32 i = 1; i < samples.Num(); ++i)
                length += span(i);
            f64 left = length * FallPermille(guest) / 1'000.0;
            for (i32 i = 1; i < samples.Num(); ++i)
            {
                const f64 here = span(i);
                if (left <= here || i + 1 == samples.Num())
                {
                    const f64 share = here > 0.0 ? std::min(left / here, 1.0) : 0.0;
                    const auto a = samples[i - 1].Position, b = samples[i].Position;
                    return Arrival::Pack({ static_cast<i32>(std::lround(a.X + share * (static_cast<f64>(b.X) - a.X))),
                                           static_cast<i32>(std::lround(a.Z + share * (static_cast<f64>(b.Z) - a.Z))) });
                }
                left -= here;
            }
            return guest.Spot;
        }

        // The abstract recovery of a world without a ski patrol. A future lift fall
        // (#2015) can use it too once the passenger is clear of the line. No bill.
        void RecoverInjury(Context& context, Guest& guest, u64 at)
        {
            guest.Day.Injured = 0;
            Bring(context, guest, at, Departure::Injured);
        }

        Snow::Quality SkiSurface(Context& context, const RoutingSegment& segment, u64 guestId)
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
            Snow::RecordTraffic(*context.Snowpack, { cell(uv->x), cell(uv->y), 1, segment.SnowWidthMetres, (guestId & 1) ? 1 : -1 });
            return surface;
        }

        void StartSkiing(Context& context, Guest& guest, const RoutingSegment& segment, u64 at)
        {
            SetActivity(context.Guests, guest, Activity::Skiing);
            guest.Where = segment.Id;
            // The run ends where it ended when the guest set off, even if the
            // corridor is edited under it.
            guest.Destination = context.Guests.Routing.NodeIds[static_cast<i32>(segment.To)];
            if (const auto* end = context.Valley ? PlaceOf(context.Network, guest.Destination) : nullptr)
                guest.Spot = Arrival::Pack(*end);
            guest.Since = at;
            const Snow::Quality surface = SkiSurface(context, segment, guest.Id);
            const auto snow = static_cast<sizet>(surface);
            guest.WakeAt = at + std::max<u64>(1, SpeedTravel(guest, segment.Travel) * Tuning::kSurfaceTravel[snow] / 1'000);
            const i32 fit = RunMood(guest, segment.AssessedRank);
            const i32 quality = fit + Tuning::kSurfaceMood[snow];
            if (quality < 0)
            {
                guest.Day.PoorRun = segment.Id;
                Complain(context.Guests, guest, Reason::Run, -quality);
            }
            else
                AddMood(context.Guests, guest, quality);
            const u32 occupancy = ++context.Guests.Occupancy[segment.Id];
            const bool crowded = segment.Capacity && occupancy > segment.Capacity;
            if (crowded)
                Complain(context.Guests, guest, Reason::Crowding, 6);
            Reputation::CountRun(context.Reported, surface, fit < 0, crowded);
            if (context.Watch && !(guest.Day.Complaints & ReasonBit(Reason::Crash)) && Patrol::HasUnattendedCasualty(*context.Watch, segment.Id, at))
                Complain(context.Guests, guest, Reason::Crash, Tuning::kUnattendedMood);
            const auto speed = static_cast<u32>(1'000ull * segment.Travel / (guest.WakeAt - at));
            // Derive a local PCG from the Guests domain. Sampling risk
            // must not spend the next visitor's arrival or route draw.
            auto incident = KestrelRng::FromSeed(context.Rng.State ^ guest.Id, at ^ segment.Id);
            u32 roll = incident.UniformU32(Tuning::kRiskScale);
            if (context.Watch && Patrol::IsUnswept(*context.Watch, segment.Id))
                roll = roll * Tuning::kUnsweptRollNumerator / Tuning::kUnsweptRollDenominator;
            if (Crashes(guest.Skill, segment.AssessedRank, surface, speed, roll))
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
                const u64 reached = at + (segment.Ski ? SpeedTravel(guest, segment.Travel) : queue + segment.Travel);
                if (!skiing && (HomeSlackOf(cache, tier, home, segment.To) >= slackHere || !GetsHome(cache, tier, home, segment.To, reached, close)))
                    continue;
                context.Options.Add(cache.OutSegments[static_cast<i32>(i)]);
            }
            // The shortest way home first; equal ways in segment-ID order (the CSR's order).
            std::stable_sort(context.Options.begin(), context.Options.end(), [&](u32 a, u32 b)
                             {
                                 const RoutingSegment& left = cache.Segments[static_cast<i32>(a)];
                                 const RoutingSegment& right = cache.Segments[static_cast<i32>(b)];
                                 return static_cast<u64>(left.Travel) + distance(left.To) < static_cast<u64>(right.Travel) + distance(right.To); });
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

        // The recreational choice at `node`: which lift next, then which run toward it.
        void Recreate(Context& context, Guest& guest, u64 at, u32 node, u32 home, u32 homeNode)
        {
            const RoutingCache& cache = context.Guests.Routing;
            const u32 tier = TierOf(guest.Skill);
            const u32 nodes = static_cast<u32>(cache.NodeIds.Num());
            const u64 close = CloseOf(context.Config, at);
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
                    const u64 arrive = at + SpeedTravel(guest, ski);
                    wait = emptyQueue            ? 0
                           : lift.Bottom == node ? Lifts::WaitEstimateSeconds(context.World, *record)
                                                 : Lifts::AverageWaitSecondsToday(*record);
                    return arrive < close && ReturnsFrom(cache, tier, home, lift, arrive + wait + lift.Ride, close);
                };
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
                if (atTarget)
                {
                    u64 none = 0;
                    const bool withoutQueue = feasible(static_cast<u32>(target), none, true);
                    if (keep && guest.Committed == 0)
                    {
                        const Lifts::Lift* record = LiftRecord(context, guest.Target);
                        keep = expected <= static_cast<u64>(Lifts::AverageWaitSecondsToday(*record)) + Tuning::kSurpriseSeconds;
                    }
                    queueCaused = !keep && withoutQueue;
                    // A guest that already diverted once does not change queues
                    // again: if this queue alone leaves it no way home, it goes home.
                    if (queueCaused && guest.Committed != 0)
                    {
                        guest.Leaving = at >= close ? Departure::Closing : Departure::NoTerrain;
                        HeadHome(context, guest, at, node, home, homeNode);
                        return;
                    }
                }
                if (!keep)
                {
                    context.Utilities.Reset();
                    context.Options.Reset();
                    const u32 first = cache.ReachStart[static_cast<i32>((tier - 1) * nodes + node)];
                    const u32 last = cache.ReachStart[static_cast<i32>((tier - 1) * nodes + node) + 1];
                    for (u32 i = first; i < last; ++i)
                    {
                        const u32 index = cache.ReachLifts[static_cast<i32>(i)];
                        const RoutingLift& lift = cache.Lifts[static_cast<i32>(index)];
                        u64 wait = 0;
                        if (lift.Id == refused[0] || lift.Id == refused[1] || !feasible(index, wait))
                            continue;
                        const u64 skiing = SpeedTravel(guest, SkiToLift(cache, tier, index, node));
                        const i32 utility = TerrainFit(guest, lift.TopRanks[tier - 1]) - TravelPoints(skiing) - WaitPoints(guest, wait) +
                                            (Recently(guest, lift.Id) ? 0 : static_cast<i32>(guest.Variety));
                        context.Utilities.Add(utility);
                        context.Options.Add(index);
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
                const u64 posted = targetRecord ? Lifts::AverageWaitSecondsToday(*targetRecord) : 0;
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
                    const u64 arrive = at + SpeedTravel(guest, static_cast<u64>(segment.Travel) + onward);
                    if (arrive >= close || !ReturnsFrom(cache, tier, home, lift, arrive + posted + lift.Ride, close))
                        continue;
                    const u64 detour = static_cast<u64>(segment.Travel) + onward - std::min<u64>(here, static_cast<u64>(segment.Travel) + onward);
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

        void Serve(Context& context, Guest& guest, u64 building, u64 at, bool buy)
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
                AddMood(context.Guests, guest, 60);
            }
            day.Facility = building;
            day.Cold = 0;
            day.Fatigue /= 2;
            guest.Since = at;
            guest.WakeAt = at + Tuning::kBreak;
            SetActivity(context.Guests, guest, Activity::Resting);
            PushWake(context.Guests, guest);
        }

        // The shared shortest route can end beyond this guest's last
        // lift home. Only then search the other safe branches for one of `stops`
        // to spend `stay` seconds at. The first feasible stop popped is the
        // earliest one at this skier's speed.
        const RoutingSegment* AlternativeStop(const RoutingCache& cache, const TArray<ServiceRoute>& stops, u32 stay, const Guest& guest, u32 node,
                                              u32 home, u64 at, u64 close)
        {
            const u32 tier = TierOf(guest.Skill);
            const auto nodes = static_cast<u32>(cache.NodeIds.Num());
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
                const auto& stop = stops[static_cast<i32>((tier - 1) * nodes + here)];
                if (first != kUnreachable && stop.Travel == 0 &&
                    GetsHome(cache, tier, home, here, when + stay, close, Tuning::kReturnMarginSeconds))
                    return &cache.Segments[static_cast<i32>(first)];
                for (u32 i = cache.OutStart[static_cast<i32>(here)]; i < cache.OutStart[static_cast<i32>(here) + 1]; ++i)
                {
                    const u32 index = cache.OutSegments[static_cast<i32>(i)];
                    const auto& segment = cache.Segments[static_cast<i32>(index)];
                    if (!segment.Ski || segment.Rank > tier)
                        continue;
                    const u64 arrived = when + SpeedTravel(guest, segment.Travel);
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

        bool SeekService(Context& context, Guest& guest, u64 at, u32 node, u32 home, bool buy)
        {
            const auto& cache = context.Guests.Routing;
            const u32 tier = TierOf(guest.Skill);
            const auto& route = cache.Service[static_cast<i32>((tier - 1) * static_cast<u32>(cache.NodeIds.Num()) + node)];
            const u64 close = CloseOf(context.Config, at);
            if (!route.Building || at + Tuning::kBreak >= close)
                return false;
            // Rounding down per leg can save seconds, but the one-second
            // minimum can cost a fast skier seconds on short connectors.
            // Nominal travel bounds the fast case. Check exact times below
            // whenever the conservative estimate misses a deadline.
            const u64 upper = route.Travel == 0 ? 0 : std::max<u64>(route.Travel, SpeedTravel(guest, route.Travel));
            const u64 finish = at + Tuning::kBreak + upper;
            if (finish < close && GetsHome(cache, tier, home, route.Stop, finish, close, Tuning::kReturnMarginSeconds))
            {
                if (route.Travel == 0)
                {
                    Serve(context, guest, route.Building, at, buy);
                    return true;
                }
                // A closure en route must still leave a way home.
                const auto& next = cache.Segments[static_cast<i32>(route.Next)];
                if (GetsHome(cache, tier, home, next.To, at + SpeedTravel(guest, next.Travel), close, Tuning::kReturnMarginSeconds))
                {
                    StartSkiing(context, guest, next, at);
                    return true;
                }
            }
            const auto* alternate = AlternativeStop(cache, cache.Service, Tuning::kBreak, guest, node, home, at, close);
            if (alternate)
                StartSkiing(context, guest, *alternate, at);
            return alternate != nullptr;
        }

        bool TakeBreak(Context& context, Guest& guest, u64 at, u32 node, u32 home)
        {
            const Experience& day = guest.Day;
            const bool buy = !day.Ate && day.Hunger >= Tuning::kLunch && guest.Budget >= Tuning::kMealPrice;
            const bool cold = day.Cold >= Tuning::kChilled;
            const bool tired = day.Fatigue >= 6ull * guest.StaminaSeconds;
            if ((buy || cold || tired) && !context.Guests.Routing.Service.IsEmpty() && SeekService(context, guest, at, node, home, buy))
                return true;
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
                !GetsHome(cache, tier, home, next->To, at + SpeedTravel(guest, next->Travel), close, Tuning::kReturnMarginSeconds))
                next = AlternativeStop(cache, cache.Lesson, terms.Seconds, guest, node, home, at, close);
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
            // The lifts can open or close inside a tick whose hours are off its grid:
            // a decision in another phase than the tables were built in sees the
            // lifts as they are at its own second.
            if (static_cast<u8>(Calendar::PhaseAt(at, context.Config)) != context.Guests.Routing.Phase)
                RefreshRouting(context.World, context.Guests.Routing, at);
            if (guest.Trip.Run != 0)
            {
                DecideOnTrip(context, guest, at);
                return;
            }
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

        // A run's end: the guest is at the segment's end node and acts there.
        void FinishRun(Context& context, Guest& guest, u64 at)
        {
            AccrueNeeds(context, guest, at);
            if (guest.Day.Injured == kFallsAtWake &&
                Patrol::ReportCrash(context.World, { guest.Id, guest.Where, FallPermille(guest), guest.Destination, at }))
            {
                // It stays on the run, and in its occupancy, until EvacuateInjured.
                guest.Day.Injured = kDown;
                return;
            }
            LeaveRun(context.Guests, guest.Where);
            if (guest.Day.Injured)
            {
                RecoverInjury(context, guest, at);
                return;
            }
            guest.SkiedSeconds += static_cast<u32>(std::min<u64>(guest.WakeAt - guest.Since, std::numeric_limits<u32>::max() - guest.SkiedSeconds));
            guest.Runs = static_cast<u16>(std::min<u32>(guest.Runs + 1u, 0xFFFF));
            ++context.Guests.RunsToday;
            SetActivity(context.Guests, guest, Activity::Deciding);
            guest.Where = guest.Destination;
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
                AccrueNeeds(context, *guest, handoff.At);
                SetActivity(context.Guests, *guest, Activity::Deciding);
                guest->Since = handoff.At;
                guest->WakeAt = handoff.At;
                switch (handoff.Kind)
                {
                    case Lifts::HandoffKind::Delivered:
                    {
                        guest->Where = line ? line->To : 0;
                        guest->Rides = static_cast<u16>(std::min<u32>(guest->Rides + 1u, 0xFFFF));
                        ++context.Guests.RidesToday;
                        guest->Recent = { handoff.Lift, guest->Recent[0] };
                        guest->Target = 0;
                        guest->Committed = 0;
                        guest->Trip.AtTop = guest->Trip.Run != 0 ? 1 : 0;
                        const Lifts::Lift* record = LiftRecord(context, handoff.Lift);
                        const u64 ride = record ? Lifts::RideSecondsOf(context.World, *record).value_or(0) : 0;
                        // An early unload shortens the ride, never the queue.
                        const u64 arrival = std::max(handoff.ScheduledArrival, handoff.At);
                        const u64 boarded = arrival - std::min(arrival, ride);
                        const u64 wait = boarded - std::min(boarded, joined);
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
            for (const Guest& guest : guests.Present)
            {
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
            if ((lifts && !lifts->GuestHandoffs.IsEmpty()) || guests->UnpostedRevenue > 0 || guests->UnpostedFood > 0 || guests->UnpostedHire > 0)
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
            else if (IsAtRun(guest->Act))
                ActAtRun(context, *guest, at);
            else
            {
                if (guest->Act == Activity::Learning)
                    FinishLesson(context, *guest, at);
                if (guest->Act == Activity::Resting || guest->Act == Activity::Learning)
                {
                    guest->Day.Facility = 0;
                    guest->Since = at;
                    SetActivity(context.Guests, *guest, Activity::Deciding);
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
            (void)Ledger::PostOwed(scene, Construction::kBook, month, Ledger::RevenueCategory::Rental, guests->UnpostedHire, guests->HireErrorReported, "the guests'");
            const u32 present = static_cast<u32>(guests->Present.Num()) - guests->Departed;
            guests->PeakToday = std::max(guests->PeakToday, present);
            if (guests->Departed > 1'024 && guests->Departed * 4 > static_cast<u32>(guests->Present.Num()))
                Rebuild(*guests);
            ++guests->Revision;
        }

        void OnEvent(Scene& scene, const CalendarConfig& config, ClockState& state, const ClockEvent& event)
        {
            if (event.Class != ClockEventClass::Day || event.Sequence != 0)
                return;
            Component* guests = FindWritable(scene);
            if (!guests)
                return;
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
            u64 recovered = guests->LeftToday[static_cast<u32>(Departure::Recovered)] - recoveredBefore;
            for (Guest& guest : guests->Present)
            {
                if (guest.Act == Activity::Departed)
                    continue;
                if (guest.Act == Activity::WithLift)
                    (void)Lifts::Release(scene, guest.Where, guest.Id);
                guest.Act = Activity::Departed;
                guest.Leaving = Departure::Recovered;
                ++recovered;
            }
            // Kept past the reset of the day's figures, for the day that just ended.
            guests->RecoveredOvernight = recovered;
            if (recovered > 0)
                OLO_WARN("[Kestrel.Guests] {} guests were still out at midnight and were brought back by staff.", recovered);
            guests->Day = {};
            guests->ArrivedToday = 0;
            guests->DeclinedToday = 0;
            guests->LeftToday = {};
            guests->RunsToday = 0;
            guests->RidesToday = 0;
            guests->DivertedToday = 0;
            guests->ReroutedToday = 0;
            guests->TurnedAwayToday = 0;
            guests->RevenueToday = 0;
            guests->HireRevenueToday = 0;
            // A run that is gone is forgotten, the others begin a new day.
            guests->FunRuns.RemoveAll([&](const FunRuns::RunState& state)
                                      { return FunRuns::Find(scene, state.Run) == nullptr; });
            for (FunRuns::RunState& state : guests->FunRuns)
            {
                state.Rides = state.Riders = state.Again = state.Falls = state.TopSpeed = 0;
                state.FunSum = state.CandidateCredit = state.VisitCredit = 0;
            }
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
            ar << day.QueueLift << day.PoorRun << day.Facility << day.Hunger << day.Cold << day.Fatigue << day.Complaints << day.Ate << day.Injured;
            auto& trip = guest.Trip;
            ar << trip.Run << trip.With << trip.Lift << trip.Rides << trip.Fall << trip.Sled << trip.Leads << trip.AtTop << trip.Waited;
            if (ar.IsLoading())
            {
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
                (OnTheWay(guest.Act) || IsAtRun(guest.Act)) != (guest.About != Errand::None) ||
                IsAtRun(guest.Act) != (guest.About >= Errand::Hire))
                return "a guest's errand is out of range";
            const auto& trip = guest.Trip;
            if (trip.Sled > 2 || trip.Leads > 1 || trip.AtTop > 1 || trip.Fall > 1'000 || (trip.With != 0 && (trip.With == guest.Id || trip.Run == 0)) ||
                (trip.Run == 0 && (trip.Lift || trip.Rides || trip.Fall || trip.Sled || trip.Leads || trip.AtTop || trip.Waited)))
                return "a guest's sledding is out of range";
            if (IsAtRun(guest.Act) && (guest.Where != trip.Run || trip.Run == 0 || guest.Leaving != Departure::None || guest.WakeAt <= guest.Since ||
                                       guest.WakeAt - guest.Since > kSecondsPerDay || (guest.Act == Activity::Sledding) != (guest.About == Errand::Ride)))
                return "a guest's place at a toboggan run is inconsistent";
            if (OnTheWay(guest.Act))
            {
                const bool out = guest.About == Errand::Home || guest.About == Errand::Coach;
                const bool goes = guest.Act == Activity::Walking || guest.Act == Activity::Brought;
                if (guest.WakeAt <= guest.Since || guest.WakeAt - guest.Since > kSecondsPerDay || out != (guest.Leaving != Departure::None) ||
                    (goes && guest.Destination == 0))
                    return "a guest's way in or out is inconsistent";
            }
            if (guest.Home == 0 || guest.Where == 0 || guest.Skill > 1'000 || guest.Mood > 1'000 || guest.Budget < 0 || guest.StaminaSeconds == 0)
                return "a guest's characteristics are out of range";
            const auto& day = guest.Day;
            if (day.Hunger > kSecondsPerDay || day.Cold > 4 * kSecondsPerDay || day.Fatigue > 5 * kSecondsPerDay ||
                day.Complaints >= (1u << kReasons) || day.Ate > 1 || day.Injured > kDown || (day.Injured && guest.Act != Activity::Skiing && guest.Act != Activity::Sledding))
                return "a guest's needs, reasons or injury are out of range";
            const bool stopped = guest.Act == Activity::Resting || guest.Act == Activity::Learning;
            if ((day.Facility != 0) != stopped || (stopped && guest.WakeAt <= guest.Since) ||
                (guest.Act == Activity::Resting && guest.WakeAt - guest.Since != Tuning::kBreak) ||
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
               << guests.RevenueToday << guests.PeakToday << guests.RecoveredOvernight;
            ar << guests.UnpostedHire << guests.HireRevenueToday;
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
            if (!FunRuns::Serialize(ar, guests.FunRuns))
            {
                OLO_ERROR("[Kestrel.Guests] The save's toboggan runs are truncated or inconsistent; the load is refused.");
                guests = {};
                ar.SetError();
                return;
            }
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
                for (Guest& guest : guests.Present)
                {
                    if (guest.Act != Activity::Departed)
                        SerializeGuest(ar, guest);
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
                !ConsistentReport(guests) || guests.UnpostedHire < 0 || guests.HireRevenueToday < 0)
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
                   views.template GetColumn<i64>(kView, "UnpostedHire")[0] == 0 &&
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
            row.Column<u32>("AtRuns")[0] = census.AtRuns;
            row.Column<i64>("HireRevenueToday")[0] = guests.HireRevenueToday;
            row.Column<i64>("UnpostedHire")[0] = guests.UnpostedHire;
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
            hasher.WriteU16(day.Complaints);
            hasher.WriteU8(day.Ate);
            hasher.WriteU8(day.Injured);
            const auto& trip = guest.Trip;
            hasher.WriteU64(trip.Run);
            if (trip.Run != 0)
            {
                hasher.WriteU64(trip.With);
                hasher.WriteU64(trip.Lift);
                hasher.WriteU16(trip.Rides);
                hasher.WriteU16(trip.Fall);
                for (const u8 value : { trip.Sled, trip.Leads, trip.AtTop, trip.Waited })
                    hasher.WriteU8(value);
            }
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

    u32 FallPermille(const Guest& guest)
    {
        // Between 30 and 70 % of the way, fixed by the guest and the run it began.
        // SplitMix64's finaliser, no draw: nothing else in the world shifts.
        u64 value = (guest.Id ^ guest.Since) + 0x9E3779B97F4A7C15ull;
        value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
        value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
        return 300 + static_cast<u32>((value ^ (value >> 31)) % 401);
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
        Bring(*guests, scene, Arrival::Of(std::as_const(scene)), *guest, at, Departure::Injured);
        if (guests->RecordActs)
            guests->Acts.Add({ at, *guest });
        ++guests->Revision;
        return true;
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
                case Activity::Sledding:
                case Activity::OnFoot:
                case Activity::AtRun:
                    ++census.AtRuns;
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
        for (const Activity act : { Activity::Sledding, Activity::OnFoot, Activity::AtRun })
            census.AtRuns += guests.Active[static_cast<u32>(act)];
        census.Present = census.Deciding + census.Skiing + census.WithLifts + census.Resting + census.Learning + census.OnTheWay + census.AtRuns;
        census.MoodSum = guests.MoodSum;
        return census;
    }

    u32 Satisfaction(const KestrelGuestsComponent& guests)
    {
        return guests.ArrivedToday ? static_cast<u32>((guests.Day.DepartedMood + guests.MoodSum) / guests.ArrivedToday) : 0;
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
                    const u64 top = at + Arrival::LongestWayIn(*walk) + skiing + wait + lift.Ride;
                    if (!GetsHome(cache, tier, 0, lift.Top, top, close, Tuning::kReturnMarginSeconds))
                        continue;
                    const i32 utility = TerrainFit(guest, lift.TopRanks[tier - 1]) - TravelPoints(skiing) - WaitPoints(guest, wait);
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
                    const CalendarConfig& config, Guest& guest, const Guest* leader)
        {
            const u64 at = guest.Since;
            guest.HoldsPass = batch.SeasonPassHolder ? 1 : 0;
            // Two who come to sled together come the same way.
            guest.FromVillage = leader ? leader->FromVillage : rng.UniformU32(100) < Arrival::Tuning::kVillagePercent ? 1
                                                                                                                       : 0;
            if (batch.Run == 0)
                guest.Home = ChooseStation(scene, guests, valley, batch, rng, guest, at);
            const auto station = MeetingPlace(scene, guest);
            const u64 house = Arrival::Pack(Arrival::HouseOf(guest.Id).At);
            if (guest.FromVillage && station && !Arrival::WalkSeconds(valley, Arrival::Unpack(house), *station))
                guest.FromVillage = 0;
            const auto run = guest.FromVillage ? std::nullopt : Arrival::NextEntering(at, config);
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
            // On a sled it is how daring somebody is, from a careful child on.
            guest.Skill = batch.Run != 0 ? static_cast<u16>(rng.UniformU32(1'001)) : drawTierSkill();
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
        u64 decided = 0; // when the one that leads a pair decided to come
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
            const Guest* leader = nullptr;
            if (batch.Run != 0)
            {
                guest.Home = guest.Where = guest.Trip.Run = batch.Run;
                const Guest* before = k > 0 ? &guests.Present.Last() : nullptr;
                if (before && before->Trip.Leads && before->Trip.With == guest.Id)
                {
                    leader = before;
                    guest.Trip.With = before->Id;
                    guest.Since = guest.WakeAt = decided;
                }
                else if (k + 1 < commitCount && ((guest.Id * 0x9E3779B97F4A7C15ull) >> 33) % 100 < Tuning::kPairPercent)
                {
                    guest.Trip.With = guest.Id + 1;
                    guest.Trip.Leads = 1;
                    decided = guest.Since;
                }
            }
            if (valley)
                SetOff(scene, guests, *valley, batch, rng, config, guest, leader);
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
        hasher.WriteI64(guests.UnpostedHire);
        hasher.WriteI64(guests.HireRevenueToday);
        FunRuns::Digest(guests.FunRuns, hasher);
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
                                  { "RecoveredLastNight", GameViewColumnType::U64 },
                                  { "OnTheWay", GameViewColumnType::U32 },
                                  { "AtRuns", GameViewColumnType::U32 },
                                  { "HireRevenueToday", GameViewColumnType::I64 },
                                  { "UnpostedHire", GameViewColumnType::I64 } } });
    }
} // namespace Kestrel::Guests
