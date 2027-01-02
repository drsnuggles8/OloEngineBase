#include "OloEnginePCH.h"

#include "Kestrel/Playtest/PlayLog.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Goals/KestrelGoals.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Playtest/FrameTrace.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Core/FrameTimeTail.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <utility>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        // The numbers are the enums' own; a new entry must get its word here.
        constexpr std::array<std::string_view, Guests::kDepartureCount> kLeft{ "", "tired", "unhappy", "at closing", "nothing to ride",
                                                                               "stranded", "injured", "queue too long", "pistes closed early" };
        constexpr std::array<std::string_view, Guests::kReasons> kComplaints{ "queue", "run", "crowding", "crash", "price",
                                                                              "weather", "hunger", "cold", "tired" };

        template<typename T>
        std::optional<T> Read(const GameCommandRecord& record)
        {
            if (record.Payload.size() != sizeof(T))
                return std::nullopt;
            T value;
            std::memcpy(&value, record.Payload.data(), sizeof(T));
            return value;
        }

        std::string Money(i64 minor)
        {
            return std::format("{:.2f}", static_cast<f64>(minor) / static_cast<f64>(Ledger::kMinorUnitsPerWhole));
        }

        std::string DateText(u64 second, const CalendarConfig& config)
        {
            const auto date = Calendar::DateOf(second, config);
            return std::format("{:04}-{:02}-{:02} {:02}:{:02}", date.Year, date.Month, date.Day, date.SecondOfDay / 3'600, date.SecondOfDay / 60 % 60);
        }

        std::string ContentName(const Scene& scene, ContentRef ref)
        {
            const auto content = GameModuleHost::GetSceneContent(scene);
            const auto* definition = content && content->Database ? content->Database->Find(ref) : nullptr;
            return definition ? std::string(definition->Id.ToView()) : std::string("unknown content");
        }

        std::string_view KindWord(Construction::Kind kind)
        {
            switch (kind)
            {
                case Construction::Kind::Building:
                    return "building";
                case Construction::Kind::Lift:
                    return "lift";
                case Construction::Kind::Trail:
                    return "run";
                case Construction::Kind::Grade:
                    return "levelled ground";
                case Construction::Kind::Clear:
                    return "clearing";
            }
            return "construction";
        }

        // "3 queue, 1 cold", without those that are 0; empty when all are.
        template<sizet N>
        std::string Counts(const std::array<u64, N>& counts, const std::array<std::string_view, N>& words)
        {
            std::string text;
            for (sizet i = 0; i < N; ++i)
            {
                if (counts[i] != 0 && !words[i].empty())
                    text += std::format("{}{} {}", text.empty() ? "" : ", ", counts[i], words[i]);
            }
            return text;
        }

        std::string_view GoalName(Goals::Step step)
        {
            switch (step)
            {
                case Goals::Step::BuildLift:
                    return "Build a lift";
                case Goals::Step::OpenLiftAndPiste:
                    return "Open a lift and a piste";
                case Goals::Step::TicketOffice:
                    return "Build a ticket office";
                case Goals::Step::SeasonStart:
                    return "Advance to the start of the season";
                case Goals::Step::FeedGuests:
                    return "Give your guests something to eat";
                case Goals::Step::Done:
                case Goals::Step::Count:
                    break;
            }
            return {};
        }

        const Problems::Problem* FindCause(const TArray<Problems::Problem>& problems, Problems::Cause cause)
        {
            const auto found = std::ranges::find(problems, cause, &Problems::Problem::Cause);
            return found != problems.end() ? &*found : nullptr;
        }

        std::string FormatProblem(const Problems::Problem& problem)
        {
            if (problem.Why.IsEmpty())
                return std::string(problem.What.ToView());
            return std::format("{} ({})", problem.What.ToView(), problem.Why.ToView());
        }

        // Why nobody came on a ski-season day, using the module's own reasons (Problems.cpp and
        // Economy/demand, mirroring NobodyComes in ResortNeeds.cs).
        std::string WhyNoGuests(const Scene& scene, u64 dayStart)
        {
            using Problems::Cause;
            using Problems::Level;
            using Problems::Problem;

            const auto* site = Construction::Find(scene);
            const Construction::Record* bestLift = nullptr;
            std::optional<Problem> lacks;
            std::optional<Problem> stands;
            std::optional<Problem> dry;
            std::optional<Problem> held;
            i32 bestRank = std::numeric_limits<i32>::max();
            bool free = false;
            bool parted = false;
            bool idle = false;

            if (site)
            {
                for (const auto& record : site->Records)
                {
                    if (!record.Present || record.Status != Construction::Lifecycle::Green ||
                        (record.Closures & ~static_cast<u32>(Construction::Daily)) != 0)
                        continue;

                    if (record.Kind == Construction::Kind::Trail)
                    {
                        const auto run = Problems::About(scene, record.Id);
                        const bool cutOff = FindCause(run, Cause::NoAccess) || FindCause(run, Cause::NoReturn) ||
                                            FindCause(run, Cause::ReturnClosed) || FindCause(run, Cause::LiftStopped);
                        if (cutOff)
                        {
                            parted |= FindCause(run, Cause::LiftStopped) != nullptr;
                            continue;
                        }
                        const auto* snow = FindCause(run, Cause::NoSnow);
                        const auto* sweep = FindCause(run, Cause::SweepPending);
                        if (snow && snow->Level > Level::Expected && (!dry || snow->Weight < dry->Weight))
                            dry = *snow;
                        if (!held && sweep)
                            held = *sweep;
                        free |= !snow && !sweep && !FindCause(run, Cause::WayHeld);
                    }
                    else if (record.Kind == Construction::Kind::Lift)
                    {
                        const auto about = Problems::About(scene, record.Id);
                        const auto* way = FindCause(about, Cause::ReturnClosed);
                        if (!way)
                            way = FindCause(about, Cause::NoReturn);
                        if (!way)
                            way = FindCause(about, Cause::NoAccess);

                        const Problem* still = nullptr;
                        for (const auto& problem : about)
                        {
                            if (problem.Cause == Cause::NoLine || problem.Cause == Cause::UnknownType ||
                                problem.Cause == Cause::NoOperator || problem.Cause == Cause::WindStop ||
                                problem.Cause == Cause::ClosedForNow)
                            {
                                still = &problem;
                                break;
                            }
                        }
                        idle |= still != nullptr;

                        const i32 wayRank = !way ? 0 : way->Cause == Cause::ReturnClosed ? 1
                                                   : way->Cause == Cause::NoReturn       ? 2
                                                                                         : 3;
                        const i32 rank = 2 * wayRank + (still ? 1 : 0);
                        if (rank < bestRank)
                        {
                            bestRank = rank;
                            bestLift = &record;
                            lacks = way ? std::optional<Problem>(*way) : std::nullopt;
                            stands = still ? std::optional<Problem>(*still) : std::nullopt;
                        }
                    }
                }
            }

            if (!bestLift)
                return "no open lift";

            const bool closed = lacks && lacks->Cause == Cause::ReturnClosed;
            if (lacks && !closed)
                return FormatProblem(*lacks);
            if (closed && lacks->Level == Level::Expected && dry)
                return FormatProblem(*dry);
            if (closed)
                return FormatProblem(*lacks);
            if (!free && held)
                return FormatProblem(*held);
            const bool stopped = stands.has_value() || (!free && parted && idle);
            if (!free && dry)
                return FormatProblem(*dry);
            if (stopped && stands)
                return FormatProblem(*stands);

            const auto* economy = Economy::Find(scene);
            const auto* guests = Guests::Find(scene);
            const Economy::BusinessDay* closedDay = nullptr;
            if (economy && !economy->Days.IsEmpty() && economy->Days.Last().DayStart == dayStart)
                closedDay = &economy->Days.Last();

            Ledger::Money dayPrice = closedDay ? closedDay->DayPassPrice : Economy::PrimaryDayPassPrice(scene).value_or(guests ? guests->DayPassPrice : 0);
            Ledger::Money usualPrice = 0;
            if (const auto content = Content::ForScene(scene))
            {
                for (const ContentDefinition* def : content->GetDefinitions(Content::kPassProduct))
                {
                    if (def && def->GetString("Kind").value_or("") == "Day")
                    {
                        const Ledger::Money defaultPrice = def->GetInteger("DefaultPrice").value_or(0);
                        usualPrice = def->GetInteger("ReferencePrice").value_or(defaultPrice);
                        break;
                    }
                }
            }
            if ((guests && guests->DeclinedToday > 0) || (usualPrice > 0 && dayPrice > usualPrice))
            {
                std::string reason = usualPrice > 0
                                         ? std::format("day pass costs {} (usual {})", Money(dayPrice), Money(usualPrice))
                                         : std::format("day pass costs {}", Money(dayPrice));
                if (guests && guests->DeclinedToday > 0)
                    reason += std::format("; {} found the pass too dear", guests->DeclinedToday);
                return reason;
            }
            if (closedDay && closedDay->Candidates == 0)
                return "no demand";
            return "no way up and down was open this morning";
        }
    } // namespace

    PlayLog::~PlayLog()
    {
        Unregister();
    }

    void PlayLog::ResetArrivalReasons()
    {
        m_ArrivalReasonDay = ~0ull;
        m_ArrivalReasonLastSecond = 0;
        m_ArrivalReasonKey = { ~0ull, ~0ull, ~0ull, ~0ull };
        m_ArrivalReasonCurrent.clear();
        m_ArrivalReasons.clear();
    }

    void PlayLog::Unregister()
    {
        if (m_DayEndHandle != 0)
            Guests::RemoveDayEndObserver(std::exchange(m_DayEndHandle, 0));
        if (m_TickHandle != 0)
            Clock::RemoveTickObserver(std::exchange(m_TickHandle, 0));
    }

    std::string PlayDate(const Scene& scene)
    {
        const auto* clock = Clock::Find(scene);
        return clock ? DateText(clock->State.Now, Clock::ConfigOf(*clock)) : std::string("no clock");
    }

    void PlayLog::Start(const Scene& scene, std::string_view how)
    {
        Unregister();
        m_Names.clear();
        m_NamesRevision = ~0ull;
        m_NamesGiven = ~0ull;
        m_Day = {};
        m_LastWrittenDay.reset();
        m_GoalStep.reset();
        ResetArrivalReasons();
        m_HadGuests = false;
        m_HadRides = false;
        m_Played = 0.0;
        m_SinceStatus = 0.0;
        m_Frames.clear();
        m_Running = true;
        m_DayEndHandle = Guests::AddDayEndObserver(scene, [this](const Scene& s, u64 midnight, u64 recoveredAtMidnight)
                                                   { OnDayEnded(s, midnight, recoveredAtMidnight); });
        m_TickHandle = Clock::AddTickObserver(scene, [this](const Scene& s, const CalendarConfig& config, u64 start, u32 seconds)
                                              { OnTick(s, config, start, seconds); });
        RememberNames(scene);
        if (const auto* goals = Goals::Find(scene))
            m_GoalStep = goals->Step;
        if (const auto* clock = Clock::Find(scene))
        {
            m_Day.Number = clock->State.Now / kSecondsPerDay;
            m_Day.Date = PlayDate(scene).substr(0, 10);
        }
        // A loaded game may have had both. Rides are counted for today only; of the days before, the
        // reputation remembers whether anybody skied a run, and that never fades to nothing.
        if (const auto* guests = Guests::Find(scene))
        {
            const auto* reputation = Reputation::Find(scene);
            m_HadGuests = guests->NextSerial > 1;
            m_HadRides = guests->RidesToday > 0 || (reputation && reputation->Memory.Runs > 0);
        }
        OLO_INFO("[Play] {}: {}", PlayDate(scene), how);
        WriteStatus(scene);
    }

    void PlayLog::Stop()
    {
        if (!m_Running)
            return;
        WriteDay(m_Day, false);
        OLO_INFO("[Play] The game is left after {:.0f} minutes of play", m_Played / 60.0);
        m_Running = false;
        Unregister();
    }

    void PlayLog::RememberNames(const Scene& scene)
    {
        const auto* site = Construction::Find(scene);
        if (!site)
            return;
        const u64 given = Names::Revision(scene);
        if (site->Revision == m_NamesRevision && given == m_NamesGiven)
            return;
        m_NamesRevision = site->Revision;
        m_NamesGiven = given;
        for (const auto& record : site->Records)
        {
            if (record.Present)
                m_Names[record.Id] = std::format("{} '{}'", KindWord(record.Kind), Names::Of(scene, record));
        }
    }

    std::string PlayLog::NameOf(const Scene& scene, u64 record)
    {
        const auto* site = Construction::Find(scene);
        if (site)
        {
            for (const auto& row : site->Records)
            {
                if (row.Id == record && row.Present)
                    return std::format("{} '{}'", KindWord(row.Kind), Names::Of(scene, row));
            }
        }
        const auto known = m_Names.find(record);
        return known != m_Names.end() ? known->second : std::format("object {}", record);
    }

    void PlayLog::Command(const Scene& scene, const GameCommandRecord& record)
    {
        if (!m_Running)
            return;
        std::string_view name = record.Name;
        if (name.starts_with("Kestrel."))
            name.remove_prefix(std::string_view("Kestrel.").size());
        if (record.Status != GameCommandStatus::Applied)
        {
            OLO_INFO("[Play] {}: {} did not happen: {}", PlayDate(scene), name, record.Reason);
            return;
        }

        const auto trail = record.Name == PisteNetwork::kBuildTrail ? Read<PisteNetwork::TrailCommand>(record) : std::nullopt;
        // Any command without words of its own is reported by its name.
        std::string text(name);
        const auto* clock = Clock::Find(scene);
        const auto* site = Construction::Find(scene);
        const auto object = [&](std::string_view verb)
        {
            if (const auto command = Read<Construction::ObjectCommand>(record))
                text = std::format("{} {}", verb, NameOf(scene, command->Id));
        };
        if (trail && trail->Edit != 0)
            text = std::format("redrew {} for {}", NameOf(scene, trail->Edit), Money(trail->QuotedCost));
        else if (record.Name == Construction::kPlace || record.Name == LiftTool::kBuildCommand || record.Name == PisteNetwork::kBuildTrail)
        {
            // The new record is the one with the highest ID.
            if (site && !site->Records.IsEmpty())
            {
                const auto& built = site->Records[site->Records.Num() - 1];
                text = std::format("built {} ({}) for {}", NameOf(scene, built.Id), std::string_view(built.Definition.ToView()), Money(built.Paid));
            }
        }
        else if (record.Name == Construction::kModify)
        {
            if (const auto command = Read<Construction::PlacementCommand>(record))
                text = std::format("changed {} for {}", NameOf(scene, command->Object), Money(command->QuotedCost));
        }
        else if (record.Name == Construction::kUndo || record.Name == Construction::kRedo)
        {
            const bool undo = record.Name == Construction::kUndo;
            const auto command = Read<Construction::ObjectCommand>(record);
            // An undo without an ID took the newest step back: it is on top of the other stack now.
            u64 id = command ? command->Id : 0;
            if (id == 0 && site)
            {
                const auto& moved = undo ? site->Redo : site->Undo;
                id = moved.IsEmpty() ? 0 : moved[moved.Num() - 1];
            }
            text = std::format("{} {}", undo ? "took back" : "built again", id ? NameOf(scene, id) : std::string("something"));
        }
        else if (record.Name == Construction::kTest)
            object("tests");
        else if (record.Name == Construction::kOpen)
            object("opened");
        else if (record.Name == Construction::kClose)
            object("closed");
        else if (record.Name == Construction::kDemolish)
            object("demolished");
        else if (record.Name == Construction::kSetClosures)
        {
            if (const auto command = Read<Construction::ClosuresCommand>(record))
                text = std::format("{} {}", command->Mask ? "closed for now:" : "ended the closure of", NameOf(scene, command->Id));
        }
        else if (record.Name == Clock::kSetSpeedCommand)
            text = clock ? std::format("speed: {}", SpeedState(*clock)) : text;
        else if (record.Name == Clock::kAdvanceToCommand)
        {
            if (const auto command = Read<AdvanceToCommand>(record); command && clock)
                text = command->Target ? std::format("advances to {}", DateText(command->Target, Clock::ConfigOf(*clock))) : std::string("advances to the next event");
        }
        else if (record.Name == Names::kRenameCommand)
        {
            // The old name is the one remembered: the new one is not in the list yet.
            if (const auto command = Read<Names::RenameCommand>(record))
            {
                const auto old = m_Names.find(command->Record);
                text = std::format("renamed {} to '{}'", old != m_Names.end() ? old->second : std::format("object {}", command->Record),
                                   Names::Of(scene, command->Record));
            }
        }
        else if (record.Name == Guests::kSetDayPassPriceCommand)
        {
            if (const auto command = Read<Guests::SetDayPassPriceCommand>(record))
                text = std::format("day pass costs {}", Money(command->Price));
        }
        else if (record.Name == Economy::kSetPassPriceCommand)
        {
            if (const auto command = Read<Economy::SetPassPriceCommand>(record))
                text = std::format("{} costs {}", ContentName(scene, command->Product), Money(command->Price));
        }
        else if (record.Name == SkiSchool::kSetLessonPriceCommand)
        {
            if (const auto command = Read<SkiSchool::SetLessonPriceCommand>(record))
                text = std::format("a lesson costs {}", Money(command->Price));
        }
        else if (record.Name == Economy::kDrawLoanCommand)
        {
            if (const auto command = Read<Economy::DrawLoanCommand>(record))
                text = std::format("borrowed {} ({})", Money(command->Principal), ContentName(scene, command->Product));
        }
        else if (record.Name == Economy::kRepayLoanCommand)
        {
            if (const auto command = Read<Economy::RepayLoanCommand>(record))
                text = std::format("paid back {}", Money(command->Amount));
        }
        else if (record.Name == Research::kResearchCommand)
        {
            if (const auto command = Read<Research::ResearchCommand>(record))
                text = std::format("researched {} for {}", ContentName(scene, command->Node), Money(command->QuotedCost));
        }
        else if (record.Name == Goals::kFoldCommand)
        {
            if (const auto command = Read<Goals::FoldCommand>(record))
                text = command->Folded ? "folded the goals" : "showed the goals";
        }
        OLO_INFO("[Play] {}: {}", PlayDate(scene), text);
        RememberNames(scene);
    }

    void PlayLog::WriteStatus(const Scene& scene)
    {
        std::string text = std::format("minute {:.0f}", m_Played / 60.0);
        if (const auto* clock = Clock::Find(scene))
            text += ", " + SpeedState(*clock);
        if (const auto* ledger = Ledger::Find(scene))
        {
            if (const auto* book = Ledger::FindBook(*ledger, Construction::kBook))
                text += std::format("; cash {}", Money(Ledger::GetBalanceSheet(*book).Cash));
        }
        if (const auto* lifts = Lifts::Find(scene))
        {
            u32 running = 0;
            u32 queued = 0;
            for (const auto& lift : lifts->Operated)
            {
                running += Lifts::ServesQueue(Lifts::StatusOf(scene, lift).State) ? 1u : 0u;
                queued += lift.QueueLength();
            }
            text += std::format("; {} of {} lifts running, {} in queues", running, lifts->Operated.Num(), queued);
        }
        if (const auto* site = Construction::Find(scene))
        {
            std::array<u32, 2> runs{};
            std::array<u32, 2> buildings{};
            for (const auto& record : site->Records)
            {
                if (!record.Present || (record.Kind != Construction::Kind::Trail && record.Kind != Construction::Kind::Building))
                    continue;
                auto& count = record.Kind == Construction::Kind::Trail ? runs : buildings;
                ++count[1];
                count[0] += record.Status == Construction::Lifecycle::Green && record.Closures == 0 ? 1u : 0u;
            }
            text += std::format("; {} of {} runs and {} of {} buildings open", runs[0], runs[1], buildings[0], buildings[1]);
        }
        if (const auto* guests = Guests::Find(scene))
        {
            const auto census = Guests::CensusOf(*guests);
            text += std::format("; {} guests: {} skiing, {} at lifts, {} resting, {} on the way, satisfaction {}", census.Present, census.Skiing,
                                census.WithLifts, census.Resting, census.OnTheWay, Guests::Satisfaction(*guests));
        }
        if (!m_Frames.empty())
        {
            f64 sum = 0.0;
            for (const f32 ms : m_Frames)
                sum += ms;
            const auto count = static_cast<f64>(m_Frames.size());
            std::ranges::sort(m_Frames);
            text += std::format("; {:.0f} frames a second, 95 % within {:.0f} ms, longest {:.0f} ms", 1000.0 * count / sum,
                                NearestRankPercentile(m_Frames, 0.95f), m_Frames.back());
            m_Frames.clear();
        }
        m_SinceStatus = 0.0;
        OLO_INFO("[Play] {}: {}", PlayDate(scene), text);
    }

    void PlayLog::WriteDay(const Day& day, bool over) const
    {
        if (day.Arrived == 0)
            return;
        std::string text = std::format("{} guests, at most {} at once, {} rides, {} runs, passes {}", day.Arrived, day.Peak,
                                       day.Rides, day.Runs, Money(day.Revenue));
        if (day.SeasonPasses > 0 || day.SeasonRevenue != 0)
            text += std::format(", season passes {} ({})", day.SeasonPasses, Money(day.SeasonRevenue));
        text += std::format(", food {}", Money(day.Food));
        if (day.OtherIncome != 0)
            text += std::format(", other income {}", Money(day.OtherIncome));
        if (day.Costs != 0)
            text += std::format(", costs {}", Money(day.Costs));
        text += std::format(", satisfaction {}", day.Satisfaction);
        // While the clock advances, one frame can hold hours.
        if (over && day.Second < 22 * 3'600)
            text += std::format("; last seen at {:02}:{:02}", day.Second / 3'600, day.Second / 60 % 60);
        if (day.Declined)
            text += std::format("; {} found the pass too dear", day.Declined);
        if (const auto left = Counts(day.Left, kLeft); !left.empty())
            text += "; went home: " + left;
        if (const auto complaints = Counts(day.Complaints, kComplaints); !complaints.empty())
            text += "; complaints: " + complaints;
        OLO_INFO("[Play] The day {} had {}{}", day.Date, over ? "" : "so far ", text);
    }

    void PlayLog::OnTick(const Scene& scene, const CalendarConfig& config, u64 start, u32 seconds)
    {
        if (!m_Running || seconds == 0)
            return;
        const u64 dayStart = start - start % kSecondsPerDay;
        const u64 windowStart = dayStart + config.LiftsOpenSecond;
        const u64 windowEnd = windowStart + Guests::Tuning::kArrivalWindowSeconds;
        const u64 from = std::max(start, windowStart);
        const u64 to = std::min(start + seconds, windowEnd);
        if (from >= to)
            return;
        const CalendarDate date = Calendar::DateOf(dayStart, config);
        if (!Calendar::IsSkiSeasonDay(date.Month, date.Day, config))
            return;
        if (const auto* guests = Guests::Find(scene); guests && guests->ArrivedToday > 0)
            return;
        const u64 dayNumber = dayStart / kSecondsPerDay;
        if (m_ArrivalReasonDay != dayNumber || start < m_ArrivalReasonLastSecond)
        {
            ResetArrivalReasons();
            m_ArrivalReasonDay = dayNumber;
        }
        m_ArrivalReasonLastSecond = start;

        const auto* site = Construction::Find(scene);
        const auto* economy = Economy::Find(scene);
        const auto* snow = Snow::Find(scene);
        const std::array<u64, 4> key{ site ? site->Revision : 0, economy ? economy->Revision : 0, snow ? snow->Revision : 0, to / 600 };
        if (m_ArrivalReasonCurrent.empty() || key != m_ArrivalReasonKey)
        {
            m_ArrivalReasonKey = key;
            m_ArrivalReasonCurrent = WhyNoGuests(scene, dayStart);
        }
        const u64 duration = to - from;
        for (auto& [reason, held] : m_ArrivalReasons)
        {
            if (reason == m_ArrivalReasonCurrent)
            {
                held += duration;
                return;
            }
        }
        m_ArrivalReasons.emplace_back(m_ArrivalReasonCurrent, duration);
    }

    void PlayLog::OnDayEnded(const Scene& scene, u64 midnight, u64 recoveredAtMidnight)
    {
        if (!m_Running || midnight < kSecondsPerDay)
            return;
        const auto* clock = Clock::Find(scene);
        if (!clock)
            return;
        const CalendarConfig config = Clock::ConfigOf(*clock);
        const u64 dayStart = midnight - kSecondsPerDay;
        const u64 dayNumber = dayStart / kSecondsPerDay;
        if (m_LastWrittenDay && *m_LastWrittenDay == dayNumber)
            return;
        const CalendarDate ended = Calendar::DateOf(dayStart, config);
        const std::string date = std::format("{:04}-{:02}-{:02}", ended.Year, ended.Month, ended.Day);
        if (const auto* guests = Guests::Find(scene); guests && guests->ArrivedToday > 0)
        {
            if (!m_HadGuests)
            {
                m_HadGuests = true;
                OLO_INFO("[Play] {}: the first guest is here, after {:.0f} minutes of play", DateText(dayStart + config.LiftsOpenSecond, config), m_Played / 60.0);
            }
            if (!m_HadRides && guests->RidesToday > 0)
            {
                m_HadRides = true;
                OLO_INFO("[Play] {}: the first ride is over", DateText(dayStart + config.LiftsOpenSecond, config));
            }
            Day day;
            day.Number = dayNumber;
            day.Date = date;
            day.Second = kSecondsPerDay;
            day.Arrived = guests->ArrivedToday;
            day.Declined = guests->DeclinedToday;
            day.Rides = guests->RidesToday;
            day.Runs = guests->RunsToday;
            day.Peak = guests->PeakToday;
            day.Satisfaction = Guests::Satisfaction(*guests);
            day.Revenue = guests->RevenueToday;
            day.Food = guests->Day.FoodRevenue;
            if (const auto* economy = Economy::Find(scene); economy && !economy->Days.IsEmpty() && economy->Days.Last().DayStart == dayStart)
            {
                const auto& closedDay = economy->Days.Last();
                day.SeasonPasses = closedDay.SeasonPassesSold;
                day.SeasonRevenue = closedDay.Flows.Passes - day.Revenue;
                day.Food = closedDay.Flows.Food;
                day.OtherIncome = closedDay.Flows.OtherIncome;
                day.Costs = closedDay.Flows.Costs();
            }
            day.Left = guests->LeftToday;
            day.Left[static_cast<sizet>(Guests::Departure::Recovered)] += recoveredAtMidnight;
            day.Complaints = guests->Day.Complaints;
            WriteDay(day, true);
        }
        else if (Calendar::IsSkiSeasonDay(ended.Month, ended.Day, config))
        {
            std::string reason;
            if (m_ArrivalReasonDay == dayNumber && !m_ArrivalReasons.empty())
            {
                const auto longest = std::ranges::max_element(m_ArrivalReasons, {}, &std::pair<std::string, u64>::second);
                reason = longest->first;
            }
            else
            {
                reason = WhyNoGuests(scene, dayStart);
            }
            OLO_INFO("[Play] The day {} had no guests: {}", date, reason);
        }
        ResetArrivalReasons();
        m_LastWrittenDay = dayNumber;
        m_Day = {};
        m_Day.Number = midnight / kSecondsPerDay;
        m_Day.Date = DateText(midnight, config).substr(0, 10);
    }

    void PlayLog::Frame(const Scene& scene, f32 frameMs, bool played)
    {
        static_assert(std::tuple_size_v<decltype(Day::Left)> == Guests::kDepartureCount);
        static_assert(std::tuple_size_v<decltype(Day::Complaints)> == Guests::kReasons);
        if (!m_Running)
            return;
        if (const auto* goals = Goals::Find(scene))
        {
            if (!m_GoalStep)
            {
                m_GoalStep = goals->Step;
            }
            else if (goals->Step > *m_GoalStep)
            {
                for (u32 step = static_cast<u32>(*m_GoalStep); step < static_cast<u32>(goals->Step); ++step)
                {
                    const auto name = GoalName(static_cast<Goals::Step>(step));
                    if (!name.empty())
                        OLO_INFO("[Play] {}: goal reached: {}, after {:.0f} minutes of play", PlayDate(scene), name, m_Played / 60.0);
                }
                if (goals->Step == Goals::Step::Done)
                    OLO_INFO("[Play] {}: all goals reached, after {:.0f} minutes of play", PlayDate(scene), m_Played / 60.0);
                m_GoalStep = goals->Step;
            }
            else if (goals->Step < *m_GoalStep)
            {
                m_GoalStep = goals->Step;
            }
        }
        const auto* clock = Clock::Find(scene);
        if (const auto* guests = Guests::Find(scene); guests && clock)
        {
            const u64 day = clock->State.Now / kSecondsPerDay;
            if (day < m_Day.Number)
            {
                // The clock went backwards (e.g. an in-place save restore): discard the aborted day.
                m_Day = {};
                m_Day.Number = day;
                m_Day.Date = PlayDate(scene).substr(0, 10);
                ResetArrivalReasons();
                if (m_LastWrittenDay && *m_LastWrittenDay >= day)
                    m_LastWrittenDay.reset();
            }
            else if (day > m_Day.Number || m_Day.Date.empty())
            {
                // Fallback if the clock jumped past midnight without firing ClockEventClass::Day.
                if (day > m_Day.Number && !m_Day.Date.empty() && (!m_LastWrittenDay || *m_LastWrittenDay != m_Day.Number))
                {
                    if (day == m_Day.Number + 1)
                        m_Day.Left[static_cast<sizet>(Guests::Departure::Recovered)] += guests->RecoveredOvernight;
                    WriteDay(m_Day, true);
                    m_LastWrittenDay = m_Day.Number;
                }
                m_Day = {};
                m_Day.Number = day;
                m_Day.Date = PlayDate(scene).substr(0, 10);
            }
            m_Day.Second = clock->State.Now % kSecondsPerDay;
            m_Day.Arrived = guests->ArrivedToday;
            m_Day.Declined = guests->DeclinedToday;
            m_Day.Rides = guests->RidesToday;
            m_Day.Runs = guests->RunsToday;
            m_Day.Peak = guests->PeakToday;
            m_Day.Satisfaction = Guests::Satisfaction(*guests);
            m_Day.Revenue = guests->RevenueToday;
            m_Day.SeasonPasses = 0;
            m_Day.SeasonRevenue = 0;
            m_Day.Food = guests->Day.FoodRevenue;
            m_Day.OtherIncome = 0;
            m_Day.Costs = 0;
            if (const auto current = Economy::CurrentBusinessDay(scene))
            {
                m_Day.SeasonPasses = current->SeasonPassesSold;
                m_Day.SeasonRevenue = current->Flows.Passes - m_Day.Revenue;
                m_Day.Food = current->Flows.Food;
                m_Day.OtherIncome = current->Flows.OtherIncome;
                m_Day.Costs = current->Flows.Costs();
            }
            m_Day.Left = guests->LeftToday;
            m_Day.Complaints = guests->Day.Complaints;
            if (!m_HadGuests && guests->ArrivedToday > 0)
            {
                m_HadGuests = true;
                OLO_INFO("[Play] {}: the first guest is here, after {:.0f} minutes of play", PlayDate(scene), m_Played / 60.0);
            }
            if (!m_HadRides && guests->RidesToday > 0)
            {
                m_HadRides = true;
                OLO_INFO("[Play] {}: the first ride is over", PlayDate(scene));
            }
        }
        const f32 ms = played ? PlayedMs(frameMs) : 0.0f;
        if (ms <= 0.0f)
            return;
        m_Frames.push_back(ms);
        const f64 seconds = static_cast<f64>(ms) / 1000.0;
        m_Played += seconds;
        m_SinceStatus += seconds;
        if (m_SinceStatus >= kStatusSeconds)
            WriteStatus(scene);
    }
} // namespace Kestrel
