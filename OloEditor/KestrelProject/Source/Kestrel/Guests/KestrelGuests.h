#pragma once

// KESTREL's guests (issue #1745): day visitors (G-01) who arrive through an
// access node, buy a day pass into the ledger, and choose lifts and runs on the
// piste network through the day (G-06), until they are tired, unhappy or the
// lifts close, when they head home by a safe route (G-05, G-14).
//
// Event-driven and integer-only. A guest acts only at its decision instants:
// when it arrives, finishes skiing or resting, or is handed back by a lift. Each
// decision is a weighted draw from the Kestrel.Guests random domain over the
// options' utilities, in whole points: 8 points halve an option's weight.
//
//   which lift next: the terrain its top serves this guest or leads on to (skill
//     fit, less the way there), minus the wait it expects (the queues in sight,
//     the lift's posted average wait elsewhere: G-08), minus the skiing to its
//     bottom, plus novelty; only lifts from whose top the guest can still get
//     home by a run it may ski, or by lifts before they close (G-05, G-14);
//   which run toward it, or way on foot (KestrelFootLinks.h): skill fit of the run's published rating, minus the
//     detour, minus crowding (G-07);
//   safety bound: a guest never chooses a run rated above what its skill allows
//     (G-02, G-06), so its choices are probabilistic only among safe runs.
//
// After a ride a guest may stop at the top for a while (Halt::Looking), longer
// the less stamina and the more patience it has. A queue longer than it waits it
// does not join: it takes another lift, a break, or goes home (#2293).
//
// A guest standing at its target lift sees the real queue and may choose
// another lift (a diversion); a closed run or lift changes the routing tables,
// and the next choice routes around it. Every number below is an EXP-05
// placeholder tunable, not a decision.
//
// The contract (commands, views, refusals, save and digest) is written up in
// OloEditor/KestrelProject/docs/gameplay/guests.md.

#include "Kestrel/Guests/KestrelGuestsComponent.h"
#include "Kestrel/Snow/KestrelSnowpack.h"

#include "OloEngine/Project/GameModule/GameCommands.h"

#include <algorithm>
#include <array>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel
{
    struct CalendarConfig;
    struct KestrelRng;
} // namespace Kestrel

namespace Kestrel::Arrival
{
    struct Run;
}

namespace Kestrel::PisteNetwork
{
    struct Corridor;
} // namespace Kestrel::PisteNetwork

namespace Kestrel::Clock
{
    struct SceneListener;
}

namespace Kestrel::PisteNetwork
{
    struct Stretch;
}

namespace Kestrel::Guests
{
    // Commands.
    inline constexpr std::string_view kSetDayPassPriceCommand = "Kestrel.SetDayPassPrice";
    // Test-only: the stand-in demand until #1751 (resort choice, G-03).
    inline constexpr std::string_view kSetArrivalsCommand = "Kestrel.Test.SetGuestArrivals";
    // Test-only: injures a guest skiing a run now, for the ski patrol's tests,
    // replays and captures (#1857). Real injuries are one crash in ten.
    inline constexpr std::string_view kInjureSkierCommand = "Kestrel.Test.InjureSkier";

    // Scheduler names.
    inline constexpr std::string_view kStateChannel = "Kestrel.GuestsState";
    inline constexpr std::string_view kPublishSystem = "Kestrel.GuestsPublish";

    // One row. Columns:
    //   Present u32 (guests on the mountain), PeakToday u32, Deciding u32, Skiing u32,
    //   WithLifts u32 (queuing or riding), ArrivedToday u64, DeclinedToday u64,
    //   LeftTiredToday u64, LeftUnhappyToday u64, LeftClosingToday u64,
    //   LeftNoTerrainToday u64, RecoveredToday u64, RunsToday u64, RidesToday u64,
    //   DivertedToday u64, ReroutedToday u64, TurnedAwayToday u64, AverageMood u32,
    //   DayPassPrice i64, RevenueToday i64, UnpostedRevenue i64 (minor units),
    //   RecoveredLastNight u64 (guests still out at the last midnight),
    //   Resting u32, Learning u32 (in a ski lesson, #1859), MealsToday u64, FoodRevenueToday i64, UnpostedFood i64,
    //   CrashesToday u64, InjuriesRecoveredToday u64, Satisfaction u32,
    //   <reason>Complaints u64 (distinct visitors today, departed included),
    //   LeftQueueToday u64 (went home because of a queue), QueueBreaksToday u64,
    //   OnTheWay u32 (of Present: in a coach, on foot, waiting or on a sled, #2209).
    inline constexpr std::string_view kView = "Kestrel.Guests";

