#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <glm/glm.hpp>

#include <array>
#include <optional>

namespace Kestrel::SkiSchool
{
    // The most instructors a school has, pupils an instructor takes and skill a lesson
    // gives: the schema's limits (KestrelContent.cpp), which bound a save's.
    inline constexpr u32 kMaxInstructors = 20;
    inline constexpr u32 kMaxGroup = 20;
    inline constexpr u32 kMaxPlaces = kMaxInstructors * kMaxGroup;
    inline constexpr u32 kMaxSkillGain = 500;
    inline constexpr u32 kMaxSkillCeiling = 1'000;

    // How many instructors the player employs at one school. A school without a
    // row has the content's default. An abstract count: nobody is an individual (AUD-25).
    struct Staffing
    {
        u64 Building = 0;
        u32 Instructors = 0;
    };

    enum class Lesson : u8
    {
        Learning, // in class now
        Learned,  // had its lesson
        NoPlace,  // came to a school with no free place, and has had no lesson since
    };

    // One guest who asked for a lesson today. A guest asks for one lesson a day.
    struct Pupil
    {
        u64 Guest = 0;
        u64 School = 0; // the building it learns or learned at, or that turned it away
        i64 Paid = 0;   // minor units
        u16 SkillBefore = 0;
        u16 Gain = 0;  // skill the lesson gives, decided when it starts
        u16 Place = 0; // which of the school's places it holds, 0 first; for the class on screen
        Lesson State = Lesson::Learning;
    };

    // ── Derived ─────────────────────────────────────────────────────────────

    // The pinned SkiSchoolModel, read once per content fingerprint.
    struct Terms
    {
        i64 DefaultPrice = 0; // minor units, like every amount here
        i64 Worth = 0;
        i64 HourlyWage = 0;
        u32 Group = 1;
        u32 DefaultInstructors = 0;
        u32 MaxInstructors = 0;
        u32 Seconds = 0;
        u32 MaxGain = 0;
        u32 SkillCeiling = 1;
        u32 PoorSnowPercent = 100;
        u32 MoodGain = 0;
    };

    // Today's figures of one school, or of all of them.
    struct Tally
    {
        u32 Learning = 0; // in class now
        u32 Lessons = 0;  // begun today, the ones above included
        u32 Learned = 0;
        u32 NoPlace = 0;
        u32 Promoted = 0; // finished a lesson and may now ski a harder class of run
        u64 Gained = 0;   // skill points, finished lessons only
        i64 Income = 0;
    };

    // One standing ski school, from its construction record.
    struct School
    {
        u64 Id = 0;
        glm::vec3 Center{ 0.0f }; // absolute metres
        glm::vec3 Size{ 0.0f };
        u32 Instructors = 0;
        bool Open = false; // green, no closure
        Tally Today;
        std::array<u64, (kMaxPlaces + 63) / 64> Taken{}; // a bit per place held

        // Teaching costs and earns only here: open and with someone to teach.
        [[nodiscard]] bool Staffed() const
        {
            return Open && Instructors > 0;
        }
    };

    struct Desk
    {
        bool Valid = false;
        u64 Construction = ~0ull;
        u64 Content = ~0ull;
        std::optional<Terms> Rules;        // empty when the content has no SkiSchoolModel
        OloEngine::TArray<School> Schools; // by Id
        Tally Today;
    };
} // namespace Kestrel::SkiSchool

namespace Kestrel
{
    // The resort's ski schools (issue #1859): lesson price, instructors and who
    // asked for a lesson today. One per scene, on the world entity (NewWorld
    // creates it empty). Which schools stand comes from the construction records.
    // Without a built ski school nothing here changes and no guest reads it.
    struct KestrelSkiSchoolComponent
    {
        // ── State (saved and digested) ───────────────────────────────────────

        // What a lesson costs, minor units, once the player has set it; the
        // content's default until then.
        OLO_SERIALIZE(Skip)
        bool HasPrice = false;
        OLO_SERIALIZE(Skip)
        i64 LessonPrice = 0;

        // By Building.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<SkiSchool::Staffing> Staff;

        // By Guest. Emptied at midnight.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<SkiSchool::Pupil> Pupils;

        // Lesson income and wages the ledger has not taken yet, retried every tick.
        OLO_SERIALIZE(Skip)
        i64 UnpostedIncome = 0;
        OLO_SERIALIZE(Skip)
        i64 UnpostedWages = 0;
        // Wages below one minor unit, in minor units x seconds.
        OLO_SERIALIZE(Skip)
        u64 WageRemainder = 0;
        OLO_SERIALIZE(Skip)
        i64 WagesToday = 0;

        // ── Derived (rebuilt on demand, never saved or digested) ─────────────

        OLO_SERIALIZE(Skip)
        mutable SkiSchool::Desk Roster;

        // Changes with the state above: whether the views publish again.
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;
        OLO_SERIALIZE(Skip)
        u64 PublishedRevision = ~0ull;
        OLO_SERIALIZE(Skip)
        u64 PublishedNow = ~0ull;
        OLO_SERIALIZE(Skip)
        u64 PublishedConstruction = ~0ull;
        OLO_SERIALIZE(Skip)
        u64 PublishedContent = ~0ull;

        // Seconds paid instructors have worked, all together, and everything guests have
        // paid for lessons: the audit's counts, like KestrelLiftsComponent::OperatorSeconds.
        // Neither saved nor digested.
        OLO_SERIALIZE(Skip)
        u64 PaidSeconds = 0;
        OLO_SERIALIZE(Skip)
        i64 LessonTakings = 0;

        // Whether a refusal was already logged. Not state.
        OLO_SERIALIZE(Skip)
        bool IncomeErrorReported = false;
        OLO_SERIALIZE(Skip)
        bool WageErrorReported = false;
        OLO_SERIALIZE(Skip)
        bool ViewErrorReported = false;
    };
} // namespace Kestrel
