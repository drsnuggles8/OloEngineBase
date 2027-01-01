#pragma once

// What in the resort does not work, why, and what helps (issue #2177): the one source of
// these words for the list of problems, the panel of the thing itself and the text under
// the pointer, so they cannot differ (AUD-14).
//
// Why something does not work is worded by the system that decides it (Lifts::Describe,
// Snow::Describe, SkiSchool::Describe, Patrol::Describe, Guests::Describe,
// Construction::Describe, GuestFlow::DescribeQueue, Reputation::Describe). This file reads
// those states, says what helps and how bad it is, and makes one list of them.
//
// Presentation only (G-17): every function takes a const scene, nothing here is saved or
// digested, and nothing here is a command.
//
// The contract is OloEditor/KestrelProject/docs/gameplay/problems.md.

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomyComponent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Patrol/KestrelPatrolComponent.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"

#include <optional>
#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

// Not its header: whoever includes this one must not see the rating (KestrelReputationBoundary).
namespace Kestrel::Reputation
{
    enum class Cause : u8;
}

namespace Kestrel::Problems
{
    // Inspection aids, not rules.
    namespace Tuning
    {
        // Money runs out: the cash lasts fewer days than this at the average loss of
        // up to kLossDays closed days, at least kLeastLossDays of them.
        inline constexpr i64 kCashDays = 14;
        inline constexpr i32 kLossDays = 7;
        inline constexpr i32 kLeastLossDays = 3;
        // Guests' troubles today, from this many guests on: one that costs today's rating
        // half a star is a warning, one that costs a tenth is a note.
        inline constexpr u64 kLeastGuests = 20;
        inline constexpr u32 kStarHundredths = 20'000;
        inline constexpr u32 kWarningCost = kStarHundredths / 2;
        inline constexpr u32 kNoteCost = kStarHundredths / 10;
        inline constexpr i32 kGuestRows = 3;
        // Guests who go home hungry, or cold, are a problem from this many on, and from one in
        // kOneInMany of the day's: a few miss a kitchen that serves the rest (owner, 2026-12-24).
        inline constexpr u64 kManyGuests = 20;
        inline constexpr u64 kOneInMany = 20;
        // A restaurant or hut is full when so many looked for a seat in vain today (#2318).
        inline constexpr u32 kManyWithoutSeat = 10;
    } // namespace Tuning

    // How bad it is. Mirrored by ProblemLevel in Assets/Scripts/Source/UI/ProblemList.cs.
    enum class Level : u32
    {
        Expected, // as the player left it or as the hour wants it: said at the thing, not listed
        Note,     // worth knowing: it will not fix itself
        Warning,  // costs guests' patience or money now
        Serious,  // something does not work at all
        Count
    };

    // What is wrong. Problems with one cause and the same words are one row of the list.
    enum class Cause : u32
    {
        NotOpen,
        TestRun,
        ClosedForNow,
        NoLine,      // a lift outside the piste network, or whose line follows another record
        UnknownType, // a lift whose type is not in the content
        NoOperator,
        OutOfHours, // the hour or the season
        LongQueue,
        NoAccess, // a lift or piste guests cannot get to
        NoReturn, // no way down leads back to the lift
        ReturnClosed,
        LiftStopped, // a piste without a round of running lifts
        SweepPending,
        Unswept,
        SkierHurt,
        NoSnow,
        NotGroomed,
        NoSnowMade,
        NoGuests, // a building no guest gets to
        NoLessons,
        SchoolFull,
        GuestTrouble,
        Debt,
        MoneyRunsOut,
        GuestsHungry,
        GuestsCold,
        WayHeld,         // a piste behind another one the patrol has not swept
        WindStop,        // too much wind across a lift's line
        FullAtNoon = 28, // a restaurant or hut with more guests than seats
        FullToday,       // the same, mostly at another time of the day
        NoFoodInReach,   // an open lift area from which hungry guests cannot reach any open food building
        CrampedQueue,    // road or piste leaves too little room behind a valley station for its queue
        OutsideHours,    // a piste before it opens or after it closes (#2294)
        HoursTooLong,    // the player keeps it open without a lift or in the dark
        WayOutsideHours, // a piste behind another one that its hours close
        Count
    };

    struct Problem
    {
        Problems::Cause Cause = Problems::Cause::NotOpen;
        Problems::Level Level = Problems::Level::Expected;
        // "Lift #1 does not run"; from the Of functions "does not run", for the caller to name.
        OloEngine::FString What;
        // One short sentence each. Helps is empty where the player has nothing to do.
        OloEngine::FString Why;
        OloEngine::FString Helps;
        // What happens without the player, "It usually opens around New Year."
        OloEngine::FString Outlook;
        // What the event feed says of it, once a day; empty for one it names by What, whenever it comes back.
        OloEngine::FString DailyEvent;
        // The operated lift's segment, or 0.
        u64 Lift = 0;
        // The construction records it is about, the one to show first; empty for the resort.
        OloEngine::TArray<u64> Things;
        // How bad it is within its level, on a rough scale to 1000: an hour of waiting, all five stars.
        u64 Weight = 0;
    };

