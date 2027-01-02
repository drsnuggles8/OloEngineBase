#pragma once

#include "Kestrel/Guests/KestrelFootLinks.h"
#include "Kestrel/Lifts/KestrelLiftsComponent.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <array>
#include <bit>
#include <unordered_map>

namespace Kestrel::Guests
{
    // What a guest is doing. The per-guest view is #1863's.
    enum class Activity : u8
    {
        Deciding, // at the node Where, choosing at WakeAt
        Skiing,   // on the ski segment Where since Since; at its end at WakeAt
        WithLift, // queuing for or riding the lift Where (the lift holds it)
        Resting,  // sheltered at node Where until WakeAt
        Learning, // in a ski school lesson at node Where until WakeAt (#1859)
        // On the way in or out, in the start valley (Arrival, #2209). Where and Destination
        // are places there (Arrival::Pack), not nodes; the Errand says what it is about. Only who walks
        // on the mountain (Errand::Across) goes from node to node.
        Travelling, // in the coach that stops at second Where, over the edge of the map at Since or WakeAt
        Walking,    // from Where to Destination, skis on the shoulder
        Waiting,    // at the place Where until WakeAt
        Brought,    // on a rescue sled from Where to Destination
        Departed,   // gone home; its record is dropped at the next compaction
    };

    // What a guest on its way in or out is about: what the end of it means.
    enum class Errand : u8
    {
        None,    // on the mountain
        Skis,    // in the coach, then taking the skis off its roof
        Office,  // walking to the ticket office
        Paying,  // in front of it
        Station, // walking to its valley station
        Opening, // there before the lifts open
        Home,    // walking home to the village, or to the coach stop
        Coach,   // waiting for the coach that stops at second Destination, then in it
        Across,  // on the mountain, walking from one lift or piste to the next one beside it (FootLink)
        Count
    };

    // Why a guest is leaving (or left). None during recreation and breaks.
    enum class Departure : u8
    {
        None,
        Tired,     // exhausted without rest
        Unhappy,   // low mood, hunger or cold
        Closing,   // the lifts closed
        NoTerrain, // nothing it can and wants to ride is open
        Recovered, // stranded with no ordinary way home: staff brought it back (G-14)
        Injured,   // taken away after an injury: by the ski patrol (#1857), or abstractly without one
        Queue,     // the queue was longer than it waits, and still was after its breaks (#2293)
        Count,
    };
    inline constexpr u32 kDepartureCount = static_cast<u32>(Departure::Count);

    // Why a guest stands about where it is (Deciding, until WakeAt), or sits inside (Resting):
    // what its panel says (#2293). Experience::QueueLift names the lift of a queue.
    enum class Halt : u8
    {
        None,
        OffLift,       // has just come off a lift, and may stop there before it goes on
        Looking,       // stops at the top: gets its breath back, looks round, waits for friends
        Queue,         // takes a break until the queue is shorter
        Breather,      // takes a breather at the edge of a run (#2358)
        AfterBreather, // skiing the remainder of the run after a mid-run breather (#2358)
        Count
    };

    // A bit per complaint. The resort counts distinct visitors per cause,
    // including guests who have already left.
    enum class Reason : u8
    {
        Queue,
        Run,
        Crowding,
        Crash,
        Price,
        Weather,
        Hunger,
        Cold,
        Fatigue,
        Count
    };
    inline constexpr u32 kReasons = static_cast<u32>(Reason::Count);

    // Experience::Injured. Without a ski patrol an injured guest is taken away at
    // the run's end; with one (#1857) it falls at its next wake, part-way down, and
    // lies on the run, waking no more, until the patrol has brought it down.
    inline constexpr u8 kInjuredAtRunEnd = 1;
    inline constexpr u8 kFallsAtWake = 2;
    inline constexpr u8 kDown = 3;

    struct Experience
    {
        u64 QueueLift = 0; // most recent long wait or turned-away queue
        u64 PoorRun = 0;
        u64 Facility = 0; // the building it rests or learns at now, zero otherwise
        u32 Hunger = 0;
        u32 Cold = 0;
        u32 Fatigue = 0; // the day's energy used up, against Energy::kDayOfStamina times its stamina
        u16 Spent = 0;   // strength used up, of Energy::kFull: gone and back in minutes (KestrelEnergy.h)
        u16 Complaints = 0;
        u8 Ate = 0;
        u8 Injured = 0; // 0, or one of the three above while on the run
        Halt Standing = Halt::None;
        u8 QueueBreaks = 0; // breaks taken today because of a queue
        // Where to sit down (#2318). All but Missed start afresh once it has sat.
        u64 SeekSeatAt = 0; // every place was full: it skis on, and looks again from this second on
        u8 Outside = 0;     // 1: it sits on the terrace of Facility
        u8 FullLooks = 0;   // how often it looked and found every place full, at most Tuning::kFullLooks
        u8 SentOn = 0;      // 1: it stood before a full place and is on its way to another
        u8 MissedToday = 0; // 1: it is counted in FoodPlace::Missed
    };

