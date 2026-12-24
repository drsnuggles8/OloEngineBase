#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelSkiSchoolLab.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Scene/Scene.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <string>

namespace Kestrel::SkiSchoolLab
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;

        constexpr u32 kBins = 10; // of 100 skill points each

        // How a group of guests skis: its size, mean skill, spread and how many may
        // ski each class of run at most (Guests::TierOf).
        struct Distribution
        {
            u64 Count = 0;
            u64 Sum = 0;
            std::array<u64, kBins> Bins{};
            std::array<u64, 3> Tiers{};

            void Add(u32 skill)
            {
                ++Count;
                Sum += skill;
                ++Bins[std::min(skill / 100, kBins - 1)];
                ++Tiers[Guests::TierOf(skill) - 1];
            }

            [[nodiscard]] Json Describe() const
            {
                return { { "guests", Count },
                         { "mean_skill", Count > 0 ? static_cast<f64>(Sum) / static_cast<f64>(Count) : 0.0 },
                         { "by_100_points", Bins },
                         { "blue_only", Tiers[0] },
                         { "up_to_red", Tiers[1] },
                         { "up_to_black", Tiers[2] } };
            }
        };

        Json Verdict(bool holds, std::string problem)
        {
            return holds ? Json(true) : Json(std::move(problem));
        }
    } // namespace

    void Observe(const Scene& scene, Json& metrics)
    {
        const auto* guests = Guests::Find(scene);
        const auto* office = SkiSchool::Find(scene);
        const auto* clock = Clock::Find(scene);
        if (!guests || !office || !clock)
            return;
        // The classes never hold more than their places, at any step.
        for (const SkiSchool::School& school : SkiSchool::SchoolsOf(scene))
        {
            const auto& rules = SkiSchool::DeskOf(scene, *office).Rules;
            if (rules && school.Today.Learning > school.Instructors * rules->Group)
                metrics["ski_school_overfull"] = std::format("school {} teaches {} pupils with {} instructors", school.Id, school.Today.Learning, school.Instructors);
        }
        auto& series = metrics["skill_by_hour"];
        if (series.is_null())
            series = Json::object();
        const std::string key = std::format("{:02}:00", clock->State.Now / 3'600 % 24);
        if (series.contains(key))
            return;
        Distribution now;
        Distribution untaught;
        for (const Guests::Guest& guest : guests->Present)
        {
            if (guest.Act == Guests::Activity::Departed)
                continue;
            now.Add(guest.Skill);
            const auto* pupil = SkiSchool::FindPupil(*office, guest.Id);
            untaught.Add(guest.Skill - (pupil && pupil->State == SkiSchool::Lesson::Learned ? pupil->Gain : 0u));
        }
        Json row = now.Describe();
        row["in_class"] = Guests::CensusOf(*guests).Learning;
        // The same guests had nobody had a lesson.
        row["mean_skill_untaught"] = untaught.Describe().at("mean_skill");
        series[key] = std::move(row);
    }

    void Inspect(const Scene& scene, const Json& config, Json& metrics, Json& invariants)
    {
        const auto* guests = Guests::Find(scene);
        const auto* office = SkiSchool::Find(scene);
        const auto* clock = Clock::Find(scene);
        const auto* ledger = Ledger::Find(scene);
        const auto* book = ledger ? Ledger::FindBook(*ledger, Construction::kBook) : nullptr;
        if (!guests || !office || !clock || !book)
        {
            invariants["ski_school_present"] = "the fixture has no guests, ski school, clock or book";
            return;
        }
        const auto& desk = SkiSchool::DeskOf(scene, *office);
        if (!desk.Rules)
        {
            invariants["ski_school_present"] = "the content has no ski school rules";
            return;
        }
        const u32 asked = config.at("schools").get<u32>();
        const bool teaching = asked > 0 && config.at("instructors").get<u32>() > 0;
        invariants["ski_school_present"] = Verdict(static_cast<u32>(desk.Schools.Num()) == asked && std::ranges::all_of(desk.Schools, &SkiSchool::School::Open),
                                                   std::format("{} schools stand, {} were asked for", desk.Schools.Num(), asked));

        Distribution before, after;
        std::array<u64, 3> takers{}; // by ability band at arrival
        i64 paid = 0;
        u32 noPlace = 0;
        std::string unbounded;
        for (const SkiSchool::Pupil& pupil : office->Pupils)
        {
            if (pupil.State == SkiSchool::Lesson::NoPlace)
            {
                ++noPlace;
                continue;
            }
            paid += pupil.Paid;
            ++takers[static_cast<u32>(Guests::LiftSkillOf(pupil.SkillBefore))];
            before.Add(pupil.SkillBefore);
            after.Add(static_cast<u32>(pupil.SkillBefore) + (pupil.State == SkiSchool::Lesson::Learned ? pupil.Gain : 0u));
            if (unbounded.empty() && (pupil.Gain > desk.Rules->MaxGain || static_cast<u32>(pupil.SkillBefore) + pupil.Gain > desk.Rules->SkillCeiling))
                unbounded = std::format("guest {} went from {} by {}", pupil.Guest, pupil.SkillBefore, pupil.Gain);
        }
        invariants["lesson_gain_bounded"] = Verdict(unbounded.empty(), unbounded);
        invariants["classes_fit"] = metrics.contains("ski_school_overfull") ? metrics.at("ski_school_overfull") : Json(true);
        invariants["lessons_taken"] = Verdict((before.Count > 0) == teaching, std::format("{} lessons at {} schools", before.Count, asked));

        const i64 income = Ledger::Balance(*book, Ledger::Account::SkiSchool);
        const i64 wages = Ledger::Balance(*book, Ledger::Account::Wages);
        if (clock->State.Now < kSecondsPerDay)
        {
            invariants["lesson_income_posted"] = Verdict(office->UnpostedIncome == 0 && income == paid,
                                                         std::format("pupils paid {}, the ledger holds {}, {} owed", paid, income, office->UnpostedIncome));
            // Every instructor for every second the lifts were open so far, and nobody
            // else: the lab's lifts use the test staffing.
            u64 instructors = 0;
            for (const SkiSchool::School& school : desk.Schools)
                instructors += school.Staffed() ? school.Instructors : 0;
            const u64 open = Calendar::PhaseSecondsBetween(0, clock->State.Now, Clock::ConfigOf(*clock)).LiftsOpen;
            const i64 owed = static_cast<i64>(instructors * static_cast<u64>(desk.Rules->HourlyWage) * open / 3'600);
            invariants["instructors_paid"] = Verdict(office->UnpostedWages == 0 && wages == owed,
                                                     std::format("{} instructors earned {}, the ledger holds {}, {} owed", instructors, owed, wages, office->UnpostedWages));
        }

        const auto share = [](u64 part, u64 whole)
        { return whole > 0 ? 100.0 * static_cast<f64>(part) / static_cast<f64>(whole) : 0.0; };
        metrics["ski_school"] = {
            { "schools", desk.Schools.Num() },
            { "lesson_price_minor", SkiSchool::PriceOf(*office, *desk.Rules) },
            { "lessons", before.Count },
            { "learned", desk.Today.Learned },
            { "no_place", noPlace },
            { "uptake_percent", share(before.Count, guests->ArrivedToday) },
            { "takers_beginner", takers[0] },
            { "takers_intermediate", takers[1] },
            { "takers_expert", takers[2] },
            { "average_gain", desk.Today.Learned > 0 ? static_cast<f64>(desk.Today.Gained) / desk.Today.Learned : 0.0 },
            { "promoted", desk.Today.Promoted },
            { "income_minor", income },
            { "wages_minor", wages },
            { "pupils_before", before.Describe() },
            { "pupils_after", after.Describe() },
        };
    }
} // namespace Kestrel::SkiSchoolLab