    // ── One state each ──────────────────────────────────────────────────────
    // Empty for a state in which it works. Every other one has a sentence, and what helps or
    // its outlook unless it is Expected: KestrelProblemsTest walks through all of them.

    [[nodiscard]] std::optional<Problem> Of(Construction::Lifecycle status, Construction::Kind kind, bool everOpened, bool testDone);
    [[nodiscard]] std::optional<Problem> OfClosures(u32 closures);
    [[nodiscard]] std::optional<Problem> Of(Lifts::StopCause cause);
    // `guns`, here and below: Snow::HasGunResearch. Advice names snow guns only when they can be built.
    // `lacksSnow`: ReturnStatus::LacksSnow.
    [[nodiscard]] std::optional<Problem> Of(World::Link link, bool lift, bool lacksSnow, bool guns);
    // The same of a lift or piste that guests reach by other lifts and pistes: the way from there to where
    // guests arrive, and the way there, which is closed. One wording for lifts and pistes: one gap is one row.
    [[nodiscard]] std::optional<Problem> OfWayThere(bool lacksSnow, bool guns);
    [[nodiscard]] std::optional<Problem> OfWayHome(World::Link link, bool lacksSnow, bool guns);
    // Whether a run the player opened has the snow it needs (#2169): Operation's Cover, SnowMm and
    // OpensInDays, and RunNeed::OpenMm.
    [[nodiscard]] std::optional<Problem> OfCover(Snow::RunCover cover, i32 snowMm, i32 openMm, i32 opensInDays, bool guns, const CalendarDate& today);
    // An open piste's hours now (PisteHours::Describe) and what is odd about them (PisteHours::Hint).
    [[nodiscard]] std::optional<Problem> OfHours(std::string_view now);
    [[nodiscard]] std::optional<Problem> OfLongHours(std::string_view hint);
    // `piste`: it is a piste's night shift, not a building of the snow service.
    [[nodiscard]] std::optional<Problem> Of(Snow::Outcome outcome, bool piste);
    [[nodiscard]] std::optional<Problem> Of(SkiSchool::Status status, bool guns);
    [[nodiscard]] std::optional<Problem> Of(Guests::FoodStopState state, f32 metres);
    // `missed`: how many guests looked for a seat today when this restaurant or hut was full, `atNoon` of them at noon.
    [[nodiscard]] std::optional<Problem> OfSeats(u32 missed, u32 atNoon);
    // An open lift area with no reachable open food building. `closedFood`: a built food building stands closed there.
    [[nodiscard]] Problem OfNoFoodArea(bool closedFood, std::string_view closedName = {});
    // `held`: guests are kept off until it is swept; `crewless`: the player hires nobody.
    [[nodiscard]] std::optional<Problem> Of(Patrol::SweepState state, bool held, bool crewless, bool liftsOpen);
    // Cause::Hunger or Cause::Cold: `count` of the day's `arrived` guests gave up for it. Some are still on
    // their way home, so the words are not in the past. `served`:
    // a kitchen sold meals today, so there is one and they did not get to it.
    [[nodiscard]] std::optional<Problem> OfGoingHome(Reputation::Cause cause, u64 count, u64 arrived, bool served);
    // Cash is in minor units.
    [[nodiscard]] std::optional<Problem> OfMoney(Ledger::Money cash, Economy::DistressStage stage);

    // ── The resort ──────────────────────────────────────────────────────────

    // Everything a construction record does not do, why it is so first. Empty for one that
    // works, or that is not there.
    [[nodiscard]] OloEngine::TArray<Problem> About(const OloEngine::Scene& scene, u64 record);
    // The list: nothing Expected, equal causes in one row, the worst first.
    [[nodiscard]] OloEngine::TArray<Problem> Collect(const OloEngine::Scene& scene);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Problems

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::Problems::Problem>
    {
        using Row = Kestrel::Problems::Problem;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Row::Cause)> && TIsTriviallyRelocatable_V<decltype(Row::Level)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::What)> && TIsTriviallyRelocatable_V<decltype(Row::Why)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Helps)> && TIsTriviallyRelocatable_V<decltype(Row::Outlook)> && TIsTriviallyRelocatable_V<decltype(Row::DailyEvent)> && TIsTriviallyRelocatable_V<decltype(Row::Lift)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Things)> && TIsTriviallyRelocatable_V<decltype(Row::Weight)>;
    };
} // namespace OloEngine
