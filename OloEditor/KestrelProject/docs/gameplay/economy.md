# Economy, finance and recovery

Status: consolidated v1.0 draft, adopted into the repository 2026-11-27 as documentation only (nothing here is implemented or human-playtested by adoption). Approved directions below are full-game design unless explicitly scoped; candidate algorithms, exact values and validation plans are not approved implementation mandates.

The [resort ledger](ledger.md) implements double-entry accounting (#1844), the May–April financial year and opening-gated depreciation (#1987), the scaled money unit and shared formatter (#1988), and the `Kestrel.LedgerPeriods` and `Kestrel.LedgerAccounts` finance views (#1751). The [native economy module](#native-module-contract-1751) implements 1950s day and season pass products, daily demand with the [G-03](guests-and-networks.md#g-03) no-visit alternative and returning satisfied visitors, loans with monthly interest and repayment, and sandbox financial distress handling (#1751), alongside lift operator wages (#1750), open lift running costs ([operated lifts](lifts.md#costs), #1743) and research spending ([research](research.md), #1752). The [finance panel](#finance-panel-1866) (#1866) shows all of it to the player. [Reputation and the star rating](reputation.md) (#1860) only read from here: demand never reads them. All placeholder tunables and player experience still need human validation.

## Design contract

Manage a business with understandable prices, demand, operating costs, maintenance, debt, investments and seasonal liquidity. Ski passes cover domains rather than individual lifts; a single ride costs the same on every lift ([E-03](#e-03)). Multiple viable strategies exist, including small local and premium resorts; utilities and material supply chains should not become mandatory logistics micromanagement.

Keep a consistent accounting ledger for cash, revenue, assets, liabilities, capex, depreciation and consolidated finances. Loan principal is not income or an operating expense. Internal transfers cannot create group wealth; shared passes and concessions cannot double-count revenue. One currency, no FX, gradual inflation; distinguish nominal and real historical comparisons. Exact accounting conventions and ownership models remain open where noted.

Financial recovery helps new players learn, not min-max failure. Support credible conditional restructuring and assistance, with configurable severe consequences and no surprise hostile takeovers.

## Decision records

<a id="e-01"></a>

### E-01

**Disposition:** Accepted.

Combine accessible attraction management in the style of RollerCoaster Tycoon with Transport Fever-style infrastructure, demand and capacity economics. Abstract utilities/materials; no industrial supply chains as a core requirement.

<a id="e-02"></a>

### E-02

**Disposition:** Accepted direction; model open.

Player-built facilities should generate income. Direct operating income and leasing/concession income are candidates; owner suggests a rent-like or tax-like payment from third-party businesses. Exact ownership, revenue split and operating responsibilities remain open. Do not count third-party turnover as operator revenue.

<a id="e-03"></a>

### E-03

**Disposition:** Accepted; the single ride added by owner decision, 2026-12-23.

Price passes for the ski resort/domain, not individual lifts. Every ticket is valid on every lift. One kind, the single ride, pays for one ride, and it costs the same on every lift. Day, half-day, multi-day, season and other appropriate pass products; group discounts. Support configurable dynamic pricing policies, potentially unlocked by research/expertise. Weekday and weekend prices come with research (owner, 2026-12-23); gating of any other policy is a proposal, not final. Which kinds there are, and the research packages that add them: [lift tickets](ticket-types.md). Provenance of the single ride: the owner's answers of 2026-12-23 on #2211, [one price on every lift](https://github.com/drsnuggles8/OloEngineBase/issues/2211#issuecomment-8007719337) and [the page approved](https://github.com/drsnuggles8/OloEngineBase/issues/2211#issuecomment-8008565819).

<a id="e-04"></a>

### E-04

**Disposition:** Accepted.

Multiple viable business strategies: affordable high-volume, premium, family, small local, and other context-dependent profiles; visitor count alone does not define success.

<a id="e-05"></a>

### E-05

**Disposition:** Accepted.

Meaningful operating costs and opening/resource allocation decisions, with routine operation delegated to policies.

<a id="e-06"></a>

### E-06

**Disposition:** Accepted.

Maintenance and aging create economic decisions; automated by default, with optional fine-tuning that rewards understanding the system. Keep safety floors and avoid mandatory repetitive clicks.

<a id="e-07"></a>

### E-07

**Disposition:** Accepted.

Investment planning should include forecasts of likely demand, costs, financial outcomes and uncertainty.

<a id="e-08"></a>

### E-08

**Disposition:** Accepted.

Different loan products and public investment applications for specific projects; local/regional and potentially other government funding. Exact products, eligibility, conditions and terms remain open.

<a id="e-09"></a>

### E-09

**Disposition:** Accepted.

Weather and snow conditions affect cash flow; failing to save sufficient reserves before a bad season should create meaningful challenges. Preserve seasonal costs and income even when off-season is accelerated or skipped.

<a id="e-10"></a>

### E-10

**Disposition:** Accepted direction.

Mismanagement must have consequences; banks and government may offer recovery options. Configurable financial failure remains supported; no unconditional bailout guarantee. Specific distress, refinancing, rescue and bankruptcy rules require design/playtesting.

<a id="e-11"></a>

### E-11

**Disposition:** Accepted.

Targeted marketing campaigns: choose audience/location, spending and message (owner references Hollywood Animals as inspiration). Awareness and actual resort experience should interact; no guaranteed guests for spending money.

<a id="e-12"></a>

### E-12

**Disposition:** Accepted.

Abstract and understandable stakeholder/government relationships, project approvals and occasional meaningful decisions rather than political micromanagement. Land rights and protected areas remain meaningful.

<a id="e-13"></a>

### E-13

**Disposition:** Accepted.

One worldwide game currency, no exchange rates. Include some form of gradual inflation or rising prices over time. Exact currency name, nominal/real presentation, rate, treatment of wages/revenue and historical comparison remain open.

<a id="e-14"></a>

### E-14

**Disposition:** Accepted direction; configurable.

Local resort accounts plus empire capital allocation/support, with configurable rules where appropriate. Cross-era transfers and local/global clock semantics remain unresolved.

<a id="e-15"></a>

### E-15

**Disposition:** Accepted.

Conventional management-game financial UI, with accessible summaries and optional details, history and asset/sector breakdowns.

<a id="e-16-e-18"></a>

### E-16–E-18

**Disposition:** Accepted.

Automated balancing/exploit tests and human playtesting are essential. Start with a small playable economy prototype; retain the construction-led economic philosophy.

<a id="aud-06"></a>

### AUD-06

**Disposition:** Accepted.

Rigorous internal accounting for assets, liabilities, depreciation, cash, revenue, capex, debt and consolidated empire finances, with accessible management UI. Lightweight double-entry ledger is preferred. One universal currency and consistent inflation model remain as previously approved.

<a id="aud-11"></a>

### AUD-11

**Disposition:** Accepted with owner emphasis.

Financial distress and recovery are intended to help inexperienced or slower-learning players regain their footing, not to be a min-max strategy. Conditional assistance, refinancing, debt restructuring and credible recovery plans may be available; avoid unconditional repeated bailouts, asset/cash duplication and deliberate insolvency as a dominant strategy. Configurable severe consequences and no surprise hostile takeovers remain in force. Distinguish temporary illiquidity, insolvency and assistance; exact eligibility, terms and recovery mechanics require balancing. Do not penalize learning or assume all poor outcomes indicate mismanagement.

<a id="d-8"></a>

### D-8

**Disposition:** Accepted (owner decision, 2026-12-09).

Content prices are written in whole currency units and scaled ×100 into the ledger's minor units on load. One money formatter serves the HUD, build mode and the finance screen. Implemented by #1988 for content prices, the ledger and the formatter, which the HUD, build mode and the finance panel (#1866) use ([resort ledger](ledger.md)). Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 8.

<a id="d-9"></a>

### D-9

**Disposition:** Accepted (owner decision, 2026-12-09).

The financial year runs from May to April, so one ski season is one year of accounts; the start month is a tunable under EXP-07. Months stay calendar months. Implemented by #1987 ([ledger aggregates](ledger.md#aggregates)). Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 9.

<a id="d-10"></a>

### D-10

**Disposition:** Accepted (owner decision, 2026-12-09).

Depreciation starts at a building's first opening (green). An undo before opening is a clean reversal with no depreciation. A paid replacement recovers the configurable recovery rate, like demolition. A closed-month guard refuses postings into months already closed. Implemented by #1987 ([ledger rules](ledger.md#rules), [depreciation](ledger.md#depreciation), [construction transactions](construction-transactions.md#postings)). Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 10.

<a id="d-18"></a>

### D-18

**Disposition:** Accepted (owner decision, 2026-12-11).

An open lift charges its full hourly running cost whether or not anyone rides. Closing idle lifts or setting their hours is the player's lever. Implemented by #1743 ([operated lifts](lifts.md#costs)). Provenance: [owner decisions of 2026-12-11 on PR #2016](https://github.com/drsnuggles8/OloEngineBase/pull/2016#issuecomment-7619019634), item 1.

## Native module contract (#1751)

Code: `Source/Kestrel/Economy/` (`KestrelEconomy.h`, `KestrelEconomyComponent.h`, `KestrelEconomy.cpp`) and `Assets/Content/Economy.olocontent`. Every price, elasticity, candidate pool, return rate, snow or weather weight, loan rate and distress threshold in `Economy.olocontent` is an unselected placeholder proposal under [EXP-05](../OPEN_QUESTIONS.md), [EXP-07](../OPEN_QUESTIONS.md) and [EXP-10](../OPEN_QUESTIONS.md).

- **Pass products ([E-03](#e-03), [D-8](#d-8)).** `PassProduct` definitions declare day and season passes in whole 1950s currency units, scaled ×100 into minor units on content build. `Kestrel.SetPassPrice` sets a product's price (`0` to `100 000 000` minor units). Day-pass buyers pay on arrival through `Guests::AdmitDemandVisitors`, posting directly into `PassSales` before paid admissions commit. Season-pass buyers purchase once for the ski season on open operating days (also posting directly into `PassSales` before paid passes are issued, while free passes commit without a posting) and visit across the season without paying a second pass fee; `SkiSeasonClose` clears active season-pass holders.
<a id="word-of-mouth"></a>
- **Word of mouth (#2293).** `KnownBasisPoints` is the share of the region that has heard enough good of the resort to think of coming. It scales `BaseDailyCandidates` and `SeasonPassCandidates`. The values and what they come to: [the first weeks](../validation/first-winter.md#the-first-weeks). A scene says how known its resort is at the start: a new one (`KestrelStart.olo`) is little known, any other fully. At midnight it moves one `WordOfMouthDays`-th of the way to what the day's guests told, which follows their satisfaction alone: everybody at `WordGoodSatisfaction`, `KnownLeastBasisPoints` at `WordPoorSatisfaction`, in proportion between; fewer than `WordOfMouthGuests` guests move it less. So a resort is never stuck: it rises as soon as guests are content, and enough people always come to find that out. **Nothing limits demand by what the lifts can carry** (owner, 2026-12-25): a famous resort draws more guests than its lifts take, their queues spoil the day, and word gets round until the player builds. It never reads the star rating, which is worked out from other counts for another purpose ([reputation](reputation.md#no-guest-decision-reads-it)).
- **What the player can plan by (#2293).** `Kestrel.GuestOutlook`, one row, read again every hour and after a change: `TomorrowLow` to `TomorrowHigh` and `SaturdayLow` to `SaturdayHigh`, the guests to expect with what is open now (`Economy::ForecastGuests`: bad weather to good, 10 % wider each way, rounded outwards; 0 when nobody can come); `GuestsADay`, what the open lifts keep moving without a long queue ([guests](guests.md#lifts)); `BottleneckLift` and `BottleneckWaitSeconds`, the lift with the longest average wait today once that passes 10 minutes; and word of mouth: `KnownBasisPoints`, `ToldBasisPoints`, `KnownChange`, and what most of the last day's guests complained about. The resort's panel shows the two ranges under *Guests to expect* (`nobody can come` for 0 to 0; one line when tomorrow is a Saturday), the lift is named in its own panel and [in the list of problems](problems.md#the-lift-that-holds-everything-up), and the finance panel says word of mouth in a sentence. Research may narrow the range later (open).
- **Daily demand with the option not to visit ([G-03](guests-and-networks.md#g-03)).** When a scene carries `KestrelEconomyComponent` (authored in `KestrelStart.olo` or added by `Economy::Ensure`) and no manual `Kestrel.Test.SetGuestArrivals` override is active, regional and returning skiers in the beginner, intermediate and expert bands compare the open resort offer against `NoVisitUtility` using the integer 8-point-halving choice curve. Utility reads open returnable lifts and pistes per tier, matched difficulty rank, hourly lift capacity (more is a bigger attraction, up to `CapacityUtilityMax` at `CapacityReferenceRidersPerHour`), posted waits, pass prices, snowpack water equivalent, daily weather, day of week and ski-season phase, plus one daily draw from `Kestrel.Economy`. **Demand never reads any star rating or single resort score** ([reputation](reputation.md#no-guest-decision-reads-it)). `CandidatesToday` always equals `VisitingToday + ChoseNotToVisitToday`. A day pass above the largest budget a visitor can have turns the whole batch away at the gate, without drawing its guests. At midnight, when the resort-wide daily average `Satisfaction` reaches `SatisfiedReturnThreshold`, `Economy` adds a fraction of that day's day-pass arrivals (`ArrivedToday - SeasonPassVisitorsToday`) to `ReturningPool` before `Guests` resets daily counters; season-pass visits are excluded because their holders return through `ActiveSeasonPassHolders`.
- **Market size (#1866).** `KestrelEconomyComponent::MarketPercent` scales `BaseDailyCandidates` and `SeasonPassCandidates` to the map: 100 is the slice valley, and the First Business region runs at 2,600 to 4,000 so that the resort's own demand fills it. It is authored per scene, like the terrain.
- **Business days (#1866).** Every midnight `Economy` closes one `BusinessDay`: candidates, visitors, passes and meals sold, satisfaction, the largest complaint, the day pass price its visitors were asked, and the operating lines as differences of ledger balances. The days of a month add up to that month's operating lines, so a sale or a cost is counted once. A price changed after the arrivals belongs to the next day, and one changed while visitors arrive is logged as the average they were asked (`DayPassAskedToday`, `DayPassAskedSum`). 500 days are kept, a year and a season, so that the page of the last season stays whole until the next one is over; `Kestrel.BusinessDays` publishes the last 60 and the day in progress.
- **Loans and sandbox distress ([E-08](#e-08), [AUD-11](#aud-11)).** `LoanProduct` definitions declare standard and emergency restructuring facilities. `Kestrel.DrawLoan` posts `Ledger::DrawLoan` (`Dr Cash, Cr Loans`), and `Kestrel.RepayLoan` posts `Ledger::RepayLoan` (`Dr Loans, Cr Cash`) up to cash on hand and remaining principal. Inside `Ledger`'s atomic `CloseMonth` gate, `Economy::SettleMonthClose` settles any queued season-pass revenue, posts monthly interest via `Ledger::PayInterest` (carrying sub-minor-unit remainders so 12 monthly charges match the annual basis-point rate without drift), and matures due principal against positive cash before `CloseThrough`, and `Economy::EvaluateMonthCloseDistress` evaluates distress against the completed post-depreciation balance sheet once `CloseThrough` succeeds. `Kestrel.SetDistressMode` switches sandbox distress between `Off` (`0`, unrestricted overdrafts) and `Soft` (`1`, distinguishing `Illiquid` from `Restructuring`, raising alert `1751` on entering `Restructuring`, freezing new standard loans until cash is nonnegative (including zero), no loan is overdue, and either equity is nonnegative or outstanding ledger loans are zero — the same recovery predicate used for both instant and month-close recovery — and offering emergency credit up to the lifetime `SoftDistressCreditLimit` cap with no bailout farming and no forced game-over).
- **Commands and views.** Commands: `Kestrel.SetPassPrice`, `Kestrel.DrawLoan`, `Kestrel.RepayLoan`, `Kestrel.SetDistressMode`. Views: `Kestrel.PassProducts`, `Kestrel.Demand`, `Kestrel.Loans`, `Kestrel.BusinessDays`, `Kestrel.GuestOutlook`, and `Kestrel.SeasonSummary` for the [season's end](../validation/simulation-clock.md#the-seasons-end) (paired with typed C# readers in `Assets/Scripts/Source/Economy/`, while finance period and account summaries come from `Kestrel.LedgerPeriods` and `Kestrel.LedgerAccounts` in [ledger.md](ledger.md#aggregates)).
- **Save and digest.** `KestrelEconomyComponent` saves in format version `3` (KESTREL save version `20`) and is digested in section `Kestrel.Economy` (added in state digest version `21`, market size and business days in `24`, word of mouth in `31`).

<a id="finance-panel-1866"></a>

## Finance panel (#1866)

Code: `Assets/Scripts/Source/Finance/` (`FinancePanel.cs`, and `FinanceText.cs` for every sentence and figure). The **Finance** button at the top edge opens it. It serves [E-15](#e-15) (accessible summary, history and breakdown) and [U-05](../experience/UX.md#u-05), and it asks the CP2 question: "Do I understand why I made or lost money?" The panel adds nothing up: each figure is a column of a native view.

- **Results.** One sentence says whether running the resort made or lost money this month, what brought most of the income and what cost most. Under it stand this month, last month and the season (the financial year): income by source, running costs by kind, the running result, then interest, wear and demolitions down to profit or loss, then the cash bridge (building, loans, owner's money) down to the change in cash. Costs carry a minus sign. A period without postings shows a dash.
- **Guests and prices.** The day and season pass prices with minus and plus buttons (one and five whole units a click), the price the region is used to, and today's sales. It says how many people considered a visit, how many came and how many stayed at home ([G-03](guests-and-networks.md#g-03)), whether [word of mouth](#word-of-mouth) rises or falls and what the last guests complained about most, and names what spoke for and against the resort today: weekday, season, snow, weather and the price those people were asked. A bar chart and a table show the days so far, today first, with what was built that day beside the mood, so a price change or an investment reads as a before and after. The same two prices stand in the panel of every ticket office, with the same steps and refusals, and its button "Guests and income" opens this tab.
- **Loans.** What the resort owes, where it stands with its lenders ([AUD-11](#aud-11)) and one button per loan product (a fifth of its limit a click, at least the product's smallest draw, and at the end what is left of the limit) and per loan owed. Four owed loans stand on a page, and two buttons turn the pages. A click repays the loan its button showed when it went down, also when a month end pays that loan off meanwhile. In restructuring the panel states the whole rule the banks lend by, equity included, and whether any emergency credit is left.

A placed building is open at once; the buttons on its panel close and open it. A restaurant or hut also says how far guests walk to it, or why none come: no station or piste end is within reach, the nearest one is closed, or no open run or lift leads there or home again. An open one shows how many of its seats are taken, inside and on the terrace, why nobody sits outside ([seats](guests.md#seats)) and what it sold today. The build tool says how far guests walk before the player pays, and what [the spot](guests.md#a-good-spot) offers.

<a id="d-34"></a>

### D-34

**Disposition:** Accepted (owner decision, 2026-12-25), delivered by [#2293](https://github.com/drsnuggles8/OloEngineBase/issues/2293).

**No limit on guests by lift capacity.** How many guests come depends on what guests tell others, on what the resort offers and on price, never on what the lifts can carry. A very good resort can attract more guests than it can serve. Overload makes bad days, and bad days bring fewer guests later. The game shows which lift is the bottleneck.

## Validation and acceptance (proposed test focus)

Test liquidity versus profit, shared income, seasonal stress, debt, assistance and repeated distress; verify ledger conservation and no refund/transfer arbitrage.

## Related design decisions

[AUD-01](construction.md#aud-01), [AUD-07](empire-and-acquisitions.md#aud-07), [AUD-08](empire-and-acquisitions.md#aud-08), [AUD-15](snow-and-weather.md#aud-15), [A-04](empire-and-acquisitions.md#a-04), [A-05](empire-and-acquisitions.md#a-05)

The native module's ledger, its default chart of accounts and its posting rules: [ledger.md](ledger.md).

Approved design, not built: [lift tickets](ticket-types.md) (#2211).

See [decision index](../DECISIONS.md) and [open questions](../OPEN_QUESTIONS.md).