    // The most guests a world holds, and the largest daily demand of one source.
    inline constexpr u32 kMaxGuests = 1u << 22;
    inline constexpr u32 kMaxVisitorsPerDay = 1'000'000;
    inline constexpr u32 kMaxSources = 256;
    inline constexpr i64 kMaxDayPassPrice = 100'000'000;

    // ── Tunables (EXP-05 placeholders) ──────────────────────────────────────
    namespace Tuning
    {
        // Arrivals spread evenly over this long from the lifts' opening.
        inline constexpr u32 kArrivalWindowSeconds = 3 * 3'600;
        // Skill per ability band at arrival: beginners 0-299, intermediates 300-649, experts 650-1000.
        inline constexpr std::array<u32, 4> kSkillBands = { 0, 300, 650, 1'001 };
        // The challenge of each published rank (1 blue, 2 red, 3 black, European
        // convention), on the skill scale. An unrated ski segment counts as rank 3.
        inline constexpr std::array<u32, 4> kRankChallenge = { 0, 250, 550, 850 };
        inline constexpr u8 kUnratedRank = 3;
        // The safety bound: a guest skis a rank only if its challenge is at most
        // skill + this.
        inline constexpr u32 kSafetyMargin = 300;
        // Skill fit: one point per this much distance between a run's challenge
        // and the challenge the guest wants.
        inline constexpr u32 kFitStep = 25;
        // A guest's preferred challenge offset is drawn in [-kChallengeSpread, +kChallengeSpread].
        inline constexpr i32 kChallengeSpread = 150;
        // Patience: points per kPatienceSeconds of expected queue, drawn in [min, max]. Standing in a queue is
        // worse than as long on skis.
        inline constexpr u32 kPatienceSeconds = 2 * 60;
        inline constexpr u32 kPatienceMin = 2;
        inline constexpr u32 kPatienceMax = 8;
        // Novelty: points for a lift not among the last two ridden, drawn in [0, max].
        inline constexpr u32 kVarietyMax = 8;
        // Detour: points per minute of skiing to reach a lift or added by a run.
        inline constexpr u32 kTravelPointsPerMinute = 1;
        // Diversion: at its target's bottom station a guest chooses again only when
        // the queue it sees is this much longer than the wait the lift posts.
        inline constexpr u32 kSurpriseSeconds = 5 * 60;
        // A guest sees the queues of the lifts that start this near, and goes to the next one when it is worth
        // so many points more than the one whose queue it has come to.
        inline constexpr i64 kSeenQueueCentimetres = 150 * 100;
        inline constexpr i32 kWorthChanging = 4;
        // And it would rather ski than carry its skis, by so many points.
        inline constexpr i32 kOnFootPoints = 8;
        // The longest queue a guest joins: the most impatient's and the most patient's.
        inline constexpr u32 kQueueLimitMin = 16 * 60;
        inline constexpr u32 kQueueLimitMax = 34 * 60;
        // A break because of a queue lasts this long outdoors (inside, kBreak). After so many the
        // guest goes home. Mood lost by a break, and by going.
        inline constexpr u32 kQueueBreakMin = 10 * 60;
        inline constexpr u32 kQueueBreakMax = 20 * 60;
        inline constexpr u32 kQueueBreaks = 2;
        inline constexpr i32 kQueueBreakMood = 30;
        inline constexpr i32 kQueueLeaveMood = 200;
        // What GuestsADay calls no long queue, and the metres of lift line a guest skis down a second.
        inline constexpr u32 kShortQueueSeconds = 2 * 60;
        // And a guest's stops at the top, shared out over all of its rides (KestrelEnergy.h).
        inline constexpr u32 kMeanStopSeconds = 60;
        inline constexpr u32 kLineMetresPerSecond = 5;
        // A guest plans to be home this long before the lifts close when a lift
        // is on its way home (queues on the way are not foreseen).
        inline constexpr u32 kReturnMarginSeconds = 10 * 60;
        // A breather is beside a piece of its run this wide on either side of the middle, at most so far from
        // BreatherPermille, and not in the first and last metres. Metres.
        inline constexpr f32 kBreatherHalfWidth = 5.5f;
        inline constexpr f32 kBreatherReach = 48.0f;
        inline constexpr f32 kBreatherClearOfEnds = 15.0f;
        // Crowding: points on a run at or above its capacity.
        inline constexpr u32 kCrowdedPoints = 8;
        // Skiing speed: a guest takes TravelSeconds x (kSlowest - skill x kSpeedSlope / 1000) / 1000.
        inline constexpr u32 kSlowest = 1'300;
        inline constexpr u32 kSpeedSlope = 600;
        // Stamina, seconds of skiing, drawn in [min, max].
        inline constexpr u32 kStaminaMin = 2 * 3'600;
        inline constexpr u32 kStaminaMax = 5 * 3'600;
        // Mood: drawn at arrival in [min, max]; unhappy below kUnhappyMood.
        inline constexpr u32 kMoodMin = 600;
        inline constexpr u32 kMoodMax = 800;
        inline constexpr u32 kUnhappyMood = 250;
        // A run adds up to kRunJoy, less one per fit point; an easier run than the
        // guest wants adds at least 0, a harder one at least kRunMisery.
        inline constexpr i32 kRunJoy = 6;
        inline constexpr i32 kRunMisery = -12;
        // The first runs of a day count most: after so many a run moves the mood half as far, after
        // three times as many a quarter. What a day does to a guest does not grow with every run (#2293).
        inline constexpr i32 kRunsToGetUsed = 8;
        // A queue: mood lost per 10 minutes of wait past kToleratedWaitSeconds, times patience / 2.
        inline constexpr u32 kToleratedWaitSeconds = 10 * 60;
        // A turned-away queue costs this much mood.
        inline constexpr u32 kTurnedAwayMood = 30;
        // Budget at arrival, minor units, drawn in [min, max].
        inline constexpr u32 kBudgetMin = 300;
        inline constexpr u32 kBudgetMax = 3'000;
    } // namespace Tuning

