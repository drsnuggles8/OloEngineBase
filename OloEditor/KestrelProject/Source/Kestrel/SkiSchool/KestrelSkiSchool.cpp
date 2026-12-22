#include "OloEnginePCH.h"

#include "Kestrel/SkiSchool/KestrelSkiSchool.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::SkiSchool
{
    using namespace OloEngine;

    namespace
    {
        using Component = KestrelSkiSchoolComponent;
        using Verdict = GameCommandVerdict;

        // 1: price, staffing, today's pupils, unposted money (#1859).
        constexpr u32 kSaveVersion = 1;
        constexpr u32 kStaffingBytes = 8 + 4;
        constexpr u32 kPupilBytes = 3 * 8 + 3 * 2 + 1;
        // As many schools as a save may hold staffing for.
        constexpr u32 kMaxSchools = 4'096;
        constexpr u64 kSecondsPerHour = 3'600;
        // Any school the content allows, working around the clock for a month the
        // ledger could not close.
        constexpr i64 kMaxUnpostedWages = Content::kMaxOperatorWage * kMaxInstructors * i64{ kMaxSchools } * 24 * 31;
        constexpr i64 kMaxUnpostedIncome = kMaxLessonPrice * i64{ Guests::kMaxGuests } * 31;
        static_assert(kMaxUnpostedWages <= std::numeric_limits<i64>::max() / 4 && kMaxUnpostedIncome <= std::numeric_limits<i64>::max() / 4);

        Component* FindWritable(Scene& scene)
        {
            return const_cast<Component*>(Find(std::as_const(scene)));
        }

        std::optional<Terms> ReadTerms(const ContentDatabase* content)
        {
            if (!content)
                return std::nullopt;
            const auto models = content->GetDefinitions(Content::kSkiSchoolModel);
            if (models.IsEmpty())
                return std::nullopt;
            const ContentDefinition& model = *models[0];
            const auto integer = [&](std::string_view field)
            { return model.GetInteger(field).value(); };
            Terms terms;
            terms.DefaultPrice = integer("DefaultLessonPrice");
            terms.Worth = integer("LessonWorth");
            terms.HourlyWage = integer("InstructorHourlyWage");
            terms.Group = static_cast<u32>(integer("GroupSize"));
            terms.MaxInstructors = static_cast<u32>(integer("MaxInstructors"));
            terms.DefaultInstructors = std::min(static_cast<u32>(integer("DefaultInstructors")), terms.MaxInstructors);
            terms.Seconds = static_cast<u32>(integer("LessonMinutes")) * 60;
            terms.MaxGain = static_cast<u32>(integer("MaxSkillGain"));
            terms.SkillCeiling = static_cast<u32>(integer("SkillCeiling"));
            terms.PoorSnowPercent = static_cast<u32>(integer("PoorSnowGainPercent"));
            terms.MoodGain = static_cast<u32>(integer("MoodGain"));
            return terms;
        }

        u32 PlacesOf(const School& school, const Terms& terms)
        {
            return school.Staffed() ? std::min(school.Instructors * terms.Group, kMaxPlaces) : 0;
        }

        bool Promotes(const Pupil& pupil)
        {
            return Guests::TierOf(pupil.SkillBefore) < Guests::TierOf(static_cast<u32>(pupil.SkillBefore) + pupil.Gain);
        }

        // Adds a pupil to a tally, or takes it out again.
        void Count(Tally& tally, const Pupil& pupil, bool add)
        {
            const auto step = [add](auto& value, auto by)
            {
                value = add ? value + by : value - by;
            };
            if (pupil.State == Lesson::NoPlace)
            {
                step(tally.NoPlace, 1u);
                return;
            }
            step(tally.Lessons, 1u);
            step(tally.Income, pupil.Paid);
            if (pupil.State == Lesson::Learning)
            {
                step(tally.Learning, 1u);
                return;
            }
            step(tally.Learned, 1u);
            step(tally.Gained, static_cast<u64>(pupil.Gain));
            step(tally.Promoted, Promotes(pupil) ? 1u : 0u);
        }

        School* FindSchool(Desk& desk, u64 id)
        {
            const auto at = std::lower_bound(desk.Schools.begin(), desk.Schools.end(), id, [](const School& school, u64 key)
                                             { return school.Id < key; });
            return at != desk.Schools.end() && at->Id == id ? &*at : nullptr;
        }

        void SetTaken(School& school, u32 place, bool taken)
        {
            const u64 bit = 1ull << (place % 64);
            u64& word = school.Taken[place / 64];
            word = taken ? word | bit : word & ~bit;
        }

        // The lowest free place of the first `places`, or `places` when all are taken.
        u32 FreePlace(const School& school, u32 places)
        {
            for (u32 word = 0; word * 64 < places; ++word)
            {
                if (const u32 place = word * 64 + static_cast<u32>(std::countr_one(school.Taken[word])); place < (word + 1) * 64)
                    return std::min(place, places);
            }
            return places;
        }

        // One pupil's effect on every figure kept beside the pupils.
        void Count(Desk& desk, const Pupil& pupil, bool add)
        {
            Count(desk.Today, pupil, add);
            // A demolished school's pupils stay in the resort's figures only.
            School* school = FindSchool(desk, pupil.School);
            if (!school)
                return;
            Count(school->Today, pupil, add);
            if (pupil.State == Lesson::Learning)
                SetTaken(*school, pupil.Place, add);
        }

        Pupil* FindWritablePupil(Component& office, u64 guest)
        {
            return const_cast<Pupil*>(FindPupil(office, guest));
        }

        // The pupil's record, a new one in guest order when it has none.
        Pupil& PupilFor(Component& office, u64 guest)
        {
            const auto at = std::lower_bound(office.Pupils.begin(), office.Pupils.end(), guest, [](const Pupil& pupil, u64 key)
                                             { return pupil.Guest < key; });
            const i32 index = static_cast<i32>(at - office.Pupils.begin());
            if (at == office.Pupils.end() || at->Guest != guest)
            {
                Pupil pupil;
                pupil.Guest = guest;
                office.Pupils.Insert(pupil, index);
            }
            return office.Pupils[index];
        }

        // The snow at the school, sampled where its classes meet. A world without a
        // snowpack (a flat headless network) counts as packed snow, as for a run.
        Snow::Quality SnowAt(const Scene& scene, const School& school)
        {
            const Snow::Field* field = Snow::Find(scene);
            const KestrelWeatherComponent* weather = Weather::Find(scene);
            if (!field || !weather || !weather->Microclimate)
                return Snow::Quality::Packed;
            const auto uv = Weather::TerrainUV(*weather->Microclimate, { school.Center.x, school.Center.z });
            if (!uv)
                return Snow::Quality::Packed;
            const auto cell = [](f32 fraction)
            { return std::min(static_cast<i32>(fraction * Snow::kResolution), Snow::kResolution - 1); };
            const i32 index = field->Grid.Index(cell(uv->x), cell(uv->y));
            return Snow::Classify(field->Grid[index].Snow, field->Wear[index]);
        }

        // ── Money ───────────────────────────────────────────────────────────

        bool HasArrears(const Component& office)
        {
            return office.UnpostedIncome > 0 || office.UnpostedWages > 0;
        }

        // Posts what is owed; a refusal keeps it owed and is said once.
        void PostOwed(Scene& scene, Component& office, Ledger::LedgerMonth month)
        {
            auto* ledger = Ledger::Find(scene);
            const auto post = [&](i64& owed, bool& reported, std::string_view what, auto&& record)
            {
                if (owed <= 0)
                    return false;
                const auto error = ledger ? record(owed) : Ledger::PostingError::UnknownBook;
                if (error == Ledger::PostingError::None)
                {
                    owed = 0;
                    reported = false;
                    return true;
                }
                if (!std::exchange(reported, true))
                    OLO_ERROR("[Kestrel.SkiSchool] The ledger refused the ski school's {} ({}): {} minor units stay owed and are retried every tick.",
                              what, Ledger::Describe(error), owed);
                return false;
            };
            const bool paid = post(office.UnpostedIncome, office.IncomeErrorReported, "lesson income", [&](i64 amount)
                                   { return Ledger::RecordRevenue(*ledger, Construction::kBook, month, Ledger::RevenueCategory::SkiSchool, amount); });
            (void)post(office.UnpostedWages, office.WageErrorReported, "wages", [&](i64 amount)
                       { return Ledger::RecordExpense(*ledger, Construction::kBook, month, Ledger::ExpenseCategory::Wages, amount); });
            if (paid)
                Economy::RefreshDistressRecovery(scene);
        }

        // ── The clock listener ──────────────────────────────────────────────

        u64 NextTick(const Scene& scene, const CalendarConfig& config, const ClockState&, u64 from)
        {
            const Component* office = Find(scene);
            if (!office)
                return Clock::kNever;
            if (HasArrears(*office))
                return from;
            if (!std::ranges::any_of(DeskOf(scene, *office).Schools, &School::Staffed))
                return Clock::kNever;
            // A tick that holds any open second pays for it: hours need not lie on the tick grid.
            if (Calendar::PhaseSecondsBetween(from, from + config.TickSeconds, config).LiftsOpen > 0)
                return from;
            const u64 day = from - from % kSecondsPerDay;
            const u64 opening = from <= day + config.LiftsOpenSecond ? day + config.LiftsOpenSecond
                                                                     : day + kSecondsPerDay + config.LiftsOpenSecond;
            return std::max(from, opening - opening % config.TickSeconds);
        }

        void Tick(Scene& scene, const CalendarConfig& config, ClockState&, u64 start, u32 seconds)
        {
            const auto tick = OloEngine::ScopedHeadlessProfiler::Zone("SkiSchool::Tick");
            Component* office = FindWritable(scene);
            if (!office)
                return;
            const Desk& desk = DeskOf(scene, *office);
            if (desk.Rules)
            {
                // Hired by the hour, not by the pupil: an empty class costs the same.
                u64 instructors = 0;
                for (const School& school : desk.Schools)
                    instructors += school.Staffed() ? school.Instructors : 0;
                const u64 open = Calendar::PhaseSecondsBetween(start, start + seconds, config).LiftsOpen;
                const u64 owed = instructors * static_cast<u64>(desk.Rules->HourlyWage) * open + office->WageRemainder;
                office->WageRemainder = owed % kSecondsPerHour;
                const i64 wages = static_cast<i64>(owed / kSecondsPerHour);
                office->UnpostedWages += wages;
                office->WagesToday += wages;
            }
            const CalendarDate date = Calendar::DateOf(start, config);
            PostOwed(scene, *office, { date.Year, date.Month });
            ++office->Revision;
        }

        void OnEvent(Scene& scene, const CalendarConfig&, ClockState&, const ClockEvent& event)
        {
            if (event.Class != ClockEventClass::Day || event.Sequence != 0)
                return;
            // After the guests' own midnight: every day visitor has left.
            Component* office = FindWritable(scene);
            if (!office || (office->Pupils.IsEmpty() && office->WagesToday == 0))
                return;
            office->Pupils.Reset();
            office->WagesToday = 0;
            office->Roster.Valid = false;
            ++office->Revision;
        }

        // ── Commands ────────────────────────────────────────────────────────

        Verdict ValidatePrice(const Scene&, const SetLessonPriceCommand& command)
        {
            return command.Price >= 0 && command.Price <= kMaxLessonPrice
                       ? Verdict::Accept()
                       : Verdict::Refuse(std::format("A lesson costs 0 to {} minor units.", kMaxLessonPrice));
        }

        Verdict ApplyPrice(Scene& scene, const SetLessonPriceCommand& command)
        {
            if (auto verdict = ValidatePrice(scene, command); !verdict.Accepted)
                return verdict;
            Component& office = Ensure(scene);
            office.HasPrice = true;
            office.LessonPrice = command.Price;
            ++office.Revision;
            return Verdict::Accept();
        }

        Verdict ValidateInstructors(const Scene& scene, const SetInstructorsCommand& command)
        {
            const auto terms = ReadTerms(Content::ForScene(scene).Raw());
            if (!terms)
                return Verdict::Refuse("This world's content has no ski school rules.");
            const auto schools = SchoolsOf(scene);
            const auto school = std::ranges::find(schools, command.Building, &School::Id);
            if (school == schools.end())
                return Verdict::Refuse("There is no ski school with that ID.");
            if (command.Reserved != 0 || command.Instructors > terms->MaxInstructors)
                return Verdict::Refuse(std::format("A ski school has 0 to {} instructors.", terms->MaxInstructors));
            return Verdict::Accept();
        }

        Verdict ApplyInstructors(Scene& scene, const SetInstructorsCommand& command)
        {
            if (auto verdict = ValidateInstructors(scene, command); !verdict.Accepted)
                return verdict;
            Component& office = Ensure(scene);
            // Records keep an undone building while a redo can bring it back, and so
            // does this list; one that is gone for good is dropped here.
            const auto* site = Construction::Find(scene);
            office.Staff.RemoveAll([&](const Staffing& row)
                                   { return !std::ranges::any_of(site->Records, [&](const Construction::Record& record)
                                                                 { return record.Id == row.Building; }); });
            const auto at = std::lower_bound(office.Staff.begin(), office.Staff.end(), command.Building, [](const Staffing& row, u64 key)
                                             { return row.Building < key; });
            if (at != office.Staff.end() && at->Building == command.Building)
                at->Instructors = command.Instructors;
            else
                office.Staff.Insert(Staffing{ command.Building, command.Instructors }, static_cast<i32>(at - office.Staff.begin()));
            office.Roster.Valid = false;
            ++office.Revision;
            return Verdict::Accept();
        }

        // ── Save ────────────────────────────────────────────────────────────

        // Why a loaded block could not have been written by this module, or empty.
        std::string CheckLoaded(const Component& office)
        {
            if (office.LessonPrice < 0 || office.LessonPrice > kMaxLessonPrice || (!office.HasPrice && office.LessonPrice != 0))
                return "the lesson price is out of range";
            if (office.UnpostedIncome < 0 || office.UnpostedIncome > kMaxUnpostedIncome || office.UnpostedWages < 0 ||
                office.UnpostedWages > kMaxUnpostedWages || office.WageRemainder >= kSecondsPerHour || office.WagesToday < 0 ||
                office.WagesToday > kMaxUnpostedWages)
                return "the money owed is out of range";
            for (i32 i = 0; i < office.Staff.Num(); ++i)
            {
                const Staffing& row = office.Staff[i];
                if (row.Building == 0 || row.Instructors > kMaxInstructors || (i > 0 && office.Staff[i - 1].Building >= row.Building))
                    return std::format("staffing {} is out of order or range", i);
            }
            std::vector<std::pair<u64, u32>> held; // school, place
            for (i32 i = 0; i < office.Pupils.Num(); ++i)
            {
                const Pupil& pupil = office.Pupils[i];
                if ((pupil.Guest & Lifts::kGuestRiderBit) == 0 || (i > 0 && office.Pupils[i - 1].Guest >= pupil.Guest))
                    return std::format("pupil {} is not a guest of this world, or out of order", i);
                if (pupil.School == 0 || static_cast<u8>(pupil.State) > static_cast<u8>(Lesson::NoPlace) || pupil.Paid < 0 ||
                    pupil.Paid > kMaxLessonPrice || static_cast<u32>(pupil.SkillBefore) + pupil.Gain > 1'000 || pupil.Place >= kMaxPlaces)
                    return std::format("pupil {} is out of range", i);
                if (pupil.State == Lesson::NoPlace && (pupil.Paid != 0 || pupil.Gain != 0 || pupil.Place != 0))
                    return std::format("pupil {} was turned away and learned", i);
                if (pupil.State == Lesson::Learning)
                    held.emplace_back(pupil.School, pupil.Place);
            }
            std::ranges::sort(held);
            if (std::ranges::adjacent_find(held) != held.end())
                return "two pupils hold one place";
            return {};
        }

        void SerializeSave(FArchive& ar, Component& office)
        {
            const auto refuse = [&](std::string_view why)
            {
                OLO_ERROR("[Kestrel.SkiSchool] The save's ski school block cannot be read ({}); the load is refused.", why);
                office = {};
                ar.SetError();
            };
            u32 version = kSaveVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveVersion)
            {
                refuse(std::format("it is format {}, this build reads format {}", version, kSaveVersion));
                return;
            }
            u8 priced = office.HasPrice ? 1 : 0;
            u32 staff = static_cast<u32>(office.Staff.Num());
            u32 pupils = static_cast<u32>(office.Pupils.Num());
            ar << priced << office.LessonPrice << office.UnpostedIncome << office.UnpostedWages << office.WageRemainder << office.WagesToday;
            ar << staff << pupils;
            if (ar.IsLoading())
            {
                if (ar.IsError() || priced > 1 || staff > kMaxSchools || pupils > Guests::kMaxGuests ||
                    !CountFitsRemainingBytes(ar, static_cast<u64>(staff) * kStaffingBytes + static_cast<u64>(pupils) * kPupilBytes))
                {
                    refuse("it is truncated or a count is out of range");
                    return;
                }
                office.HasPrice = priced != 0;
                office.Staff.Reset();
                office.Staff.SetNum(static_cast<i32>(staff));
                office.Pupils.Reset();
                office.Pupils.SetNum(static_cast<i32>(pupils));
            }
            for (Staffing& row : office.Staff)
                ar << row.Building << row.Instructors;
            for (Pupil& pupil : office.Pupils)
            {
                u8 state = static_cast<u8>(pupil.State);
                ar << pupil.Guest << pupil.School << pupil.Paid << pupil.SkillBefore << pupil.Gain << pupil.Place << state;
                pupil.State = static_cast<Lesson>(state);
            }
            if (!ar.IsLoading())
                return;
            if (ar.IsError())
            {
                refuse("it is truncated");
                return;
            }
            if (const std::string problem = CheckLoaded(office); !problem.empty())
            {
                refuse(problem);
                return;
            }
            office.Roster = {};
            ++office.Revision;
        }

        // ── Views ───────────────────────────────────────────────────────────

        void Publish(Scene& scene, Timestep)
        {
            Component* office = FindWritable(scene);
            if (!office)
                return;
            auto& views = scene.GetGameState().Views;
            const Desk& desk = DeskOf(scene, *office);
            // A school's status follows the hour and the snow; with no school standing
            // the clock changes nothing here.
            const u64 now = desk.Schools.IsEmpty() ? 0 : Clock::Now(scene);
            if (office->PublishedRevision == office->Revision && office->PublishedNow == now && office->PublishedConstruction == desk.Construction &&
                office->PublishedContent == desk.Content && views.GetVersion(kView) != 0)
                return;
            auto row = views.BeginPublish(kView, desk.Rules ? 1u : 0u);
            auto rows = views.BeginPublish(kSchoolsView, desk.Rules ? static_cast<u32>(desk.Schools.Num()) : 0u);
            if (!row.IsValid() || !rows.IsValid())
            {
                if (!std::exchange(office->ViewErrorReported, true))
                    OLO_ERROR("[Kestrel.SkiSchool] The active module does not declare the {} views; ski schools cannot be shown.", kView);
                return;
            }
            office->PublishedRevision = office->Revision;
            office->PublishedNow = now;
            office->PublishedConstruction = desk.Construction;
            office->PublishedContent = desk.Content;
            if (!desk.Rules)
                return;
            const Terms& terms = *desk.Rules;
            row.Column<i64>("LessonPrice")[0] = PriceOf(*office, terms);
            row.Column<i64>("DefaultPrice")[0] = terms.DefaultPrice;
            row.Column<i64>("HourlyWage")[0] = terms.HourlyWage;
            row.Column<u32>("LessonMinutes")[0] = terms.Seconds / 60;
            row.Column<u32>("GroupSize")[0] = terms.Group;
            row.Column<u32>("MaxInstructors")[0] = terms.MaxInstructors;
            row.Column<u32>("SkillCeiling")[0] = terms.SkillCeiling;
            row.Column<u32>("Learning")[0] = desk.Today.Learning;
            row.Column<u32>("LessonsToday")[0] = desk.Today.Lessons;
            row.Column<u32>("LearnedToday")[0] = desk.Today.Learned;
            row.Column<u32>("NoPlaceToday")[0] = desk.Today.NoPlace;
            row.Column<u32>("PromotedToday")[0] = desk.Today.Promoted;
            row.Column<u32>("AverageGain")[0] = desk.Today.Learned > 0 ? static_cast<u32>(desk.Today.Gained / desk.Today.Learned) : 0;
            row.Column<i64>("IncomeToday")[0] = desk.Today.Income;
            row.Column<i64>("WagesToday")[0] = office->WagesToday;
            row.Column<i64>("UnpostedIncome")[0] = office->UnpostedIncome;
            row.Column<i64>("UnpostedWages")[0] = office->UnpostedWages;
            for (i32 i = 0; i < desk.Schools.Num(); ++i)
            {
                const School& school = desk.Schools[i];
                rows.Column<u64>("Id")[i] = school.Id;
                rows.Column<u32>("State")[i] = static_cast<u32>(StatusAt(scene, school, now));
                rows.Column<u32>("Instructors")[i] = school.Instructors;
                rows.Column<u32>("Places")[i] = std::min(school.Instructors * terms.Group, kMaxPlaces);
                rows.Column<u32>("Learning")[i] = school.Today.Learning;
                rows.Column<u32>("LessonsToday")[i] = school.Today.Lessons;
                rows.Column<u32>("NoPlaceToday")[i] = school.Today.NoPlace;
                rows.Column<u32>("PromotedToday")[i] = school.Today.Promoted;
                rows.Column<i64>("IncomeToday")[i] = school.Today.Income;
            }
        }
    } // namespace

    // ── Rules ───────────────────────────────────────────────────────────────

    i64 WorthOf(const Terms& terms, u32 skill, i32 challenge)
    {
        if (skill >= terms.SkillCeiling)
            return 0;
        // 0 for the guest who most wants an easy day, twice the spread for the one
        // who most wants harder runs than it can ski.
        constexpr i64 kSpread = Guests::Tuning::kChallengeSpread;
        const i64 want = std::clamp<i64>(challenge + kSpread, 0, 2 * kSpread);
        return terms.Worth * want / (2 * kSpread) * (terms.SkillCeiling - skill) / terms.SkillCeiling;
    }

    u32 GainOf(const Terms& terms, u32 skill, Snow::Quality snow)
    {
        if (skill >= terms.SkillCeiling || snow == Snow::Quality::Bare)
            return 0;
        const u32 percent = snow == Snow::Quality::Powder || snow == Snow::Quality::Packed ? 100 : terms.PoorSnowPercent;
        const u32 room = terms.SkillCeiling - skill;
        return std::min(room, terms.MaxGain * room / terms.SkillCeiling * percent / 100);
    }

    // ── Queries ─────────────────────────────────────────────────────────────

    const KestrelSkiSchoolComponent* Find(const Scene& scene)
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

    KestrelSkiSchoolComponent& Ensure(Scene& scene)
    {
        if (Component* existing = FindWritable(scene))
            return *existing;
        return Simulation::WorldEntity(scene).AddComponent<Component>();
    }

    const Desk& DeskOf(const Scene& scene, const KestrelSkiSchoolComponent& office)
    {
        Desk& desk = office.Roster;
        const auto* site = Construction::Find(scene);
        const auto content = Content::ForScene(scene);
        const u64 construction = site ? site->Revision : 0;
        const u64 fingerprint = content ? content->GetFingerprint().Value : 0;
        if (desk.Valid && desk.Construction == construction && desk.Content == fingerprint)
            return desk;
        desk = { .Valid = true, .Construction = construction, .Content = fingerprint, .Rules = ReadTerms(content.Raw()), .Schools = {}, .Today = {} };
        if (site && desk.Rules)
        {
            for (const Construction::Record& record : site->Records)
            {
                if (!record.Present || record.Kind != Construction::Kind::Building || record.Definition.ToView() != kBuilding)
                    continue;
                School school;
                school.Id = record.Id;
                school.Center = record.Center;
                school.Size = record.Size;
                const auto staff = std::ranges::find(office.Staff, record.Id, &Staffing::Building);
                school.Instructors = std::min(staff != office.Staff.end() ? staff->Instructors : desk.Rules->DefaultInstructors, desk.Rules->MaxInstructors);
                const auto gate = Construction::QueryAvailability(scene, record.Id);
                school.Open = gate && gate->AllowsPassengerRevenue();
                desk.Schools.Add(school);
            }
        }
        for (const Pupil& pupil : office.Pupils)
            Count(desk, pupil, true);
        return desk;
    }

    std::span<const School> SchoolsOf(const Scene& scene)
    {
        const Component* office = Find(scene);
        if (!office)
            return {};
        const auto& schools = DeskOf(scene, *office).Schools;
        return { schools.GetData(), static_cast<sizet>(schools.Num()) };
    }

    i64 PriceOf(const KestrelSkiSchoolComponent& office, const Terms& terms)
    {
        return office.HasPrice ? office.LessonPrice : terms.DefaultPrice;
    }

    Status StatusAt(const Scene& scene, const School& school, u64 at)
    {
        if (!school.Open)
            return Status::NotOpen;
        if (school.Instructors == 0)
            return Status::NoInstructors;
        const auto* clock = Clock::Find(scene);
        if (Calendar::PhaseAt(at, clock ? Clock::ConfigOf(*clock) : CalendarConfig{}) != OperatingPhase::LiftsOpen)
            return Status::AfterHours;
        return SnowAt(scene, school) == Snow::Quality::Bare ? Status::NoSnow : Status::Teaching;
    }

    const Pupil* FindPupil(const KestrelSkiSchoolComponent& office, u64 guest)
    {
        const auto at = std::lower_bound(office.Pupils.begin(), office.Pupils.end(), guest, [](const Pupil& pupil, u64 key)
                                         { return pupil.Guest < key; });
        return at != office.Pupils.end() && at->Guest == guest ? &*at : nullptr;
    }

    // ── The guests' side ────────────────────────────────────────────────────

    bool Wants(const Scene& scene, const KestrelSkiSchoolComponent& office, const Guests::Guest& guest)
    {
        const Desk& desk = DeskOf(scene, office);
        if (!desk.Rules)
            return false;
        const i64 price = PriceOf(office, *desk.Rules);
        // A free lesson is still only for a guest who gets something out of it.
        const i64 worth = WorthOf(*desk.Rules, guest.Skill, guest.Challenge);
        if (worth <= 0 || price > worth || price > guest.Budget)
            return false;
        const Pupil* pupil = FindPupil(office, guest.Id);
        return !pupil || pupil->State == Lesson::NoPlace;
    }

    Answer Book(Scene& scene, KestrelSkiSchoolComponent& office, Guests::Guest& guest, u64 id, u64 at)
    {
        (void)DeskOf(scene, office);
        Desk& desk = office.Roster;
        School* school = FindSchool(desk, id);
        if (!school || !desk.Rules || StatusAt(scene, *school, at) != Status::Teaching)
            return Answer::Closed;
        const u32 places = PlacesOf(*school, *desk.Rules);
        const u32 place = FreePlace(*school, places);
        // Fewer instructors than classes in progress: those finish, and nobody joins.
        if (place >= places || school->Today.Learning >= places)
            return Answer::NoPlace;
        Pupil& pupil = PupilFor(office, guest.Id);
        if (pupil.State == Lesson::NoPlace)
            Count(desk, pupil, false);
        pupil = { .Guest = guest.Id,
                  .School = id,
                  .Paid = PriceOf(office, *desk.Rules),
                  .SkillBefore = guest.Skill,
                  .Gain = static_cast<u16>(GainOf(*desk.Rules, guest.Skill, SnowAt(scene, *school))),
                  .Place = static_cast<u16>(place),
                  .State = Lesson::Learning };
        guest.Budget -= pupil.Paid;
        office.UnpostedIncome += pupil.Paid;
        Count(desk, pupil, true);
        ++office.Revision;
        return Answer::Booked;
    }

    void TurnAway(const Scene& scene, KestrelSkiSchoolComponent& office, const Guests::Guest& guest, u64 school)
    {
        if (FindPupil(office, guest.Id))
            return;
        (void)DeskOf(scene, office);
        Pupil& pupil = PupilFor(office, guest.Id);
        pupil.School = school;
        pupil.SkillBefore = guest.Skill;
        pupil.State = Lesson::NoPlace;
        Count(office.Roster, pupil, true);
        ++office.Revision;
    }

    u32 Finish(const Scene& scene, KestrelSkiSchoolComponent& office, u64 guest)
    {
        Pupil* pupil = FindWritablePupil(office, guest);
        if (!pupil || pupil->State != Lesson::Learning)
        {
            // Only a save edited by hand gets here: the two blocks disagree.
            OLO_ERROR("[Kestrel.SkiSchool] Guest {} ends a lesson no ski school gave; it learns nothing.", guest & ~Lifts::kGuestRiderBit);
            return 0;
        }
        (void)DeskOf(scene, office);
        Count(office.Roster, *pupil, false);
        pupil->State = Lesson::Learned;
        Count(office.Roster, *pupil, true);
        ++office.Revision;
        return pupil->Gain;
    }

    // ── Module ──────────────────────────────────────────────────────────────

    bool SettleMonth(Scene& scene, i32 year, u32 month)
    {
        Component* office = FindWritable(scene);
        if (!office || !HasArrears(*office))
            return true;
        PostOwed(scene, *office, { year, month });
        ++office->Revision;
        return !HasArrears(*office);
    }

    void Digest(const Scene& scene, CanonicalHasher& hasher)
    {
        // A scene without the component digests as an empty one, which is what a
        // new world holds.
        const Component* found = Find(scene);
        const Component empty;
        const Component& office = found ? *found : empty;
        hasher.WriteU8(office.HasPrice ? 1 : 0);
        hasher.WriteI64(office.LessonPrice);
        hasher.WriteI64(office.UnpostedIncome);
        hasher.WriteI64(office.UnpostedWages);
        hasher.WriteU64(office.WageRemainder);
        hasher.WriteI64(office.WagesToday);
        hasher.WriteU64(static_cast<u64>(office.Staff.Num()));
        for (const Staffing& row : office.Staff)
        {
            hasher.WriteU64(row.Building);
            hasher.WriteU32(row.Instructors);
        }
        hasher.WriteU64(static_cast<u64>(office.Pupils.Num()));
        for (const Pupil& pupil : office.Pupils)
        {
            hasher.WriteU64(pupil.Guest);
            hasher.WriteU64(pupil.School);
            hasher.WriteI64(pupil.Paid);
            hasher.WriteU16(pupil.SkillBefore);
            hasher.WriteU16(pupil.Gain);
            hasher.WriteU16(pupil.Place);
            hasher.WriteU8(static_cast<u8>(pupil.State));
        }
    }

    Clock::SceneListener ClockListener()
    {
        // Posting writes the ledger's channel and refreshes the economy's: both are
        // declared on the clock system by their own listeners.
        static constexpr std::array writes{ kStateChannel };
        return {
            .Name = "SkiSchool",
            .Writes = writes,
            .RngDomains = {},
            .NextTick = &NextTick,
            .Tick = &Tick,
            .Event = &OnEvent,
        };
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Component>(&SerializeSave);
        registry.AddSystem(std::string(kPublishSystem), &Publish)
            .After(Ledger::kPublishSystem)
            .Reads(kStateChannel)
            .Reads(Clock::kClockChannel)
            .Writes("Kestrel.SkiSchoolView");
        registry.AddCommand<SetLessonPriceCommand>(std::string(kSetLessonPriceCommand), &ValidatePrice, &ApplyPrice);
        registry.AddCommand<SetInstructorsCommand>(std::string(kSetInstructorsCommand), &ValidateInstructors, &ApplyInstructors);
        registry.AddStateView({ std::string(kView),
                                { { "LessonPrice", GameViewColumnType::I64 },
                                  { "DefaultPrice", GameViewColumnType::I64 },
                                  { "HourlyWage", GameViewColumnType::I64 },
                                  { "LessonMinutes", GameViewColumnType::U32 },
                                  { "GroupSize", GameViewColumnType::U32 },
                                  { "MaxInstructors", GameViewColumnType::U32 },
                                  { "SkillCeiling", GameViewColumnType::U32 },
                                  { "Learning", GameViewColumnType::U32 },
                                  { "LessonsToday", GameViewColumnType::U32 },
                                  { "LearnedToday", GameViewColumnType::U32 },
                                  { "NoPlaceToday", GameViewColumnType::U32 },
                                  { "PromotedToday", GameViewColumnType::U32 },
                                  { "AverageGain", GameViewColumnType::U32 },
                                  { "IncomeToday", GameViewColumnType::I64 },
                                  { "WagesToday", GameViewColumnType::I64 },
                                  { "UnpostedIncome", GameViewColumnType::I64 },
                                  { "UnpostedWages", GameViewColumnType::I64 } } });
        registry.AddStateView({ std::string(kSchoolsView),
                                { { "Id", GameViewColumnType::U64 },
                                  { "State", GameViewColumnType::U32 },
                                  { "Instructors", GameViewColumnType::U32 },
                                  { "Places", GameViewColumnType::U32 },
                                  { "Learning", GameViewColumnType::U32 },
                                  { "LessonsToday", GameViewColumnType::U32 },
                                  { "NoPlaceToday", GameViewColumnType::U32 },
                                  { "PromotedToday", GameViewColumnType::U32 },
                                  { "IncomeToday", GameViewColumnType::I64 } } });
    }
} // namespace Kestrel::SkiSchool
