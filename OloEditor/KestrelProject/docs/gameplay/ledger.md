# Resort ledger: accounts, sign conventions and posting rules

Status: technical contract of the native module (#1844), implemented 2026-12-06. It applies
[AUD-06](economy.md#aud-06) (a lightweight double-entry ledger), [E-13](economy.md#e-13) (one currency),
[E-08](economy.md#e-08) (loans exist) and [E-09](economy.md#e-09) (cash flow is what a bad season tests). The
chart of accounts, the depreciation default and the accounting convention are **defaults under EXP-07**
([open questions](../OPEN_QUESTIONS.md)), not decisions; nothing here is human-validated.

**Every money movement in a resort is one balanced posting in that resort's book, made by a named rule in
the native module.** Nothing else holds money: there is no second wallet, and C# never writes a balance.
Construction (#1850), wages (#1750), running costs (#1743, #1738), sales (#1751) and the ski school (#1859)
post through these rules. Code: `Source/Kestrel/Ledger/` (`KestrelLedger.h` is the API).

## Books

A **book** is one resort run by one owner, keyed by `(Resort, Owner)`, two opaque 64-bit ids. Two resorts of
one owner are two books; so is one resort under two owners. Transfers between books and consolidated empire
accounts ([E-14](economy.md#e-14)) are not built; nothing in the key or the posting rules prevents them.

Money is an `i64` count of hundredths of the one game currency. No float ever holds money, so a season of
postings reconciles to the unit on every platform. Inflation ([E-13](economy.md#e-13)) is not modelled; amounts
are nominal, and a later inflation model only changes what callers post.
Content prices and authored site amounts (`OpeningCapital`, `TestCost`, `DemolitionCost`) are in whole
currency units. The content database scales prices by 100 and scene systems scale site amounts at
the ledger boundary. Ledger reports and state views carry hundredths.

## Accounts

| Class | Accounts | Natural side |
|---|---|---|
| Asset | `Cash`, `FixedAssets` (cost of what is held), `AccumulatedDepreciation` (contra-asset) | debit; credit for the contra-asset |
| Liability | `Loans` (principal outstanding) | credit |
| Equity | `OwnerCapital` | credit |
| Operating revenue | `PassSales`, `FoodAndBeverage`, `Rental`, `Lodging`, `SkiSchool`, `Concessions`, `OtherRevenue` | credit |
| Other income | `GainOnDisposal` | credit |
| Operating expense | `Wages`, `Energy`, `Maintenance`, `Snowmaking`, `Grooming`, `Marketing`, `Administration`, `Research`, `OtherExpense` | debit |
| Non-operating expense | `Interest`, `Depreciation`, `LossOnDisposal` | debit |

`Concessions` is the rent or fee a third-party business pays, never its turnover ([E-02](economy.md#e-02)).
`Research` holds technology research ([research contract](research.md), #1752), added in ledger save format 3.
Any change to the chart, an added account included, changes the save format. A new revenue or expense account
goes inside its block, next to its category.

## Sign conventions

- A book stores each balance **debit-positive**: a debit adds, a credit subtracts. A book's balances
  therefore always sum to zero, which is the double-entry invariant.
- `Balance(book, account)` returns the **natural sign**: positive when the account holds what it is for
  (cash in hand, a loan owed, revenue earned, cost incurred). The `Kestrel.LedgerBalances` view uses it too.
- A rule's amounts are always positive. The rule decides which side each account is on.
- Monthly totals keep debits and credits apart, both as positive sums.

## Rules

Every posting a rule makes balances, and a rule either completes or refuses with a `PostingError` and changes
nothing. Most rules make one posting; `OpenBook` without capital makes none, `DepreciateThrough` one per charged
month, and `RetireAsset` first charges the asset's uncharged months.

| Rule | Debit | Credit | Profit | Cash |
|---|---|---|---|---|
| `OpenBook(book, month, capital)` | Cash | OwnerCapital | none | in |
| `ContributeCapital` | Cash | OwnerCapital | none | in |
| `RecordRevenue(category)` | Cash | the category | revenue | in |
| `RecordExpense(category)` | the category | Cash | expense | out |
| `DrawLoan` | Cash | Loans | **none**: principal is not income | in |
| `RepayLoan` | Loans | Cash | **none**: principal is not expense | out |
| `PayInterest` | Interest | Cash | expense | out |
| `Capitalize(assetId, cost, policy)` | FixedAssets | Cash | **none**: capex is not an operating cost | out |
| `ReverseCapitalization(assetId, refund)` | Cash (refund), LossOnDisposal (any unrecovered cost) | FixedAssets | none at a full refund | in |
| `DepreciateThrough(month)` | Depreciation | AccumulatedDepreciation | expense | none |
| `RetireAsset(assetId, proceeds)` | Cash (proceeds), AccumulatedDepreciation | FixedAssets (cost) | gain or loss on the difference | in |

- `RepayLoan` is refused for more principal than is outstanding.
- `Capitalize` puts the asset in the book's fixed-asset register; an asset id already held is refused.
- Asset ids come from the ledger: `AllocateAssetId` hands out an id above every id the ledger has registered, and
  `Capitalize` keeps that true for an id given explicitly, so ids never collide across the systems that capitalize
  assets (#1990). An id of zero or the last `u64` is refused. The next id is saved and digested with the books.
- `ReverseCapitalization` reverses pre-opening capex in the current month. The full refund exactly
  reverses the cash and fixed-asset lines. Test expenses remain posted. A partial refund records the
  actual unrecovered cost as a loss. The asset leaves the register, so the refund cannot be repeated.
- `RetireAsset` serves sales, paid replacements and demolitions. Replacement and demolition use
  the same recovery rate. Retirement charges any remaining depreciation through the open retirement
  month and records proceeds against the carrying value. Removing the asset prevents duplicate
  retirement. The rule refuses retirement before acquisition, before an existing charge, or in a closed month.
- Revenue and expense categories are separate enums, so interest, depreciation and disposals can only be
  posted by their own rules.

Overdraft is not refused: whether a purchase is affordable is the caller's rule, and negative cash is a
distress state for [E-10](economy.md#e-10), not a ledger error.

## Depreciation

The method is data passed with the capex (`DepreciationPolicy`), so the building definition (#1843) can
choose it per asset class:

- `None`: never depreciated (land).
- `StraightLine`: cost minus residual spread evenly over `UsefulLifeMonths`; rounding is spread too.
- `DecliningBalance`: `AnnualRateBasisPoints / 12` of the remaining book value each month.

A building waiting for its first opening has no depreciation schedule. The first green opening starts
its schedule in that calendar month. Retests and reopenings retain that start. A replacement has its
own schedule and starts it when the replacement opens. Assets capitalized in service charge from the
month after acquisition. The final month writes the asset down to its residual value exactly.
`Tunables::kDefaultDepreciation` uses 240 months of straight-line depreciation with no residual.

## Time

The ledger's resolution is the month (`LedgerMonth { Year, Month }`). The calendar (#1842) says which
month it is; the ledger never reads a clock, uses no randomness and no floats, so it is the same at every
time speed, frame rate and camera ([G-17](guests-and-networks.md#g-17)).
The last tick posts operator pay as a Wages debit and Cash credit to the construction book.
Before delivering `MonthEnd`, the listener retries whatever is still owed in the outgoing month: the lifts' wages, energy and maintenance, the [ski patrol](patrol.md)'s wages, and the [ski school](ski-school.md)'s wages and income. The month stays open until all of it is posted. All of them, and the guests' passes and meals, use `Ledger::PostOwed`: a refused amount stays owed, is logged once and is retried every tick. Hourly money goes through `Ledger::AccrueHourly`, which carries what is below one minor unit.
A refusal pauses the clock at that boundary. A successful tick payment stays posted even if the
subsequent close fails. The ledger listener then settles queued season-pass revenue, active loan interest
and maturities for the closing month (`Economy::SettleMonthClose`, #1751), then `CloseThrough` posts
scheduled depreciation and advances each book's inclusive closed-through month together, and
`Economy::EvaluateMonthCloseDistress` evaluates distress on the completed closing balance sheet. If either
posting step fails, both components roll back to their pre-close state, the clock pauses at the pending
boundary, and resume retries it.
A posting dated in or before `ClosedThrough` is refused.

## Aggregates

`MonthSummary(book, month)` and `YearSummary(book, year)` return per-account debits, credits and
the figures a finance screen needs to tell profit from cash. Months follow the calendar. Financial
years run from May through April by default and are labelled by their starting year. The financial
year starting in May 1950 includes January 1951. `SetFinancialYearStartMonth` configures the start
before the first book opens ([EXP-07](../OPEN_QUESTIONS.md)).

| Figure | Meaning |
|---|---|
| `Revenue`, `OperatingExpenses`, `OperatingProfit` | operating revenue, operating cost, their difference |
| `Interest`, `Depreciation`, `OtherIncome`, `LossOnDisposal` | the non-operating lines |
| `NetProfit` | all revenue and income less all expense |
| `CashIn`, `CashOut`, `NetCashFlow` | movements of `Cash` |
| `Capex`, `LoanDrawn`, `LoanRepaid`, `OwnerContributions` | why cash and profit differ |
| `Lines` | `Revenue` and `OperatingExpenses` by line (`OperatingLines`): passes, food, other income; wages, lifts (energy and maintenance), snow (snowmaking and grooming), other costs. An account added to the chart falls into one of the two "other" lines |
| `NetBorrowing`, `BuildingCash`, `Disposals` | loans drawn less repaid; cash paid for building less refunds and proceeds (negative when spent); gains less losses on disposal. `NetCashFlow` = `OperatingProfit` - `Interest` + `BuildingCash` + `NetBorrowing` + `OwnerContributions` |

`GetBalanceSheet(book)` gives the position now; `TotalAssets` always equals `TotalLiabilities + TotalEquity`.

C# and UI read five state views, published when the books change, plus a sixth that says which publish they hold:

| View | One row per | Columns |
|---|---|---|
| `Kestrel.LedgerBalances` | book and account | `ResortId`, `OwnerId`, `Account`, `Balance` (natural sign) |
| `Kestrel.LedgerMonths` | book, month and account with activity, in the 24 calendar months ending with the book's latest month with a posting | `ResortId`, `OwnerId`, `Year`, `Month`, `Account`, `Debits`, `Credits` |
| `Kestrel.LedgerYears` | book, financial year and account with activity | `ResortId`, `OwnerId`, `Year`, `Account`, `Debits`, `Credits`, `Clamped` (1 when a total reached the end of the `i64` range) |
| `Kestrel.LedgerPeriods` | book and period with activity (`PeriodKind` `0` for the 24-month window, `1` for financial years) | `ResortId`, `OwnerId`, `PeriodKind`, `Year`, `Month` (`1`–`12` for months, `0` for years), `FinancialYearStartMonth`, `PostingCount`, `Revenue`, `OtherIncome`, `OperatingExpenses`, `Interest`, `Depreciation`, `LossOnDisposal`, `OperatingProfit`, `NetProfit`, `CashIn`, `CashOut`, `NetCashFlow`, `Capex`, `LoanDrawn`, `LoanRepaid`, `OwnerContributions`, `Passes`, `Food`, `OtherRevenue`, `Wages`, `LiftCosts`, `SnowCosts`, `OtherCosts`, `Disposals`, `NetBorrowing`, `BuildingCash`, `Clamped` |
| `Kestrel.LedgerAccounts` | account in chart order (`0` to `Account::Count - 1`) | `Account`, `Class` (`AccountClass`), `DebitNormal` (`0`/`1`), `Operating` (`0`/`1`) |
| `Kestrel.LedgerPublish` | publish (one row) | `Serial`: unique to each complete publish of the views above; empty while they are not one consistent publish. A reader takes the serial before and after reading and uses the rows only when both are the same non-zero value (`KestrelLedgerBalances.Complete`, `KestrelLedgerPeriods.Complete`); the HUD shows funds as unavailable otherwise |

`Kestrel.LedgerPeriods` and `Kestrel.LedgerAccounts` (#1751) expose native `Derive` summaries and chart metadata directly so typed C# readers (`KestrelLedgerPeriods`, `KestrelLedgerAccounts` in `Assets/Scripts/Source/Ledger/KestrelLedger.cs`) perform zero accounting in C#.

`Account` is the `Ledger::Account` enum value; money columns are `i64`. Older months stay in the books and
in `MonthSummary`; the window keeps the rows a publish writes from growing with the length of the game.
Summaries and balance sheets that reach the end of the `i64` range clamp there and set `Saturated`.

## State and saves

The ledger is the `KestrelLedgerComponent` on one entity per scene (`Ledger::Ensure` creates it). It holds
each book's balances, monthly totals and closed-through month, the fiscal start month and the fixed-asset register; individual postings are not
kept. It is saved by save-games through the module's save-game serializer and carried into Play. A save
whose books break any invariant (unbalanced, monthly totals that disagree with balances, a register that
disagrees with `FixedAssets`) is refused with the whole load. The state digest (#1841) covers it as the
`Kestrel.Ledger` section ([deterministic-core.md](../validation/deterministic-core.md#the-state-digest));
end-to-end coverage is verified at CP1 (#1865).

## Verification

`Kestrel-Tests --gtest_filter=KestrelLedger*`: one test per rule, a seeded season of every posting kind
checked against a shadow model, the aggregates on a hand-worked posting set, the save round trip and a
corrupt-save refusal, resort and owner keying, and the throughput of 20 000 guests a day.