    // EXP-05/07 proposals. Meal eligibility follows elapsed time only.
    // Exposure and exertion can lead to free shelter but never another sale.
    namespace Tuning
    {
        inline constexpr i64 kMealPrice = 100;
        inline constexpr u32 kLunch = 3 * 3'600;
        inline constexpr u32 kHungry = 5 * 3'600;
        inline constexpr u32 kChilled = 6 * 3'600;
        inline constexpr u32 kBreak = 20 * 60;
        // A hungry guest takes the known shortest way to food unless it would queue for longer than this on it. Then it
        // looks for another way.
        inline constexpr u32 kQueueForFood = 10 * 60;
        // A break in the sun on the terrace, and one with a view (FoodSpot::View of 100): how much longer
        // it takes and how much more it cheers up (#2318). A smaller view counts for its share.
        inline constexpr u32 kSunBreak = 3 * 60;
        inline constexpr u32 kViewBreak = 2 * 60;
        inline constexpr i32 kSunMood = 12;
        inline constexpr i32 kViewMood = 10;
        inline constexpr u32 kWalkMetres = 80;
        // Every place to sit was full (#2318): a guest skis on for this long before it looks
        // again. A cold or exhausted one goes home when it has looked in vain so many times.
        inline constexpr u32 kFullPause = 20 * 60;
        inline constexpr u32 kFullLooks = 3;
        // Whoever only waits for a queue to get shorter leaves at least a third of the seats to those who are hungry or cold.
        inline constexpr u32 kSeatsKept = 3;
        // What counts as noon, seconds of the day.
        inline constexpr u32 kNoonFrom = 11 * 3'600;
        inline constexpr u32 kNoonTo = 14 * 3'600;
        // A terrace is used in the sun (no more cloud than this), in no more wind and no more cold,
        // and with no more than a trace of snow or rain an hour, as for ExposureRate.
        inline constexpr f32 kTerraceWet = 0.1f;
        inline constexpr f32 kTerraceCloud = 0.6f;
        inline constexpr f32 kTerraceWind = 5.0f;
        inline constexpr f32 kTerraceCold = -5.0f;
        inline constexpr u32 kRiskScale = 1'000'000;

