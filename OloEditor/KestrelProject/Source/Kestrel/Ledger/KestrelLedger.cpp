#include "OloEnginePCH.h"

#include "Kestrel/Ledger/KestrelLedger.h"

#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>

namespace Kestrel::Ledger
{
    using namespace OloEngine;

    namespace
    {
        // ── Arithmetic ──────────────────────────────────────────────────────────

        constexpr Money kMoneyMax = std::numeric_limits<Money>::max();
        constexpr Money kMoneyMin = std::numeric_limits<Money>::min();
        constexpr i32 kLastMonthIndex = LedgerMonth{ LedgerMonth::kMaxYear, 12 }.ToIndex();

        [[nodiscard]] i32 FinancialYearOf(i32 monthIndex, u32 startMonth)
        {
            const LedgerMonth month = LedgerMonth::FromIndex(monthIndex);
            return month.Year - (month.Month < startMonth ? 1 : 0);
        }

        // The ledger keeps every amount in [-kMoneyMax, kMoneyMax]: symmetric, so a
        // balance can always be negated into its natural sign. kMoneyMin itself is
        // never held.
        // `value += delta`, or false (and `value` unchanged) when the sum would
        // leave that range.
        [[nodiscard]] bool AddChecked(Money& value, Money delta)
        {
            if ((delta > 0 && value > kMoneyMax - delta) || (delta < 0 && value < -kMoneyMax - delta))
                return false;
            value += delta;
            return true;
        }

        // a + b, clamped to the range. Only the read side (summaries, balance
        // sheets, year rows) uses it: sums of values that each fit need not, and
        // there saturating is better than wrapping. Postings never saturate.
        // `saturated` is set when it clamps, so a figure that hit the end of the
        // range is reported as such instead of passing for a real one.
        [[nodiscard]] Money SaturatingAdd(Money a, Money b, bool& saturated)
        {
            Money sum = a;
            if (AddChecked(sum, b))
                return sum;
            saturated = true;
            return b > 0 ? kMoneyMax : -kMoneyMax;
        }

        // floor(a * b / c) for a >= 0, b >= 0, c > 0, without the intermediate
        // product: exact as long as the result and q * b fit, which holds for every
        // use here (b <= c, or b <= 10 000 with c = 120 000).
        [[nodiscard]] Money MulDiv(Money a, Money b, Money c)
        {
            const Money q = a / c;
            const Money r = a % c;
            return q * b + (r * b) / c;
        }

        // An exact sum of non-negative amounts, 128 bits wide: the invariant checks
        // compare totals that no Money (and no wrapping u64) can hold.
        struct WideSum
        {
            u64 Low = 0;
            u64 High = 0;

            void Add(Money nonNegative)
            {
                const auto value = static_cast<u64>(nonNegative);
                Low += value;
                High += Low < value ? 1u : 0u;
            }
            [[nodiscard]] bool IsZero() const
            {
                return Low == 0 && High == 0;
            }
            [[nodiscard]] bool operator==(const WideSum&) const = default;
        };

        // ── Lookup ──────────────────────────────────────────────────────────────

        [[nodiscard]] i32 FindBookIndex(const KestrelLedgerComponent& ledger, BookKey key)
        {
            const BookRecord* begin = ledger.Books.GetData();
            const BookRecord* end = begin + ledger.Books.Num();
            const BookRecord* it = std::lower_bound(begin, end, key, [](const BookRecord& record, const BookKey& k)
                                                    { return record.Key < k; });
            return (it != end && it->Key == key) ? static_cast<i32>(it - begin) : -1;
        }

        // The index of the month record for (key, monthIndex), or the index where it
        // would be inserted, and whether it exists.
        [[nodiscard]] std::pair<i32, bool> LocateMonth(const KestrelLedgerComponent& ledger, BookKey key, i32 monthIndex)
        {
            const MonthRecord* begin = ledger.Months.GetData();
            const MonthRecord* end = begin + ledger.Months.Num();
            const auto target = std::tie(key, monthIndex);
            const MonthRecord* it = std::lower_bound(begin, end, target, [](const MonthRecord& record, const auto& t)
                                                     { return std::tie(record.Key, record.MonthIndex) < t; });
            const bool found = it != end && it->Key == key && it->MonthIndex == monthIndex;
            return { static_cast<i32>(it - begin), found };
        }

        [[nodiscard]] std::pair<i32, bool> LocateAsset(const KestrelLedgerComponent& ledger, BookKey key, u64 assetId)
        {
            const FixedAssetRecord* begin = ledger.Assets.GetData();
            const FixedAssetRecord* end = begin + ledger.Assets.Num();
            const auto target = std::tie(key, assetId);
            const FixedAssetRecord* it = std::lower_bound(begin, end, target, [](const FixedAssetRecord& record, const auto& t)
                                                          { return std::tie(record.Key, record.AssetId) < t; });
            const bool found = it != end && it->Key == key && it->AssetId == assetId;
            return { static_cast<i32>(it - begin), found };
        }

        // ── Posting ─────────────────────────────────────────────────────────────

        // One side of a posting: a positive Amount is a debit, a negative one a
        // credit. A zero line is skipped.
        struct Line
        {
            Account Target;
            Money Amount;
        };

        // The one place a book changes. Checks that the lines balance and that no
        // balance or period total overflows, on copies, and only then commits, so
        // a refused posting leaves the ledger exactly as it was.
        [[nodiscard]] PostingError PostLines(KestrelLedgerComponent& ledger, BookKey key, i32 monthIndex, std::span<const Line> lines)
        {
            const i32 bookIndex = FindBookIndex(ledger, key);
            if (bookIndex < 0)
                return PostingError::UnknownBook;
            BookRecord& book = ledger.Books[bookIndex];
            if (monthIndex <= book.ClosedThrough)
                return PostingError::ClosedMonth;

            Money sum = 0;
            for (const Line& line : lines)
            {
                if (!AddChecked(sum, line.Amount))
                    return PostingError::Overflow;
            }
            if (sum != 0)
                return PostingError::Unbalanced;

            const auto [monthAt, monthExists] = LocateMonth(ledger, key, monthIndex);

            std::array<Money, kAccountCount> balances = book.Balances;
            std::array<Money, kAccountCount> debits{};
            std::array<Money, kAccountCount> credits{};
            if (monthExists)
            {
                debits = ledger.Months[monthAt].Debits;
                credits = ledger.Months[monthAt].Credits;
            }
            bool posted = false;
            for (const Line& line : lines)
            {
                if (line.Amount == 0)
                    continue;
                const auto account = static_cast<sizet>(line.Target);
                if (!AddChecked(balances[account], line.Amount))
                    return PostingError::Overflow;
                // A credit's magnitude: -Amount is safe, the sum check above
                // already refused anything that cannot be negated into range.
                if (line.Amount == kMoneyMin)
                    return PostingError::Overflow;
                if (!(line.Amount > 0 ? AddChecked(debits[account], line.Amount) : AddChecked(credits[account], -line.Amount)))
                    return PostingError::Overflow;
                posted = true;
            }
            if (!posted)
                return PostingError::InvalidAmount;

            book.Balances = balances;
            ++book.PostingCount;
            if (!monthExists)
            {
                MonthRecord record;
                record.Key = key;
                record.MonthIndex = monthIndex;
                ledger.Months.Insert(record, monthAt);
            }
            MonthRecord& month = ledger.Months[monthAt];
            month.Debits = debits;
            month.Credits = credits;
            ++month.PostingCount;
            ++ledger.PostingCount;
            ++ledger.Revision;
            return PostingError::None;
        }

        // A two-line posting: `amount` debited to one account, credited to another.
        [[nodiscard]] PostingError PostPair(KestrelLedgerComponent& ledger, BookKey key, LedgerMonth month, Account debit, Account credit,
                                            Money amount)
        {
            if (!month.IsValid())
                return PostingError::InvalidMonth;
            if (amount <= 0)
                return PostingError::InvalidAmount;
            const std::array<Line, 2> lines{ { { debit, amount }, { credit, -amount } } };
            return PostLines(ledger, key, month.ToIndex(), lines);
        }

        // ── Depreciation ────────────────────────────────────────────────────────

        [[nodiscard]] bool IsValidPolicy(const DepreciationPolicy& policy)
        {
            // A residual above the cost would make the asset's book value negative,
            // whatever the method.
            if (policy.ResidualBasisPoints > 10000)
                return false;
            const bool lifeInRange = policy.UsefulLifeMonths >= 1 && policy.UsefulLifeMonths <= DepreciationPolicy::kMaxUsefulLifeMonths;
            switch (policy.Method)
            {
                case DepreciationMethod::None:
                    return true;
                case DepreciationMethod::StraightLine:
                    return lifeInRange;
                case DepreciationMethod::DecliningBalance:
                    return lifeInRange && policy.AnnualRateBasisPoints >= 1 && policy.AnnualRateBasisPoints <= 10000;
            }
            return false;
        }

        [[nodiscard]] Money ResidualValue(const FixedAssetRecord& asset)
        {
            return MulDiv(asset.Cost, asset.Policy.ResidualBasisPoints, 10000);
        }

