// The resort ledger in a running scene (issue #1844): registered with the module,
// saved and restored by save-games, carried into Play, and published as the
// read-only views the finance screen will read.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelLedgerTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Ledger/KestrelLedgerComponent.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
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
        for (const std::string_view view : { kBalancesView, kMonthsView, kYearsView })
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
        FillLedger(Ensure(*m_Scene));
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
        EXPECT_EQ(CheckInvariants(*restored), "");
        ASSERT_NE(FindAsset(*restored, kValley, 1), nullptr);
        EXPECT_EQ(FindAsset(*restored, kValley, 1)->Accumulated, 10'000);

        // The restored ledger keeps working: depreciation resumes where it stopped.
        KestrelLedgerComponent& resumed = *Find(*m_Scene);
        ASSERT_TRUE(Posted(DepreciateThrough(resumed, { 1951, 2 })));
        EXPECT_EQ(FindAsset(resumed, kValley, 1)->Accumulated, 20'000);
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

        // Years: the same activity summed per year. December 1950's opening and
        // January 1951's trade are in different years.
        const auto yearYear = views.GetColumn<i32>(kYearsView, kColumnYear);
        const auto yearResort = views.GetColumn<u64>(kYearsView, kColumnResort);
        const auto yearAccount = views.GetColumn<u32>(kYearsView, kColumnAccount);
        const auto yearCredits = views.GetColumn<i64>(kYearsView, kColumnCredits);
        ASSERT_FALSE(yearCredits.empty());
        const PeriodSummary valley1951 = YearSummary(ledger, kValley, 1951);
        bool sawPassSales = false;
        for (sizet row = 0; row < yearCredits.size(); ++row)
        {
            if (yearResort[row] == kValley.Resort && yearYear[row] == 1951 && yearAccount[row] == static_cast<u32>(Account::PassSales))
            {
                EXPECT_EQ(yearCredits[row], valley1951.Credits[static_cast<sizet>(Account::PassSales)]);
                sawPassSales = true;
            }
        }
        EXPECT_TRUE(sawPassSales);

        // Unchanged books are not published again; a posting is.
        const u64 version = views.GetVersion(kBalancesView);
        RunFrames(2);
        EXPECT_EQ(views.GetVersion(kBalancesView), version) << "nothing changed, nothing republished";
        ASSERT_TRUE(Posted(RecordRevenue(*Find(*m_Scene), kGlacier, kJan1951, RevenueCategory::SkiSchool, 1'234)));
        RunFrames(1);
        EXPECT_EQ(views.GetVersion(kBalancesView), version + 1);
        EXPECT_EQ(views.GetColumn<i64>(kBalancesView, kColumnBalance)[kAccountCount + static_cast<sizet>(Account::SkiSchool)], 1'234);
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
    }
} // namespace Kestrel::Tests