        // Falls that stop a skier, per million kilometres on packed snow at the usual speed, and for each step
        // of skill that is missing. One in ten of them is an injury. A fall is a matter of how far somebody
        // skis, not of how many runs that is.
        // Real: 7.6 injuries per 1,000 skiers and day at Sun Valley 1952-1957 (Earle and others, in Hunter,
        // Skiing Injuries), 5.9 at Mount Snow 1961 (Haddon and others 1962), on days of about 2,400 metres of
        // descent.
        inline constexpr u32 kFallsPerKilometre = 600;
        inline constexpr u32 kFallsPerMismatch = 10;

        // With a ski patrol (#1857). A guest lies patiently for this long, then
        // loses a mood point per kWaitSecondsPerPoint, at most kWaitLossMax.
        inline constexpr u32 kToleratedHelpSeconds = 5 * 60;
        inline constexpr u32 kWaitSecondsPerPoint = 10;
        inline constexpr u32 kWaitLossMax = 300;
        // Skiing past somebody injured with nobody there yet: whoever comes by first.
        inline constexpr i32 kUnattendedMood = 40;
        // A crash is half as likely again on a run nobody has swept today: the
        // roll is taken at two thirds.
        inline constexpr u32 kUnsweptRollNumerator = 2;
        inline constexpr u32 kUnsweptRollDenominator = 3;

        // How the snow under a run changes it, by Snow::Quality: bare, powder, packed,
        // crud, ice, slush, wet. The chance of a fall, as a multiple of packed snow's;
        // the time down, in thousandths of packed snow's; and the mood it adds.
        inline constexpr std::array<u32, 7> kSurfaceRisk{ 5, 2, 1, 3, 6, 3, 2 };
        inline constexpr std::array<u32, 7> kSurfaceTravel{ 1'600, 1'150, 1'000, 1'200, 1'100, 1'300, 1'100 };
        inline constexpr std::array<i32, 7> kSurfaceMood{ -12, 3, 0, -3, -8, -5, -2 };
    } // namespace Tuning

    // Falls per million kilometres. Speed is relative to the segment's published
    // travel time, in per mille.
    [[nodiscard]] u32 CrashRisk(u32 skill, u32 rank, Snow::Quality surface, u32 speed);
    [[nodiscard]] bool Crashes(u32 skill, u32 rank, Snow::Quality surface, u32 speed, u32 metres, u32 roll);
    [[nodiscard]] u32 ExposureRate(f32 temperature, f32 wind, f32 precipitation);
    // Whether guests sit on a terrace in this weather, or what keeps them inside. Mirrored by
    // TerraceState in Assets/Scripts/Source/UI/BuildingService.cs.
    enum class TerraceState : u32
    {
        Open,
        Wet, // snow or rain
        Windy,
        Cold,
        NoSun,
        Count
    };
    // `radiation`: Climate::Hour::SolarRadiationFraction, 0 where the sun does not reach the slope.
    [[nodiscard]] TerraceState TerraceIn(f32 temperature, f32 wind, f32 precipitation, f32 cloud, f32 radiation);

    [[nodiscard]] constexpr u16 ReasonBit(Reason reason)
    {
        return static_cast<u16>(1u << static_cast<u32>(reason));
    }

    // ── Commands ────────────────────────────────────────────────────────────

    // The day pass's price, minor units (D-8). The seam #1751's pricing sets.
    struct SetDayPassPriceCommand
    {
        i64 Price = 0;
    };
    static_assert(sizeof(SetDayPassPriceCommand) == 8);

    // Test-only. VisitorsPerDay day visitors stand at access node Node (in the start valley:
    // at a station guests walk to, without the way there) over the arrival window of each operating day, the given shares beginners and
    // intermediates and the rest experts. 0 visitors removes the source.
    struct SetArrivalsCommand
    {
        u64 Node = 0;
        u32 VisitorsPerDay = 0;
        u16 BeginnerPercent = 0;
        u16 IntermediatePercent = 0;
    };
    static_assert(sizeof(SetArrivalsCommand) == 16);