        // The charge for the asset's `k`-th month of life (1-based), given what has
        // been charged before it. Never more than the book value above residual;
        // month `UsefulLifeMonths` takes whatever is left down to residual.
        [[nodiscard]] Money MonthlyCharge(const FixedAssetRecord& asset, i32 k)
        {
            // Before the end-of-life write-down below, which would otherwise give an
            // undepreciated asset with a useful life set a charge in its last month.
            if (asset.Policy.Method == DepreciationMethod::None)
                return 0;
            const Money residual = ResidualValue(asset);
            const Money remaining = std::max<Money>(asset.Cost - asset.Accumulated - residual, 0);
            const i32 life = asset.Policy.UsefulLifeMonths;
            if (k < 1 || k > life || remaining == 0)
                return 0;
            if (k == life)
                return remaining;

            Money charge = 0;
            switch (asset.Policy.Method)
            {
                case DepreciationMethod::None:
                    return 0;
                case DepreciationMethod::StraightLine:
                {
                    // Cumulative schedule, differenced: the k-th month's share of the
                    // depreciable amount, with the rounding spread over the months
                    // instead of piling up in the last one.
                    const Money depreciable = asset.Cost - residual;
                    charge = MulDiv(depreciable, k, life) - MulDiv(depreciable, k - 1, life);
                    break;
                }
                case DepreciationMethod::DecliningBalance:
                    charge = MulDiv(asset.Cost - asset.Accumulated, asset.Policy.AnnualRateBasisPoints, 12 * 10000);
                    break;
            }
            return std::clamp<Money>(charge, 0, remaining);
        }

        // The last month up to `last` that may carry a depreciation charge for the
        // asset: the end of its useful life, or nothing for an undepreciated one.
        // DepreciateThrough's loop and its snapshot decision both use it.
        [[nodiscard]] i32 LastChargeableMonth(const FixedAssetRecord& asset, i32 last)
        {
            if (asset.FirstDepreciationMonth == kNoMonth || asset.Policy.Method == DepreciationMethod::None)
                return asset.DepreciatedThrough;
            return std::min(last, asset.FirstDepreciationMonth + static_cast<i32>(asset.Policy.UsefulLifeMonths) - 1);
        }

        // Charges one asset for every month after its cursor up to `last`, each
        // month's charge in that month, and moves the cursor to `last`. Not atomic
        // by itself: a caller that can be refused snapshots the ledger first.
        [[nodiscard]] PostingError ChargeAsset(KestrelLedgerComponent& ledger, i32 assetIndex, i32 last)
        {
            // PostLines changes books and months, never the register, so this
            // reference stays valid across the postings.
            FixedAssetRecord& asset = ledger.Assets[assetIndex];
            if (asset.FirstDepreciationMonth == kNoMonth)
                return PostingError::None;
            const i32 stop = LastChargeableMonth(asset, last);
            for (i32 m = asset.DepreciatedThrough + 1; m <= stop; ++m)
            {
                const Money charge = MonthlyCharge(asset, m - asset.FirstDepreciationMonth + 1);
                if (charge > 0)
                {
                    const std::array<Line, 2> lines{ { { Account::Depreciation, charge }, { Account::AccumulatedDepreciation, -charge } } };
                    if (const PostingError error = PostLines(ledger, asset.Key, m, lines); error != PostingError::None)
                        return error;
                    asset.Accumulated += charge;
                }
                asset.DepreciatedThrough = m;
            }
            // Past the end of its life (or never depreciated): nothing more to
            // charge, and the record says it is up to date.
            if (asset.DepreciatedThrough < last)
            {
                asset.DepreciatedThrough = last;
                ++ledger.Revision;
            }
            return PostingError::None;
        }

        // The depreciation the asset's own schedule has charged through its
        // cursor: what Accumulated must hold. Replays MonthlyCharge month by
        // month, as DepreciateThrough and RetireAsset do.
        [[nodiscard]] Money ScheduledAccumulated(const FixedAssetRecord& asset)
        {
            // An undepreciated asset's schedule is empty, however many months its
            // cursor covers: no replay, so a load does not loop over them.
            if (asset.FirstDepreciationMonth == kNoMonth || asset.Policy.Method == DepreciationMethod::None)
                return 0;
            FixedAssetRecord replay = asset;
            replay.Accumulated = 0;
            const i32 months = LastChargeableMonth(asset, asset.DepreciatedThrough) - asset.FirstDepreciationMonth + 1;
            for (i32 k = 1; k <= months; ++k)
                replay.Accumulated += MonthlyCharge(replay, k);
            return replay.Accumulated;
        }

        // ── Views ───────────────────────────────────────────────────────────────

        void AddMonth(PeriodSummary& summary, const MonthRecord& month)
        {
            summary.PostingCount += month.PostingCount;
            for (sizet a = 0; a < kAccountCount; ++a)
            {
                summary.Debits[a] = SaturatingAdd(summary.Debits[a], month.Debits[a], summary.Saturated);
                summary.Credits[a] = SaturatingAdd(summary.Credits[a], month.Credits[a], summary.Saturated);
            }
        }

        void Derive(PeriodSummary& summary)
        {
            for (const AccountInfo& info : kAccounts)
            {
                const Money flow = summary.Flow(info.Id);
                if (info.Class == AccountClass::Revenue)
                {
                    Money& line = info.Operating ? summary.Revenue : summary.OtherIncome;
                    line = SaturatingAdd(line, flow, summary.Saturated);
                    summary.NetProfit = SaturatingAdd(summary.NetProfit, flow, summary.Saturated);
                }
                else if (info.Class == AccountClass::Expense)
                {
                    if (info.Operating)
                        summary.OperatingExpenses = SaturatingAdd(summary.OperatingExpenses, flow, summary.Saturated);
                    summary.NetProfit = SaturatingAdd(summary.NetProfit, -flow, summary.Saturated);
                }
            }
            summary.Interest = summary.Flow(Account::Interest);
            summary.Depreciation = summary.Flow(Account::Depreciation);
            summary.LossOnDisposal = summary.Flow(Account::LossOnDisposal);
            summary.OperatingProfit = SaturatingAdd(summary.Revenue, -summary.OperatingExpenses, summary.Saturated);

            const auto cash = static_cast<sizet>(Account::Cash);
            summary.CashIn = summary.Debits[cash];
            summary.CashOut = summary.Credits[cash];
            summary.NetCashFlow = summary.CashIn - summary.CashOut;
            summary.Capex = summary.Debits[static_cast<sizet>(Account::FixedAssets)];
            summary.LoanDrawn = summary.Credits[static_cast<sizet>(Account::Loans)];
            summary.LoanRepaid = summary.Debits[static_cast<sizet>(Account::Loans)];
            summary.OwnerContributions = summary.Credits[static_cast<sizet>(Account::OwnerCapital)];

            summary.Lines = GroupOperating([&summary](Account account)
                                           { return summary.Flow(account); });
            summary.Disposals = ClampedSubtract(summary.OtherIncome, summary.LossOnDisposal);
            summary.NetBorrowing = ClampedSubtract(summary.LoanDrawn, summary.LoanRepaid);
            // Every operating posting and all interest move cash, and so do loans
            // and owner money: what is left was paid for building or came back from it.
            const Money explained = ClampedAdd(ClampedAdd(ClampedSubtract(summary.OperatingProfit, summary.Interest), summary.NetBorrowing),
                                               summary.OwnerContributions);
            summary.BuildingCash = ClampedSubtract(summary.NetCashFlow, explained);
        }

        struct PeriodRow
        {
            BookKey Key;
            PeriodKind Kind = PeriodKind::Month;
            i32 Year = 0;
            u32 Month = 0;
            PeriodSummary Summary;
        };

        [[nodiscard]] bool PublishAccountMetadata(GameStateViewStore& views)
        {
            constexpr auto rows = static_cast<u32>(kAccountCount);
            auto writer = views.BeginPublish(kAccountsView, rows);
            if (!writer.IsValid())
                return false;
            const auto account = writer.Column<u32>(kColumnAccount);
            const auto accountClass = writer.Column<u32>(kColumnClass);
            const auto debitNormal = writer.Column<u32>(kColumnDebitNormal);
            const auto operating = writer.Column<u32>(kColumnOperating);
            if (account.size() != rows || accountClass.size() != rows || debitNormal.size() != rows || operating.size() != rows)
                return false;
            for (sizet a = 0; a < kAccountCount; ++a)
            {
                account[a] = static_cast<u32>(kAccounts[a].Id);
                accountClass[a] = static_cast<u32>(kAccounts[a].Class);
                debitNormal[a] = kAccounts[a].DebitNormal ? 1u : 0u;
                operating[a] = kAccounts[a].Operating ? 1u : 0u;
            }
            return true;
        }

        // The year rows are built per publish; kept between calls so a steady
        // publish allocates nothing. The publisher is not Parallelizable, so it only
        // ever runs on the game thread.
        struct YearRow
        {
            BookKey Key;
            i32 Year;
            Account Target;
            Money Debits;
            Money Credits;
            bool Clamped; // a total reached the end of Money's range
        };

        // The row of (key, year, account) among the rows of the year being built,
        // which are the last ones added.
        [[nodiscard]] YearRow* FindYearRow(TArray<YearRow>& rows, BookKey key, i32 year, Account account)
        {
            for (i32 i = rows.Num() - 1; i >= 0 && rows[i].Key == key && rows[i].Year == year; --i)
            {
                if (rows[i].Target == account)
                    return &rows[i];
            }
            return nullptr;
        }

        // The serial each publish of the ledger views carries. Process-wide, so no
        // two publishes in any scene ever share one.
        std::atomic<u64> s_NextPublishSerial{ 1 };
        // PublishedSerial of a ledger whose last publish the store refused in part.
        constexpr u64 kRefusedPublish = ~0ull;

