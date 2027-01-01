#pragma once

// KESTREL's ski school (issue #1859, G-13, AUD-25): a building that sells one
// lesson a day to guests who want one, and gives them a bounded amount of skill.
//
// Switched on by building it: the ski school needs its technology (#1752) and a
// tested, opened building with an instructor. Until then no guest considers a
// lesson, no random number is drawn and no money moves.
//
// The rules, in integers only and without a random draw:
//
//   who wants one: a guest below the skill ceiling values a lesson at Worth x its
//     want x its need. Want is its own wish for harder runs than it can ski
//     (Guest::Challenge, 0 to 100 %), need is how far below the ceiling it is. It
//     takes the lesson when the price is at most that, and it can pay;
//   how many: Instructors x GroupSize places at a school. A guest who finds none
//     free skis on, and joins a class later only if it passes a school with a place;
//   what it gives: MaxSkillGain at skill 0, falling to nothing at the ceiling, less
//     on ice, crust or wet snow. A school on bare ground does not teach;
//   what follows: skill is the guest's own field, so its next choice of lift, its
//     choice of run, its speed, its crash risk and its lift loading all follow;
//   what it costs: every instructor of an open school is paid for every hour of
//     the operating day, with pupils or without.
//
// The guests' side (when a guest asks, and its way to the school) is TakeLesson in
// KestrelGuests.cpp. The contract is in OloEditor/KestrelProject/docs/gameplay/ski-school.md.

#include "Kestrel/SkiSchool/KestrelSkiSchoolComponent.h"
#include "Kestrel/Snow/KestrelSnowpack.h"

#include "OloEngine/Project/GameModule/GameCommands.h"

#include <optional>
#include <span>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Clock
{
    struct SceneListener;
}

namespace Kestrel::Guests
{
    struct Guest;
}

namespace Kestrel::SkiSchool
{
    inline constexpr std::string_view kBuilding = "kestrel.building.ski_school";

    // Commands.
    inline constexpr std::string_view kSetLessonPriceCommand = "Kestrel.SetLessonPrice";
    inline constexpr std::string_view kSetInstructorsCommand = "Kestrel.SetSkiSchoolInstructors";

    inline constexpr std::string_view kStateChannel = "Kestrel.SkiSchoolState";
    inline constexpr std::string_view kPublishSystem = "Kestrel.SkiSchoolPublish";
    inline constexpr std::string_view kDigestSection = "Kestrel.SkiSchool";

    // One row for the resort. Columns:
    //   LessonPrice, DefaultPrice, HourlyWage i64 (minor units), LessonMinutes,
    //   GroupSize, MaxInstructors, SkillCeiling u32, Learning, LessonsToday,
    //   LearnedToday, NoPlaceToday, PromotedToday u32 (finished a lesson and may now
    //   ski a harder class of run), AverageGain u32 (skill points, finished lessons),
    //   IncomeToday, WagesToday, UnpostedIncome, UnpostedWages i64.
    // No rows when the content has no SkiSchoolModel.
    inline constexpr std::string_view kView = "Kestrel.SkiSchool";
    // One row per standing ski school, by Id. Columns:
    //   Id u64, State u32 (Status), Instructors, Places, Learning, LessonsToday,
    //   NoPlaceToday, PromotedToday u32, IncomeToday i64.
    inline constexpr std::string_view kSchoolsView = "Kestrel.SkiSchools";

    inline constexpr i64 kMaxLessonPrice = 1'000'000; // minor units

    // Why a school gives no lessons now, the first reason that holds. Mirrored by
    // SkiSchoolView.Status in Assets/Scripts/Source/UI/SkiSchoolView.cs.
    enum class Status : u32
    {
        Teaching,
        NotOpen, // under construction, on its test run or closed
        NoInstructors,
        NoSnow,     // bare ground at the school
        AfterHours, // outside the operating day or the ski season
        Count,
    };
    // Why, one short sentence; empty while it teaches.
    [[nodiscard]] std::string_view Describe(Status status);