    // A restaurant or hut that somebody sits in, ate in or found full today (#2318).
    struct FoodPlace
    {
        u64 Building = 0;
        u32 Missed = 0;  // state: today's guests who looked for a seat when this, the nearest, was full
        u32 AtNoon = 0;  // state: how many of them between 11:00 and 14:00
        u32 Inside = 0;  // derived: who sits there now
        u32 Terrace = 0; // derived
        u32 Meals = 0;   // state: what it served today
    };

    // How often guests came to a stop: off a lift, off a run or from the valley (#2318).
    struct StopPasses
    {
        u64 Node = 0;
        u32 Today = 0;
        u32 Yesterday = 0;
    };

    // The hours a spot's sun is looked at: those of the lifts.
    inline constexpr u32 kSpotFrom = 9;
    inline constexpr u32 kSpotUntil = 16;

    // What the ground gives a food stop on one day (Guests::LookAtSpot).
    struct FoodSpot
    {
        u32 ShadedHours = 0; // bit h: mountain or trees hide the sun at hour h
        u32 View = 0;        // 0 (walls or trees all round) to 100 (open over most of it)

        [[nodiscard]] u32 SunHours() const
        {
            return kSpotUntil - kSpotFrom - static_cast<u32>(std::popcount(ShadedHours));
        }
    };

    struct KnownSpot
    {
        u64 Building = 0;
        FoodSpot Spot;
    };

    struct DayReport
    {
        std::array<u64, kReasons> Complaints{};
        u64 DepartedMood = 0;
        u64 Crashes = 0;
        u64 Meals = 0;
        i64 FoodRevenue = 0;
    };

    // One day visitor (G-01) on the mountain: an individual with continuous
    // characteristics (G-02), wants and a budget, where it is and what it is
    // doing. Plain data in one contiguous array, sorted by Id; every field is
    // authoritative state (saved and digested).
    struct Guest
    {
        u64 Id = 0;                  // Lifts::kGuestRiderBit | serial: its rider ID at the lifts too
        u64 Home = 0;                // the access node it arrived at and leaves from
        u64 Where = 0;               // Deciding: node; Skiing: segment; WithLift: lift
        u64 Destination = 0;         // Skiing: the node the run ends at, as it was when the run began
        u64 Target = 0;              // the lift it is heading for, 0 for none
        u64 Since = 0;               // the second its activity began
        u64 WakeAt = 0;              // Deciding: its decision second; Skiing: the second it reaches the segment's end
        std::array<u64, 2> Recent{}; // the lifts it rode last, newest first (novelty)
        i64 Budget = 0;              // minor units left after the day pass
        u32 SkiedSeconds = 0;        // total seconds of skiing today
        u32 StaminaSeconds = 0;      // base endurance for the fatigue threshold
        u16 Skill = 0;               // 0 (first day) to 1000 (racer)
        i16 Challenge = 0;           // wants: how much harder than its skill it likes its runs
        u16 Patience = 0;            // wants: utility points lost per 10 minutes of queue
        u16 Variety = 0;             // wants: utility points for a lift it did not just ride
        u16 Mood = 0;                // 0 to 1000; unhappy below the threshold
        u16 Runs = 0;                // runs judged today (IsJudgedHere)
        u16 Rides = 0;               // lift rides finished today
        i8 Lateral = 0;              // where across a run it skis, -128 (left edge) to 127 (right edge)
        Activity Act = Activity::Deciding;
        Departure Leaving = Departure::None;
        // 1 once it diverted from a queue: it joins its next target's queue as it
        // finds it, until it has ridden (a guest hops queues at most once).
        u8 Committed = 0;
        Errand About = Errand::None;
        u8 FromVillage = 0; // 1: it comes on foot from the village, 0: by coach
        u8 HoldsPass = 0;   // 1: a season pass, so it passes the ticket office by
        u64 Spot = 0;       // the place it was at last, for staff to fetch it from even when its node is gone
        Experience Day;
    };