        void PublishViews(Scene& scene, Timestep)
        {
            GameStateViewStore& views = scene.GetGameState().Views;
            KestrelLedgerComponent* ledger = Find(scene);
            // A fresh store (Play's copy of the scene, a restored save) has never
            // been published to: publish whatever the ledger holds, even nothing.
            const bool neverPublished = views.GetVersion(kBalancesView) == 0;
            if (!ledger)
            {
                if (views.GetVersion(kAccountsView) == 0 || views.GetRowCount(kAccountsView) != kAccountCount)
                    std::ignore = PublishAccountMetadata(views);
                if (neverPublished || views.GetRowCount(kBalancesView) != 0 || views.GetRowCount(kPublishView) != 0)
                {
                    std::ignore = views.BeginPublish(kBalancesView, 0);
                    std::ignore = views.BeginPublish(kMonthsView, 0);
                    std::ignore = views.BeginPublish(kYearsView, 0);
                    std::ignore = views.BeginPublish(kPeriodsView, 0);
                    std::ignore = views.BeginPublish(kPublishView, 0);
                }
                return;
            }
            // Up to date only when nothing changed since this ledger published AND
            // the store still holds that publish. The serial is unique in the
            // process, so another ledger's publish (a second scene-file entry, a
            // component an undo put back) and another scene's store (a component
            // copied in) can never pass for this ledger's.
            const auto current = views.GetColumn<u64>(kPublishView, kColumnSerial);
            const bool storeHoldsThisPublish = current.size() == 1 && ledger->PublishedSerial != 0 && current[0] == ledger->PublishedSerial;
            if (storeHoldsThisPublish && ledger->PublishedRevision == ledger->Revision)
                return;
            // A publish the store refused for this revision is not retried until the
            // ledger changes: a refusal (an undeclared view or column) does not heal
            // by itself, and rebuilding every table each step would hide its cost.
            if (ledger->PublishedSerial == kRefusedPublish && ledger->PublishedRevision == ledger->Revision)
                return;
            const u64 revision = ledger->Revision;
            bool complete = true; // every view's publish accepted by the store
            // The serial view is emptied first and given the new serial only when
            // every data view below was accepted, so a reader never sees a serial
            // beside a mix of new and old tables: no serial means no consistent
            // publish.
            std::ignore = views.BeginPublish(kPublishView, 0);

            // Chart-of-accounts metadata: static across books, published once per view store.
            if (views.GetVersion(kAccountsView) == 0 || views.GetRowCount(kAccountsView) != kAccountCount)
                complete = complete && PublishAccountMetadata(views);

            // Balances: every account of every book.
            {
                const u32 rows = static_cast<u32>(ledger->Books.Num()) * static_cast<u32>(kAccountCount);
                auto writer = views.BeginPublish(kBalancesView, rows);
                complete = complete && writer.IsValid();
                const auto resort = writer.Column<u64>(kColumnResort);
                const auto owner = writer.Column<u64>(kColumnOwner);
                const auto account = writer.Column<u32>(kColumnAccount);
                const auto balance = writer.Column<i64>(kColumnBalance);
                if (resort.size() == rows && owner.size() == rows && account.size() == rows && balance.size() == rows)
                {
                    sizet row = 0;
                    for (const BookRecord& book : ledger->Books)
                    {
                        for (sizet a = 0; a < kAccountCount; ++a, ++row)
                        {
                            resort[row] = book.Key.Resort;
                            owner[row] = book.Key.Owner;
                            account[row] = static_cast<u32>(a);
                            balance[row] = Balance(book, static_cast<Account>(a));
                        }
                    }
                }
            }

            // Years: every account with activity, summed over each year of each book.
            // Months of one book are consecutive and ascending, so the rows of the
            // year being built are always the last ones added.
            static TArray<YearRow> s_YearRows;
            s_YearRows.SetNumUninitialized(0, EAllowShrinking::No);
            for (const MonthRecord& month : ledger->Months)
            {
                for (sizet a = 0; a < kAccountCount; ++a)
                {
                    if (month.Debits[a] == 0 && month.Credits[a] == 0)
                        continue;
                    const i32 year = FinancialYearOf(month.MonthIndex, ledger->FinancialYearStartMonth);
                    if (YearRow* existing = FindYearRow(s_YearRows, month.Key, year, static_cast<Account>(a)))
                    {
                        existing->Debits = SaturatingAdd(existing->Debits, month.Debits[a], existing->Clamped);
                        existing->Credits = SaturatingAdd(existing->Credits, month.Credits[a], existing->Clamped);
                    }
                    else
                    {
                        s_YearRows.Add({ month.Key, year, static_cast<Account>(a), month.Debits[a], month.Credits[a], false });
                    }
                }
            }

            // Months: the kMonthsViewWindow calendar months of each book that end
            // with its latest month with a posting, so the rows a publish writes
            // stop growing with the length of the game. Finding them still walks
            // the book's records, as the year rows above do.
            static TArray<i32> s_WindowRecords;
            s_WindowRecords.SetNumUninitialized(0, EAllowShrinking::No);
            u32 monthRows = 0;
            for (i32 begin = 0; begin < ledger->Months.Num();)
            {
                i32 end = begin + 1;
                while (end < ledger->Months.Num() && ledger->Months[end].Key == ledger->Months[begin].Key)
                    ++end;
                const i32 firstMonth = ledger->Months[end - 1].MonthIndex - (kMonthsViewWindow - 1);
                for (i32 i = std::max(begin, end - kMonthsViewWindow); i < end; ++i)
                {
                    if (ledger->Months[i].MonthIndex < firstMonth)
                        continue;
                    s_WindowRecords.Add(i);
                    const MonthRecord& month = ledger->Months[i];
                    for (sizet a = 0; a < kAccountCount; ++a)
                        monthRows += (month.Debits[a] != 0 || month.Credits[a] != 0) ? 1u : 0u;
                }
                begin = end;
            }
            {
                auto writer = views.BeginPublish(kMonthsView, monthRows);
                complete = complete && writer.IsValid();
                const auto resort = writer.Column<u64>(kColumnResort);
                const auto owner = writer.Column<u64>(kColumnOwner);
                const auto yearColumn = writer.Column<i32>(kColumnYear);
                const auto monthColumn = writer.Column<u32>(kColumnMonth);
                const auto account = writer.Column<u32>(kColumnAccount);
                const auto debits = writer.Column<i64>(kColumnDebits);
                const auto credits = writer.Column<i64>(kColumnCredits);
                if (resort.size() == monthRows && owner.size() == monthRows && yearColumn.size() == monthRows &&
                    monthColumn.size() == monthRows && account.size() == monthRows && debits.size() == monthRows &&
                    credits.size() == monthRows)
                {
                    sizet row = 0;
                    for (const i32 record : s_WindowRecords)
                    {
                        const MonthRecord& month = ledger->Months[record];
                        const LedgerMonth when = LedgerMonth::FromIndex(month.MonthIndex);
                        for (sizet a = 0; a < kAccountCount; ++a)
                        {
                            if (month.Debits[a] == 0 && month.Credits[a] == 0)
                                continue;
                            resort[row] = month.Key.Resort;
                            owner[row] = month.Key.Owner;
                            yearColumn[row] = when.Year;
                            monthColumn[row] = when.Month;
                            account[row] = static_cast<u32>(a);
                            debits[row] = month.Debits[a];
                            credits[row] = month.Credits[a];
                            ++row;
                        }
                    }
                }
            }

            // Years: the month rows summed, sorted by book, year, then account.
            {
                const auto rows = static_cast<u32>(s_YearRows.Num());
                std::span<YearRow> sorted(s_YearRows.GetData(), rows);
                std::ranges::sort(sorted, [](const YearRow& l, const YearRow& r)
                                  { return std::tie(l.Key, l.Year, l.Target) < std::tie(r.Key, r.Year, r.Target); });
                auto writer = views.BeginPublish(kYearsView, rows);
                complete = complete && writer.IsValid();
                const auto resort = writer.Column<u64>(kColumnResort);
                const auto owner = writer.Column<u64>(kColumnOwner);
                const auto yearColumn = writer.Column<i32>(kColumnYear);
                const auto account = writer.Column<u32>(kColumnAccount);
                const auto debits = writer.Column<i64>(kColumnDebits);
                const auto credits = writer.Column<i64>(kColumnCredits);
                const auto clamped = writer.Column<u32>(kColumnClamped);
                if (resort.size() == rows && owner.size() == rows && yearColumn.size() == rows && account.size() == rows &&
                    debits.size() == rows && credits.size() == rows && clamped.size() == rows)
                {
                    for (sizet row = 0; row < rows; ++row)
                    {
                        resort[row] = sorted[row].Key.Resort;
                        owner[row] = sorted[row].Key.Owner;
                        yearColumn[row] = sorted[row].Year;
                        account[row] = static_cast<u32>(sorted[row].Target);
                        debits[row] = sorted[row].Debits;
                        credits[row] = sorted[row].Credits;
                        clamped[row] = sorted[row].Clamped ? 1u : 0u;
                    }
                }
            }

            // Periods: native PeriodSummary rows per book and period (24-month window as
            // PeriodKind::Month and financial years as PeriodKind::FinancialYear), so C#
            // finance readers perform zero accounting (#1751, #1753).
            static TArray<PeriodRow> s_PeriodRows;
            s_PeriodRows.SetNumUninitialized(0, EAllowShrinking::No);
            for (i32 begin = 0; begin < ledger->Months.Num();)
            {
                i32 end = begin + 1;
                while (end < ledger->Months.Num() && ledger->Months[end].Key == ledger->Months[begin].Key)
                    ++end;

                const BookKey bookKey = ledger->Months[begin].Key;
                const i32 firstMonth = ledger->Months[end - 1].MonthIndex - (kMonthsViewWindow - 1);
                for (i32 i = std::max(begin, end - kMonthsViewWindow); i < end; ++i)
                {
                    if (ledger->Months[i].MonthIndex < firstMonth)
                        continue;
                    const MonthRecord& month = ledger->Months[i];
                    const LedgerMonth when = LedgerMonth::FromIndex(month.MonthIndex);
                    PeriodRow row;
                    row.Key = bookKey;
                    row.Kind = PeriodKind::Month;
                    row.Year = when.Year;
                    row.Month = when.Month;
                    AddMonth(row.Summary, month);
                    Derive(row.Summary);
                    s_PeriodRows.Add(row);
                }

                for (i32 i = begin; i < end;)
                {
                    const i32 fy = FinancialYearOf(ledger->Months[i].MonthIndex, ledger->FinancialYearStartMonth);
                    PeriodRow row;
                    row.Key = bookKey;
                    row.Kind = PeriodKind::FinancialYear;
                    row.Year = fy;
                    row.Month = 0;
                    while (i < end && FinancialYearOf(ledger->Months[i].MonthIndex, ledger->FinancialYearStartMonth) == fy)
                    {
                        AddMonth(row.Summary, ledger->Months[i]);
                        ++i;
                    }
                    Derive(row.Summary);
                    s_PeriodRows.Add(row);
                }

                begin = end;
            }
            {
                const auto rows = static_cast<u32>(s_PeriodRows.Num());
                auto writer = views.BeginPublish(kPeriodsView, rows);
                complete = complete && writer.IsValid();
                const auto resort = writer.Column<u64>(kColumnResort);
                const auto owner = writer.Column<u64>(kColumnOwner);
                const auto kind = writer.Column<u32>(kColumnPeriodKind);
                const auto yearColumn = writer.Column<i32>(kColumnYear);
                const auto monthColumn = writer.Column<u32>(kColumnMonth);
                const auto fyStart = writer.Column<u32>(kColumnFinancialYearStartMonth);
                const auto postings = writer.Column<u64>(kColumnPostingCount);
                const auto revenue = writer.Column<i64>(kColumnRevenue);
                const auto otherIncome = writer.Column<i64>(kColumnOtherIncome);
                const auto opExpenses = writer.Column<i64>(kColumnOperatingExpenses);
                const auto interest = writer.Column<i64>(kColumnInterest);
                const auto depreciation = writer.Column<i64>(kColumnDepreciation);
                const auto lossOnDisposal = writer.Column<i64>(kColumnLossOnDisposal);
                const auto opProfit = writer.Column<i64>(kColumnOperatingProfit);
                const auto netProfit = writer.Column<i64>(kColumnNetProfit);
                const auto cashIn = writer.Column<i64>(kColumnCashIn);
                const auto cashOut = writer.Column<i64>(kColumnCashOut);
                const auto netCashFlow = writer.Column<i64>(kColumnNetCashFlow);
                const auto capex = writer.Column<i64>(kColumnCapex);
                const auto loanDrawn = writer.Column<i64>(kColumnLoanDrawn);
                const auto loanRepaid = writer.Column<i64>(kColumnLoanRepaid);
                const auto ownerContrib = writer.Column<i64>(kColumnOwnerContributions);
                const std::array<std::pair<std::string_view, Money (*)(const PeriodSummary&)>, 10> lines{ {
                    { kColumnPasses, [](const PeriodSummary& s)
                      { return s.Lines.Passes; } },
                    { kColumnFood, [](const PeriodSummary& s)
                      { return s.Lines.Food; } },
                    { kColumnOtherRevenue, [](const PeriodSummary& s)
                      { return s.Lines.OtherIncome; } },
                    { kColumnWages, [](const PeriodSummary& s)
                      { return s.Lines.Wages; } },
                    { kColumnLiftCosts, [](const PeriodSummary& s)
                      { return s.Lines.Lifts; } },
                    { kColumnSnowCosts, [](const PeriodSummary& s)
                      { return s.Lines.Snow; } },
                    { kColumnOtherCosts, [](const PeriodSummary& s)
                      { return s.Lines.OtherCosts; } },
                    { kColumnDisposals, [](const PeriodSummary& s)
                      { return s.Disposals; } },
                    { kColumnNetBorrowing, [](const PeriodSummary& s)
                      { return s.NetBorrowing; } },
                    { kColumnBuildingCash, [](const PeriodSummary& s)
                      { return s.BuildingCash; } },
                } };
                for (const auto& [name, figure] : lines)
                {
                    const auto column = writer.Column<i64>(name);
                    complete = complete && column.size() == rows;
                    for (sizet row = 0; row < column.size(); ++row)
                        column[row] = figure(s_PeriodRows[static_cast<i32>(row)].Summary);
                }
                const auto clamped = writer.Column<u32>(kColumnClamped);
                if (resort.size() == rows && owner.size() == rows && kind.size() == rows && yearColumn.size() == rows &&
                    monthColumn.size() == rows && fyStart.size() == rows && postings.size() == rows && revenue.size() == rows &&
                    otherIncome.size() == rows && opExpenses.size() == rows && interest.size() == rows &&
                    depreciation.size() == rows && lossOnDisposal.size() == rows && opProfit.size() == rows &&
                    netProfit.size() == rows && cashIn.size() == rows && cashOut.size() == rows &&
                    netCashFlow.size() == rows && capex.size() == rows && loanDrawn.size() == rows &&
                    loanRepaid.size() == rows && ownerContrib.size() == rows && clamped.size() == rows)
                {
                    for (sizet row = 0; row < rows; ++row)
                    {
                        const PeriodRow& src = s_PeriodRows[static_cast<i32>(row)];
                        const PeriodSummary& sum = src.Summary;
                        resort[row] = src.Key.Resort;
                        owner[row] = src.Key.Owner;
                        kind[row] = static_cast<u32>(src.Kind);
                        yearColumn[row] = src.Year;
                        monthColumn[row] = src.Month;
                        fyStart[row] = ledger->FinancialYearStartMonth;
                        postings[row] = sum.PostingCount;
                        revenue[row] = sum.Revenue;
                        otherIncome[row] = sum.OtherIncome;
                        opExpenses[row] = sum.OperatingExpenses;
                        interest[row] = sum.Interest;
                        depreciation[row] = sum.Depreciation;
                        lossOnDisposal[row] = sum.LossOnDisposal;
                        opProfit[row] = sum.OperatingProfit;
                        netProfit[row] = sum.NetProfit;
                        cashIn[row] = sum.CashIn;
                        cashOut[row] = sum.CashOut;
                        netCashFlow[row] = sum.NetCashFlow;
                        capex[row] = sum.Capex;
                        loanDrawn[row] = sum.LoanDrawn;
                        loanRepaid[row] = sum.LoanRepaid;
                        ownerContrib[row] = sum.OwnerContributions;
                        clamped[row] = sum.Saturated ? 1u : 0u;
                    }
                }
            }

            // The serial last, and only over a complete publish: it says the views
            // above are this ledger's, all from one publish.
            const u64 serial = s_NextPublishSerial.fetch_add(1, std::memory_order_relaxed);
            if (complete)
            {
                auto writer = views.BeginPublish(kPublishView, 1);
                complete = writer.IsValid();
                if (const auto column = writer.Column<u64>(kColumnSerial); column.size() == 1)
                    column[0] = serial;
            }
            ledger->PublishedRevision = revision;
            ledger->PublishedSerial = complete ? serial : kRefusedPublish;
            if (!complete)
            {
                static bool s_Reported = false;
                if (!s_Reported)
                    OLO_ERROR("[Kestrel.Ledger] The view store refused part of a ledger publish (see its error above). The "
                              "Kestrel.Ledger* views are incomplete and carry no publish serial; the next change retries.");
                s_Reported = true;
            }
        }