    // The price of a lesson at every school, minor units (D-8).
    struct SetLessonPriceCommand
    {
        i64 Price = 0;
    };
    static_assert(sizeof(SetLessonPriceCommand) == 8);

    struct SetInstructorsCommand
    {
        u64 Building = 0;
        u32 Instructors = 0;
        u32 Reserved = 0;
    };
    static_assert(sizeof(SetInstructorsCommand) == 16);

    // ── Rules ───────────────────────────────────────────────────────────────

    // What a lesson is worth to a guest of this skill and wish, minor units.
    [[nodiscard]] i64 WorthOf(const Terms& terms, u32 skill, i32 challenge);
    // The skill a lesson gives: never past the ceiling, 0 on bare ground.
    // Nor does it open more than the next harder class of run (AUD-25), whatever the content says.
    [[nodiscard]] u32 GainOf(const Terms& terms, u32 skill, Snow::Quality snow);

    // ── Queries ─────────────────────────────────────────────────────────────

    [[nodiscard]] const KestrelSkiSchoolComponent* Find(const OloEngine::Scene& scene);
    KestrelSkiSchoolComponent& Ensure(OloEngine::Scene& scene);

    // The standing schools and the content's rules, brought up to date with the
    // construction records, the content and the staffing.
    // The rules the content gives every school, also before the first one stands; nothing without them.
    [[nodiscard]] std::optional<Terms> RulesOf(const OloEngine::Scene& scene);
    [[nodiscard]] const Desk& DeskOf(const OloEngine::Scene& scene, const KestrelSkiSchoolComponent& office);
    [[nodiscard]] std::span<const School> SchoolsOf(const OloEngine::Scene& scene);
    [[nodiscard]] i64 PriceOf(const KestrelSkiSchoolComponent& office, const Terms& terms);
    [[nodiscard]] Status StatusAt(const OloEngine::Scene& scene, const School& school, u64 at);
    // Whether it teaches in opening hours: open, with an instructor and with snow.
    [[nodiscard]] bool CanTeach(const OloEngine::Scene& scene, const School& school);
    [[nodiscard]] const Pupil* FindPupil(const KestrelSkiSchoolComponent& office, u64 guest);

    // ── The guests' side ────────────────────────────────────────────────────

    // Whether this guest would pay for a lesson today: it has not had one, it can
    // still learn, the price is worth it and it has the money.
    [[nodiscard]] bool Wants(const OloEngine::Scene& scene, const KestrelSkiSchoolComponent& office, const Guests::Guest& guest);

    enum class Answer : u8
    {
        Booked,  // the guest paid and is in class
        NoPlace, // every place is taken
        Closed,  // the school does not teach now
    };
    // Books a guest who Wants a lesson into `school` at `at`: takes the price from its
    // budget and a place for the lesson. Nothing changes on another answer.
    [[nodiscard]] Answer Book(OloEngine::Scene& scene, KestrelSkiSchoolComponent& office, Guests::Guest& guest, u64 school, u64 at);
    // Records that the guest came for a lesson and found every place taken.
    void TurnAway(const OloEngine::Scene& scene, KestrelSkiSchoolComponent& office, const Guests::Guest& guest, u64 school);
    // The guest's lesson ended: frees its place and returns the skill it gained.
    // Nothing when the lesson was given to another skill than the guest's: only a save whose
    // two blocks disagree holds that.
    [[nodiscard]] u32 Finish(const OloEngine::Scene& scene, KestrelSkiSchoolComponent& office, const Guests::Guest& guest);

    // ── Module ──────────────────────────────────────────────────────────────

    // The outgoing month cannot close with lesson income or wages still due.
    [[nodiscard]] bool SettleMonth(OloEngine::Scene& scene, i32 year, u32 month);

    // The Kestrel.SkiSchool digest section (deterministic-core.md).
    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hasher);
    // The clock listener that pays the instructors and posts the income, after the guests.
    [[nodiscard]] Clock::SceneListener ClockListener();
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::SkiSchool
