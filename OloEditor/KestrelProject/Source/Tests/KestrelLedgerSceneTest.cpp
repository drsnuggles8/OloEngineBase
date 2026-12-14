// The resort ledger in a running scene (issue #1844): registered with the module,
// saved and restored by save-games, carried into Play, and published as the
// read-only views the finance screen will read.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelLedgerTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Ledger/KestrelLedgerComponent.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Serialization/Archive.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace Kestrel::Ledger;

    namespace
    {
        constexpr BookKey kValley{ 7, 1 };
        constexpr BookKey kGlacier{ 8, 1 };
        constexpr LedgerMonth kDec1950{ 1950, 12 };
        constexpr LedgerMonth kJan1951{ 1951, 1 };

        // Two books with every kind of record: balances, two months, a depreciating asset.
        void FillLedger(KestrelLedgerComponent& ledger)
        {
            ASSERT_TRUE(Posted(OpenBook(ledger, kValley, kDec1950, 2'000'000)));
            ASSERT_TRUE(Posted(OpenBook(ledger, kGlacier, kDec1950, 500'000)));
            ASSERT_TRUE(Posted(DrawLoan(ledger, kValley, kDec1950, 300'000)));
            ASSERT_TRUE(Posted(Capitalize(ledger, kValley, kDec1950, 1, 1'200'000, { DepreciationMethod::StraightLine, 0, 120, 0, 0 })));
            ASSERT_TRUE(Posted(RecordRevenue(ledger, kValley, kJan1951, RevenueCategory::PassSales, 90'000)));
            ASSERT_TRUE(Posted(RecordExpense(ledger, kGlacier, kJan1951, ExpenseCategory::Wages, 40'000)));
            ASSERT_TRUE(Posted(DepreciateThrough(ledger, kJan1951)));
        }
    } // namespace

    class KestrelLedgerScene : public KestrelSceneTest
    {
    };

    TEST_F(KestrelLedgerScene, TheLedgerIsRegisteredWithASaveGameSerializerAViewPublisherAndItsViews)
    {
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelLedgerComponent");
        ASSERT_NE(info, nullptr);
        EXPECT_TRUE(static_cast<bool>(info->SerializeSaveGame)) << "the ledger is part of save-games";

        const GameModuleRegistry* module = GameModuleHost::GetActive();
        ASSERT_NE(module, nullptr);
        for (const std::string_view view : { kBalancesView, kMonthsView, kYearsView, kPeriodsView, kAccountsView, kPublishView })
            EXPECT_NE(module->FindStateView(view), nullptr) << view;
        const auto systems = module->GetSystems();
        const auto publisher = std::ranges::find(systems, std::string(kPublishSystem), &GameSystemInfo::Name);
        ASSERT_NE(publisher, systems.end()) << "the view publisher is registered";
        EXPECT_FALSE(publisher->Parallel) << "it has not had the thread-safety audit";
        EXPECT_EQ(publisher->Reads, std::vector<std::string>{ std::string(kStateChannel) });
        EXPECT_EQ(publisher->Writes, std::vector<std::string>{ std::string(kViewChannel) });
    }

    TEST_F(KestrelLedgerScene, EnsureCreatesOneLedgerAndFindsItAgain)
    {
        EXPECT_EQ(Find(*m_Scene), nullptr);
        KestrelLedgerComponent& ledger = Ensure(*m_Scene);
        EXPECT_EQ(&Ensure(*m_Scene), &ledger) << "a second Ensure must not make a second ledger";
        EXPECT_EQ(Find(*m_Scene), &ledger);
        EXPECT_EQ(m_Scene->GetAllEntitiesWith<KestrelLedgerComponent>().size(), 1u);
    }

    // The save-game is how the books persist: a capture, a divergence and a restore
    // must give back exactly the books that were captured.
    TEST_F(KestrelLedgerScene, SaveGameRoundTripRestoresTheBooksExactly)
    {
        auto& ledger = Ensure(*m_Scene);
        ASSERT_FALSE(SetFinancialYearStartMonth(ledger, 13));
        ASSERT_TRUE(SetFinancialYearStartMonth(ledger, 1));
        FillLedger(ledger);
        ASSERT_TRUE(Posted(CloseThrough(ledger, kDec1950)));
        const KestrelLedgerComponent saved = *Find(*m_Scene);
        ASSERT_EQ(CheckInvariants(saved), "");

        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());

        // Diverge: more trade, another book, a retirement.
        KestrelLedgerComponent& live = *Find(*m_Scene);
        ASSERT_TRUE(Posted(RecordRevenue(live, kGlacier, kJan1951, RevenueCategory::Lodging, 5'000)));
        ASSERT_TRUE(Posted(OpenBook(live, { 9, 9 }, kJan1951, 1)));
        ASSERT_TRUE(Posted(RetireAsset(live, kValley, kJan1951, 1, 0)));
        ASSERT_FALSE(SameBooks(*Find(*m_Scene), saved));

        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, save));
        const KestrelLedgerComponent* restored = Find(*m_Scene);
        ASSERT_NE(restored, nullptr);
        EXPECT_TRUE(SameBooks(*restored, saved)) << "the restored books differ from the saved ones";
        EXPECT_EQ(YearSummary(*restored, kValley, 1951).Revenue, 90'000);
        EXPECT_EQ(CheckInvariants(*restored), "");
        ASSERT_NE(FindAsset(*restored, kValley, 1), nullptr);
        EXPECT_EQ(FindAsset(*restored, kValley, 1)->Accumulated, 10'000);

        // The restored ledger keeps working: depreciation resumes where it stopped.
        KestrelLedgerComponent& resumed = *Find(*m_Scene);
        EXPECT_EQ(RecordRevenue(resumed, kValley, kDec1950, RevenueCategory::PassSales, 1), PostingError::ClosedMonth);
        ASSERT_TRUE(Posted(DepreciateThrough(resumed, { 1951, 2 })));
        EXPECT_EQ(FindAsset(resumed, kValley, 1)->Accumulated, 20'000);
    }

    TEST_F(KestrelLedgerScene, AFailedMonthClosePausesAndRetriesThatBoundaryAfterRestore)
    {
        constexpr LedgerMonth november{ 1949, 11 };
        constexpr LedgerMonth december{ 1949, 12 };
        constexpr LedgerMonth january{ 1950, 1 };
        constexpr u64 february = 31 * kSecondsPerDay;
        constexpr Money largeCost = 5'000'000'000'000'000'000;
        constexpr DepreciationPolicy oneMonth{ DepreciationMethod::StraightLine, 0, 1, 0, 0 };

        auto& ledger = Ensure(*m_Scene);
        ASSERT_TRUE(Posted(OpenBook(ledger, kValley, november, 1'000'000)));
        ASSERT_TRUE(Posted(Capitalize(ledger, kValley, november, 1, largeCost, oneMonth)));
        ASSERT_TRUE(Posted(RetireAsset(ledger, kValley, december, 1, 0)));
        ASSERT_TRUE(Posted(ContributeCapital(ledger, kValley, december, largeCost)));
        const auto repaired = ledger;
        ASSERT_TRUE(Posted(Capitalize(ledger, kValley, december, 2, largeCost, oneMonth)));
        const auto before = ledger;
        auto& clock = Kestrel::Clock::Ensure(*m_Scene);
        m_Scene->CreateEntity("Weather").AddComponent<KestrelWeatherComponent>();
        clock.DriveTimeOfDay = false;
        clock.StepBudgetMicroseconds = 0;
        ASSERT_NE(Kestrel::Clock::Schedule(clock.State, february, ClockEventClass::Scheduled, 1), 0u);

        const AdvanceToCommand command{ february + kSecondsPerDay, 0, 0 };
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Kestrel::Clock::kAdvanceToCommand, command).Accepted);
        RunFrames(1, 0.0f);
        EXPECT_EQ(clock.State.Now, february);
        EXPECT_LT(clock.State.CalendarCursor, february);
        EXPECT_EQ(clock.Pacing.LastStop.Reason, ClockStopReason::MonthCloseFailed);
        EXPECT_FALSE(clock.Pacing.Advancing);
        EXPECT_EQ(clock.Pacing.Speed, 0u);
        EXPECT_EQ(clock.State.Delivered[static_cast<sizet>(ClockEventClass::MonthEnd)], 0u);
        EXPECT_EQ(clock.State.Delivered[static_cast<sizet>(ClockEventClass::Scheduled)], 0u);
        EXPECT_TRUE(SameBooks(ledger, before));
        ASSERT_NE(Weather::Find(*m_Scene), nullptr);
        EXPECT_EQ(Weather::Find(*m_Scene)->DayStart, february - kSecondsPerDay);
        const auto* simulation = Simulation::Find(*m_Scene);
        ASSERT_NE(simulation, nullptr);
        const auto weatherRng = Simulation::EffectiveRng(*simulation, RngDomain::Weather);
        const auto shownMonth = m_Scene->GetGameState().Views.GetColumn<u32>(Kestrel::Clock::kView, Kestrel::Clock::kViewMonth);
        ASSERT_EQ(shownMonth.size(), 1u);
        EXPECT_EQ(shownMonth.front(), january.Month);

        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto resumed = Scene::Create();
        resumed->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*resumed, save));
        auto* resumedClock = Kestrel::Clock::Find(*resumed);
        ASSERT_NE(resumedClock, nullptr);
        ASSERT_TRUE(resumed->GetGameState().Commands.Submit(*resumed, Kestrel::Clock::kSetSpeedCommand, SetSimulationSpeedCommand{}).Accepted);
        resumed->OnUpdateRuntime(Timestep{ 1.0f });
        EXPECT_EQ(resumedClock->Pacing.LastStop.Reason, ClockStopReason::MonthCloseFailed);
        EXPECT_EQ(resumedClock->State.Now, february);
        ASSERT_NE(Weather::Find(*resumed), nullptr);
        EXPECT_EQ(Weather::Find(*resumed)->DayStart, february - kSecondsPerDay);
        ASSERT_NE(Simulation::Find(*resumed), nullptr);
        EXPECT_EQ(Simulation::EffectiveRng(*Simulation::Find(*resumed), RngDomain::Weather), weatherRng);

        *Find(*resumed) = repaired;
        ASSERT_TRUE(resumed->GetGameState().Commands.Submit(*resumed, Kestrel::Clock::kAdvanceToCommand, command).Accepted);
        resumed->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(resumedClock->State.Now, command.Target);
        EXPECT_EQ(resumedClock->State.Delivered[static_cast<sizet>(ClockEventClass::MonthEnd)], 1u);
        EXPECT_EQ(resumedClock->State.Delivered[static_cast<sizet>(ClockEventClass::Scheduled)], 1u);
        EXPECT_EQ(Weather::Find(*resumed)->DayStart, command.Target);
        EXPECT_EQ(FindBook(*Find(*resumed), kValley)->ClosedThrough, january.ToIndex());
        EXPECT_EQ(CheckInvariants(*Find(*resumed)), "");
    }

    TEST_F(KestrelLedgerScene, AFailedMonthCloseRollsBackEconomyRestructuringAlertAndEmitsOnceOnRecovery)
    {
        constexpr LedgerMonth november{ 1949, 11 };
        constexpr LedgerMonth december{ 1949, 12 };
        constexpr LedgerMonth january{ 1950, 1 };
        constexpr u64 february = 31 * kSecondsPerDay;
        constexpr Money largeCost = 5'000'000'000'000'000'000;
        constexpr DepreciationPolicy oneMonth{ DepreciationMethod::StraightLine, 0, 1, 0, 0 };

        auto& ledger = Ensure(*m_Scene);
        // Distressed resort book (Cash = -400 000, TotalEquity < 0) so Economy::SettleMonthClose enters Restructuring.
        ASSERT_TRUE(Posted(OpenBook(ledger, Construction::kBook, november, 100'000)));
        ASSERT_TRUE(Posted(RecordExpense(ledger, Construction::kBook, january, ExpenseCategory::Maintenance, 500'000)));
        // Second book with an overflowing depreciation asset so CloseThrough fails after SettleMonthClose.
        ASSERT_TRUE(Posted(OpenBook(ledger, kValley, november, 1'000'000)));
        ASSERT_TRUE(Posted(Capitalize(ledger, kValley, november, 1, largeCost, oneMonth)));
        ASSERT_TRUE(Posted(RetireAsset(ledger, kValley, december, 1, 0)));
        ASSERT_TRUE(Posted(ContributeCapital(ledger, kValley, december, largeCost)));
        const auto repaired = ledger;
        ASSERT_TRUE(Posted(Capitalize(ledger, kValley, december, 2, largeCost, oneMonth)));

        auto& economy = Economy::Ensure(*m_Scene);
        economy.DistressSetting = 1; // Soft
        auto& clock = Kestrel::Clock::Ensure(*m_Scene);
        clock.DriveTimeOfDay = false;
        clock.StepBudgetMicroseconds = 0;

        auto countQueuedAlerts = [](const ClockState& state)
        {
            u32 count = 0;
            for (const ClockEvent& ev : state.Queue.Events())
            {
                if (ev.Class == ClockEventClass::Alert)
                    ++count;
            }
            return count;
        };

        const AdvanceToCommand command{ february + kSecondsPerDay, 0, 0 };
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Kestrel::Clock::kAdvanceToCommand, command).Accepted);
        RunFrames(1, 0.0f);
        for (int i = 0; i < 64 && clock.Pacing.Advancing; ++i)
            RunFrames(1, 0.0f);

        EXPECT_EQ(clock.Pacing.LastStop.Reason, ClockStopReason::MonthCloseFailed);
        EXPECT_EQ(Economy::Find(*m_Scene)->Stage, Economy::DistressStage::Healthy);
        EXPECT_EQ(clock.State.Delivered[static_cast<sizet>(ClockEventClass::Alert)], 0u);
        EXPECT_EQ(countQueuedAlerts(clock.State), 0u) << "Failed month close must not leave a restructuring alert queued";

        // A second failed retry must not queue an alert either.
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Kestrel::Clock::kSetSpeedCommand, SetSimulationSpeedCommand{}).Accepted);
        RunFrames(1, 1.0f);
        EXPECT_EQ(clock.Pacing.LastStop.Reason, ClockStopReason::MonthCloseFailed);
        EXPECT_EQ(countQueuedAlerts(clock.State), 0u);

        // Repair the overflowing asset and advance: close succeeds and emits exactly one alert.
        *Find(*m_Scene) = repaired;
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Kestrel::Clock::kAdvanceToCommand, command).Accepted);
        RunFrames(1, 0.0f);
        for (int i = 0; i < 64 && clock.Pacing.Advancing; ++i)
            RunFrames(1, 0.0f);

        EXPECT_EQ(clock.State.Now, command.Target);
        EXPECT_EQ(Economy::Find(*m_Scene)->Stage, Economy::DistressStage::Restructuring);
        EXPECT_EQ(clock.State.Delivered[static_cast<sizet>(ClockEventClass::Alert)], 1u);
        EXPECT_EQ(countQueuedAlerts(clock.State), 0u);
    }

    // An undepreciated asset whose policy also names a useful life saves and loads.
    TEST_F(KestrelLedgerScene, ASaveWithAnUndepreciatedAssetPastItsLifeLoads)
    {
        KestrelLedgerComponent& ledger = Ensure(*m_Scene);
        ASSERT_TRUE(Posted(OpenBook(ledger, kValley, kDec1950, 50'000)));
        ASSERT_TRUE(Posted(Capitalize(ledger, kValley, kDec1950, 1, 12'000, { DepreciationMethod::None, 0, 12, 0, 0 })));
        ASSERT_TRUE(Posted(DepreciateThrough(ledger, { 1952, 6 })));
        const KestrelLedgerComponent saved = ledger;
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);

        Ref<Scene> fresh = Scene::Create();
        fresh->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*fresh, save)) << "the ledger refused its own save";
        ASSERT_NE(Find(*fresh), nullptr);
        EXPECT_TRUE(SameBooks(*Find(*fresh), saved));
    }

    // A restore into a scene that never had a ledger brings the ledger's entity back.
    TEST_F(KestrelLedgerScene, ASaveRestoresIntoASceneThatHasNoLedger)
    {
        FillLedger(Ensure(*m_Scene));
        const KestrelLedgerComponent saved = *Find(*m_Scene);
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);

        Ref<Scene> fresh = Scene::Create();
        fresh->SetRenderingEnabled(false);
        ASSERT_EQ(Find(*fresh), nullptr);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*fresh, save));
        const KestrelLedgerComponent* restored = Find(*fresh);
        ASSERT_NE(restored, nullptr);
        EXPECT_TRUE(SameBooks(*restored, saved));
    }

    // A save is a file from outside the process. Books that do not balance are
    // refused with the whole load, never restored and never silently repaired.
    TEST_F(KestrelLedgerScene, ASaveWhoseBooksDoNotBalanceIsRefused)
    {
        FillLedger(Ensure(*m_Scene));
        KestrelLedgerComponent& ledger = *Find(*m_Scene);
        ledger.Books[0].Balances[static_cast<sizet>(Account::Cash)] += 1; // a corrupt book
        ASSERT_NE(CheckInvariants(ledger), "");
        const std::vector<u8> corrupt = SaveGameSerializer::CaptureSceneState(*m_Scene);

        Ref<Scene> fresh = Scene::Create();
        fresh->SetRenderingEnabled(false);
        EXPECT_FALSE(SaveGameSerializer::RestoreSceneState(*fresh, corrupt)) << "the load must be refused";
        EXPECT_EQ(Find(*fresh), nullptr) << "and nothing of the corrupt ledger may be left behind";
    }

    // A record count larger than the bytes left in the save is refused before
    // anything is allocated: a corrupt count must not ask for gigabytes.
    TEST_F(KestrelLedgerScene, ASaveWhoseRecordCountExceedsItsBytesIsRefusedBeforeAllocating)
    {
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelLedgerComponent");
        ASSERT_NE(info, nullptr);
        KestrelLedgerComponent ledger;
        FillLedger(ledger);
        std::vector<u8> bytes;
        {
            FMemoryWriter writer(bytes);
            info->SerializeSaveGame(writer, &ledger);
        }

        // The months count follows the header (version, account count, posting
        // count, fiscal start month, next asset id), the book count and the books.
        constexpr sizet kBookBytes = 2 * 8 + 8 + 4 + kAccountCount * 8;
        const sizet monthsCountAt = 4 + 4 + 8 + 4 + 8 + 4 + static_cast<sizet>(ledger.Books.Num()) * kBookBytes;
        ASSERT_LT(monthsCountAt + sizeof(u32), bytes.size());
        // Version 1 had no fiscal years or closed months; version 3 no asset-id
        // allocator (#1990). Both are refused (D-6).
        for (const u32 previousVersion : { 1u, 3u })
        {
            auto oldVersion = bytes;
            std::memcpy(oldVersion.data(), &previousVersion, sizeof(previousVersion));
            FMemoryReader oldReader(oldVersion);
            KestrelLedgerComponent incompatible;
            info->SerializeSaveGame(oldReader, &incompatible);
            EXPECT_TRUE(oldReader.IsError()) << "ledger save version " << previousVersion << " is refused";
        }

        u32 savedMonths = 0;
        std::memcpy(&savedMonths, bytes.data() + monthsCountAt, sizeof(u32));
        ASSERT_EQ(savedMonths, static_cast<u32>(ledger.Months.Num())) << "the offset no longer points at the months count";

        // An intact save loads.
        {
            KestrelLedgerComponent loaded;
            FMemoryReader reader(bytes);
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_FALSE(reader.IsError());
            EXPECT_TRUE(SameBooks(loaded, ledger));
        }
        // A million month records cannot fit in what is left.
        const u32 corrupt = 1'000'000;
        std::memcpy(bytes.data() + monthsCountAt, &corrupt, sizeof(u32));
        KestrelLedgerComponent loaded;
        FMemoryReader reader(bytes);
        info->SerializeSaveGame(reader, &loaded);
        EXPECT_TRUE(reader.IsError()) << "the load must be refused";
        // Refused at the count: the reader stopped right after it. A loader that
        // allocated and then read records until the bytes ran out would stand at
        // the end of the save instead.
        EXPECT_EQ(reader.Tell(), static_cast<i64>(monthsCountAt + sizeof(u32))) << "the count was not refused before reading records";
        EXPECT_EQ(loaded.Books.Num(), 0) << "a refused load leaves no books behind";
    }

    // The months view covers 24 calendar months, not 24 records: a book that posts
    // once a year shows the last two of those months, not decades of them.
    TEST_F(KestrelLedgerScene, TheMonthsViewCoversTwentyFourCalendarMonths)
    {
        KestrelLedgerComponent& ledger = Ensure(*m_Scene);
        ASSERT_TRUE(Posted(OpenBook(ledger, kValley, { 1950, 3 }, 1'000)));
        for (i32 year = 1950; year <= 1960; ++year)
            ASSERT_TRUE(Posted(RecordRevenue(ledger, kValley, { year, 3 }, RevenueCategory::Lodging, 10)));
        RunFrames(1);
        const auto years = m_Scene->GetGameState().Views.GetColumn<i32>(kMonthsView, kColumnYear);
        ASSERT_FALSE(years.empty());
        EXPECT_EQ(*std::ranges::min_element(years), 1959) << "March 1958 is 24 months before March 1960, outside the window";
        EXPECT_EQ(*std::ranges::max_element(years), 1960);
    }

    // Play runs on a copy of the edit scene; the books must come along, and the
    // copy's postings must not reach the edit scene.
    TEST_F(KestrelLedgerScene, SceneCopyForPlayCarriesTheBooks)
    {
        FillLedger(Ensure(*m_Scene));
        const KestrelLedgerComponent saved = *Find(*m_Scene);

        Ref<Scene> playing = Scene::Copy(m_Scene);
        KestrelLedgerComponent* copied = Find(*playing);
        ASSERT_NE(copied, nullptr);
        EXPECT_TRUE(SameBooks(*copied, saved));

        ASSERT_TRUE(Posted(RecordRevenue(*copied, kValley, kJan1951, RevenueCategory::Rental, 1'000)));
        EXPECT_TRUE(SameBooks(*Find(*m_Scene), saved)) << "the play scene's posting reached the edit scene";
    }

    // The finance screen reads the books through three column views. Balances are
    // in their natural sign; months and years carry raw debits and credits per account.
    TEST_F(KestrelLedgerScene, TheViewsPublishBalancesMonthlyAndYearlyActivity)
    {
        FillLedger(Ensure(*m_Scene));
        RunFrames(1);
        const GameStateViewStore& views = m_Scene->GetGameState().Views;
        const KestrelLedgerComponent& ledger = *Find(*m_Scene);

        // Balances: two books, every account.
        const auto resort = views.GetColumn<u64>(kBalancesView, kColumnResort);
        const auto account = views.GetColumn<u32>(kBalancesView, kColumnAccount);
        const auto balance = views.GetColumn<i64>(kBalancesView, kColumnBalance);
        ASSERT_EQ(balance.size(), 2 * kAccountCount);
        ASSERT_EQ(resort.size(), balance.size());
        ASSERT_EQ(account.size(), balance.size());
        EXPECT_EQ(resort[0], kValley.Resort) << "books in key order";
        EXPECT_EQ(resort[kAccountCount], kGlacier.Resort);
        const BookRecord& valley = *FindBook(ledger, kValley);
        for (sizet a = 0; a < kAccountCount; ++a)
        {
            EXPECT_EQ(account[a], static_cast<u32>(a));
            EXPECT_EQ(balance[a], Balance(valley, static_cast<Account>(a))) << kAccounts[a].Name;
        }
        EXPECT_EQ(balance[static_cast<sizet>(Account::Loans)], 300'000) << "a loan owed is positive, its natural sign";

        // Months: one row per account with activity; their debits less credits per
        // account and book add up to the balances.
        const auto monthResort = views.GetColumn<u64>(kMonthsView, kColumnResort);
        const auto monthYear = views.GetColumn<i32>(kMonthsView, kColumnYear);
        const auto monthMonth = views.GetColumn<u32>(kMonthsView, kColumnMonth);
        const auto monthAccount = views.GetColumn<u32>(kMonthsView, kColumnAccount);
        const auto monthDebits = views.GetColumn<i64>(kMonthsView, kColumnDebits);
        const auto monthCredits = views.GetColumn<i64>(kMonthsView, kColumnCredits);
        ASSERT_FALSE(monthDebits.empty());
        ASSERT_EQ(monthCredits.size(), monthDebits.size());
        std::array<Money, kAccountCount> valleyFromMonths{};
        for (sizet row = 0; row < monthDebits.size(); ++row)
        {
            EXPECT_TRUE(monthDebits[row] != 0 || monthCredits[row] != 0) << "a row without activity was published";
            EXPECT_TRUE((monthYear[row] == 1950 && monthMonth[row] == 12) || (monthYear[row] == 1951 && monthMonth[row] == 1));
            if (monthResort[row] == kValley.Resort)
                valleyFromMonths[monthAccount[row]] += monthDebits[row] - monthCredits[row];
        }
        for (sizet a = 0; a < kAccountCount; ++a)
            EXPECT_EQ(valleyFromMonths[a], valley.Balances[a]) << kAccounts[a].Name;

        // Years: December 1950's opening and January 1951's trade share the
        // financial year that starts in May 1950.
        const auto yearYear = views.GetColumn<i32>(kYearsView, kColumnYear);
        const auto yearResort = views.GetColumn<u64>(kYearsView, kColumnResort);
        const auto yearAccount = views.GetColumn<u32>(kYearsView, kColumnAccount);
        const auto yearCredits = views.GetColumn<i64>(kYearsView, kColumnCredits);
        ASSERT_FALSE(yearCredits.empty());
        const PeriodSummary valley1950 = YearSummary(ledger, kValley, 1950);
        bool sawPassSales = false;
        for (sizet row = 0; row < yearCredits.size(); ++row)
        {
            if (yearResort[row] == kValley.Resort && yearYear[row] == 1950 && yearAccount[row] == static_cast<u32>(Account::PassSales))
            {
                EXPECT_EQ(yearCredits[row], valley1950.Credits[static_cast<sizet>(Account::PassSales)]);
                sawPassSales = true;
            }
        }
        EXPECT_TRUE(sawPassSales);
        for (const u32 clamped : views.GetColumn<u32>(kYearsView, kColumnClamped))
            EXPECT_EQ(clamped, 0u) << "no year total here reaches the end of the range";

        // A complete publish carries one serial, the one the ledger recorded.
        const auto serial = views.GetColumn<u64>(kPublishView, kColumnSerial);
        ASSERT_EQ(serial.size(), 1u);
        EXPECT_NE(serial[0], 0u);
        EXPECT_EQ(serial[0], Find(*m_Scene)->PublishedSerial);

        // Unchanged books are not published again; a posting is.
        const u64 version = views.GetVersion(kBalancesView);
        RunFrames(2);
        EXPECT_EQ(views.GetVersion(kBalancesView), version) << "nothing changed, nothing republished";
        ASSERT_TRUE(Posted(RecordRevenue(*Find(*m_Scene), kGlacier, kJan1951, RevenueCategory::SkiSchool, 1'234)));
        RunFrames(1);
        EXPECT_EQ(views.GetVersion(kBalancesView), version + 1);
        EXPECT_EQ(views.GetColumn<i64>(kBalancesView, kColumnBalance)[kAccountCount + static_cast<sizet>(Account::SkiSchool)], 1'234);
    }

    // A scene file can hold two ledger entries. The views show the first by
    // entity id; when it goes, they must show the other one's books, not keep
    // the removed one's rows.
    TEST_F(KestrelLedgerScene, WhenTheScenesLedgerChangesTheViewsFollow)
    {
        // B is the scene's ledger and is published...
        Entity second = m_Scene->CreateEntityWithUUID(UUID(2), "Ledger B");
        ASSERT_TRUE(Posted(OpenBook(second.AddComponent<KestrelLedgerComponent>(), kGlacier, kJan1951, 200)));
        RunFrames(1);
        const GameStateViewStore& views = m_Scene->GetGameState().Views;
        ASSERT_EQ(views.GetColumn<u64>(kBalancesView, kColumnResort).size(), kAccountCount);
        EXPECT_EQ(views.GetColumn<u64>(kBalancesView, kColumnResort)[0], kGlacier.Resort);

        // ...then A, with a lower id, takes over and is published in its place...
        Entity first = m_Scene->CreateEntityWithUUID(UUID(1), "Ledger A");
        ASSERT_TRUE(Posted(OpenBook(first.AddComponent<KestrelLedgerComponent>(), kValley, kJan1951, 100)));
        ASSERT_EQ(Find(*m_Scene), &first.GetComponent<KestrelLedgerComponent>());
        RunFrames(1);
        EXPECT_EQ(views.GetColumn<u64>(kBalancesView, kColumnResort)[0], kValley.Resort);

        // ...and goes. B's own revision has not changed since it was published.

        const KestrelLedgerComponent removedA = first.GetComponent<KestrelLedgerComponent>();
        first.RemoveComponent<KestrelLedgerComponent>();
        RunFrames(1);
        const auto resorts = views.GetColumn<u64>(kBalancesView, kColumnResort);
        ASSERT_EQ(resorts.size(), kAccountCount);
        EXPECT_EQ(resorts[0], kGlacier.Resort) << "the views still show the removed ledger's books";
        EXPECT_EQ(views.GetColumn<i64>(kBalancesView, kColumnBalance)[static_cast<sizet>(Account::Cash)], 200);

        // An undo puts A back as it was, published counters included: it is the
        // scene's ledger again, and the views must follow it back.
        first.AddComponent<KestrelLedgerComponent>(removedA);
        ASSERT_EQ(Find(*m_Scene), &first.GetComponent<KestrelLedgerComponent>());
        RunFrames(1);
        EXPECT_EQ(views.GetColumn<u64>(kBalancesView, kColumnResort)[0], kValley.Resort) << "the views kept B's books after A came back";
    }

    // A ledger copied into another scene (a paste, a copy between stores) carries
    // its publish bookkeeping from the first store. Store versions start from the
    // same small numbers everywhere, so only a serial unique to each publish tells
    // the new store has never shown this ledger.
    TEST_F(KestrelLedgerScene, ALedgerCopiedIntoAnotherSceneIsPublishedThere)
    {
        FillLedger(Ensure(*m_Scene));
        RunFrames(1);
        const KestrelLedgerComponent published = *Find(*m_Scene);
        ASSERT_NE(published.PublishedSerial, 0u);

        Ref<Scene> other = Scene::Create();
        other->SetRenderingEnabled(false);
        other->OnUpdateRuntime(Timestep{ kStep }); // no ledger yet: it publishes empty views
        ASSERT_EQ(other->GetGameState().Views.GetRowCount(kBalancesView), 0u);

        Entity pasted = other->CreateEntity("Pasted ledger");
        pasted.AddComponent<KestrelLedgerComponent>(published);
        other->OnUpdateRuntime(Timestep{ kStep });
        const auto resorts = other->GetGameState().Views.GetColumn<u64>(kBalancesView, kColumnResort);
        ASSERT_EQ(resorts.size(), 2 * kAccountCount) << "the pasted ledger's books were never published in the new scene";
        EXPECT_EQ(resorts[0], kValley.Resort);
    }

    // A scene without a ledger still publishes the views, empty, so a reader sees
    // "no books" rather than "never published".
    TEST_F(KestrelLedgerScene, ASceneWithoutALedgerPublishesEmptyViews)
    {
        RunFrames(1);
        const GameStateViewStore& views = m_Scene->GetGameState().Views;
        EXPECT_GE(views.GetVersion(kBalancesView), 1u);
        EXPECT_EQ(views.GetRowCount(kBalancesView), 0u);
        EXPECT_EQ(views.GetRowCount(kMonthsView), 0u);
        EXPECT_EQ(views.GetRowCount(kYearsView), 0u);
        EXPECT_EQ(views.GetRowCount(kPeriodsView), 0u);
        EXPECT_EQ(views.GetRowCount(kAccountsView), kAccountCount);
    }

    TEST_F(KestrelLedgerScene, PeriodsAndAccountsViewsPublishDerivedSummariesAndChartMetadata)
    {
        KestrelLedgerComponent& ledger = Ensure(*m_Scene);
        FillLedger(ledger);
        ASSERT_TRUE(Posted(PayInterest(ledger, kValley, kJan1951, 3'500)));
        ASSERT_TRUE(Posted(RepayLoan(ledger, kValley, kJan1951, 50'000)));
        RunFrames(1);

        const GameStateViewStore& views = m_Scene->GetGameState().Views;

        // Chart-of-accounts metadata matches kAccounts 1-for-1.
        const auto metaAccount = views.GetColumn<u32>(kAccountsView, kColumnAccount);
        const auto metaClass = views.GetColumn<u32>(kAccountsView, kColumnClass);
        const auto metaDebit = views.GetColumn<u32>(kAccountsView, kColumnDebitNormal);
        const auto metaOperating = views.GetColumn<u32>(kAccountsView, kColumnOperating);
        ASSERT_EQ(metaAccount.size(), kAccountCount);
        for (sizet a = 0; a < kAccountCount; ++a)
        {
            EXPECT_EQ(metaAccount[a], static_cast<u32>(kAccounts[a].Id));
            EXPECT_EQ(metaClass[a], static_cast<u32>(kAccounts[a].Class));
            EXPECT_EQ(metaDebit[a], kAccounts[a].DebitNormal ? 1u : 0u);
            EXPECT_EQ(metaOperating[a], kAccounts[a].Operating ? 1u : 0u);
        }

        // Period summaries match MonthSummary and YearSummary natively derived in C++.
        const auto resort = views.GetColumn<u64>(kPeriodsView, kColumnResort);
        const auto kind = views.GetColumn<u32>(kPeriodsView, kColumnPeriodKind);
        const auto year = views.GetColumn<i32>(kPeriodsView, kColumnYear);
        const auto month = views.GetColumn<u32>(kPeriodsView, kColumnMonth);
        const auto fyStart = views.GetColumn<u32>(kPeriodsView, kColumnFinancialYearStartMonth);
        const auto revenue = views.GetColumn<i64>(kPeriodsView, kColumnRevenue);
        const auto opExpenses = views.GetColumn<i64>(kPeriodsView, kColumnOperatingExpenses);
        const auto interest = views.GetColumn<i64>(kPeriodsView, kColumnInterest);
        const auto depreciation = views.GetColumn<i64>(kPeriodsView, kColumnDepreciation);
        const auto opProfit = views.GetColumn<i64>(kPeriodsView, kColumnOperatingProfit);
        const auto netProfit = views.GetColumn<i64>(kPeriodsView, kColumnNetProfit);
        const auto netCashFlow = views.GetColumn<i64>(kPeriodsView, kColumnNetCashFlow);
        const auto capex = views.GetColumn<i64>(kPeriodsView, kColumnCapex);
        const auto loanDrawn = views.GetColumn<i64>(kPeriodsView, kColumnLoanDrawn);
        const auto loanRepaid = views.GetColumn<i64>(kPeriodsView, kColumnLoanRepaid);

        const PeriodSummary janExpected = MonthSummary(ledger, kValley, kJan1951);
        const PeriodSummary fyExpected = YearSummary(ledger, kValley, 1950);
        bool sawJan = false;
        bool sawFy = false;
        for (sizet r = 0; r < resort.size(); ++r)
        {
            EXPECT_EQ(fyStart[r], ledger.FinancialYearStartMonth);
            if (resort[r] == kValley.Resort && kind[r] == static_cast<u32>(PeriodKind::Month) && year[r] == 1951 && month[r] == 1)
            {
                sawJan = true;
                EXPECT_EQ(revenue[r], janExpected.Revenue);
                EXPECT_EQ(interest[r], janExpected.Interest);
                EXPECT_EQ(depreciation[r], janExpected.Depreciation);
                EXPECT_EQ(netProfit[r], janExpected.NetProfit);
                EXPECT_EQ(netCashFlow[r], janExpected.NetCashFlow);
                EXPECT_EQ(loanRepaid[r], janExpected.LoanRepaid);
            }
            if (resort[r] == kValley.Resort && kind[r] == static_cast<u32>(PeriodKind::FinancialYear) && year[r] == 1950)
            {
                sawFy = true;
                EXPECT_EQ(month[r], 0u);
                EXPECT_EQ(revenue[r], fyExpected.Revenue);
                EXPECT_EQ(opExpenses[r], fyExpected.OperatingExpenses);
                EXPECT_EQ(interest[r], fyExpected.Interest);
                EXPECT_EQ(depreciation[r], fyExpected.Depreciation);
                EXPECT_EQ(opProfit[r], fyExpected.OperatingProfit);
                EXPECT_EQ(netProfit[r], fyExpected.NetProfit);
                EXPECT_EQ(netCashFlow[r], fyExpected.NetCashFlow);
                EXPECT_EQ(capex[r], fyExpected.Capex);
                EXPECT_EQ(loanDrawn[r], fyExpected.LoanDrawn);
                EXPECT_EQ(loanRepaid[r], fyExpected.LoanRepaid);
            }
        }
        EXPECT_TRUE(sawJan);
        EXPECT_TRUE(sawFy);
    }
} // namespace Kestrel::Tests