    // Test-only. The first uninjured guest by ID on ski segment Segment falls now.
    struct InjureSkierCommand
    {
        u64 Segment = 0;
    };
    static_assert(sizeof(InjureSkierCommand) == 8);

    // ── Queries ─────────────────────────────────────────────────────────────

    [[nodiscard]] const KestrelGuestsComponent* Find(const OloEngine::Scene& scene);
    KestrelGuestsComponent& Ensure(OloEngine::Scene& scene);
    [[nodiscard]] const Guest* FindGuest(const KestrelGuestsComponent& guests, u64 id);

    // The ability tier a skill allows, 1 to 3: the highest rank it may ski.
    [[nodiscard]] u32 TierOf(u32 skill);
    // The least skill of `tier`, 1 to 3.
    [[nodiscard]] constexpr u32 LeastSkillOf(u32 tier)
    {
        const u32 challenge = Tuning::kRankChallenge[tier];
        return tier == 1 || challenge < Tuning::kSafetyMargin ? 0 : challenge - Tuning::kSafetyMargin;
    }
    // The lift loading class of a skill (G-07).
    [[nodiscard]] Lifts::Skill LiftSkillOf(u32 skill);
    // Utility points of a run of `rank` for a guest (0 at a perfect fit, negative otherwise).
    [[nodiscard]] i32 FitPoints(const Guest& guest, u32 rank);

    // The longest queue this guest joins, in seconds.
    [[nodiscard]] u32 QueueLimitSeconds(const Guest& guest);
    // About how many guests a lift of this machine and length keeps moving in a day without a long
    // queue: the riders it carries of the given beginner, intermediate and expert shares (percent),
    // times what a round takes them: a short wait, the ride, the stop at the top and the way down.
    [[nodiscard]] u32 GuestsADay(const Lifts::Machine& machine, u32 lengthMetres, const std::array<u32, 3>& sharesPercent);

    // How far down its run, per mille, an injured guest falls.
    [[nodiscard]] u32 FallPermille(const Guest& guest);
    // How far down its run, per mille (250..750), a guest stops for a mid-run breather (#2358).
    [[nodiscard]] u32 BreatherPermille(const Guest& guest);
    // Whether the run is wide enough near there for somebody to stop.
    [[nodiscard]] bool HasRoomToStop(const PisteNetwork::Corridor& corridor, u32 permille);
    // The ski patrol (#1857) has brought an injured guest (kDown) down, who lay
    // `waited` seconds before anybody came: from `at` on it goes home, unbilled (G-14),
    // in the start valley by sled to the coach stop. False when the guest is no longer there.
    bool EvacuateInjured(OloEngine::Scene& scene, u64 id, u64 waited, u64 at);

    // The seats and the meals of a restaurant or hut now (#2318), empty for any other record.
    struct Seating
    {
        u32 InsideTaken = 0;
        u32 Inside = 0;
        u32 TerraceTaken = 0;
        u32 Terrace = 0;
        TerraceState Outdoors = TerraceState::Open;
        u32 Missed = 0; // FoodPlace::Missed
        u32 AtNoon = 0; // FoodPlace::AtNoon
        u32 Meals = 0;  // FoodPlace::Meals
    };
    [[nodiscard]] std::optional<Seating> SeatingOf(const OloEngine::Scene& scene, u64 building);

    // Guests not departed, and how many of them do what.
    struct Census
    {
        u32 Present = 0;
        u32 Deciding = 0;
        u32 Skiing = 0;
        u32 WithLifts = 0;
        u32 Resting = 0;
        u32 Learning = 0;
        u32 OnTheWay = 0; // between the edge of the map, the village and the lifts (#2209)
        u64 MoodSum = 0;
    };
    // From the counts the module keeps as guests change: no scan.
    [[nodiscard]] Census CensusOf(const KestrelGuestsComponent& guests);
    [[nodiscard]] u32 Satisfaction(const KestrelGuestsComponent& guests);
    // The same, counted guest by guest (the fixture checks the two agree).
    [[nodiscard]] Census CountGuests(const KestrelGuestsComponent& guests);
    // How many coaches a run needs when it comes over the edge of the map, or 0 when nobody
    // has to do with it (one comes all the same). The picture asks before that tick has run.
    [[nodiscard]] u32 CoachesNeeded(const KestrelGuestsComponent& guests, const CalendarConfig& config, const Arrival::Run& run);
    // A junction split a piste into other segments, or it is whole again: whoever is on it stays
    // where it is and as fast as it is, and skis to the end of the segment it is on now.
    void FollowPiste(OloEngine::Scene& scene, const OloEngine::TArray<PisteNetwork::Stretch>& before, const OloEngine::TArray<PisteNetwork::Stretch>& after);
    // Recomputes the kept counts from the records (after a load or a direct edit).
    void Recount(KestrelGuestsComponent& guests);