        // ── Save-games ──────────────────────────────────────────────────────────

        // Bumped by any change to what is written below, its order or the chart of
        // accounts. An older save is refused, not migrated: there are no saves in
        // the wild to keep (no external users yet).
        constexpr u32 kSaveFormatVersion = 4; // 3: the Research expense account (#1752); 4: NextAssetId (#1990)
        // Far above any real ledger. A count is also checked against the bytes left
        // in the save before anything is allocated (SerializeRecords).
        constexpr u32 kMaxSavedRecords = 1u << 22;

        // The bytes each record takes in a save, as written below.
        constexpr u64 kSavedBookBytes = 2 * 8 + 8 + 4 + kAccountCount * 8;
        constexpr u64 kSavedMonthBytes = 2 * 8 + 4 + 8 + 2 * kAccountCount * 8;
        constexpr u64 kSavedAssetBytes = 2 * 8 + 8 + 8 + 8 + 1 + 2 + 2 + 2 + 4 + 4 + 4;

        void SerializeKey(FArchive& ar, BookKey& key)
        {
            ar << key.Resort << key.Owner;
        }

        void SerializeAmounts(FArchive& ar, std::array<Money, kAccountCount>& amounts)
        {
            for (Money& amount : amounts)
                ar << amount;
        }

        template<typename T, typename SerializeOne>
        void SerializeRecords(FArchive& ar, TArray<T>& records, std::string_view kind, u64 bytesPerRecord, SerializeOne&& serializeOne)
        {
            // An earlier part of the save already failed and said why; a refusal
            // here would only report the leftovers of that failure.
            if (ar.IsLoading() && ar.IsError())
                return;
            u32 count = static_cast<u32>(records.Num());
            ar << count;
            if (ar.IsLoading())
            {
                // The bytes left, when the archive knows both its size and its position.
                const i64 total = ar.TotalSize();
                const i64 position = ar.Tell();
                const bool sizeKnown = total >= 0 && position >= 0 && position <= total;
                const u64 bytesLeft = sizeKnown ? static_cast<u64>(total - position) : 0;
                const bool fitsInSave = !sizeKnown || static_cast<u64>(count) * bytesPerRecord <= bytesLeft;
                if (ar.IsError() || count > kMaxSavedRecords || !fitsInSave)
                {
                    OLO_ERROR("[Kestrel.Ledger] The save's ledger claims {} {} records{}; the load is refused rather than "
                              "reading a truncated or corrupt ledger.",
                              count, kind, sizeKnown ? std::format(" but has {} bytes left", bytesLeft) : std::string());
                    ar.SetError();
                    return;
                }
                records.SetNum(static_cast<i32>(count));
            }
            for (T& record : records)
            {
                serializeOne(record);
                if (ar.IsError())
                {
                    OLO_ERROR("[Kestrel.Ledger] The save ends inside its {} records; the load is refused.", kind);
                    return;
                }
            }
        }

