#include "OloEnginePCH.h"

#include "Kestrel/Reputation/KestrelReputation.h"

#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"

#include <algorithm>
#include <format>
#include <numeric>
#include <string>
#include <utility>

namespace Kestrel::Reputation
{
    using namespace OloEngine;

    namespace
    {
        using Component = KestrelReputationComponent;

        // 1: today's counts, the evidence, the guests rated and the day log (#1860).
        // 2: the cause PistesEarly (#2294).
        constexpr u32 kSaveVersion = 2;
        constexpr u32 kSaveWithoutPistesEarly = 1; // KESTREL saves 27 and 28, see kOldestSaveVersion
        static_assert(static_cast<u32>(Cause::PistesEarly) + 1 == kCauses, "format 1 is format 2 without the last cause");

        static_assert(std::accumulate(Tuning::kWeights.begin(), Tuning::kWeights.end(), 0u) == 100, "the weights are percent");
        static_assert(kMaxEvidence <= ~0ull / kPerMillion, "a share is worked out without overflow");
        static_assert(kMaxRatedDays > Tuning::kTrendDays);
        static_assert(Tuning::kPromptRescueSeconds < Tuning::kSlowRescueSeconds);
        static_assert(Tuning::kShortWaitSeconds < Tuning::kWorstWaitSeconds);
        // What one queue can add to Inputs::LongWaitSeconds.
        constexpr u64 kMostLongWait = Tuning::kWorstWaitSeconds - Tuning::kShortWaitSeconds;
        static_assert(kMaxDailyCount * kMostLongWait <= ~0ull / kPerMillion, "the share of the waits is worked out without overflow");

        constexpr sizet Index(auto value)
        {
            return static_cast<sizet>(value);
        }

        u64 BaseOf(const Evidence& memory, Cause cause)
        {
            return kRules[Index(cause)].Share == Base::Runs ? memory.Runs : memory.Guests;
        }

        // Whether the category has any evidence: one of its causes has a base.
        bool HasEvidence(const Evidence& memory, Category category)
        {
            for (u32 i = 0; i < kCauses; ++i)
            {
                if (kRules[i].Of == category && BaseOf(memory, static_cast<Cause>(i)) > 0)
                    return true;
            }
            return false;
        }

        Component* FindWritable(Scene& scene)
        {
            return const_cast<Component*>(Find(std::as_const(scene)));
        }

        // The rated day the panel compares with, or null.
        const RatedDay* Earlier(const Component& reputation, u32& days)
        {
            const i32 last = reputation.Days.Num() - 1;
            const i32 index = std::max(0, last - Tuning::kTrendDays);
            days = last > index ? static_cast<u32>(last - index) : 0;
            return days > 0 ? &reputation.Days[index] : nullptr;
        }

        i32 ChangeOf(u32 now, u32 before)
        {
            return now == kNoScore || before == kNoScore ? 0 : static_cast<i32>(now) - static_cast<i32>(before);
        }

        Overnight StillOut(const KestrelGuestsComponent& guests)
        {
            // On the run, or on the way out of the valley already (#2209).
            const auto injured = std::ranges::count_if(guests.Present, [](const Guests::Guest& guest)
                                                       { return guest.Act != Guests::Activity::Departed && (guest.Day.Injured != 0 || guest.Leaving == Guests::Departure::Injured); });
            return { Guests::CensusOf(guests).Present, static_cast<u64>(injured) };
        }

        // ── Save ────────────────────────────────────────────────────────────