    // The coaches of one run (Arrival::Run), once a guest has to do with them. A run
    // nobody has to do with is one coach.
    struct CoachRun
    {
        u64 At = 0;      // the second it stops
        u32 In = 0;      // who comes with it
        u32 Out = 0;     // who goes with it
        u32 Coaches = 0; // decided when it comes over the edge of the map, 0 before
    };

    // A guest's record as it left it at a second it acted (KestrelGuestsComponent::Acts).
    struct ActRecord
    {
        u64 At = 0;
        Guest After;
    };

    // Day visitors arriving through one access node (the stand-in demand source,
    // Kestrel.Test.SetGuestArrivals, until #1751's demand): VisitorsPerDay over
    // the arrival window, with the given skill mix.
    struct ArrivalSource
    {
        u64 Node = 0;
        u32 VisitorsPerDay = 0;
        u32 BeginnerPercent = 0;
        u32 IntermediatePercent = 0;
        // Owed fractions of a visitor, in visitor x window-seconds units.
        u64 Credit = 0;
    };

    // A pending decision: the guest Id wakes at At. The heap order (At, Id) is
    // the order guests act in within a tick.
    struct Wake
    {
        u64 At = 0;
        u64 Id = 0;
    };

    inline constexpr u32 kWholePiste = 1'000'000;

    // The derived routing tables (KestrelGuestRouting.cpp), rebuilt when the network, construction
    // lifecycle, content, the set of running lifts or the ways on foot change.
    struct RoutingSegment
    {
        u64 Id = 0;
        u32 From = 0; // dense node indices
        u32 To = 0;
        u32 Travel = 0;   // seconds for a typical skier, the lift's ride, or for everybody on foot
        u32 Capacity = 0; // skiers the segment holds comfortably; 0 = unlimited
        i32 Lift = -1;    // index into RoutingLift, for a running lift's segment
        u8 Rank = 0;      // the published difficulty, 1 (easiest) to 3; 0 for a lift
        bool Ski = true;
        bool Walk = false;   // a way on foot (FootLink), with Id and Rank 0: taken as a run is, by everybody
        bool OnSkis = false; // of those, only a few steps
        // How much longer a guest would rather ski than take it, seconds: a preference. No clock counts it.
        u32 Reluctance = 0;
        u8 AssessedRank = 0; // physical difficulty, independent of advertising
        i32 SnowWidthMetres = 1;
        f32 SnowX = 0; // midpoint of the corridor's central samples, absolute metres
        f32 SnowZ = 0;
        // The construction the segment is a part of, 0 for none, and the part it is: from and to,
        // of kWholePiste, by length. Every point the player clicks splits a piste.
        u64 Piste = 0;
        u32 PartFrom = 0;
        u32 PartTo = kWholePiste;
        // How long the whole of it is: the piste, or the segment itself where no construction owns it.
        u32 WholeMetres = 0;
    };

    struct RoutingLift
    {
        u64 Id = 0;
        u32 Bottom = 0; // dense node indices
        u32 Top = 0;
        u32 Ride = 0;
        // Per ability tier: the ranks a guest of that tier can ski down from the
        // top (bit r for rank r), the terrain the lift serves it.
        std::array<u8, 3> TopRanks{};
        // Per tier and rank: the seconds from the top, on runs, lifts and on foot, to where that terrain
        // begins. 0 for what the top itself serves, kUnreachable for what it does not lead to.
        std::array<std::array<u32, 4>, 3> Beyond{};
        // Where it starts, absolute centimetres.
        i32 BottomX = 0;
        i32 BottomZ = 0;
    };

    // What of a way to a lift is on foot.
    struct FootShare
    {
        u32 Seconds = 0;
        u32 Carried = 0; // how often the skis are carried
    };

    struct ServiceRoute
    {
        u64 Building = 0;
        u32 Stop = 0; // dense node within walking distance
        u32 Travel = ~0u;
        u32 Next = ~0u;     // next ski segment toward Stop
        u32 Reluctance = 0; // of the ways on foot on it, not in Travel
    };

    // The seats of an open restaurant or hut, and the node its guests come from (#2318).
    struct SeatStop
    {
        u64 Building = 0;
        u32 Node = 0; // dense node index
        u32 Inside = 0;
        u32 Terrace = 0;
    };

    // A ski school and the node its pupils come from (#1859).
    struct LessonStop
    {
        u64 School = 0;
        u32 Node = 0; // dense node index
    };