        void SerializeLedgerSaveGame(FArchive& ar, KestrelLedgerComponent& ledger)
        {
            u32 version = kSaveFormatVersion;
            u32 accountCount = static_cast<u32>(kAccountCount);
            ar << version << accountCount;
            if (ar.IsLoading() && (version != kSaveFormatVersion || accountCount != kAccountCount))
            {
                OLO_ERROR("[Kestrel.Ledger] The save's ledger is format {} with {} accounts; this build reads format {} with {}. "
                          "The load is refused rather than misreading the books: load a save made by this build, or start "
                          "a new game.",
                          version, accountCount, kSaveFormatVersion, kAccountCount);
                ledger = {};
                ar.SetError();
                return;
            }

            ar << ledger.PostingCount << ledger.FinancialYearStartMonth << ledger.NextAssetId;
            SerializeRecords(ar, ledger.Books, "book", kSavedBookBytes, [&ar](BookRecord& book)
                             {
                                 SerializeKey(ar, book.Key);
                                 ar << book.PostingCount << book.ClosedThrough;
                                 SerializeAmounts(ar, book.Balances); });
            SerializeRecords(ar, ledger.Months, "month", kSavedMonthBytes, [&ar](MonthRecord& month)
                             {
                                 SerializeKey(ar, month.Key);
                                 ar << month.MonthIndex << month.PostingCount;
                                 SerializeAmounts(ar, month.Debits);
                                 SerializeAmounts(ar, month.Credits); });
            SerializeRecords(ar, ledger.Assets, "fixed-asset", kSavedAssetBytes, [&ar](FixedAssetRecord& asset)
                             {
                                 SerializeKey(ar, asset.Key);
                                 auto method = static_cast<u8>(asset.Policy.Method);
                                 ar << asset.AssetId << asset.Cost << asset.Accumulated << method << asset.Policy.UsefulLifeMonths
                                    << asset.Policy.ResidualBasisPoints << asset.Policy.AnnualRateBasisPoints << asset.AcquiredMonth
                                    << asset.FirstDepreciationMonth << asset.DepreciatedThrough;
                                 asset.Policy.Method = static_cast<DepreciationMethod>(method); });

            if (!ar.IsLoading())
                return;
            if (ar.IsError())
            {
                ledger = {};
                return;
            }
            // A save is a file from outside the process: the books it holds must be
            // books this ledger could have produced, or the load is refused.
            if (const std::string broken = CheckInvariants(ledger); !broken.empty())
            {
                OLO_ERROR("[Kestrel.Ledger] The save's ledger is inconsistent ({}). The load is refused rather than "
                          "restoring books that do not balance.",
                          broken);
                ledger = {};
                ar.SetError();
                return;
            }
            // The restored books are new to this scene's view store.
            ++ledger.Revision;
        }
    } // namespace

    // ── Finding the ledger ──────────────────────────────────────────────────────

    const KestrelLedgerComponent* Find(const Scene& scene)
    {
        const KestrelLedgerComponent* found = nullptr;
        u64 foundId = 0;
        auto view = scene.GetAllEntitiesWith<IDComponent, KestrelLedgerComponent>();
        for (const auto entity : view)
        {
            const auto id = static_cast<u64>(view.get<IDComponent>(entity).ID);
            if (!found || id < foundId)
            {
                found = &view.get<KestrelLedgerComponent>(entity);
                foundId = id;
            }
        }
        return found;
    }

    KestrelLedgerComponent* Find(Scene& scene)
    {
        return const_cast<KestrelLedgerComponent*>(Find(std::as_const(scene)));
    }

    KestrelLedgerComponent& Ensure(Scene& scene)
    {
        if (KestrelLedgerComponent* existing = Find(scene))
            return *existing;
        // On the world entity: a fixed id, the same in every run of the scene.
        return Simulation::WorldEntity(scene).AddComponent<KestrelLedgerComponent>();
    }

    // ── Rules ───────────────────────────────────────────────────────────────────

    PostingError OpenBook(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, Money openingCapital)
    {
        if (!month.IsValid())
            return PostingError::InvalidMonth;
        if (openingCapital < 0)
            return PostingError::InvalidAmount;
        if (FindBookIndex(ledger, book) >= 0)
            return PostingError::BookExists;

        const BookRecord* begin = ledger.Books.GetData();
        const BookRecord* end = begin + ledger.Books.Num();
        const BookRecord* at = std::lower_bound(begin, end, book, [](const BookRecord& record, const BookKey& k)
                                                { return record.Key < k; });
        BookRecord record;
        record.Key = book;
        ledger.Books.Insert(record, static_cast<i32>(at - begin));
        ++ledger.Revision;

        if (openingCapital == 0)
            return PostingError::None;
        return PostPair(ledger, book, month, Account::Cash, Account::OwnerCapital, openingCapital);
    }

    bool SetFinancialYearStartMonth(KestrelLedgerComponent& ledger, u32 startMonth)
    {
        if (startMonth < 1 || startMonth > 12 || !ledger.Books.IsEmpty())
            return false;
        ledger.FinancialYearStartMonth = startMonth;
        ++ledger.Revision;
        return true;
    }

    PostingError ContributeCapital(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, Money amount)
    {
        return PostPair(ledger, book, month, Account::Cash, Account::OwnerCapital, amount);
    }

    PostingError RecordRevenue(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, RevenueCategory category, Money amount)
    {
        if (category >= RevenueCategory::Count)
            return PostingError::InvalidCategory;
        return PostPair(ledger, book, month, Account::Cash, ToAccount(category), amount);
    }

    PostingError RecordExpense(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, ExpenseCategory category, Money amount)
    {
        if (category >= ExpenseCategory::Count)
            return PostingError::InvalidCategory;
        return PostPair(ledger, book, month, ToAccount(category), Account::Cash, amount);
    }

    Money AccrueHourly(Money perHour, u64 seconds, u64& remainder)
    {
        constexpr u64 kSecondsPerHour = 3'600;
        const u64 owed = static_cast<u64>(perHour) * seconds + remainder;
        remainder = owed % kSecondsPerHour;
        return static_cast<Money>(owed / kSecondsPerHour);
    }

    namespace
    {
        template<typename Category>
        bool PostOwedTo(Scene& scene, BookKey book, LedgerMonth month, Category category, Money& owed, bool& reported, std::string_view whose)
        {
            if (owed <= 0)
                return false;
            auto* ledger = Find(scene);
            PostingError error = PostingError::UnknownBook;
            if constexpr (std::is_same_v<Category, ExpenseCategory>)
                error = ledger ? RecordExpense(*ledger, book, month, category, owed) : error;
            else
                error = ledger ? RecordRevenue(*ledger, book, month, category, owed) : error;
            if (error == PostingError::None)
            {
                owed = 0;
                reported = false;
                return true;
            }
            if (!std::exchange(reported, true))
                OLO_ERROR("[Kestrel.Ledger] The ledger refused {} {} ({}): {} minor units stay owed and are retried every tick.",
                          whose, GetAccountInfo(ToAccount(category)).Name, Describe(error), owed);
            return false;
        }
    } // namespace

    bool PostOwed(Scene& scene, BookKey book, LedgerMonth month, ExpenseCategory category, Money& owed, bool& reported, std::string_view whose)
    {
        return PostOwedTo(scene, book, month, category, owed, reported, whose);
    }

    bool PostOwed(Scene& scene, BookKey book, LedgerMonth month, RevenueCategory category, Money& owed, bool& reported, std::string_view whose)
    {
        if (!PostOwedTo(scene, book, month, category, owed, reported, whose))
            return false;
        Economy::RefreshDistressRecovery(scene);
        return true;
    }

    PostingError DrawLoan(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, Money principal)
    {
        return PostPair(ledger, book, month, Account::Cash, Account::Loans, principal);
    }

    PostingError RepayLoan(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, Money principal)
    {
        if (!month.IsValid())
            return PostingError::InvalidMonth;
        if (principal <= 0)
            return PostingError::InvalidAmount;
        const BookRecord* record = FindBook(ledger, book);
        if (!record)
            return PostingError::UnknownBook;
        if (principal > Balance(*record, Account::Loans))
            return PostingError::ExceedsOutstanding;
        return PostPair(ledger, book, month, Account::Loans, Account::Cash, principal);
    }