        // Why a loaded reputation could not have been produced by this module, or empty.
        std::string CheckLoaded(const Component& reputation)
        {
            const Inputs& today = reputation.Today;
            const u64 poorSnow = today.BareRuns + today.IcyRuns + today.CrudRuns + today.SoftRuns;
            for (const u64 count : { today.Runs, today.BareRuns, today.IcyRuns, today.CrudRuns, today.SoftRuns, today.Waits })
            {
                if (count > kMaxDailyCount)
                    return "a count of today is out of range";
            }
            if (poorSnow > today.Runs || today.TooHardRuns > today.Runs || today.CrowdedRuns > today.Runs)
                return "today's counts do not fit each other";
            if (today.LongWaitSeconds > today.Waits * kMostLongWait)
                return "today's guests waited longer than their queues allow";
            if (reputation.Memory.Guests > kMaxEvidence || reputation.Memory.Runs > kMaxEvidence)
                return "the evidence is out of range";
            for (u32 i = 0; i < kCauses; ++i)
            {
                if (reputation.Memory.Causes[i] > BaseOf(reputation.Memory, static_cast<Cause>(i)))
                    return "a cause touched more than everyone";
            }
            // Fading never empties a base that a day has filled.
            if ((reputation.GuestsRated == 0) != (reputation.Memory.Guests == 0))
                return "the guests rated and the evidence disagree";
            u64 logged = 0;
            for (i32 i = 0; i < reputation.Days.Num(); ++i)
            {
                const RatedDay& day = reputation.Days[i];
                const bool scores = std::ranges::all_of(day.Scores, [](u32 score)
                                                        { return score <= kFullScore || score == kNoScore; });
                if (day.DayStart % kSecondsPerDay != 0 || (i > 0 && reputation.Days[i - 1].DayStart >= day.DayStart) ||
                    day.Guests == 0 || day.Guests > kMaxDailyCount || day.Rating > kFullScore || day.DayRating > kFullScore || !scores)
                    return "the day log is out of order or out of range";
                logged += day.Guests;
            }
            if (logged > reputation.GuestsRated)
                return "the day log has more guests than were rated";
            return {};
        }

        void SerializeSave(FArchive& ar, Component& reputation)
        {
            const auto refuse = [&](std::string_view why)
            {
                OLO_ERROR("[Kestrel.Reputation] The save's reputation cannot be read: {}. The load is refused rather than showing a "
                          "rating the resort did not earn: load a save made by this build, or start a new game.",
                          why);
                reputation = {};
                ar.SetError();
            };
            u32 version = kSaveVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveVersion && version != kSaveWithoutPistesEarly)
                return refuse(std::format("it is format {} and this build reads format {}", version, kSaveVersion));

            Inputs& today = reputation.Today;
            ar << today.Runs << today.BareRuns << today.IcyRuns << today.CrudRuns << today.SoftRuns << today.TooHardRuns << today.CrowdedRuns << today.Waits << today.LongWaitSeconds;
            ar << reputation.Memory.Guests << reputation.Memory.Runs;
            if (ar.IsLoading())
                reputation.Memory.Causes.back() = 0;
            for (u32 i = 0; i < kCauses - (version == kSaveWithoutPistesEarly ? 1 : 0); ++i)
                ar << reputation.Memory.Causes[i];
            ar << reputation.GuestsRated;
            u32 count = static_cast<u32>(reputation.Days.Num());
            ar << count;
            if (ar.IsLoading())
            {
                if (ar.IsError() || count > static_cast<u32>(kMaxRatedDays))
                    return refuse("it is truncated or its day log is too long");
                reputation.Days.SetNum(static_cast<i32>(count));
            }
            for (RatedDay& day : reputation.Days)
            {
                ar << day.DayStart << day.Guests << day.Rating << day.DayRating;
                for (u32& score : day.Scores)
                    ar << score;
            }
            if (!ar.IsLoading())
                return;
            if (ar.IsError())
                return refuse("it is truncated");
            if (const std::string problem = CheckLoaded(reputation); !problem.empty())
                return refuse(problem);
            ++reputation.Revision;
        }

        // ── Views ───────────────────────────────────────────────────────────