    // Demand-driven arrivals (#1751, G-03): admits `Count` skiers in routing `Tier`
    // (1..3, matching Guests::TierOf) at `AccessNode` over [WindowFrom, WindowTo),
    // drawing each guest's skill from `BandSharesPercent` conditioned on `TierOf(skill) == Tier`.
    // Season-pass holders enter without paying the day-pass fee again (E-03).
    // Paid day-pass admissions post directly into `AccountingMonthIndex` (or the month
    // of `WindowFrom` when < 0) and are declined if the ledger refuses that posting.
    struct DemandArrivalBatch
    {
        u64 AccessNode = 0;
        u32 Tier = 1;
        std::array<u32, 3> BandSharesPercent{ 35, 40, 25 };
        u64 Count = 0; // a large market can send more in one long tick than u32 holds
        bool SeasonPassHolder = false;
        i64 DayPassPrice = 0;
        i64 ReferenceDayPrice = 500;
        u32 PriceMoodPenaltyPerReference = 0;
        u64 WindowFrom = 0;
        u64 WindowTo = 0;
        i32 AccountingMonthIndex = -1;
        // The start valley (#2209): the tables each guest picks its valley station by, on
        // foot from the stop. Without them everybody goes to AccessNode.
        const RoutingCache* Stations = nullptr;
        // Optional cap for tests; clamped to kMaxGuests.
        u32 MaxActiveGuests = kMaxGuests;
    };

    struct DemandArrivalResult
    {
        u32 Admitted = 0;
        u64 DeclinedBudget = 0;
        i64 Revenue = 0;
    };

    DemandArrivalResult AdmitDemandVisitors(OloEngine::Scene& scene, KestrelRng& rng, const DemandArrivalBatch& batch);

    // The Kestrel.Guests digest section (deterministic-core.md).
    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hasher);

    // The clock listener that runs the guests tick by tick, after the lifts.
    [[nodiscard]] Clock::SceneListener ClockListener();

    // Read-only hook called at midnight before the ended day's guest counters reset.
    // `recoveredAtMidnight` is the count recovered by the midnight sweep itself (not yet in
    // LeftToday[Recovered]). Observers must not mutate simulation state. AddDayEndObserver returns
    // the handle RemoveDayEndObserver takes.
    using DayEndObserver = std::function<void(const OloEngine::Scene& scene, u64 midnight, u64 recoveredAtMidnight)>;
    [[nodiscard]] u64 AddDayEndObserver(const OloEngine::Scene& scene, DayEndObserver observer);
    void RemoveDayEndObserver(u64 handle);

    // The save-game serializer, the commands, the publisher and the view.
    void Register(OloEngine::GameModuleRegistry& registry);

    // ── Routing (KestrelGuestRouting.cpp) ───────────────────────────────────

    inline constexpr u32 kUnreachable = ~0u;