    PostingError PayInterest(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, Money interest)
    {
        return PostPair(ledger, book, month, Account::Interest, Account::Cash, interest);
    }

    PostingError Capitalize(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, u64 assetId, Money cost,
                            DepreciationPolicy policy, AssetService service)
    {
        if (!month.IsValid())
            return PostingError::InvalidMonth;
        if (cost <= 0)
            return PostingError::InvalidAmount;
        if (!IsValidPolicy(policy))
            return PostingError::InvalidPolicy;
        if (FindBookIndex(ledger, book) < 0)
            return PostingError::UnknownBook;
        if (assetId == 0 || assetId == std::numeric_limits<u64>::max())
            return PostingError::InvalidAsset;
        const auto [assetAt, assetExists] = LocateAsset(ledger, book, assetId);
        if (assetExists)
            return PostingError::DuplicateAsset;

        if (const PostingError error = PostPair(ledger, book, month, Account::FixedAssets, Account::Cash, cost); error != PostingError::None)
            return error;
        ledger.NextAssetId = std::max(ledger.NextAssetId, assetId + 1);

        FixedAssetRecord asset;
        asset.Key = book;
        asset.AssetId = assetId;
        asset.Cost = cost;
        asset.Policy = policy;
        asset.AcquiredMonth = month.ToIndex();
        if (service == AssetService::InService)
        {
            asset.FirstDepreciationMonth = asset.AcquiredMonth + 1;
            asset.DepreciatedThrough = asset.AcquiredMonth;
        }
        ledger.Assets.Insert(asset, assetAt);
        return PostingError::None;
    }

    std::optional<u64> AllocateAssetId(KestrelLedgerComponent& ledger)
    {
        if (ledger.NextAssetId == 0 || ledger.NextAssetId == std::numeric_limits<u64>::max())
            return std::nullopt;
        return ledger.NextAssetId++;
    }

    PostingError PlaceInService(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, u64 assetId)
    {
        if (!month.IsValid())
            return PostingError::InvalidMonth;
        const BookRecord* record = FindBook(ledger, book);
        if (!record)
            return PostingError::UnknownBook;
        const i32 openedIn = month.ToIndex();
        if (openedIn <= record->ClosedThrough)
            return PostingError::ClosedMonth;
        const auto [assetAt, assetExists] = LocateAsset(ledger, book, assetId);
        if (!assetExists)
            return PostingError::UnknownAsset;
        FixedAssetRecord& asset = ledger.Assets[assetAt];
        if (openedIn < asset.AcquiredMonth)
            return PostingError::InvalidMonth;
        if (asset.FirstDepreciationMonth == kNoMonth)
        {
            asset.FirstDepreciationMonth = openedIn;
            asset.DepreciatedThrough = openedIn - 1;
            ++ledger.Revision;
        }
        return PostingError::None;
    }

    PostingError ReverseCapitalization(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, u64 assetId, Money refund)
    {
        if (!month.IsValid())
            return PostingError::InvalidMonth;
        if (!FindBook(ledger, book))
            return PostingError::UnknownBook;
        const auto [assetAt, assetExists] = LocateAsset(ledger, book, assetId);
        if (!assetExists)
            return PostingError::UnknownAsset;
        const FixedAssetRecord& asset = ledger.Assets[assetAt];
        if (asset.FirstDepreciationMonth != kNoMonth)
            return PostingError::AssetInService;
        if (refund < 0 || refund > asset.Cost)
            return PostingError::InvalidAmount;
        if (month.ToIndex() < asset.AcquiredMonth)
            return PostingError::InvalidMonth;
        const std::array<Line, 3> lines{ {
            { Account::FixedAssets, -asset.Cost },
            { Account::Cash, refund },
            { Account::LossOnDisposal, asset.Cost - refund },
        } };
        if (const PostingError error = PostLines(ledger, book, month.ToIndex(), lines); error != PostingError::None)
            return error;
        ledger.Assets.RemoveAt(assetAt, 1, EAllowShrinking::No);
        return PostingError::None;
    }

    PostingError RetireAsset(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, u64 assetId, Money proceeds)
    {
        if (!month.IsValid())
            return PostingError::InvalidMonth;
        if (proceeds < 0)
            return PostingError::InvalidAmount;
        const BookRecord* record = FindBook(ledger, book);
        if (!record)
            return PostingError::UnknownBook;
        const i32 retiredIn = month.ToIndex();
        if (retiredIn <= record->ClosedThrough)
            return PostingError::ClosedMonth;
        const auto [assetAt, assetExists] = LocateAsset(ledger, book, assetId);
        if (!assetExists)
            return PostingError::UnknownAsset;

        {
            const FixedAssetRecord& asset = ledger.Assets[assetAt];
            // Not before its own purchase, and not before a month that may
            // already carry a charge for it: the asset's record would contradict
            // the books. Months with no possible charge (an undepreciated asset,
            // months past its useful life) do not count.
            const i32 chargedThrough = asset.Policy.Method == DepreciationMethod::None ? asset.AcquiredMonth
                                                                                       : LastChargeableMonth(asset, asset.DepreciatedThrough);
            if (retiredIn < asset.AcquiredMonth || retiredIn < chargedThrough)
                return PostingError::InvalidMonth;
        }

        // The asset's months up to and including the retirement month that are not
        // charged yet are charged first, each in its own month: the retirement
        // month carries its charge whether the month end ran before the retirement
        // or not, so the books never depend on that order.
        const bool catchUp = LastChargeableMonth(ledger.Assets[assetAt], retiredIn) > ledger.Assets[assetAt].DepreciatedThrough;
        // All or nothing: a catch-up and the disposal succeed together. Without a
        // catch-up the disposal is one posting, atomic by itself, and needs no copy.
        std::optional<KestrelLedgerComponent> before;
        if (catchUp)
        {
            before = ledger;
            if (const PostingError error = ChargeAsset(ledger, assetAt, retiredIn); error != PostingError::None)
            {
                ledger = std::move(*before);
                return error;
            }
        }

        const FixedAssetRecord& asset = ledger.Assets[assetAt];
        const Money bookValue = asset.Cost - asset.Accumulated;
        Money gain = proceeds;
        if (!AddChecked(gain, -bookValue))
        {
            if (before)
                ledger = std::move(*before);
            return PostingError::Overflow;
        }
        // The cost's credit comes before the accumulated depreciation's debit, so
        // every partial sum PostLines checks stays between -cost and the proceeds.
        const std::array<Line, 4> lines{ {
            { Account::Cash, proceeds },
            { Account::FixedAssets, -asset.Cost },
            { Account::AccumulatedDepreciation, asset.Accumulated },
            { gain >= 0 ? Account::GainOnDisposal : Account::LossOnDisposal, -gain },
        } };
        if (const PostingError error = PostLines(ledger, book, retiredIn, lines); error != PostingError::None)
        {
            if (before)
                ledger = std::move(*before);
            return error;
        }
        ledger.Assets.RemoveAt(assetAt, 1, EAllowShrinking::No);
        return PostingError::None;
    }

    PostingError DepreciateThrough(KestrelLedgerComponent& ledger, LedgerMonth through)
    {
        if (!through.IsValid())
            return PostingError::InvalidMonth;
        const i32 last = through.ToIndex();
        // All or nothing, like every rule: if any month's charge is refused (only
        // an overflow can refuse one), the ledger goes back to this copy. Taken
        // only when some asset has a month left to charge, so the month ends that
        // post nothing copy nothing. The loop below charges exactly the months
        // LastChargeableMonth allows, so a charge implies the copy exists.
        const bool mayCharge = std::ranges::any_of(ledger.Assets, [last](const FixedAssetRecord& asset)
                                                   { return LastChargeableMonth(asset, last) > asset.DepreciatedThrough; });
        std::optional<KestrelLedgerComponent> before;
        if (mayCharge)
            before = ledger;
        for (i32 index = 0; index < ledger.Assets.Num(); ++index)
        {
            if (const PostingError error = ChargeAsset(ledger, index, last); error != PostingError::None)
            {
                OLO_CORE_ASSERT(before.has_value(), "a charge was attempted without the ledger's snapshot");
                ledger = std::move(*before);
                return error;
            }
        }
        return PostingError::None;
    }

    PostingError CloseThrough(KestrelLedgerComponent& ledger, LedgerMonth through)
    {
        if (const PostingError error = DepreciateThrough(ledger, through); error != PostingError::None)
            return error;
        const i32 last = through.ToIndex();
        for (BookRecord& book : ledger.Books)
        {
            if (book.ClosedThrough < last)
            {
                book.ClosedThrough = last;
                ++ledger.Revision;
            }
        }
        return PostingError::None;
    }

    // ── Queries ─────────────────────────────────────────────────────────────────

    const BookRecord* FindBook(const KestrelLedgerComponent& ledger, BookKey book)
    {
        const i32 index = FindBookIndex(ledger, book);
        return index >= 0 ? &ledger.Books[index] : nullptr;
    }

    const FixedAssetRecord* FindAsset(const KestrelLedgerComponent& ledger, BookKey book, u64 assetId)
    {
        const auto [at, exists] = LocateAsset(ledger, book, assetId);
        return exists ? &ledger.Assets[at] : nullptr;
    }

    Money Balance(const BookRecord& book, Account account)
    {
        const Money debitPositive = book.Balances[static_cast<sizet>(account)];
        return GetAccountInfo(account).DebitNormal ? debitPositive : -debitPositive;
    }