        bool PublishSummary(GameStateViewStore& views, const Component& reputation, const Assessment& now, const DayCounts& today, const Assessment& todayAlone)
        {
            auto row = views.BeginPublish(kView, 1);
            if (!row.IsValid())
                return false;
            const bool rated = IsRated(reputation);
            u32 days = 0;
            const RatedDay* before = rated ? Earlier(reputation, days) : nullptr;
            row.Column<u32>("Rated")[0] = rated ? 1u : 0u;
            row.Column<u32>("Rating")[0] = rated ? now.Rating : 0;
            row.Column<i32>("Change")[0] = before ? ChangeOf(now.Rating, before->Rating) : 0;
            row.Column<u32>("ChangeDays")[0] = days;
            row.Column<u64>("GuestsRated")[0] = reputation.GuestsRated;
            row.Column<u64>("GuestsNeeded")[0] = Tuning::kMinimumGuests;
            row.Column<u64>("GuestsToday")[0] = today.Guests;
            row.Column<u64>("RunsToday")[0] = today.Runs;
            row.Column<u32>("TodayKnown")[0] = todayAlone.Known ? 1u : 0u;
            row.Column<u32>("TodayRating")[0] = todayAlone.Rating;
            return true;
        }

        bool PublishCategories(GameStateViewStore& views, const Component& reputation, const Assessment& now, const Assessment& todayAlone)
        {
            auto rows = views.BeginPublish(kCategoriesView, kCategories);
            if (!rows.IsValid())
                return false;
            const bool rated = IsRated(reputation);
            u32 days = 0;
            const RatedDay* before = rated ? Earlier(reputation, days) : nullptr;
            const auto score = [](u32 value)
            { return value == kNoScore ? 0u : value; };
            const auto categories = rows.Column<u32>("Category");
            const auto weights = rows.Column<u32>("WeightPercent");
            const auto known = rows.Column<u32>("Known");
            const auto scores = rows.Column<u32>("Score");
            const auto changes = rows.Column<i32>("Change");
            const auto todayKnown = rows.Column<u32>("TodayKnown");
            const auto todayScores = rows.Column<u32>("TodayScore");
            for (u32 i = 0; i < kCategories; ++i)
            {
                categories[i] = i;
                weights[i] = Tuning::kWeights[i];
                known[i] = rated && now.Scores[i] != kNoScore ? 1u : 0u;
                scores[i] = rated ? score(now.Scores[i]) : 0;
                changes[i] = before ? ChangeOf(now.Scores[i], before->Scores[i]) : 0;
                todayKnown[i] = todayAlone.Scores[i] != kNoScore ? 1u : 0u;
                todayScores[i] = score(todayAlone.Scores[i]);
            }
            return true;
        }

        bool PublishCauses(GameStateViewStore& views, const Component& reputation, const Assessment& now, const Assessment& todayAlone)
        {
            auto rows = views.BeginPublish(kCausesView, kCauses);
            if (!rows.IsValid())
                return false;
            const bool rated = IsRated(reputation);
            const auto causes = rows.Column<u32>("Cause");
            const auto categories = rows.Column<u32>("Category");
            const auto ofRuns = rows.Column<u32>("OfRuns");
            const auto shares = rows.Column<u32>("SharePerMillion");
            const auto costs = rows.Column<u32>("RatingHundredths");
            const auto todayShares = rows.Column<u32>("TodaySharePerMillion");
            for (u32 i = 0; i < kCauses; ++i)
            {
                causes[i] = i;
                categories[i] = static_cast<u32>(kRules[i].Of);
                ofRuns[i] = kRules[i].Share == Base::Runs ? 1u : 0u;
                shares[i] = rated ? now.Causes[i].SharePerMillion : 0;
                costs[i] = rated ? now.Causes[i].RatingHundredths : 0;
                todayShares[i] = todayAlone.Causes[i].SharePerMillion;
            }
            return true;
        }

