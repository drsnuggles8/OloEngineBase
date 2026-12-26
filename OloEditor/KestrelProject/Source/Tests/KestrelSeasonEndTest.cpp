// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// The season's end (#2179): the clock stops once at the midnight after the last skiing day, the page's
// numbers are the ledger's, what it says the summer costs is what the summer costs, and both ways to the
// autumn arrive, also in a loaded game. Then a second winter plays and ends like the first.

#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/SeasonEnd/KestrelSeasonEnd.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Atmosphere/Climate.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        constexpr u32 kSeasonEnds = ClockEventBit(ClockEventClass::SkiSeasonClose);
        // A new game's calendar: 15 December 1950 and 15 April 1951.
        constexpr u64 kOpens = 44 * kSecondsPerDay, kCloses = 165 * kSecondsPerDay;
        constexpr u64 kAutumn = 365 * kSecondsPerDay, kSecondOpens = kOpens + kAutumn, kSecondCloses = kCloses + 366 * kSecondsPerDay;

        Ref<Scene> StartScene()
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            EXPECT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            scene->PinGameContent();
            return scene;
        }

        Ref<Scene> Load(const std::vector<u8>& save)
        {
            auto scene = StartScene();
            EXPECT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, save));
            Clock::Ensure(*scene).StepBudgetMicroseconds = 0;
            return scene;
        }

        void Apply(Scene& scene, std::string_view command, const auto& payload)
        {
            const auto receipt = scene.GetGameState().Commands.Submit(scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene.GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        }

        void AdvanceTo(Scene& scene, u64 second)
        {
            const auto receipt = scene.GetGameState().Commands.Submit(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ second, 0, 0 });
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            for (u32 i = 0; i < 200'000 && Clock::Now(scene) < second; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_EQ(Clock::Now(scene), second);
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        const Ledger::BookRecord& Book(const Scene& scene)
        {
            return *Ledger::FindBook(*Ledger::Find(scene), Construction::kBook);
        }

        i64 Shown(const Scene& scene, std::string_view column)
        {
            const auto cell = const_cast<Scene&>(scene).GetGameState().Views.GetColumn<i64>(SeasonEnd::kView, column);
            EXPECT_EQ(cell.size(), 1u) << column;
            return cell.empty() ? 0 : cell[0];
        }

        // A new game with a rope tow and a blue run beside it, both open, and a loan.
        void Build(Scene& scene)
        {
            World::OpenResort(scene);
            Clock::Ensure(scene).StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, FirstDescent::kNewGameMorning));
            const auto& records = Construction::Find(scene)->Records;
            ASSERT_NO_FATAL_FAILURE(Apply(scene, LiftTool::kBuildCommand, FirstDescent::Tow(scene)));
            const u64 lift = records.Last().Id;
            ASSERT_NO_FATAL_FAILURE(Apply(scene, PisteNetwork::kBuildTrail, FirstDescent::Run(scene, *LiftTool::FindBuilt(scene, lift))));
            const u64 run = records.Last().Id;
            ASSERT_NO_FATAL_FAILURE(Apply(scene, Construction::kTest, Construction::ObjectCommand{ lift }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, Clock::Now(scene) + Construction::Find(scene)->TestDurationSeconds));
            ASSERT_NO_FATAL_FAILURE(Apply(scene, Construction::kOpen, Construction::ObjectCommand{ lift }));
            ASSERT_NO_FATAL_FAILURE(Apply(scene, Construction::kOpen, Construction::ObjectCommand{ run }));
            ASSERT_NO_FATAL_FAILURE(Apply(scene, Economy::kDrawLoanCommand, Economy::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 500'000 }));
        }

        // The first winter once, for every test of this file: saved at its opening, an hour before its end, and
        // what the ledger held when it opened.
        struct FirstWinter
        {
            std::vector<u8> LastEvening;
            Ledger::OperatingLines Opening;
            Ledger::Money InterestBefore = 0;
            bool Played = false;
        };

        const FirstWinter& Winter()
        {
            static const FirstWinter winter = []
            {
                FirstWinter played;
                ResetWaterSystems();
                auto scene = StartScene();
                scene->PrepareNewGameWorld({ .Seed = 100'005 });
                GameModuleHost::GetActive()->StartWorld(*scene);
                const auto play = [&]
                {
                    ASSERT_NO_FATAL_FAILURE(Build(*scene));
                    ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, kOpens));
                    EXPECT_FALSE(SeasonEnd::Summarize(*scene)) << "no season is over yet";
                    EXPECT_EQ(scene->GetGameState().Views.GetRowCount(SeasonEnd::kView), 0u);
                    played.Opening = Economy::OperatingTotals(Book(*scene));
                    played.InterestBefore = Ledger::Balance(Book(*scene), Ledger::Account::Interest);
                    ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, kCloses - 3'600));
                    EXPECT_FALSE(SeasonEnd::Summarize(*scene)) << "its last day is not over";
                    played.LastEvening = SaveGameSerializer::CaptureSceneState(*scene);
                    played.Played = !played.LastEvening.empty();
                };
                play();
                return played;
            }();
            return winter;
        }

        // The clock at a player's speed until it stops or `until` is behind it.
        void PlayAt(Scene& scene, u32 speed, u32 stops, u64 until)
        {
            ASSERT_NO_FATAL_FAILURE(Apply(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, stops }));
            const auto& clock = *Clock::Find(scene);
            for (u32 i = 0; i < 20'000 && clock.Pacing.Speed != 0 && clock.State.Now < until; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
        }
    } // namespace

    TEST(KestrelSeasonEnd, ASeasonIsFoundOnceItIsOver)
    {
        const CalendarConfig config{ .StartYear = 1950, .StartMonth = 11, .StartDay = 1 };
        EXPECT_FALSE(SeasonEnd::LastSeason(0, config));
        EXPECT_FALSE(SeasonEnd::LastSeason(kCloses - 1, config));
        const SeasonEnd::Span first{ .OpenedAt = kOpens, .ClosedAt = kCloses, .PreviousClose = 0 };
        for (const u64 now : { kCloses, kAutumn, kSecondOpens, kSecondCloses - 1 })
            EXPECT_EQ(SeasonEnd::LastSeason(now, config), first) << now;
        EXPECT_EQ(SeasonEnd::LastSeason(kSecondCloses, config), (SeasonEnd::Span{ .OpenedAt = kSecondOpens, .ClosedAt = kSecondCloses, .PreviousClose = kCloses }))
            << "1952 is a leap year";
        // A world that begins in January is in its season already.
        const CalendarConfig january;
        EXPECT_FALSE(SeasonEnd::LastSeason(103 * kSecondsPerDay, january));
        EXPECT_EQ(SeasonEnd::LastSeason(104 * kSecondsPerDay, january), (SeasonEnd::Span{ .OpenedAt = 0, .ClosedAt = 104 * kSecondsPerDay, .PreviousClose = 0 }));
        EXPECT_EQ(SeasonEnd::NextMidnightOf(11, 1, kCloses, config), kAutumn);
        EXPECT_EQ(SeasonEnd::NextMidnightOf(11, 1, kAutumn, config), kAutumn + 366 * kSecondsPerDay) << "after now, not now";
    }

    // It runs after everything that writes what it reads, whatever is registered later.
    TEST(KestrelSeasonEnd, ThePublisherDeclaresWhatItReads)
    {
        const auto systems = GameModuleHost::GetActive()->GetSystems();
        const auto publisher = std::ranges::find(systems, SeasonEnd::kPublishSystem, &GameSystemInfo::Name);
        ASSERT_NE(publisher, systems.end());
        for (const std::string_view channel : { Clock::kClockChannel, Economy::kStateChannel, Ledger::kStateChannel, Reputation::kStateChannel, std::string_view("Kestrel.ConstructionState") })
            EXPECT_TRUE(std::ranges::contains(publisher->Reads, channel)) << channel;
    }

    TEST(KestrelSeasonEnd, EverySpeedStopsOnceAtTheEndOfTheLastDay)
    {
        ASSERT_TRUE(Winter().Played);
        for (const u32 speed : { 1u, 2u, 3u, 4u, 5u })
        {
            SCOPED_TRACE(speed);
            auto scene = Load(Winter().LastEvening);
            ASSERT_NO_FATAL_FAILURE(PlayAt(*scene, speed, kSeasonEnds, kCloses + 7'200));
            const auto& clock = *Clock::Find(*scene);
            EXPECT_EQ(clock.State.Now, kCloses);
            EXPECT_EQ(clock.Pacing.Speed, 0u);
            EXPECT_EQ(clock.Pacing.LastStop.Reason, ClockStopReason::Event);
            EXPECT_EQ(clock.Pacing.LastStop.EventClass, ClockEventClass::SkiSeasonClose);
            EXPECT_EQ(clock.Pacing.LastRunningSpeed, speed) << "Space goes on as before";
            EXPECT_EQ(scene->GetGameState().Views.GetRowCount(SeasonEnd::kView), 1u) << "the page has its numbers on the frame the clock stops";
            ASSERT_NO_FATAL_FAILURE(PlayAt(*scene, speed, kSeasonEnds, kCloses + 1'800));
            EXPECT_GE(clock.State.Now, kCloses + 1'800) << "and only once";
        }
        auto lab = Load(Winter().LastEvening);
        ASSERT_NO_FATAL_FAILURE(PlayAt(*lab, 5, 0, kCloses + 3'600));
        EXPECT_GE(Clock::Now(*lab), kCloses + 3'600) << "a speed that names no stop runs on";
        const auto refused = lab->GetGameState().Commands.Submit(*lab, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1, kAllClockEventsMask });
        EXPECT_FALSE(refused.Accepted) << "a speed stops for nothing else";
    }

    TEST(KestrelSeasonEnd, ItsNumbersAreTheLedgersAndASecondWinterFollows)
    {
        ASSERT_TRUE(Winter().Played);
        auto scene = Load(Winter().LastEvening);
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, kCloses));
        const auto summary = SeasonEnd::Summarize(*scene);
        ASSERT_TRUE(summary);
        const Ledger::OperatingLines season = Economy::OperatingTotals(Book(*scene)) - Winter().Opening;
        EXPECT_EQ(summary->Days, 121u);
        EXPECT_GT(summary->Guests, 0u);
        EXPECT_GT(summary->Income, 0);
        EXPECT_EQ(summary->Income, season.Income());
        EXPECT_EQ(summary->Costs, season.Costs());
        EXPECT_GT(summary->Interest, 0);
        EXPECT_EQ(summary->Interest, Ledger::Balance(Book(*scene), Ledger::Account::Interest) - Winter().InterestBefore);
        EXPECT_EQ(Shown(*scene, "Result"), season.Result() - summary->Interest);
        EXPECT_EQ(Shown(*scene, "Earned"), season.Income());
        EXPECT_EQ(Shown(*scene, "Spent"), season.Costs() + summary->Interest);
        u64 guests = 0;
        bool best = false, worst = false;
        for (const auto& day : Economy::Find(*scene)->Days)
        {
            if (day.DayStart < kOpens || day.DayStart >= kCloses)
                continue;
            guests += day.Visitors;
            EXPECT_LE(day.Flows.Result(), summary->BestResult);
            EXPECT_GE(day.Flows.Result(), summary->WorstResult);
            best |= day.DayStart == summary->BestDay && day.Flows.Result() == summary->BestResult;
            worst |= day.DayStart == summary->WorstDay && day.Flows.Result() == summary->WorstResult;
        }
        EXPECT_EQ(summary->Guests, guests);
        EXPECT_TRUE(best && worst);

        // A new resort had no rating to begin with.
        const auto& rated = Reputation::Find(*scene)->Days;
        ASSERT_GT(rated.Num(), 1);
        EXPECT_EQ(summary->Before, SeasonEnd::FirstRating::DuringSeason);
        EXPECT_EQ(summary->BeforeDay, rated[0].DayStart);
        EXPECT_EQ(summary->RatingBefore, rated[0].Rating);
        EXPECT_TRUE(summary->Rated);
        EXPECT_EQ(summary->RatingAfter, rated.Last().Rating);

        EXPECT_EQ(summary->Lifts, 1u);
        EXPECT_EQ(summary->Pistes, 1u);
        Ledger::Money paid = 0;
        for (const auto& record : Construction::Find(*scene)->Records)
            paid += record.Present && record.BuiltAt > 0 ? record.Paid : 0;
        EXPECT_EQ(summary->BuildingCost, paid);

        // The months until then cost what the page says, and nothing else.
        const auto cash = [&]
        { return Ledger::Balance(Book(*scene), Ledger::Account::Cash); };
        const Ledger::Money before = cash();
        const Ledger::OperatingLines spring = Economy::OperatingTotals(Book(*scene));
        EXPECT_GT(summary->LoansUntilAutumn, 0);
        EXPECT_GT(summary->LoansUntilOpening, summary->LoansUntilAutumn);
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, kAutumn));
        EXPECT_EQ(before - cash(), summary->LoansUntilAutumn);
        EXPECT_EQ(Economy::OperatingTotals(Book(*scene)), spring) << "no wages and no lift costs outside the season";
        EXPECT_EQ(Shown(*scene, "Earned"), season.Income()) << "the page can be opened again";
        EXPECT_EQ(Shown(*scene, "LoansUntilAutumn"), 0) << "1 November is here, and the next one is after the opening";
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, kSecondOpens));
        EXPECT_EQ(before - cash(), summary->LoansUntilOpening);

        // The second winter.
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, kSecondCloses - 3'600));
        const auto still = SeasonEnd::Summarize(*scene);
        ASSERT_TRUE(still);
        EXPECT_EQ(still->Days, 121u) << "the last season's page is whole until the next one is over";
        EXPECT_EQ(still->Income, summary->Income);
        EXPECT_EQ(still->Guests, summary->Guests);
        EXPECT_EQ(still->LoansUntilOpening, 0) << "there is no summer to skip in winter";
        ASSERT_NO_FATAL_FAILURE(PlayAt(*scene, 5, kSeasonEnds, kSecondCloses + 7'200));
        ASSERT_EQ(Clock::Now(*scene), kSecondCloses) << "it ends with a stop, too";
        const auto second = SeasonEnd::Summarize(*scene);
        ASSERT_TRUE(second);
        EXPECT_EQ(second->Season.OpenedAt, kSecondOpens);
        EXPECT_EQ(second->Days, 122u);
        EXPECT_GT(second->Guests, 0u);
        EXPECT_EQ(second->Before, SeasonEnd::FirstRating::AtOpening) << "the log reaches back over a whole season";
        EXPECT_EQ(second->RatingBefore, summary->RatingAfter);
        EXPECT_EQ(second->Lifts + second->Pistes + second->Buildings, 0u) << "nothing was built since";
    }

    namespace
    {
        template<typename T>
        T& Only(Scene& scene)
        {
            auto view = scene.GetAllEntitiesWith<T>();
            EXPECT_NE(view.begin(), view.end());
            return view.template get<T>(*view.begin());
        }
    } // namespace

    // The page made the two logs longer. A longer log is no other state: saves and traces carry the digest.
    TEST(KestrelSeasonEnd, HowManyDaysTheLogsKeepIsNotInTheDigest)
    {
        ASSERT_TRUE(Winter().Played);
        auto scene = Load(Winter().LastEvening);
        auto& days = Only<KestrelEconomyComponent>(*scene).Days;
        auto& rated = Only<KestrelReputationComponent>(*scene).Days;
        const auto digest = [&]
        { return StateDigest::Compute(*scene); };
        const Economy::BusinessDay day = days.Last();
        const Reputation::RatedDay rating = rated.Last();
        days.Empty();
        rated.Empty();
        for (i32 i = 0; i < Economy::kMaxBusinessDays; ++i)
        {
            days.Add(day);
            days.Last().Visitors = static_cast<u64>(i);
        }
        for (i32 i = 0; i < Reputation::kMaxRatedDays; ++i)
        {
            rated.Add(rating);
            rated.Last().Guests = static_cast<u64>(i);
        }
        const auto kept = digest();
        ++days.Last().Visitors;
        EXPECT_NE(digest(), kept) << "the newest day is in it";
        --days.Last().Visitors;
        ++rated.Last().Guests;
        EXPECT_NE(digest(), kept) << "and the newest rating";
        --rated.Last().Guests;
        ASSERT_EQ(digest(), kept);
        // What a build that keeps 400 and 60 days would hold after the same days.
        days.RemoveAt(0, days.Num() - 400);
        rated.RemoveAt(0, rated.Num() - 60);
        EXPECT_EQ(digest(), kept);
        days.RemoveAt(0, 1);
        EXPECT_NE(digest(), kept) << "one day fewer than it covers";
    }

    // A game saved by the build before, in its second winter or later: the first days of the season are gone.
    TEST(KestrelSeasonEnd, ASaveThatKeptFewerDaysSaysWhatItsTotalsAreOf)
    {
        ASSERT_TRUE(Winter().Played);
        std::vector<u8> save;
        Ledger::Money income = 0;
        {
            auto scene = Load(Winter().LastEvening);
            ASSERT_NO_FATAL_FAILURE(PlayAt(*scene, 5, kSeasonEnds, kCloses + 7'200));
            auto& days = Only<KestrelEconomyComponent>(*scene).Days;
            const i32 opening = days.IndexOfByPredicate([](const auto& day)
                                                        { return day.DayStart == kOpens; });
            ASSERT_GE(opening, 0);
            days.RemoveAt(0, opening + 40); // from 24 January on
            auto& rated = Only<KestrelReputationComponent>(*scene).Days;
            ASSERT_GT(rated.Num(), 60);
            rated.RemoveAt(0, rated.Num() - 60);
            for (const auto& day : days)
                income += day.Flows.Income();
            save = SaveGameSerializer::CaptureSceneState(*scene);
        }
        auto scene = Load(save);
        const auto summary = SeasonEnd::Summarize(*scene);
        ASSERT_TRUE(summary);
        EXPECT_EQ(summary->Days, 81u);
        EXPECT_EQ(summary->FirstDay, kOpens + 40 * kSecondsPerDay);
        EXPECT_EQ(summary->Income, income);
        Ledger::Money interest = 0;
        for (const u32 month : { 1u, 2u, 3u })
            interest += Ledger::MonthSummary(*Ledger::Find(*scene), Construction::kBook, { 1951, month }).Interest;
        EXPECT_GT(interest, 0);
        EXPECT_EQ(summary->Interest, interest) << "of the same days as everything else";
        EXPECT_EQ(summary->Before, SeasonEnd::FirstRating::None) << "the first rating is not in the log any more, and nothing is made up";
        EXPECT_TRUE(summary->Rated);
#if OLO_ENABLE_CSHARP_SCRIPTING
        ASSERT_TRUE(StartScriptRuntimeOnce());
        const SceneSession session(*scene);
        for (u32 i = 0; i < 3; ++i)
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        EXPECT_EQ(scene->FindEntityByName("Season Subtitle").GetComponent<UITextComponent>().m_Text, "15 December to 14 April. Only its last 81 days are known");
#endif
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    namespace
    {
        bool IsShown(Scene& scene, const char* name)
        {
            const Entity widget = scene.FindEntityByName(name);
            EXPECT_TRUE(static_cast<bool>(widget)) << name;
            // WidgetVisibility parks what it hides far to the right.
            return widget && widget.GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x < 50'000.0f;
        }

        void Frames(Scene& scene, u32 count)
        {
            for (u32 i = 0; i < count; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        }

        void Click(Scene& scene, const char* name)
        {
            for (const UIButtonState state : { UIButtonState::Pressed, UIButtonState::Hovered, UIButtonState::Normal })
            {
                scene.FindEntityByName(name).GetComponent<UIButtonComponent>().m_State = state;
                Frames(scene, 1);
            }
        }

        // Several commands follow each other: it is there once the clock has stood still for a while.
        u32 UntilItStands(Scene& scene)
        {
            u32 frames = 0;
            for (u32 still = 0; frames < 60'000 && still < 30; ++frames)
            {
                const u64 before = Clock::Now(scene);
                Frames(scene, 1);
                still = Clock::Now(scene) == before ? still + 1 : 0;
            }
            return frames;
        }

        // A loaded evening before the season's end, played to it by the HUD's own scripts.
        void PlayToTheEnd(Scene& scene, u32 speed)
        {
            Frames(scene, 2);
            EXPECT_FALSE(IsShown(scene, "Season Panel"));
            ASSERT_NO_FATAL_FAILURE(PlayAt(scene, speed, kSeasonEnds, kCloses + 7'200));
            Frames(scene, 3);
            ASSERT_EQ(Clock::Now(scene), kCloses);
            ASSERT_TRUE(IsShown(scene, "Season Panel")) << "the page opens by itself";
        }
    } // namespace

    TEST(KestrelSeasonEnd, ThePageOpensOnceAndLeadsToTheAutumnAlsoInALoadedGame)
    {
        ASSERT_TRUE(StartScriptRuntimeOnce());
        ASSERT_TRUE(Winter().Played);
        const u64 morning = CalendarConfig{}.LiftsOpenSecond;
        std::vector<u8> atTheEnd;
        {
            auto scene = Load(Winter().LastEvening);
            const SceneSession session(*scene);
            ASSERT_NO_FATAL_FAILURE(PlayToTheEnd(*scene, 5));
            const auto text = [&](const char* name)
            { return scene->FindEntityByName(name).GetComponent<UITextComponent>().m_Text; };
            EXPECT_EQ(text("Season Title"), "Winter 1950/51");
            EXPECT_EQ(text("Season Subtitle"), "15 December to 14 April");
            EXPECT_EQ(text("Season Next Name 1"), "Loan until 15 December");
            EXPECT_TRUE(text("Season Next Text 1").starts_with("-")) << text("Season Next Text 1");
            EXPECT_EQ(text("Season Next Name 2"), "Left for building");
            // A line with an arrow opens the panel that says more, and closing that leads back.
            struct Opens
            {
                const char* Line;
                const char* Panel;
                const char* Close;
            };
            for (const auto& [line, panel, close] : { Opens{ "Season Figure Line 0", "Finance Panel", "Finance Close" }, Opens{ "Season Line 3", "Reputation Panel", "Reputation Close" },
                                                      Opens{ "Season Next Line 1", "Finance Panel", "Finance Close" } })
            {
                SCOPED_TRACE(line);
                Click(*scene, line);
                EXPECT_TRUE(IsShown(*scene, panel));
                EXPECT_FALSE(IsShown(*scene, "Season Panel"));
                Click(*scene, close);
                EXPECT_FALSE(IsShown(*scene, panel));
                EXPECT_TRUE(IsShown(*scene, "Season Panel"));
            }
            // Going on to something else instead of closing it is no way back.
            Click(*scene, "Season Figure Line 0");
            Click(*scene, "Dock Build");
            Frames(*scene, 2);
            EXPECT_FALSE(IsShown(*scene, "Finance Panel"));
            Click(*scene, "Dock Build");
            Frames(*scene, 2);
            EXPECT_FALSE(IsShown(*scene, "Season Panel")) << "the build menu closed, not Finance";
            Click(*scene, "Resort Button");
            Click(*scene, "Resort Season");
            ASSERT_TRUE(IsShown(*scene, "Season Panel"));
            EXPECT_FALSE(IsShown(*scene, "Season Line 0")) << "the guests have no page of their own yet, and no arrow says so";
            EXPECT_TRUE(IsShown(*scene, "Season Way 0") && IsShown(*scene, "Season Way 1"));
            atTheEnd = SaveGameSerializer::CaptureSceneState(*scene);

            Click(*scene, "Season Way 2");
            EXPECT_FALSE(IsShown(*scene, "Season Panel"));
            Frames(*scene, 10);
            EXPECT_FALSE(IsShown(*scene, "Season Panel")) << "closed, it stays closed";
            EXPECT_EQ(Clock::Now(*scene), kCloses) << "and nothing is skipped";
            Click(*scene, "Resort Button");
            ASSERT_TRUE(IsShown(*scene, "Resort Panel") && IsShown(*scene, "Resort Season"));
            Click(*scene, "Resort Season");
            EXPECT_TRUE(IsShown(*scene, "Season Panel")) << "the resort's panel opens it again";
            EXPECT_FALSE(IsShown(*scene, "Resort Panel"));
            Click(*scene, "Season Way 0");
            RecordProperty("frames_to_the_autumn", static_cast<int>(UntilItStands(*scene)));
            EXPECT_EQ(Clock::Now(*scene), kAutumn + morning) << "day " << Clock::Now(*scene) / kSecondsPerDay << " instead of 1 November";
            EXPECT_FALSE(IsShown(*scene, "Season Panel"));
        }
        // The same end again, as after an earlier save of this winter: the clock went back while the HUD lived on.
        {
            auto scene = Load(Winter().LastEvening);
            const SceneSession session(*scene);
            const ClockState evening = Clock::Find(*scene)->State;
            ASSERT_NO_FATAL_FAILURE(PlayToTheEnd(*scene, 5));
            Click(*scene, "Season Way 2");
            Clock::Ensure(*scene).State = evening;
            ASSERT_NO_FATAL_FAILURE(PlayToTheEnd(*scene, 5));
        }
        // Which morning is the first with snow, without the page.
        std::optional<u64> snow;
        {
            auto scene = Load(atTheEnd);
            for (u64 day = 334; day < kSecondOpens / kSecondsPerDay && !snow; ++day) // from 1 October
            {
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, day * kSecondsPerDay + morning));
                const auto kind = scene->GetGameState().Views.GetColumn<u32>(Weather::kView, "Kind");
                ASSERT_EQ(kind.size(), 1u);
                if (static_cast<Climate::Precipitation>(kind[0]) == Climate::Precipitation::Snow)
                    snow = Clock::Now(*scene);
            }
        }
        ASSERT_TRUE(snow) << "this autumn has no snow in the valley; choose another winter";
        {
            auto scene = Load(atTheEnd);
            const SceneSession session(*scene);
            Frames(*scene, 3);
            ASSERT_TRUE(IsShown(*scene, "Season Panel")) << "saved at the season's end, the game opens on its page";
            Click(*scene, "Season Way 1");
            RecordProperty("frames_to_the_snow", static_cast<int>(UntilItStands(*scene)));
            EXPECT_EQ(Clock::Now(*scene), *snow) << "day " << Clock::Now(*scene) / kSecondsPerDay << " instead of " << *snow / kSecondsPerDay;
            const auto news = scene->FindEntityByName("Feed Text 0").GetComponent<UITextComponent>().m_Text;
            EXPECT_TRUE(news.starts_with("First snow: ")) << news;
        }
    }
#endif
} // namespace Kestrel::Tests
