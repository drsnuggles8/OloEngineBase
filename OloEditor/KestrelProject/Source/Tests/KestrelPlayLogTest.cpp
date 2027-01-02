// OLO_TEST_LAYER: unit

// The play log: what a playtest's log says about the game that was played. It is driven here as the
// app shell drives it, over a first resort with its guests.

#include "OloEnginePCH.h"

#include "KestrelOpeningResort.h"

#include "Kestrel/Goals/KestrelGoals.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Playtest/PlayLog.h"
#include "Kestrel/Playtest/ResortSaves.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>
#include <spdlog/sinks/callback_sink.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        // The "[Play]" lines written while it is alive.
        class PlayLines
        {
          public:
            PlayLines()
                : m_Sink(std::make_shared<spdlog::sinks::callback_sink_mt>([this](const spdlog::details::log_msg& message)
                                                                           {
                      const std::string_view text(message.payload.data(), message.payload.size());
                      if (text.starts_with("[Play] "))
                      {
                          std::lock_guard lock(m_Mutex);
                          m_Lines.emplace_back(text);
                      } }))
            {
                Log::Get().AttachSink(m_Sink);
            }
            ~PlayLines()
            {
                Log::Get().DetachSink(m_Sink);
            }
            PlayLines(const PlayLines&) = delete;
            PlayLines& operator=(const PlayLines&) = delete;

            [[nodiscard]] u32 Count(std::string_view part) const
            {
                std::lock_guard lock(m_Mutex);
                return static_cast<u32>(std::ranges::count_if(m_Lines, [part](const std::string& line)
                                                              { return line.contains(part); }));
            }
            [[nodiscard]] std::string All() const
            {
                std::lock_guard lock(m_Mutex);
                std::string all;
                for (const auto& line : m_Lines)
                    all += line + '\n';
                return all;
            }
            [[nodiscard]] std::vector<std::string> Matching(std::string_view part) const
            {
                std::lock_guard lock(m_Mutex);
                std::vector<std::string> out;
                for (const auto& line : m_Lines)
                {
                    if (line.contains(part))
                        out.push_back(line);
                }
                return out;
            }

          private:
            mutable std::mutex m_Mutex;
            std::vector<std::string> m_Lines;
            spdlog::sink_ptr m_Sink;
        };

        void Watch(OpeningResort& resort, PlayLog& log)
        {
            (void)resort.Valley->GetGameState().Commands.AddObserver([&log](const Scene& scene, const GameCommandRecord& record)
                                                                     { log.Command(scene, record); });
        }
    } // namespace

    TEST(KestrelPlayLog, SaysWhatThePlayerDidByName)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        PlayLines lines;
        PlayLog log;
        Watch(resort, log);
        const std::string tow = Names::Of(*resort.Valley, resort.Tows[0]);

        const std::string run = Names::Of(*resort.Valley, resort.Runs[0]);
        resort.Apply(Construction::kClose, Construction::ObjectCommand{ resort.Runs[0] });
        EXPECT_EQ(lines.Count(""), 0u) << "nothing before the game starts:\n"
                                       << lines.All();

        log.Start(*resort.Valley, "continues 'Resort 1'");
        EXPECT_EQ(lines.Count("continues 'Resort 1'"), 1u);
        EXPECT_EQ(lines.Count("lifts running"), 1u) << lines.All();
        resort.Apply(Construction::kOpen, Construction::ObjectCommand{ resort.Runs[0] });
        EXPECT_EQ(lines.Count("opened run '" + run + "'"), 1u) << lines.All();

        Names::RenameCommand rename{ .Record = resort.Tows[0] };
        std::ranges::copy(std::string_view("Old Smoky"), rename.Name.begin());
        resort.Apply(Names::kRenameCommand, rename);
        EXPECT_EQ(lines.Count("renamed lift '" + tow + "' to 'Old Smoky'"), 1u) << lines.All();

        resort.Apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1, 0 });
        EXPECT_EQ(lines.Count("speed: "), 1u) << lines.All();
        resort.Apply(Guests::kSetDayPassPriceCommand, Guests::SetDayPassPriceCommand{ 450 });
        EXPECT_EQ(lines.Count("day pass costs 4.50"), 1u) << lines.All();

        // Redrawing a run replaces it where it is; the newest record is another one.
        resort.Apply(Construction::kClose, Construction::ObjectCommand{ resort.Runs[0] });
        resort.Apply(PisteNetwork::kBuildTrail, resort.Redrawn(resort.Runs[0], 1, 100));
        EXPECT_EQ(lines.Count("redrew run '" + run + "' for "), 1u) << lines.All();
        EXPECT_EQ(lines.Count("built "), 0u) << lines.All();

        // The second is refused only when its turn comes: the first took the object away.
        auto& commands = resort.Valley->GetGameState().Commands;
        for (u32 i = 0; i < 2; ++i)
            ASSERT_TRUE(commands.Submit(*resort.Valley, Construction::kDemolish, Construction::ObjectCommand{ resort.Runs[0] }).Accepted);
        resort.Valley->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(lines.Count("demolished run '" + run + "'"), 1u) << lines.All();
        EXPECT_EQ(lines.Count("did not happen: "), 1u) << lines.All();

        log.Stop();
        const u32 written = lines.Count("");
        resort.Apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
        log.Frame(*resort.Valley, 16.0f, true);
        log.Stop();
        EXPECT_EQ(lines.Count(""), written) << "nothing after it is left";
    }

    // The owner built three lifts, demolished one and read "of 4" with the next one.
    TEST(KestrelPlayLog, ADemolishedLiftIsNotCounted)
    {
        OpeningResort resort(OfferedWinters(1).at(0), 2, 50'000'000);
        EXPECT_EQ(Lifts::StandingCount(*resort.Valley), 2u);
        EXPECT_NE(ResortSaves::Progress(*resort.Valley).find("2 lifts"), std::string::npos) << ResortSaves::Progress(*resort.Valley);
        for (const u64 run : resort.Runs) // its pistes stand in the way
            resort.Apply(Construction::kDemolish, Construction::ObjectCommand{ run });
        resort.Apply(Construction::kDemolish, Construction::ObjectCommand{ resort.Tows[0] });
        ASSERT_EQ(Lifts::Find(*resort.Valley)->Operated.Num(), 2) << "control: it stays registered";
        PlayLines lines;
        PlayLog log;
        log.Start(*resort.Valley, "continues 'Resort 1'");
        EXPECT_EQ(lines.Count("of 1 lifts running"), 1u) << lines.All();
        EXPECT_NE(ResortSaves::Progress(*resort.Valley).find("1 lift"), std::string::npos) << ResortSaves::Progress(*resort.Valley);
    }

    TEST(KestrelPlayLog, AMinuteOfPlayIsOneLineAndTheMenuIsNoPlay)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        PlayLines lines;
        PlayLog log;
        log.Start(*resort.Valley, "a new game");
        for (u32 i = 0; i < 100; ++i)
            log.Frame(*resort.Valley, 1'000.0f, false);
        EXPECT_EQ(lines.Count("minute "), 1u) << "the one at the start:\n"
                                              << lines.All();
        // Every 50th frame takes twice as long: 20.4 ms on average.
        f64 played = 0.0;
        for (u32 i = 0; played < PlayLog::kStatusSeconds; ++i)
        {
            const f32 ms = i % 50 == 0 ? 40.0f : 20.0f;
            log.Frame(*resort.Valley, ms, true);
            played += static_cast<f64>(ms) / 1000.0;
        }
        EXPECT_EQ(lines.Count("minute 1, "), 1u) << lines.All();
        EXPECT_EQ(lines.Count("49 frames a second, 95 % within 20 ms, longest 40 ms"), 1u) << lines.All();
        // A computer that slept for an hour was not played for one.
        log.Frame(*resort.Valley, 3'600'000.0f, true);
        EXPECT_EQ(lines.Count("minute "), 2u) << lines.All();
    }

    TEST(KestrelPlayLog, SumsUpADayWithGuests)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        PlayLines lines;
        PlayLog log;
        log.Start(*resort.Valley, "a new game");
        resort.AdvanceToFirstOpenDay();
        log.Frame(*resort.Valley, 16.0f, true);
        const std::string date = PlayDate(*resort.Valley).substr(0, 10);
        // Loaded on the first morning: the guests are there, and nobody has ridden yet.
        PlayLog loaded;
        loaded.Start(*resort.Valley, "continues");
        u64 arrived = 0;
        u64 rides = 0;
        u64 runs = 0;
        for (u64 hour = 9; hour <= 25; ++hour)
        {
            resort.AdvanceToHour(hour);
            log.Frame(*resort.Valley, 16.0f, true);
            if (hour == 10)
            {
                loaded.Frame(*resort.Valley, 16.0f, true);
                EXPECT_EQ(lines.Count("the first ride is over"), 2u) << lines.All();
                loaded.Stop();
            }
            const auto* guests = Guests::Find(*resort.Valley);
            ASSERT_NE(guests, nullptr);
            arrived = std::max(arrived, guests->ArrivedToday);
            rides = std::max(rides, guests->RidesToday);
            runs = std::max(runs, guests->RunsToday);
        }
        ASSERT_GT(arrived, 0u);
        ASSERT_GT(rides, 0u);
        EXPECT_EQ(lines.Count("the first guest is here"), 1u) << lines.All();
        EXPECT_EQ(lines.Count("the first ride is over"), 2u) << "one of each log:\n"
                                                             << lines.All();
        EXPECT_EQ(lines.Count(std::format("The day {} had {} guests", date, arrived)), 1u) << lines.All();
        EXPECT_EQ(lines.Count(std::format(" {} rides, {} runs,", rides, runs)), 1u) << lines.All();
        // One tow and one piste, of several segments: each ride up is one run down, except for the
        // few who are hurt on the way or are brought home.
        EXPECT_LE(runs, rides);
        EXPECT_GE(runs + arrived, rides);
        EXPECT_EQ(lines.Count("went home: "), 1u) << lines.All();

        // The next day. The guests of the day before are no proof of a ride: the lifts may have been
        // closed. That somebody skied a run then is.
        auto& guests = Guests::Ensure(*resort.Valley);
        ASSERT_GT(guests.NextSerial, 1u);
        for (const bool skied : { false, true })
        {
            Reputation::Ensure(*resort.Valley).Memory.Runs = skied ? 1u : 0u;
            guests.RidesToday = 0;
            PlayLog later;
            later.Start(*resort.Valley, "continues");
            guests.RidesToday = 1;
            later.Frame(*resort.Valley, 16.0f, true);
            EXPECT_EQ(lines.Count("the first ride is over"), 3u) << (skied ? "one more only without a run" : "it was missing") << '\n'
                                                                 << lines.All();
        }
    }

    TEST(KestrelPlayLog, LogsGoalsReachedAndFolded)
    {
        ResetWaterSystems();
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        scene->PinGameContent();
        scene->PrepareNewGameWorld({});
        GameModuleHost::GetActive()->StartWorld(*scene);
        Clock::Ensure(*scene).StepBudgetMicroseconds = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });

        PlayLines lines;
        PlayLog log;
        log.Start(*scene, "a new game");
        (void)scene->GetGameState().Commands.AddObserver([&log](const Scene& s, const GameCommandRecord& record)
                                                         { log.Command(s, record); });

        const auto apply = [&](std::string_view cmd, const auto& payload)
        {
            auto& commands = scene->GetGameState().Commands;
            const auto receipt = commands.Submit(*scene, cmd, payload);
            ASSERT_TRUE(receipt.Accepted) << cmd << ": " << receipt.Reason;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << cmd << ": " << outcome.Reason;
        };
        const auto advanceTo = [&](u64 target)
        {
            auto& commands = scene->GetGameState().Commands;
            const auto receipt = commands.Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 });
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < target; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_EQ(Clock::Now(*scene), target);
        };

        apply(Goals::kFoldCommand, Goals::FoldCommand{ 1, 0 });
        apply(Goals::kFoldCommand, Goals::FoldCommand{ 0, 0 });
        EXPECT_EQ(lines.Count("folded the goals"), 1u) << lines.All();
        EXPECT_EQ(lines.Count("showed the goals"), 1u) << lines.All();

        // Pass the first goal alone.
        apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene));
        const u64 lift = Construction::Find(*scene)->Records.Last().Id;
        log.Frame(*scene, 16.0f, true);
        EXPECT_EQ(lines.Count("goal reached: Build a lift, after 0 minutes of play"), 1u) << lines.All();

        // Pass two goals at once without a frame in between: both must be logged.
        const auto built = LiftTool::FindBuilt(*scene, lift);
        ASSERT_TRUE(built);
        apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built));
        const u64 piste = Construction::Find(*scene)->Records.Last().Id;
        apply(Construction::kOpen, Construction::ObjectCommand{ piste });
        apply(Construction::kTest, Construction::ObjectCommand{ lift });
        advanceTo(Clock::Now(*scene) + Construction::Find(*scene)->TestDurationSeconds);
        apply(Construction::kOpen, Construction::ObjectCommand{ lift });
        apply(Construction::kPlace, FirstDescent::Restaurant(*scene, "kestrel.building.ticket_office"));
        log.Frame(*scene, 16.0f, true);
        EXPECT_EQ(lines.Count("goal reached: Open a lift and a piste, after "), 1u) << lines.All();
        EXPECT_EQ(lines.Count("goal reached: Build a ticket office, after "), 1u) << lines.All();

        // Advance to season start, then open a hut in reach so all goals finish.
        apply(Clock::kAdvanceToCommand, AdvanceToCommand{ 0, ClockEventBit(ClockEventClass::SkiSeasonOpen), 0 });
        for (u32 i = 0; i < 20'000 && Clock::Find(*scene)->Pacing.Advancing; ++i)
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        log.Frame(*scene, 16.0f, true);
        EXPECT_EQ(lines.Count("goal reached: Advance to the start of the season, after "), 1u) << lines.All();

        ASSERT_NO_FATAL_FAILURE(CoverWithSnow(*scene));
        apply(Construction::kPlace, FirstDescent::Restaurant(*scene, "kestrel.building.hut"));
        const u64 hut = Construction::Find(*scene)->Records.Last().Id;
        apply(Construction::kOpen, Construction::ObjectCommand{ hut });
        log.Frame(*scene, 16.0f, true);
        EXPECT_EQ(lines.Count("goal reached: Give your guests something to eat, after "), 1u) << lines.All();
        EXPECT_EQ(lines.Count("all goals reached, after "), 1u) << lines.All();
    }

    TEST(KestrelPlayLog, LogsEveryDayWithGuestsEvenWhenSeveralPassInOneFrame)
    {
        const u64 winter = OfferedWinters(1).at(0);
        OpeningResort plain(winter);
        plain.AdvanceToFirstOpenDay();
        const u64 startDay = plain.Day;
        const u64 endSecond = (startDay + 5) * kSecondsPerDay + 8 * 3'600;
        plain.AdvanceTo(endSecond);
        const auto plainDigest = StateDigest::Compute(*plain.Valley);

        OpeningResort resort(winter);
        resort.AdvanceToFirstOpenDay();
        PlayLines lines;
        PlayLog log;
        log.Start(*resort.Valley, "a new game");
        // Advance five full days without calling log.Frame in between.
        resort.AdvanceTo(endSecond);
        log.Frame(*resort.Valley, 16.0f, true);

        EXPECT_EQ(StateDigest::Compute(*resort.Valley), plainDigest) << "PlayLog must not change the simulation or its digest";

        const auto config = Clock::ConfigOf(*Clock::Find(*resort.Valley));
        for (u64 d = 0; d < 5; ++d)
        {
            const auto date = Calendar::DateOf((startDay + d) * kSecondsPerDay, config);
            const std::string dayText = std::format("{:04}-{:02}-{:02}", date.Year, date.Month, date.Day);
            EXPECT_EQ(lines.Count(std::format("The day {} had ", dayText)), 1u) << "missing day " << dayText << ":\n"
                                                                                << lines.All();
        }
        EXPECT_EQ(lines.Count("last seen at "), 0u) << "complete days should not say last seen:\n"
                                                    << lines.All();
    }

    TEST(KestrelPlayLog, LogsDaysWithoutGuestsInSeasonWithTheirReason)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        PlayLines lines;
        PlayLog log;
        log.Start(*resort.Valley, "a new game");

        // Off-season days (Nov 1..Dec 14) must not log "had no guests".
        resort.AdvanceToFirstOpenDay();
        EXPECT_EQ(lines.Count("had no guests"), 0u) << "off-season days should not log no guests:\n"
                                                    << lines.All();

        const auto config = Clock::ConfigOf(*Clock::Find(*resort.Valley));
        const auto dayText = [&](u64 day)
        {
            const auto date = Calendar::DateOf(day * kSecondsPerDay, config);
            return std::format("{:04}-{:02}-{:02}", date.Year, date.Month, date.Day);
        };

        // 1. No open lift (close before the day starts at midnight).
        resort.Apply(Construction::kClose, Construction::ObjectCommand{ resort.Tows[0] });
        ++resort.Day;
        resort.AdvanceToHour(8);
        const u64 noLiftDay = resort.Day;
        ++resort.Day;
        resort.AdvanceToHour(8);
        EXPECT_EQ(lines.Count(std::format("The day {} had no guests: no open lift", dayText(noLiftDay))), 1u) << lines.All();

        // 2. Lift open, return piste closed.
        resort.Apply(Construction::kTest, Construction::ObjectCommand{ resort.Tows[0] });
        resort.AdvanceTo(Clock::Now(*resort.Valley) + Construction::Find(*resort.Valley)->TestDurationSeconds);
        resort.Apply(Construction::kOpen, Construction::ObjectCommand{ resort.Tows[0] });
        resort.Apply(Construction::kClose, Construction::ObjectCommand{ resort.Runs[0] });
        // Who decided to come before it closed still comes, so the day after counts.
        ++resort.Day;
        resort.AdvanceToHour(8);
        const u64 closedPisteDay = resort.Day;
        ++resort.Day;
        resort.AdvanceToHour(8);
        EXPECT_EQ(lines.Count(std::format("The day {} had no guests:", dayText(closedPisteDay))), 1u) << lines.All();

        // 3. Open piste, pass price far too dear.
        resort.Apply(Construction::kOpen, Construction::ObjectCommand{ resort.Runs[0] });
        resort.Apply(Guests::kSetDayPassPriceCommand, Guests::SetDayPassPriceCommand{ 50'000 });
        const u64 dearDay = resort.Day;
        ++resort.Day;
        resort.AdvanceToHour(8);
        EXPECT_EQ(lines.Count(std::format("The day {} had no guests:", dayText(dearDay))), 1u) << lines.All();
        EXPECT_EQ(lines.Count("day pass costs"), 1u) << lines.All();

        // 4. Normal price, no snow on the run (clear snow before midnight so the next day opens dry).
        resort.Apply(Guests::kSetDayPassPriceCommand, Guests::SetDayPassPriceCommand{ 500 });
        ASSERT_NO_FATAL_FAILURE(CoverWithSnow(*resort.Valley, 0));
        ++resort.Day;
        resort.AdvanceToHour(8);
        ASSERT_NO_FATAL_FAILURE(CoverWithSnow(*resort.Valley, 0));
        const u64 dryDay = resort.Day;
        ++resort.Day;
        resort.AdvanceToHour(8);
        EXPECT_EQ(lines.Count(std::format("The day {} had no guests:", dayText(dryDay))), 1u) << lines.All();
        EXPECT_EQ(lines.Count("lacks snow"), 1u) << lines.All();
    }

    TEST(KestrelPlayLog, CashRiseOverFiveDaysReconcilesWithBusinessDays)
    {
        OpeningResort resort(OfferedWinters(1).at(0), 1, 5'000'000);
        resort.OpenRestaurant("kestrel.building.restaurant");
        resort.Apply(Construction::kPlace, FirstDescent::Restaurant(*resort.Valley, "kestrel.building.ticket_office"));
        resort.AdvanceToFirstOpenDay();

        // Measure from 08:00 on startDay to 08:00 five days later: subtract startDay's 00:00..08:00
        // flows already in cashBefore, and add the final morning's 00:00..08:00 flows in cashAfter.
        const u64 startDay = resort.Day;
        const Ledger::Money cashBefore = resort.Cash();
        const auto startCurrent = Economy::CurrentBusinessDay(*resort.Valley);
        const Ledger::Money beforeResult = startCurrent ? startCurrent->Flows.Result() : 0;
        resort.AdvanceTo((startDay + 5) * kSecondsPerDay + 8 * 3'600);
        const Ledger::Money cashAfter = resort.Cash();

        const auto* economy = Economy::Find(*resort.Valley);
        ASSERT_NE(economy, nullptr);
        Ledger::Money sumResult = 0;
        Ledger::Money sumPasses = 0;
        Ledger::Money sumFood = 0;
        u64 sumDayPasses = 0;
        u64 sumSeasonPasses = 0;
        i32 matched = 0;
        for (const auto& day : economy->Days)
        {
            const u64 dayNum = day.DayStart / kSecondsPerDay;
            if (dayNum >= startDay && dayNum < startDay + 5)
            {
                sumResult += day.Flows.Result();
                sumPasses += day.Flows.Passes;
                sumFood += day.Flows.Food;
                sumDayPasses += day.DayPassesSold;
                sumSeasonPasses += day.SeasonPassesSold;
                ++matched;
            }
        }
        ASSERT_EQ(matched, 5);
        const auto endCurrent = Economy::CurrentBusinessDay(*resort.Valley);
        const Ledger::Money afterResult = endCurrent ? endCurrent->Flows.Result() : 0;
        EXPECT_EQ(cashAfter - cashBefore, sumResult - beforeResult + afterResult)
            << "cashDelta=" << (cashAfter - cashBefore)
            << " sumResult=" << sumResult
            << " sumPasses=" << sumPasses
            << " sumFood=" << sumFood
            << " sumDayPasses=" << sumDayPasses
            << " sumSeasonPasses=" << sumSeasonPasses;
        EXPECT_GT(sumSeasonPasses, 0u) << "season passes contribute to cash beyond day-pass revenue";
    }

    TEST(KestrelPlayLog, DayLineListsSeasonPassesAndCashAddsUp)
    {
        OpeningResort resort(OfferedWinters(1).at(0), 1, 5'000'000);
        resort.OpenRestaurant("kestrel.building.restaurant");
        resort.Apply(Construction::kPlace, FirstDescent::Restaurant(*resort.Valley, "kestrel.building.ticket_office"));
        resort.AdvanceToFirstOpenDay();

        // Start cleanly at 00:00 of the next open day so no partial-day flows precede openingCash.
        const u64 targetDay = resort.Day + 1;
        resort.AdvanceTo(targetDay * kSecondsPerDay);
        const Ledger::Money openingCash = resort.Cash();

        PlayLines lines;
        PlayLog log;
        log.Start(*resort.Valley, "a new game");
        resort.AdvanceTo((targetDay + 1) * kSecondsPerDay);
        const Ledger::Money closingCash = resort.Cash();

        const auto config = Clock::ConfigOf(*Clock::Find(*resort.Valley));
        const auto date = Calendar::DateOf(targetDay * kSecondsPerDay, config);
        const std::string prefix = std::format("The day {:04}-{:02}-{:02} had ", date.Year, date.Month, date.Day);
        const auto matched = lines.Matching(prefix);
        ASSERT_EQ(matched.size(), 1u) << lines.All();
        const std::string& line = matched[0];

        const auto parseMoney = [](const std::string& s) -> Ledger::Money
        {
            return static_cast<Ledger::Money>(std::llround(std::stod(s) * static_cast<f64>(Ledger::kMinorUnitsPerWhole)));
        };
        const auto findField = [&](const std::string& pattern) -> std::optional<Ledger::Money>
        {
            std::smatch m;
            if (std::regex_search(line, m, std::regex(pattern)))
                return parseMoney(m[1].str());
            return std::nullopt;
        };

        const auto passes = findField(R"(, passes (-?[0-9]+\.[0-9]{2}))");
        const auto food = findField(R"(, food (-?[0-9]+\.[0-9]{2}))");
        const auto otherIncome = findField(R"(, other income (-?[0-9]+\.[0-9]{2}))");
        const auto costs = findField(R"(, costs (-?[0-9]+\.[0-9]{2}))");
        std::smatch seasonMatch;
        const bool hasSeason = std::regex_search(line, seasonMatch, std::regex(R"(, season passes ([0-9]+) \((-?[0-9]+\.[0-9]{2})\))"));

        ASSERT_TRUE(passes.has_value()) << line;
        ASSERT_TRUE(food.has_value()) << line;
        EXPECT_TRUE(hasSeason) << "day line should list season passes count and income:\n"
                               << line;
        const u64 seasonCount = hasSeason ? std::stoull(seasonMatch[1].str()) : 0u;
        const Ledger::Money seasonIncome = hasSeason ? parseMoney(seasonMatch[2].str()) : 0;
        EXPECT_GT(seasonCount, 0u) << line;
        EXPECT_GT(seasonIncome, 0) << line;

        const Ledger::Money listedNet = *passes + seasonIncome + *food + otherIncome.value_or(0) - costs.value_or(0);
        EXPECT_EQ(openingCash + listedNet, closingCash) << "line: " << line;
    }

    TEST(KestrelPlayLog, NeverWritesTheSameDayTwiceOverMidnightLoadAndNewGame)
    {
        const u64 winter = OfferedWinters(1).at(0);
        OpeningResort resort(winter);
        resort.AdvanceToFirstOpenDay();
        const u64 startDay = resort.Day;
        const auto config = Clock::ConfigOf(*Clock::Find(*resort.Valley));
        const auto dayPrefix = [&](u64 day)
        {
            const auto date = Calendar::DateOf(day * kSecondsPerDay, config);
            return std::format("The day {:04}-{:02}-{:02} had ", date.Year, date.Month, date.Day);
        };

        PlayLines lines;
        const auto completedCount = [&](u64 day)
        {
            u32 count = 0;
            for (const auto& line : lines.Matching(dayPrefix(day)))
            {
                if (!line.contains("had so far "))
                    ++count;
            }
            return count;
        };

        PlayLog log;
        log.Start(*resort.Valley, "a new game");

        // 1. Frame mid-day, then cross midnight at speed 3600 (multiple days in one burst) and Frame again.
        resort.AdvanceTo(startDay * kSecondsPerDay + 12 * 3'600);
        log.Frame(*resort.Valley, 16.0f, true);
        resort.Apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kMaxSpeed, 0 });
        for (u32 i = 0; i < 6'000 && Clock::Now(*resort.Valley) < (startDay + 3) * kSecondsPerDay + 10 * 3'600; ++i)
        {
            resort.Valley->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            if (i % 60 == 0)
                log.Frame(*resort.Valley, 16.0f, true);
        }
        log.Frame(*resort.Valley, 16.0f, true);
        ASSERT_GE(Clock::Now(*resort.Valley), (startDay + 3) * kSecondsPerDay);
        for (u64 d = 0; d < 3; ++d)
            EXPECT_EQ(completedCount(startDay + d), 1u) << "day " << (startDay + d) << " written wrong number of times:\n"
                                                        << lines.All();

        // 2. Save mid-day on day + 3, load into a new scene, and switch PlayLog to the loaded scene.
        const u64 loadDay = startDay + 3;
        const auto save = SaveGameSerializer::CaptureSceneState(*resort.Valley);
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(loaded).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        loaded->PinGameContent();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, save));
        Clock::Ensure(*loaded).StepBudgetMicroseconds = 0;
        loaded->OnUpdateRuntime(Timestep{ 0.0f });

        log.Stop();
        log.Start(*loaded, "continues");

        // Advancing the old scene past midnight must NOT write anything to log.
        const u32 countBeforeOld = lines.Count("");
        resort.AdvanceTo((loadDay + 1) * kSecondsPerDay + 8 * 3'600);
        EXPECT_EQ(lines.Count(""), countBeforeOld) << "old scene must not trigger PlayLog after Stop/Start:\n"
                                                   << lines.All();

        // Advancing the loaded scene past midnight must write loadDay as a completed day exactly once.
        const u64 loadedTarget = (loadDay + 1) * kSecondsPerDay + 8 * 3'600;
        const auto receipt = loaded->GetGameState().Commands.Submit(*loaded, Clock::kAdvanceToCommand, AdvanceToCommand{ loadedTarget, 0, 0 });
        ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
        for (u32 i = 0; i < 10'000 && Clock::Now(*loaded) < loadedTarget; ++i)
            loaded->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        log.Frame(*loaded, 16.0f, true);
        EXPECT_EQ(completedCount(loadDay), 1u) << lines.All();

        // 3. Starting a new game directly (without Stop) detaches the loaded scene and logs the new one once.
        OpeningResort fresh(winter);
        fresh.AdvanceToFirstOpenDay();
        log.Start(*fresh.Valley, "a new game");
        const u64 nextLoadedTarget = (loadDay + 2) * kSecondsPerDay + 8 * 3'600;
        const auto receipt2 = loaded->GetGameState().Commands.Submit(*loaded, Clock::kAdvanceToCommand, AdvanceToCommand{ nextLoadedTarget, 0, 0 });
        ASSERT_TRUE(receipt2.Accepted) << receipt2.Reason;
        for (u32 i = 0; i < 10'000 && Clock::Now(*loaded) < nextLoadedTarget; ++i)
            loaded->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        EXPECT_EQ(completedCount(loadDay + 1), 0u) << "previous loaded scene leaked after new game Start:\n"
                                                   << lines.All();

        // 4. In-place restore moving the clock backwards must not falsely write the aborted day.
        const u64 freshDay = fresh.Day;
        const auto morningSave = SaveGameSerializer::CaptureSceneState(*fresh.Valley);
        fresh.AdvanceTo(freshDay * kSecondsPerDay + 14 * 3'600);
        log.Frame(*fresh.Valley, 16.0f, true);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*fresh.Valley, morningSave));
        Clock::Ensure(*fresh.Valley).StepBudgetMicroseconds = 0;
        // Re-running Frame after the clock moved backwards inside the same day must not double-write.
        log.Frame(*fresh.Valley, 16.0f, true);
        fresh.AdvanceTo((freshDay + 1) * kSecondsPerDay + 8 * 3'600);
        log.Frame(*fresh.Valley, 16.0f, true);
        // startDay == freshDay in the same winter, so startDay was written once in step 1 and once in step 4 = 2 total.
        EXPECT_EQ(completedCount(freshDay), 2u) << lines.All();
    }

    TEST(KestrelPlayLog, MidnightWakeRecoveryIsNotDoubleCounted)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        // Use a quiet off-season day at 23:00 so only our two synthetic guests are present.
        const u64 targetDay = 5;
        const u64 midnight = (targetDay + 1) * kSecondsPerDay;
        resort.AdvanceTo(targetDay * kSecondsPerDay + 23 * 3'600);

        PlayLines lines;
        PlayLog log;
        log.Start(*resort.Valley, "a new game");

        auto& guests = Guests::Ensure(*resort.Valley);
        // Guest 1: wakes at exact midnight on a missing node (Spot == 0), so WakeOne recovers it into LeftToday.
        Guests::Guest wakeGuest;
        wakeGuest.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
        wakeGuest.Home = 999'999'999;
        wakeGuest.Where = 999'999'999;
        wakeGuest.Act = Guests::Activity::Deciding;
        wakeGuest.WakeAt = midnight;
        wakeGuest.Mood = 700;
        guests.Present.Add(wakeGuest);
        guests.Wakes.Add({ midnight, wakeGuest.Id });

        // Guest 2: still active past midnight, recovered by the midnight loop (not in LeftToday).
        Guests::Guest loopGuest;
        loopGuest.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
        loopGuest.Home = 999'999'999;
        loopGuest.Where = 999'999'999;
        loopGuest.Act = Guests::Activity::Deciding;
        loopGuest.WakeAt = midnight + 600;
        loopGuest.Mood = 700;
        guests.Present.Add(loopGuest);
        guests.Wakes.Add({ midnight + 600, loopGuest.Id });

        guests.ArrivedToday = 2;
        guests.PeakToday = 2;
        Guests::Recount(guests);

        resort.AdvanceTo(midnight);
        EXPECT_EQ(lines.Count("went home: 2 stranded"), 1u) << "midnight WakeOne recovery must not be counted twice:\n"
                                                            << lines.All();
    }

    TEST(KestrelPlayLog, NoGuestReasonTracksArrivalWindowAndLongestCause)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        resort.AdvanceToFirstOpenDay();
        const auto config = Clock::ConfigOf(*Clock::Find(*resort.Valley));
        const auto dayPrefix = [&](u64 day)
        {
            const auto date = Calendar::DateOf(day * kSecondsPerDay, config);
            return std::format("The day {:04}-{:02}-{:02} had no guests:", date.Year, date.Month, date.Day);
        };

        // Day A: pass too dear during arrival window (08:30..11:30), lift closed in the evening (18:00).
        const u64 dayA = resort.Day + 1;
        resort.AdvanceTo(dayA * kSecondsPerDay);
        resort.Apply(Guests::kSetDayPassPriceCommand, Guests::SetDayPassPriceCommand{ 50'000 });

        PlayLines lines;
        PlayLog log;
        log.Start(*resort.Valley, "a new game");

        resort.AdvanceTo(dayA * kSecondsPerDay + 18 * 3'600);
        resort.Apply(Construction::kClose, Construction::ObjectCommand{ resort.Tows[0] });
        resort.AdvanceTo((dayA + 1) * kSecondsPerDay);

        const auto dayALines = lines.Matching(dayPrefix(dayA));
        ASSERT_EQ(dayALines.size(), 1u) << lines.All();
        EXPECT_TRUE(dayALines[0].contains("day pass costs")) << "expected morning price reason, got: " << dayALines[0];
        EXPECT_FALSE(dayALines[0].contains("no open lift")) << "evening lift close must not overwrite morning reason: " << dayALines[0];

        // Day B: lift closed for first 30 min of arrival window (08:30..09:00), then opened so pass price
        // holds for the remaining ~2h29m (09:01..11:30), then lift closed again at 18:00.
        const u64 dayB = dayA + 1;
        resort.AdvanceTo(dayB * kSecondsPerDay + 9 * 3'600);
        resort.Apply(Construction::kTest, Construction::ObjectCommand{ resort.Tows[0] });
        resort.AdvanceTo(Clock::Now(*resort.Valley) + Construction::Find(*resort.Valley)->TestDurationSeconds);
        resort.Apply(Construction::kOpen, Construction::ObjectCommand{ resort.Tows[0] });
        resort.AdvanceTo(dayB * kSecondsPerDay + 18 * 3'600);
        resort.Apply(Construction::kClose, Construction::ObjectCommand{ resort.Tows[0] });
        resort.AdvanceTo((dayB + 1) * kSecondsPerDay);

        const auto dayBLines = lines.Matching(dayPrefix(dayB));
        ASSERT_EQ(dayBLines.size(), 1u) << lines.All();
        EXPECT_TRUE(dayBLines[0].contains("day pass costs")) << "expected longest arrival-window reason, got: " << dayBLines[0];
    }
} // namespace Kestrel::Tests