    BalanceSheet GetBalanceSheet(const BookRecord& book)
    {
        BalanceSheet sheet;
        sheet.Cash = Balance(book, Account::Cash);
        sheet.FixedAssetsAtCost = Balance(book, Account::FixedAssets);
        sheet.AccumulatedDepreciation = Balance(book, Account::AccumulatedDepreciation);
        sheet.NetFixedAssets = SaturatingAdd(sheet.FixedAssetsAtCost, -sheet.AccumulatedDepreciation, sheet.Saturated);
        sheet.TotalAssets = SaturatingAdd(sheet.Cash, sheet.NetFixedAssets, sheet.Saturated);
        sheet.Loans = Balance(book, Account::Loans);
        sheet.TotalLiabilities = sheet.Loans;
        sheet.OwnerCapital = Balance(book, Account::OwnerCapital);
        for (const AccountInfo& info : kAccounts)
        {
            if (info.Class == AccountClass::Revenue)
                sheet.RetainedEarnings = SaturatingAdd(sheet.RetainedEarnings, Balance(book, info.Id), sheet.Saturated);
            else if (info.Class == AccountClass::Expense)
                sheet.RetainedEarnings = SaturatingAdd(sheet.RetainedEarnings, -Balance(book, info.Id), sheet.Saturated);
        }
        sheet.TotalEquity = SaturatingAdd(sheet.OwnerCapital, sheet.RetainedEarnings, sheet.Saturated);
        return sheet;
    }

    Money PeriodSummary::Flow(Account account) const
    {
        const auto a = static_cast<sizet>(account);
        const Money debitPositive = Debits[a] - Credits[a];
        return GetAccountInfo(account).DebitNormal ? debitPositive : -debitPositive;
    }

    PeriodSummary MonthSummary(const KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month)
    {
        PeriodSummary summary;
        if (!month.IsValid())
            return summary;
        const auto [at, exists] = LocateMonth(ledger, book, month.ToIndex());
        if (exists)
            AddMonth(summary, ledger.Months[at]);
        Derive(summary);
        return summary;
    }

    PeriodSummary YearSummary(const KestrelLedgerComponent& ledger, BookKey book, i32 year)
    {
        PeriodSummary summary;
        const u32 start = ledger.FinancialYearStartMonth;
        if (year < LedgerMonth::kMinYear - (start > 1 ? 1 : 0) || year > LedgerMonth::kMaxYear)
            return summary;
        for (i32 at = LocateMonth(ledger, book, LedgerMonth{ year, start }.ToIndex()).first; at < ledger.Months.Num(); ++at)
        {
            const MonthRecord& month = ledger.Months[at];
            if (month.Key != book || FinancialYearOf(month.MonthIndex, start) != year)
                break;
            AddMonth(summary, month);
        }
        Derive(summary);
        return summary;
    }

    std::string CheckInvariants(const KestrelLedgerComponent& ledger)
    {
        if (ledger.FinancialYearStartMonth < 1 || ledger.FinancialYearStartMonth > 12)
            return "the financial year start month is outside 1–12";
        // Sorted and unique.
        for (i32 i = 1; i < ledger.Books.Num(); ++i)
        {
            if (!(ledger.Books[i - 1].Key < ledger.Books[i].Key))
                return std::format("books {} and {} are out of order or repeated", i - 1, i);
        }
        for (i32 i = 1; i < ledger.Months.Num(); ++i)
        {
            const MonthRecord& l = ledger.Months[i - 1];
            const MonthRecord& r = ledger.Months[i];
            if (!(std::tie(l.Key, l.MonthIndex) < std::tie(r.Key, r.MonthIndex)))
                return std::format("month records {} and {} are out of order or repeated", i - 1, i);
        }
        if (ledger.NextAssetId == 0)
            return "the next fixed-asset id is zero";
        for (const FixedAssetRecord& asset : ledger.Assets)
        {
            if (asset.AssetId == 0 || asset.AssetId >= ledger.NextAssetId)
                return std::format("fixed asset {} is outside the allocated ids (next {})", asset.AssetId, ledger.NextAssetId);
        }
        for (i32 i = 1; i < ledger.Assets.Num(); ++i)
        {
            const FixedAssetRecord& l = ledger.Assets[i - 1];
            const FixedAssetRecord& r = ledger.Assets[i];
            if (!(std::tie(l.Key, l.AssetId) < std::tie(r.Key, r.AssetId)))
                return std::format("fixed assets {} and {} are out of order or repeated", i - 1, i);
        }

        // Each month record belongs to an open book and holds valid totals.
        for (const MonthRecord& month : ledger.Months)
        {
            if (FindBookIndex(ledger, month.Key) < 0)
                return std::format("a month record belongs to no open book (resort {}, owner {})", month.Key.Resort, month.Key.Owner);
            if (!LedgerMonth::FromIndex(month.MonthIndex).IsValid() || month.MonthIndex < 0)
                return std::format("a month record has the invalid month index {}", month.MonthIndex);
            WideSum debits;
            WideSum credits;
            for (sizet a = 0; a < kAccountCount; ++a)
            {
                if (month.Debits[a] < 0 || month.Credits[a] < 0)
                    return std::format("a month record holds a negative total for {}", kAccounts[a].Name);
                debits.Add(month.Debits[a]);
                credits.Add(month.Credits[a]);
            }
            // Every posting balances, so every month does, exactly.
            if (debits != credits)
                return std::format("the month record {} of book (resort {}, owner {}) does not balance", month.MonthIndex, month.Key.Resort,
                                   month.Key.Owner);
            // A month record exists because a posting landed in it.
            if (month.PostingCount == 0 || debits.IsZero())
                return std::format("the month record {} of book (resort {}, owner {}) holds no posting", month.MonthIndex, month.Key.Resort,
                                   month.Key.Owner);
        }

        u64 totalPostings = 0;
        for (const BookRecord& book : ledger.Books)
        {
            totalPostings += book.PostingCount;
            const std::string where = std::format("book (resort {}, owner {})", book.Key.Resort, book.Key.Owner);
            if (book.ClosedThrough < kNoMonth || book.ClosedThrough > kLastMonthIndex)
                return where + ": its closed-through month is invalid";

            // Every amount in the ledger's symmetric range, so Balance() can negate it.
            for (sizet a = 0; a < kAccountCount; ++a)
            {
                if (book.Balances[a] == kMoneyMin)
                    return std::format("{}: the {} balance is outside the ledger's range", where, kAccounts[a].Name);
            }

            // Double entry: debits equal credits, so debit-positive balances cancel
            // exactly (summed wide, so no wrap-around can fake a zero).
            WideSum positive;
            WideSum negative;
            for (const Money balance : book.Balances)
                (balance >= 0 ? positive : negative).Add(balance >= 0 ? balance : -balance);
            if (positive != negative)
                return where + ": the balances do not sum to zero";

            // Each balance is the sum of its months: its debits plus a credit
            // balance's size equal its credits plus a debit balance's size.
            std::array<WideSum, kAccountCount> monthDebits{};
            std::array<WideSum, kAccountCount> monthCredits{};
            u64 monthPostings = 0;
            for (i32 at = LocateMonth(ledger, book.Key, std::numeric_limits<i32>::min()).first; at < ledger.Months.Num(); ++at)
            {
                const MonthRecord& month = ledger.Months[at];
                if (month.Key != book.Key)
                    break;
                monthPostings += month.PostingCount;
                for (sizet a = 0; a < kAccountCount; ++a)
                {
                    monthDebits[a].Add(month.Debits[a]);
                    monthCredits[a].Add(month.Credits[a]);
                }
            }
            for (sizet a = 0; a < kAccountCount; ++a)
            {
                const Money balance = book.Balances[a];
                WideSum debitSide = monthDebits[a];
                WideSum creditSide = monthCredits[a];
                (balance >= 0 ? creditSide : debitSide).Add(balance >= 0 ? balance : -balance);
                if (debitSide != creditSide)
                    return std::format("{}: the {} balance differs from its monthly totals", where, kAccounts[a].Name);
            }
            if (monthPostings != book.PostingCount)
                return where + ": the posting count differs from its monthly counts";

            // The register backs the fixed-asset accounts.
            WideSum cost;
            WideSum accumulated;
            for (i32 at = LocateAsset(ledger, book.Key, 0).first; at < ledger.Assets.Num(); ++at)
            {
                const FixedAssetRecord& asset = ledger.Assets[at];
                if (asset.Key != book.Key)
                    break;
                if (!IsValidPolicy(asset.Policy))
                    return std::format("{}: asset {} has an invalid depreciation policy", where, asset.AssetId);
                if (asset.Cost <= 0 || asset.Accumulated < 0 || asset.Accumulated > asset.Cost - ResidualValue(asset))
                    return std::format("{}: asset {} has cost {} and accumulated depreciation {}", where, asset.AssetId, asset.Cost,
                                       asset.Accumulated);
                if (asset.AcquiredMonth < 0 || asset.AcquiredMonth > kLastMonthIndex)
                    return std::format("{}: asset {} has an invalid acquisition month", where, asset.AssetId);
                const bool awaitingOpening = asset.FirstDepreciationMonth == kNoMonth;
                if (awaitingOpening ? asset.DepreciatedThrough != kNoMonth
                                    : asset.FirstDepreciationMonth < asset.AcquiredMonth || asset.FirstDepreciationMonth > kLastMonthIndex + 1 ||
                                          asset.DepreciatedThrough < std::max(asset.FirstDepreciationMonth - 1, book.ClosedThrough) ||
                                          asset.DepreciatedThrough > kLastMonthIndex)
                    return std::format("{}: asset {} has inconsistent months", where, asset.AssetId);
                // Depreciation is charged by the asset's schedule and nothing else, so
                // what it holds is exactly what the schedule charged through its
                // cursor. A cursor moved without the charges would skip them forever.
                if (const Money scheduled = ScheduledAccumulated(asset); asset.Accumulated != scheduled)
                    return std::format("{}: asset {} holds depreciation {} where its schedule charged {} through its last month", where,
                                       asset.AssetId, asset.Accumulated, scheduled);
                cost.Add(asset.Cost);
                accumulated.Add(asset.Accumulated);
            }
            const Money fixedAssets = Balance(book, Account::FixedAssets);
            const Money accumulatedDepreciation = Balance(book, Account::AccumulatedDepreciation);
            WideSum fixedAssetsBalance;
            WideSum accumulatedBalance;
            if (fixedAssets >= 0)
                fixedAssetsBalance.Add(fixedAssets);
            if (accumulatedDepreciation >= 0)
                accumulatedBalance.Add(accumulatedDepreciation);
            if (fixedAssets < 0 || cost != fixedAssetsBalance)
                return where + ": FixedAssets differs from the cost of the register";
            if (accumulatedDepreciation < 0 || accumulated != accumulatedBalance)
                return where + ": AccumulatedDepreciation differs from the register";
            if (Balance(book, Account::Loans) < 0)
                return where + ": more loan principal was repaid than drawn";
        }
        for (const FixedAssetRecord& asset : ledger.Assets)
        {
            if (FindBookIndex(ledger, asset.Key) < 0)
                return std::format("asset {} belongs to no open book", asset.AssetId);
        }
        if (totalPostings != ledger.PostingCount)
            return "the ledger's posting count differs from its books'";
        return {};
    }