    struct RoutingCache
    {
        bool Valid = false;
        u64 NetworkRevision = ~0ull;
        u64 ConstructionRevision = ~0ull;
        u64 Content = ~0ull;
        u64 LiftKey = ~0ull;
        // The ways on foot, of one state of the network and the mountain, and which of them the loose
        // snow closes now.
        OloEngine::TArray<FootLink> FootLinks;
        OloEngine::TArray<u8> TooDeep;
        u64 FootNetwork = ~0ull;
        u64 FootConstruction = ~0ull;
        bool FootValley = false;
        // The operating phase of the instant it was last refreshed at: a decision
        // in another phase (the lifts opened or closed within a tick) refreshes it.
        u8 Phase = 0xFF;
        // And the ten minutes, by which the wind changes what lifts run (LiftWind::kStepSeconds).
        u64 WindStep = ~0ull;

        OloEngine::TArray<u64> NodeIds;  // sorted; a node's dense index is its position
        OloEngine::TArray<u32> OutStart; // CSR of outgoing segments, NodeIds.Num() + 1 entries
        OloEngine::TArray<u32> OutSegments;
        OloEngine::TArray<RoutingSegment> Segments; // open segments only, by Id
        OloEngine::TArray<RoutingLift> Lifts;       // running lifts only, by Id
        OloEngine::TArray<u32> Homes;               // access nodes, dense indices ascending
        // In the start valley every station guests walk to is a way home, whichever they came
        // by (#2209): the home tables have one row for all of them. Elsewhere, a row each.
        bool SharedHome = false;

        // [tier][lift][node]: seconds of skiing from the node to the lift's bottom
        // on runs the tier may ski, kUnreachable when none. With the reluctance to carry the skis:
        // what a guest weighs, not when it is there.
        OloEngine::TArray<u32> SkiToLift;
        // The same, what of that way is on foot. Empty where nobody walks anywhere.
        OloEngine::TArray<FootShare> FootToLift;
        // The open restaurants and huts a guest can walk to, in the order they were built,
        // the way to the nearest by safe runs only, and the way over safe runs and running
        // lifts, [tier][node]. All empty without an open food stop.
        OloEngine::TArray<SeatStop> SeatStops;
        // What the ground gives each of them, for one day and one state of the mountain.
        OloEngine::TArray<KnownSpot> Spots;
        u64 SpotsRevision = ~0ull;
        u64 SpotsDay = ~0ull;
        // The same for the panels, of stops `Spots` does not know: closed ones, and all of them after a load until
        // the clock moves. The simulation never reads it.
        mutable OloEngine::TArray<KnownSpot> ShownSpots;
        mutable u64 ShownSpotsRevision = ~0ull;
        mutable u64 ShownSpotsDay = ~0ull;
        // How often a guest searched the whole network for a stop, which costs far more than following a known way.
        u64 Searches = 0;
        OloEngine::TArray<ServiceRoute> Service;
        OloEngine::TArray<ServiceRoute> ServiceAny;
        // The ski schools that can teach and a guest can walk to, and the way to the
        // nearest by safe runs, [tier][node] (#1859). Both empty without one.
        OloEngine::TArray<LessonStop> LessonStops;
        OloEngine::TArray<ServiceRoute> Lesson;
        // [tier][node]: CSR of the lifts reachable by skiing from the node (indices
        // into Lifts), for the candidates of a choice.
        OloEngine::TArray<u32> ReachStart;
        OloEngine::TArray<u32> ReachLifts;
        // [tier][home row][node]: seconds home by skiing only, and with the running lifts.
        OloEngine::TArray<u32> HomeSki;
        OloEngine::TArray<u32> HomeAny;
        // [tier][home][node]: the latest moment to leave the node and still get
        // home, as seconds before the lifts close (Guests::HomeSlackOf, GetsHome).
        OloEngine::TArray<i64> HomeSlack;
    };
} // namespace Kestrel::Guests

namespace Kestrel
{
    // The guests on the mountain (issue #1745). One per scene, on the world
    // entity (Guests::Ensure creates it on the first guest command). Everything
    // marked as state is saved with a save-game and covered by the state digest;
    // only the guest commands and the guest clock listener change it.
    struct KestrelGuestsComponent
    {
        // ── State ────────────────────────────────────────────────────────────

        // Every guest on the mountain, sorted by Id. Departed records stay until
        // the next compaction; they are neither saved nor digested.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Guests::Guest> Present;

        // The arrival sources, sorted by Node.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Guests::ArrivalSource> Sources;

        // The day pass, minor units (#1751 owns its price setting; this is the
        // placeholder it starts from).
        OLO_SERIALIZE(Skip)
        i64 DayPassPrice = 500;