    // Rebuilds `cache` when the network, construction, content or running lifts
    // changed since it was built; `at` is the instant the lifts are read at.
    // `sweptByThen`: asked ahead of the opening, when a run whose opening sweep is still
    // to come counts as open.
    void RefreshRouting(const OloEngine::Scene& scene, RoutingCache& cache, u64 at, bool sweptByThen = false);
    // FootLinksOf as the guests' routing has it, if that is of this state of the world; else worked out into `own`.
    [[nodiscard]] const OloEngine::TArray<FootLink>& WaysOnFoot(const OloEngine::Scene& scene, const PisteNetwork::Network& network,
                                                                OloEngine::TArray<FootLink>& own);
    // The dense index of a node, or kUnreachable.
    [[nodiscard]] u32 NodeIndex(const RoutingCache& cache, u64 node);
    // Table lookups (tier 1..3).
    [[nodiscard]] u32 SkiToLift(const RoutingCache& cache, u32 tier, u32 lift, u32 node);
    // What of that way is on foot.
    [[nodiscard]] FootShare FootToLift(const RoutingCache& cache, u32 tier, u32 lift, u32 node);
    [[nodiscard]] u32 HomeBySkiing(const RoutingCache& cache, u32 tier, u32 home, u32 node);
    [[nodiscard]] u32 HomeByAny(const RoutingCache& cache, u32 tier, u32 home, u32 node);
    // HomeSlack's sentinels: no way home at all, and a way home with no lift.
    inline constexpr i64 kNoWayHome = std::numeric_limits<i64>::max();
    inline constexpr i64 kNoDeadline = -(i64{ 1 } << 40);
    [[nodiscard]] i64 HomeSlackOf(const RoutingCache& cache, u32 tier, u32 home, u32 node);
    // Whether a guest leaving `node` at `at` gets home by some way whose lifts it
    // boards before `close`, `margin` seconds to spare (at the speed of the least
    // skilled guest of `tier`, so it holds for every guest of the tier).
    [[nodiscard]] bool GetsHome(const RoutingCache& cache, u32 tier, u32 home, u32 node, u64 at, u64 close, u64 margin = 0);
    // Whether a building sells meals and shelters guests while it is open.
    [[nodiscard]] bool ServesFood(std::string_view definition);
    enum class FoodStopState : u32
    {
        None,       // no node within walking distance
        Open,       // guests come past it and get home
        Closed,     // only closed nodes are near
        NoWayThere, // open, but no open run or operated lift leads to it from an access node
        NoWayHome,  // open, but nobody who comes gets back to the access node they came in by
        Count,
    };
    // A network node a facility at an absolute X/Z point serves: of the open ones within
    // kWalkMetres the nearest that guests come to and get home from, else the nearest open one,
    // else the nearest closed one (the first by ID on a tie). It serves all the open ones.
    // The ways there and home are judged for opening hours, whatever the hour is now.
    struct FoodStop
    {
        u64 Node = 0;
        FoodStopState State = FoodStopState::None;
        f32 Metres = 0.0f;
    };
    [[nodiscard]] FoodStop FindFoodStop(const OloEngine::Scene& scene, f32 x, f32 z);
    // Where its guests come from, or why none come, one short sentence.
    [[nodiscard]] std::string Describe(FoodStopState state, f32 metres);
    // What the ground gives a hut or restaurant at this spot today (#2318): the build preview shows it, and the
    // guests of one that stands there get it. `floor` is the height a building not yet there will stand at, for the
    // ground is levelled under it. Empty where the ground is not known.
    [[nodiscard]] std::optional<FoodSpot> LookAtSpot(const OloEngine::Scene& scene, f32 x, f32 z, f32 heading, std::optional<f32> floor = std::nullopt);
    // The spot of an open food stop, as its guests know it. Null for any other.
    [[nodiscard]] const FoodSpot* SpotOf(const RoutingCache& cache, u64 building);
    // How often guests came to the stops a hut here would serve, today or yesterday, whichever was more.
    [[nodiscard]] u64 PassesNear(const OloEngine::Scene& scene, f32 x, f32 z);
    // The rows of the home tables, and the row of a guest whose home is `homeNode` (a dense
    // node index), or kUnreachable: its own node's, or the one row the start valley's
    // stations share (RoutingCache::SharedHome).
    [[nodiscard]] inline u32 HomeRows(const RoutingCache& cache)
    {
        const auto homes = static_cast<u32>(cache.Homes.Num());
        return cache.SharedHome ? std::min(homes, 1u) : homes;
    }
    [[nodiscard]] u32 HomeSlot(const RoutingCache& cache, u32 homeNode);
    // Whether guests come and leave at this node.
    [[nodiscard]] bool IsHomeNode(const RoutingCache& cache, u32 node);
} // namespace Kestrel::Guests