    // ── Registration ────────────────────────────────────────────────────────────

    Clock::SceneListener ClockListener()
    {
        static constexpr std::array writes{ kStateChannel };
        return {
            .Name = "Ledger",
            .Writes = writes,
            .RngDomains = {},
            .CloseMonth = [](Scene& scene, const CalendarConfig& config, u64 boundaryTime)
            {
                const CalendarDate previous = Calendar::DateOf(boundaryTime - 1, config);
                // Finish any refused tick posting in its original month. A later
                // loan or depreciation retry must not pay that tick twice.
                if (!Lifts::SettleExpenses(scene, previous.Year, previous.Month) || !Patrol::SettleWages(scene, previous.Year, previous.Month) ||
                    !SkiSchool::SettleMonth(scene, previous.Year, previous.Month))
                    return false;
                auto* ledger = Find(scene);
                if (!ledger)
                    return true;
                const LedgerMonth month{ previous.Year, previous.Month };
                if (month.IsValid())
                {
                    KestrelEconomyComponent* economy = Economy::Find(scene);
                    std::optional<KestrelLedgerComponent> ledgerBefore;
                    std::optional<KestrelEconomyComponent> economyBefore;
                    bool settledEconomy = false;
                    bool enteredRestructuring = false;
                    if (economy)
                    {
                        ledgerBefore = *ledger;
                        economyBefore = *economy;
                        if (const PostingError error = Economy::SettleMonthClose(scene, month, &settledEconomy); error != PostingError::None)
                        {
                            *ledger = std::move(*ledgerBefore);
                            *economy = std::move(*economyBefore);
                            OLO_ERROR("[Kestrel.Ledger] Could not settle loans for {:04}-{:02}: {}.", month.Year, month.Month, Describe(error));
                            return false;
                        }
                    }
                    if (const PostingError error = CloseThrough(*ledger, month); error != PostingError::None)
                    {
                        if (ledgerBefore)
                            *ledger = std::move(*ledgerBefore);
                        if (economy && economyBefore)
                            *economy = std::move(*economyBefore);
                        OLO_ERROR("[Kestrel.Ledger] Could not close {:04}-{:02}: {}.", month.Year, month.Month, Describe(error));
                        return false;
                    }
                    if (settledEconomy)
                        Economy::EvaluateMonthCloseDistress(scene, month, &enteredRestructuring);
                    if (enteredRestructuring)
                    {
                        if (auto* clock = Clock::Find(scene))
                            (void)Clock::RaiseAlert(clock->State, Economy::kDistressRestructuringAlertCode, static_cast<u64>(month.ToIndex()));
                    }
                }
                return true;
            },
        };
    }

    void RegisterLedger(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<KestrelLedgerComponent>(&SerializeLedgerSaveGame);

        // Game thread, unmarked: it reads the ledger and writes only its own
        // bookkeeping field and the views, but has not had the thread-safety audit
        // Parallelizable() requires.
        registry.AddSystem(std::string(kPublishSystem), &PublishViews).Reads(kStateChannel).Writes(kViewChannel);

        registry.AddStateView({ std::string(kBalancesView),
                                { { std::string(kColumnResort), GameViewColumnType::U64 },
                                  { std::string(kColumnOwner), GameViewColumnType::U64 },
                                  { std::string(kColumnAccount), GameViewColumnType::U32 },
                                  { std::string(kColumnBalance), GameViewColumnType::I64 } } });
        registry.AddStateView({ std::string(kMonthsView),
                                { { std::string(kColumnResort), GameViewColumnType::U64 },
                                  { std::string(kColumnOwner), GameViewColumnType::U64 },
                                  { std::string(kColumnYear), GameViewColumnType::I32 },
                                  { std::string(kColumnMonth), GameViewColumnType::U32 },
                                  { std::string(kColumnAccount), GameViewColumnType::U32 },
                                  { std::string(kColumnDebits), GameViewColumnType::I64 },
                                  { std::string(kColumnCredits), GameViewColumnType::I64 } } });
        registry.AddStateView({ std::string(kYearsView),
                                { { std::string(kColumnResort), GameViewColumnType::U64 },
                                  { std::string(kColumnOwner), GameViewColumnType::U64 },
                                  { std::string(kColumnYear), GameViewColumnType::I32 },
                                  { std::string(kColumnAccount), GameViewColumnType::U32 },
                                  { std::string(kColumnDebits), GameViewColumnType::I64 },
                                  { std::string(kColumnCredits), GameViewColumnType::I64 },
                                  { std::string(kColumnClamped), GameViewColumnType::U32 } } });
        registry.AddStateView({ std::string(kPeriodsView),
                                { { std::string(kColumnResort), GameViewColumnType::U64 },
                                  { std::string(kColumnOwner), GameViewColumnType::U64 },
                                  { std::string(kColumnPeriodKind), GameViewColumnType::U32 },
                                  { std::string(kColumnYear), GameViewColumnType::I32 },
                                  { std::string(kColumnMonth), GameViewColumnType::U32 },
                                  { std::string(kColumnFinancialYearStartMonth), GameViewColumnType::U32 },
                                  { std::string(kColumnPostingCount), GameViewColumnType::U64 },
                                  { std::string(kColumnRevenue), GameViewColumnType::I64 },
                                  { std::string(kColumnOtherIncome), GameViewColumnType::I64 },
                                  { std::string(kColumnOperatingExpenses), GameViewColumnType::I64 },
                                  { std::string(kColumnInterest), GameViewColumnType::I64 },
                                  { std::string(kColumnDepreciation), GameViewColumnType::I64 },
                                  { std::string(kColumnLossOnDisposal), GameViewColumnType::I64 },
                                  { std::string(kColumnOperatingProfit), GameViewColumnType::I64 },
                                  { std::string(kColumnNetProfit), GameViewColumnType::I64 },
                                  { std::string(kColumnCashIn), GameViewColumnType::I64 },
                                  { std::string(kColumnCashOut), GameViewColumnType::I64 },
                                  { std::string(kColumnNetCashFlow), GameViewColumnType::I64 },
                                  { std::string(kColumnCapex), GameViewColumnType::I64 },
                                  { std::string(kColumnLoanDrawn), GameViewColumnType::I64 },
                                  { std::string(kColumnLoanRepaid), GameViewColumnType::I64 },
                                  { std::string(kColumnOwnerContributions), GameViewColumnType::I64 },
                                  { std::string(kColumnPasses), GameViewColumnType::I64 },
                                  { std::string(kColumnFood), GameViewColumnType::I64 },
                                  { std::string(kColumnOtherRevenue), GameViewColumnType::I64 },
                                  { std::string(kColumnWages), GameViewColumnType::I64 },
                                  { std::string(kColumnLiftCosts), GameViewColumnType::I64 },
                                  { std::string(kColumnSnowCosts), GameViewColumnType::I64 },
                                  { std::string(kColumnOtherCosts), GameViewColumnType::I64 },
                                  { std::string(kColumnDisposals), GameViewColumnType::I64 },
                                  { std::string(kColumnNetBorrowing), GameViewColumnType::I64 },
                                  { std::string(kColumnBuildingCash), GameViewColumnType::I64 },
                                  { std::string(kColumnClamped), GameViewColumnType::U32 } } });
        registry.AddStateView({ std::string(kAccountsView),
                                { { std::string(kColumnAccount), GameViewColumnType::U32 },
                                  { std::string(kColumnClass), GameViewColumnType::U32 },
                                  { std::string(kColumnDebitNormal), GameViewColumnType::U32 },
                                  { std::string(kColumnOperating), GameViewColumnType::U32 } } });
        registry.AddStateView({ std::string(kPublishView), { { std::string(kColumnSerial), GameViewColumnType::U64 } } });
    }
} // namespace Kestrel::Ledger