        void Publish(Scene& scene, Timestep)
        {
            Component* reputation = FindWritable(scene);
            auto& views = scene.GetGameState().Views;
            if (!reputation)
            {
                // No rows: a reader can tell a world without reputation from an unrated resort.
                for (const std::string_view view : { kView, kCategoriesView, kCausesView })
                {
                    if (views.GetVersion(view) == 0 || views.GetRowCount(view) != 0)
                        (void)views.BeginPublish(view, 0);
                }
                return;
            }
            const auto* guests = Guests::Find(scene);
            const auto* patrol = Patrol::Find(std::as_const(scene));
            const std::array<u64, 3> now{ reputation->Revision, guests ? guests->Revision : 0, patrol ? patrol->Revision : 0 };
            if (now == reputation->Published && views.GetVersion(kView) != 0 && views.GetRowCount(kView) == 1)
                return;

            const Assessment standing = Assess(reputation->Memory);
            const DayCounts today = CountsOf(guests, reputation->Today, patrol ? patrol->Today : Patrol::ResponseDay{});
            Evidence alone;
            Remember(alone, today);
            const Assessment todayAlone = Assess(alone);
            const bool summary = PublishSummary(views, *reputation, standing, today, todayAlone);
            const bool categories = PublishCategories(views, *reputation, standing, todayAlone);
            const bool causes = PublishCauses(views, *reputation, standing, todayAlone);
            if (summary && categories && causes)
                reputation->Published = now;
            else if (!std::exchange(reputation->ViewErrorReported, true))
                OLO_ERROR("[Kestrel.Reputation] The active module does not declare the {} views; the rating cannot be shown.", kView);
        }
    } // namespace

    // ── Inputs ──────────────────────────────────────────────────────────────

    Inputs* FindInputs(Scene& scene)
    {
        Component* reputation = FindWritable(scene);
        return reputation ? &reputation->Today : nullptr;
    }

    void CountRun(Inputs* inputs, Snow::Quality surface, bool tooHard, bool crowded)
    {
        if (!inputs)
            return;
        ++inputs->Runs;
        switch (surface)
        {
            case Snow::Quality::Bare:
                ++inputs->BareRuns;
                break;
            case Snow::Quality::Ice:
                ++inputs->IcyRuns;
                break;
            case Snow::Quality::Crud:
                ++inputs->CrudRuns;
                break;
            case Snow::Quality::Slush:
            case Snow::Quality::Wet:
                ++inputs->SoftRuns;
                break;
            case Snow::Quality::Powder:
            case Snow::Quality::Packed:
                break; // what guests come for
        }
        inputs->TooHardRuns += tooHard ? 1 : 0;
        inputs->CrowdedRuns += crowded ? 1 : 0;
    }

    void CountWait(Inputs* inputs, u64 seconds)
    {
        if (!inputs)
            return;
        ++inputs->Waits;
        inputs->LongWaitSeconds += std::clamp(seconds, Tuning::kShortWaitSeconds, Tuning::kWorstWaitSeconds) - Tuning::kShortWaitSeconds;
    }

    void CountTurnedAway(Inputs* inputs)
    {
        CountWait(inputs, Tuning::kWorstWaitSeconds);
    }

    void CloseDay(Scene& scene, u64 now)
    {
        Component* reputation = FindWritable(scene);
        if (!reputation)
            return;
        const auto* guests = Guests::Find(scene);
        const auto* patrol = Patrol::Find(std::as_const(scene));
        // Staff bring whoever is still out home right after this. Whoever still waits
        // for the patrol then has waited until now.
        const DayCounts day = CountsOf(guests, reputation->Today, patrol ? Patrol::DayEndingAt(*patrol, now) : Patrol::ResponseDay{},
                                       guests ? StillOut(*guests) : Overnight{});
        reputation->Today = {};
        ++reputation->Revision;
        // A midnight with guests has a day behind it.
        if (day.Guests == 0 || now < kSecondsPerDay)
            return;

        Remember(reputation->Memory, day);
        reputation->GuestsRated += day.Guests;
        if (!IsRated(*reputation))
            return;
        const Assessment after = Assess(reputation->Memory);
        Evidence alone;
        Remember(alone, day);
        if (reputation->Days.Num() >= kMaxRatedDays)
            reputation->Days.RemoveAt(0, reputation->Days.Num() - kMaxRatedDays + 1);
        reputation->Days.Add(RatedDay{ now - kSecondsPerDay, day.Guests, after.Rating, Assess(alone).Rating, after.Scores });
    }

    // ── The model ───────────────────────────────────────────────────────────

    void Remember(Evidence& memory, const DayCounts& day)
    {
        const u64 guests = std::min(day.Guests, kMaxDailyCount);
        const u64 runs = std::min(day.Runs, kMaxDailyCount);
        const auto fade = [](u64 value, u64 today)
        { return value - value / Tuning::kMemoryDays + today * kEvidenceScale; };
        for (u32 i = 0; i < kCauses; ++i)
        {
            // Only with its base, so a share stays the average of the days in it. The
            // same fading keeps a cause at or below its base.
            if (const u64 base = kRules[i].Share == Base::Runs ? runs : guests; base > 0)
            {
                const u64 faded = memory.Causes[i] - memory.Causes[i] / Tuning::kMemoryDays;
                memory.Causes[i] = faded + std::min(day.Causes[i] * kEvidenceScale + day.Fractions[i], base * kEvidenceScale);
            }
        }
        if (guests > 0)
            memory.Guests = fade(memory.Guests, guests);
        if (runs > 0)
            memory.Runs = fade(memory.Runs, runs);
    }

    Assessment Assess(const Evidence& memory)
    {
        Assessment result;
        std::array<u32, kCategories> lost{};
        for (u32 i = 0; i < kCauses; ++i)
        {
            const u64 base = BaseOf(memory, static_cast<Cause>(i));
            if (base == 0)
                continue;
            CauseEffect& effect = result.Causes[i];
            effect.SharePerMillion = static_cast<u32>((memory.Causes[i] * kPerMillion + base / 2) / base);
            effect.Points = static_cast<u32>((static_cast<u64>(effect.SharePerMillion) * kRules[i].Points + kPerMillion / 2) / kPerMillion);
            lost[Index(kRules[i].Of)] += effect.Points;
        }

        u32 weights = 0;
        for (u32 c = 0; c < kCategories; ++c)
        {
            if (HasEvidence(memory, static_cast<Category>(c)))
                weights += Tuning::kWeights[c];
        }
        u64 sum = 0;
        for (u32 c = 0; c < kCategories; ++c)
        {
            if (!HasEvidence(memory, static_cast<Category>(c)))
            {
                result.Scores[c] = kNoScore;
                continue;
            }
            // A category cannot lose more than it has: its causes then share out the
            // 1000 in proportion, so what is listed still adds up to what is missing.
            u32 taken = 0;
            for (u32 i = 0; i < kCauses; ++i)
            {
                CauseEffect& effect = result.Causes[i];
                if (Index(kRules[i].Of) != c)
                    continue;
                if (lost[c] > kFullScore)
                    effect.Points = static_cast<u32>(static_cast<u64>(effect.Points) * kFullScore / lost[c]);
                effect.RatingHundredths = effect.Points * 100 * Tuning::kWeights[c] / weights;
                taken += effect.Points;
            }
            result.Scores[c] = lost[c] > kFullScore ? 0 : kFullScore - taken;
            sum += static_cast<u64>(result.Scores[c]) * Tuning::kWeights[c];
        }
        result.Known = weights > 0;
        result.Rating = weights > 0 ? static_cast<u32>((sum + weights / 2) / weights) : 0;
        return result;
    }

    Words Describe(Cause cause, bool guns)
    {
        switch (cause)
        {
            case Cause::BareRuns:
                return { "Bare ground on the runs", guns ? "Make snow there, or close the run until it snows" : "Close the run until it snows" };
            case Cause::IcyRuns:
                return { "Icy runs", "Groom them overnight" };
            case Cause::CrudRuns:
                return { "Cut-up snow", "Groom the busy runs overnight" };
            case Cause::SoftRuns:
                return { "Slush and wet snow", "Warm days do this: open higher runs" };
            case Cause::TooHardRuns:
                return { "Runs too hard for the guest", "Open an easier way down beside them" };
            case Cause::CrowdedRuns:
                return { "Crowded runs", "Open another run beside them" };
            case Cause::NothingToSki:
                return { "Left with nothing to ski", "Open a run and lift for their level" };
            case Cause::LongWaits:
                return { "Long waits at the lifts", "Add or replace lifts where they queue" };
            case Cause::Hunger:
                return { "Went hungry", "Build a hut or restaurant where they pass" };
            case Cause::Cold:
                return { "Got too cold", "A hut or restaurant on the way warms them up" };
            case Cause::Fatigue:
                return { "Got too tired", "A hut on the way lets them rest" };
            case Cause::DearPass:
                return { "The pass took half their budget", "Lower the day pass" };
            case Cause::Crashes:
                return { "Crashes", "Groom ice, and rate steep runs honestly" };
            case Cause::Injuries:
                return { "Injuries", "Groom ice, and rate steep runs honestly" };
            case Cause::SlowRescue:
                return { "The injured waited for help", "Hire more patrollers in a piste's details" };
            case Cause::Stranded:
                return { "Brought home by staff", "Keep a way home open until closing" };
            case Cause::PistesEarly:
                return { "Pistes closed too early", "Keep a piste for their level open longer" };
            case Cause::Count:
                break;
        }
        return {};
    }

    DayCounts CountsOf(const KestrelGuestsComponent* guests, const Inputs& inputs, const Patrol::ResponseDay& rescues, const Overnight& overnight)
    {
        DayCounts day;
        if (!guests)
            return day;
        const auto complaints = [guests](Guests::Reason reason)
        { return guests->Day.Complaints[Index(reason)]; };
        const auto left = [guests](Guests::Departure reason)
        { return guests->LeftToday[Index(reason)]; };
        const auto at = [&day](Cause cause) -> u64&
        { return day.Causes[Index(cause)]; };
        // An average, per million of the worst, as a share of the guests.
        const auto average = [&day](Cause cause, u64 perMillion)
        {
            const u64 evidence = std::min(day.Guests, kMaxDailyCount) * kEvidenceScale * perMillion / kPerMillion;
            day.Causes[Index(cause)] = evidence / kEvidenceScale;
            day.Fractions[Index(cause)] = static_cast<u32>(evidence % kEvidenceScale);
        };

        day.Guests = guests->ArrivedToday;
        day.Runs = inputs.Runs;
        at(Cause::BareRuns) = inputs.BareRuns;
        at(Cause::IcyRuns) = inputs.IcyRuns;
        at(Cause::CrudRuns) = inputs.CrudRuns;
        at(Cause::SoftRuns) = inputs.SoftRuns;
        // Not Reason::Run, which a fitting run on ice raises too: that is the snow's doing.
        at(Cause::TooHardRuns) = inputs.TooHardRuns;
        at(Cause::CrowdedRuns) = inputs.CrowdedRuns;
        at(Cause::NothingToSki) = left(Guests::Departure::NoTerrain);
        at(Cause::PistesEarly) = left(Guests::Departure::PistesEarly);
        // Not Reason::Queue: nearly everybody waits too long once in a day, at a good resort
        // too. How long the average queue took, as a share of the guests.
        if (inputs.Waits > 0)
            average(Cause::LongWaits, inputs.LongWaitSeconds * kPerMillion / (inputs.Waits * kMostLongWait));
        at(Cause::Hunger) = complaints(Guests::Reason::Hunger);
        at(Cause::Cold) = complaints(Guests::Reason::Cold);
        at(Cause::Fatigue) = complaints(Guests::Reason::Fatigue);
        at(Cause::DearPass) = complaints(Guests::Reason::Price);
        // Not Reason::Crash, which guests who ski past an injured one raise too: what they
        // saw is the slow rescue, and that is counted below.
        at(Cause::Crashes) = guests->Day.Crashes;
        // One who still lies on the run at midnight is brought home with the others, and is
        // an injury, not a stranding.
        at(Cause::Injuries) = left(Guests::Departure::Injured) + overnight.Injured;
        at(Cause::Stranded) = left(Guests::Departure::Recovered) + overnight.StillOut - overnight.Injured;
        // How slow the average rescue was, as a share of the guests who heard of it: everyone.
        if (rescues.Reached > 0)
        {
            constexpr u64 prompt = Tuning::kPromptRescueSeconds, slow = Tuning::kSlowRescueSeconds;
            const u64 late = std::clamp<u64>(rescues.AverageSeconds(), prompt, slow) - prompt;
            average(Cause::SlowRescue, late * kPerMillion / (slow - prompt));
        }
        // Bad weather (Reason::Weather) is no cause: the resort did not make it. What it
        // does to the snow and to guests without shelter is.
        return day;
    }

    bool IsRated(const KestrelReputationComponent& reputation)
    {
        return reputation.GuestsRated >= Tuning::kMinimumGuests;
    }

    const KestrelReputationComponent* Find(const Scene& scene)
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

    KestrelReputationComponent& Ensure(Scene& scene)
    {
        if (Component* existing = FindWritable(scene))
            return *existing;
        return Simulation::WorldEntity(scene).AddComponent<Component>();
    }

    // ── Digest and registration ─────────────────────────────────────────────

    void Digest(const Scene& scene, CanonicalHasher& hasher)
    {
        const Component* reputation = Find(scene);
        hasher.WriteU8(reputation ? 1 : 0);
        if (!reputation)
            return;
        const Inputs& today = reputation->Today;
        for (const u64 count : { today.Runs, today.BareRuns, today.IcyRuns, today.CrudRuns, today.SoftRuns, today.TooHardRuns, today.CrowdedRuns, today.Waits, today.LongWaitSeconds })
            hasher.WriteU64(count);
        hasher.WriteU64(reputation->Memory.Guests);
        hasher.WriteU64(reputation->Memory.Runs);
        for (const u64 cause : reputation->Memory.Causes)
            hasher.WriteU64(cause);
        hasher.WriteU64(reputation->GuestsRated);
        const i32 digested = std::min(reputation->Days.Num(), kDigestedRatedDays);
        hasher.WriteU64(static_cast<u64>(digested));
        for (i32 i = reputation->Days.Num() - digested; i < reputation->Days.Num(); ++i)
        {
            const RatedDay& day = reputation->Days[i];
            hasher.WriteU64(day.DayStart);
            hasher.WriteU64(day.Guests);
            hasher.WriteU32(day.Rating);
            hasher.WriteU32(day.DayRating);
            for (const u32 score : day.Scores)
                hasher.WriteU32(score);
        }
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Component>(&SerializeSave);
        registry.AddSystem(std::string(kPublishSystem), &Publish)
            .After(Guests::kPublishSystem)
            .Reads(kStateChannel)
            .Reads(Guests::kStateChannel)
            .Reads(Patrol::kStateChannel)
            .Reads(Clock::kClockChannel)
            .Writes("Kestrel.ReputationView");
        registry.AddStateView({ std::string(kView),
                                { { "Rated", GameViewColumnType::U32 },
                                  { "Rating", GameViewColumnType::U32 },
                                  { "Change", GameViewColumnType::I32 },
                                  { "ChangeDays", GameViewColumnType::U32 },
                                  { "GuestsRated", GameViewColumnType::U64 },
                                  { "GuestsNeeded", GameViewColumnType::U64 },
                                  { "GuestsToday", GameViewColumnType::U64 },
                                  { "RunsToday", GameViewColumnType::U64 },
                                  { "TodayKnown", GameViewColumnType::U32 },
                                  { "TodayRating", GameViewColumnType::U32 } } });
        registry.AddStateView({ std::string(kCategoriesView),
                                { { "Category", GameViewColumnType::U32 },
                                  { "WeightPercent", GameViewColumnType::U32 },
                                  { "Known", GameViewColumnType::U32 },
                                  { "Score", GameViewColumnType::U32 },
                                  { "Change", GameViewColumnType::I32 },
                                  { "TodayKnown", GameViewColumnType::U32 },
                                  { "TodayScore", GameViewColumnType::U32 } } });
        registry.AddStateView({ std::string(kCausesView),
                                { { "Cause", GameViewColumnType::U32 },
                                  { "Category", GameViewColumnType::U32 },
                                  { "OfRuns", GameViewColumnType::U32 },
                                  { "SharePerMillion", GameViewColumnType::U32 },
                                  { "RatingHundredths", GameViewColumnType::U32 },
                                  { "TodaySharePerMillion", GameViewColumnType::U32 } } });
    }
} // namespace Kestrel::Reputation