        // The next guest's serial (its Id is Lifts::kGuestRiderBit | serial).
        OLO_SERIALIZE(Skip)
        u64 NextSerial = 1;

        // Pass revenue the ledger refused, retried every tick (minor units).
        OLO_SERIALIZE(Skip)
        i64 UnpostedRevenue = 0;
        OLO_SERIALIZE(Skip)
        i64 UnpostedFood = 0;
        OLO_SERIALIZE(Skip)
        Guests::DayReport Day;
        // Sorted by Building. Only Missed, AtNoon and Meals are state.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Guests::FoodPlace> FoodPlaces;
        // Sorted by Node: the stops guests came to today or yesterday.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Guests::StopPasses> Passes;

        // The runs of the valley's coaches that guests come or go with, in the order they stop.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Guests::CoachRun> Coaches;

        // Since 00:00 today (reset by the Day event).
        OLO_SERIALIZE(Skip)
        u64 ArrivedToday = 0;
        OLO_SERIALIZE(Skip)
        u64 DeclinedToday = 0; // the pass was above their budget (G-03's no-visit alternative)
        OLO_SERIALIZE(Skip)
        std::array<u64, Guests::kDepartureCount> LeftToday{};
        OLO_SERIALIZE(Skip)
        u64 RunsToday = 0; // pistes skied to their end, however many segments they have
        OLO_SERIALIZE(Skip)
        u64 RidesToday = 0;
        OLO_SERIALIZE(Skip)
        u64 DivertedToday = 0; // saw the queue at its target and chose another lift
        OLO_SERIALIZE(Skip)
        u64 ReroutedToday = 0; // its target or the way to it closed
        OLO_SERIALIZE(Skip)
        u64 TurnedAwayToday = 0; // a lift turned its queue away
        OLO_SERIALIZE(Skip)
        u64 QueueBreaksToday = 0; // breaks taken because a queue was too long (#2293)
        OLO_SERIALIZE(Skip)
        i64 RevenueToday = 0;
        OLO_SERIALIZE(Skip)
        u32 PeakToday = 0;
        // Guests still out at the last midnight, recovered by staff then: kept past
        // that midnight's reset so the day that ended keeps its count.
        OLO_SERIALIZE(Skip)
        u64 RecoveredOvernight = 0;

        // ── Derived (rebuilt on load, never saved or digested) ───────────────

        // Departed records still in Present, the guests out by activity
        // (every one before Departed) and the sum of their moods: kept as guests
        // change, so the view needs no scan (Guests::Recount rebuilds them).
        OLO_SERIALIZE(Skip)
        u32 Departed = 0;
        OLO_SERIALIZE(Skip)
        std::array<u32, static_cast<u32>(Guests::Activity::Departed)> Active{};
        OLO_SERIALIZE(Skip)
        u64 MoodSum = 0;
        // Scratch for a choice's options, kept to avoid allocating every tick.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<i32> ScratchUtilities;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<u32> ScratchOptions;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<u8> ScratchArrived;

        // Every guest but those with a lift by (WakeAt, Id): a min-heap.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Guests::Wake> Wakes;
        // Skiers on each ski segment, for congestion (G-07).
        OLO_SERIALIZE(Skip)
        std::unordered_map<u64, u32> Occupancy;
        OLO_SERIALIZE(Skip)
        Guests::RoutingCache Routing;

        // First serial admitted during the current tick by demand (#1751), drained
        // by Guests::Tick in the same tick so PeakToday stays exact in arrival-second
        // order. Never holds anything between ticks (like GuestHandoffs).
        OLO_SERIALIZE(Skip)
        u64 FirstNewThisTick = 0;

        // Every act of every guest, in time order. Only on the presentation's own copy
        // of the world (LookAhead, #2182), which it runs ahead to see what comes; the
        // world itself never records and nothing here reads it.
        OLO_SERIALIZE(Skip)
        bool RecordActs = false;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Guests::ActRecord> Acts;

        // Changes with every change above. Not saved and not part of the state:
        // it tells the view publisher whether to publish again.
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;
        OLO_SERIALIZE(Skip)
        u64 PublishedRevision = ~0ull;

        // Whether a refusal was already logged. Not state.
        OLO_SERIALIZE(Skip)
        bool RevenueErrorReported = false;
        OLO_SERIALIZE(Skip)
        bool FoodErrorReported = false;
        OLO_SERIALIZE(Skip)
        bool StaleSourceReported = false;
        OLO_SERIALIZE(Skip)
        bool ViewErrorReported = false;
    };
} // namespace Kestrel
