# The first winter

What a new game's first winter is like, over 131 simulated winters (#2169). The method is the
[first-winter fixture](headless-fixture.md#first-winter). The seeds are the start scene's own, 1735 to 1764 and 1900 to
1999. The run is the First Descent run, a blue run from 1,587 m down to the start area at 1,543 m
([D-28](../gameplay/geography.md#d-28)), built and opened on the first morning. Nobody builds, grooms with machines or makes snow after that.

## When a run opens

The run needs 20 cm of [packed snow](../gameplay/snowpack.md#runs-need-snow). The other rows are the day the median
snow depth of the altitude band first reaches 30 cm, which is about when a blue run there would open.

| Place | One winter in ten by | Middle winter | Nine in ten by |
|---|---|---|---|
| First run, open | 15 December | 27 December | 14 February |
| The same at the old start, 928 m | 25 December | 30 January | never |
| 1,500 to 1,800 m | 27 November | 24 December | 6 February |
| Above 1,800 m | 16 November | 16 December | 25 January |

The season starts on 15 December, so no run opens before it.

- In 9 of 131 winters (7%) the first run never opens. On the valley floor it was 50 (38%). In another 6 it is open for fewer than 30 days. The middle winter has 93 open days, against 43.
- On the first morning the run's panel estimates 2 or 3 January, a week after the middle winter.

## Money

The player has 1,758 left after building the tow and the run (5,514 before #2293 made the tow dearer). An open tow costs 80 a day
from 15 December whether its run has snow or not, so without a loan the money lasts 21 days without guests, until about 5 January.
Every winter the New game page offers opens the run by 26 December ([below](#the-first-game)), with more than 850 left. In the middle
one of all 131 winters it opens on 27 December. Whoever types the number of a later one needs the bank before the first guests come.
The lowest cash of all 131 winters has not been measured again since.

## The first weeks

Measured by `KestrelGuestNumbers` over five of the offered winters, the middle one of each (#2293), with the coaches and the walk to the lift (#2209). One tow and one run, nothing built after that:

| | One tow | Two tows |
|---|---|---|
| First open weekday: guests | 164 | 196 |
| the wait at noon | 14 min | 7 min |
| First Saturday: guests | 213 | 258 |
| the wait at noon | 18 min | 12 min |
| The next tow is paid for | after 6 open days | |

A second tow halves the queue: guests choose their valley station, so they spread over both.

The target for one tow at noon on the first weekday was 8 to 12 minutes. The queue of about 14 minutes stays (owner decision, 2027-01-01).

Before #2293 the first open Friday brought 347 guests and a wait of 38 minutes at noon. What changed is not a limit by what the tow carries:

| | Value | Why |
|---|---|---|
| Known at the start (`KnownBasisPoints`) | 60 % of the region | a new resort is not known to everybody |
| Appeal of the resort itself (`BaseVisitUtility`) | 2, was 18 | one tow is not much to come for |
| Riders an hour for the full appeal of the lifts | 1,800, was 600 | a second and a third tow still make the resort more attractive |
| A day from Monday to Thursday, a Friday (`WeekdayDemandBp`, `FridayDemandBp`) | 100 %, 115 %; were 75 %, 100 % | Saturday stays at 165 % |
| People who think of a season pass a day (`SeasonPassCandidates`) | 12, was 36 | their passes alone paid for a tow in three days |
| The rope tow, before its length (`BaseCost`) | 5,500, was 2,000 | about one good week for the next one |
| Word of mouth: worst, best | satisfaction 200, 700 | about what a day on ice without food and a good day come to |
| Stops at the top | 2 to 7 minutes on average | the same tow keeps more guests moving |

Food decides how that goes on. A hut beside the bottom station can be paid on the first morning (1,390 are left):

| One tow | No food | A hut |
|---|---|---|
| Guests who go home hungry or cold, first three days | nearly all | about 5 in 100 |
| Word of mouth after four weeks | about 47 % | about 68 % |
| Guests inside at once, first three days | none | 20 to 35 |

**Seats (#2318).** From the first open day to the end of its first weekend, the worst day of each of the same five winters, the middle one
of them (`KestrelGuestNumbers.OneHutFeedsTheFirstWeekendAndIsFullWithMoreLifts`):

| | Guests seated at once | who found no free seat | who went home hungry |
|---|---|---|---|
| One tow, a hut | 30 (28 to 37) | 5 (0 to 18) | 9 |
| Two tows, a hut | 30 | 12 (1 to 51) | 10 |
| Two tows, two huts | 35 (30 to 42) | 0 | 12 |
| Two tows, a restaurant | 35 (30 to 42) | 0 | 12 |

One hut is enough for one tow, and full with two; a second hut or a restaurant seats everybody. Those who still go hungry pass no hut in time.
The first weekends were windy, wet or cold, so all sat inside. Over the winter the terrace is open on 28 of 100 middays (21 to 34); then a hut
has seats for more than twice as many. The waits, the next tow after 6 open days and word of mouth after four weeks (67 to 70 %) stay as they were. Three lifts were not measured.

Over a whole season with one tow and no food word of mouth settles at about 43 % of the region. A resort known to everybody that builds nothing
falls to about half in six weeks, while 200 to 380 guests a day still come; one with a bad name (15 %), two tows and a restaurant is back at
45 % after four weeks.

## The first game

The owner decided on 2026-12-23 that the first winter of a new game is an easy one. So the New game page offers a random
number whose first winter is good, in every new game. A number the player types counts as it is, and the winters after
the first are left to chance.

**Good** means: the seed's own weather, falling on one column of level ground at 1,543 m, gives twice the snow the run
needs by New Year and holds it for 80 days of the season (`Snow::IsGoodFirstWinter`). It needs twice the snow because the column
has no wind, no sunny slope and no skiers. Since 2026-12-25 the run must also be [open on the opening day](#open-on-the-opening-day). A
test takes about 5 ms in Debug, and two numbers in ten pass.

What the full simulation made of the winters the rule accepted before the opening day was added:

| | 35 of the 131 winters it was set with | 42 winters it had not seen |
|---|---|---|
| Run opens | by 25 December | by 26 December, 31 of them on 15 December |
| Open days, worst and middle | 82 and 113 | 50 and 114 |
| Lowest cash | 4,736 | 4,577 |

The game opens at 08:00 on 1 November, in daylight. The launcher runs the clock through the night as the game opens.

## Open on the opening day

The owner decided on 2026-12-25 that the first run of an offered winter is open on 15 December, and that the New game page
keeps its text. **This holds for a blue run at the start area's height**, built on the first morning. A red run needs
30 cm and can open later in the same winter, and so can a run lower down.

A test game on 2026-12-24 was offered winter 145800, whose run had 6 cm of snow on 15 December
and opened on the 23rd, though the New game page says that the number "starts with a snowy winter". The test and the game
agreed: for 145800 the test's column holds the run's 20 cm eight days after 15 December, and in the game the run opened after
eight days. The old rule allowed it, because it asked only for enough snow by New Year.

Measured on 2026-12-25 in the full simulation, with the First Descent run, over the first 42 numbers from 300000 on that the
old rule accepts. In 55 winters the column and the game were never more than one day apart.

| | Old rule | New rule: also a quarter more snow than the run needs on 15 December |
|---|---|---|
| Winters accepted, of these 42 | 42 | 35 |
| Run open on the morning of 15 December | 39 | 35 |
| Run opens, latest | 27 December | 15 December |
| Numbers that pass, of 2,000 | 570 | 417 |
| Time until one is found, Debug build | 16 ms | 21 ms |

Without the quarter more, one accepted winter in 39 still opened a day late.
`KestrelNovemberStart.TheFirstRunOfAnOfferedWinterIsOpenOnTheFirstMorning` plays eight offered numbers in the full game. The
older sample above had 31 of 42 winters open on 15 December; its numbers were not kept, so the difference cannot be explained.

The 42 winters. The new rule accepts those with 25 cm on 15 December.

| Winter | Column has 20 cm | Column has 25 cm | In the game, 15 December | Run opens in the game |
|---|---|---|---|---|
| 300001 | 15 December | 15 December | 34 cm | by 15 December, 08:00 |
| 300002 | 15 December | 15 December | 37 cm | by 15 December, 08:00 |
| 300005 | 15 December | 15 December | 31 cm | by 15 December, 08:00 |
| 300008 | 15 December | 15 December | 37 cm | by 15 December, 08:00 |
| 300012 | 15 December | 15 December | 30 cm | by 15 December, 08:00 |
| 300022 | 28 December | 29 December | 8 cm | 27 December, 22:00 |
| 300024 | 15 December | 17 December | 17 cm | 16 December, 21:00 |
| 300026 | 15 December | 15 December | 41 cm | by 15 December, 08:00 |
| 300037 | 21 December | 24 December | 13 cm | 20 December, 06:00 |
| 300041 | 15 December | 15 December | 28 cm | by 15 December, 08:00 |
| 300046 | 15 December | 15 December | 33 cm | by 15 December, 08:00 |
| 300049 | 15 December | 15 December | 21 cm | by 15 December, 08:00 |
| 300054 | 15 December | 15 December | 28 cm | by 15 December, 08:00 |
| 300056 | 15 December | 15 December | 22 cm | by 15 December, 08:00 |
| 300059 | 15 December | 15 December | 27 cm | by 15 December, 08:00 |
| 300060 | 15 December | 15 December | 30 cm | by 15 December, 08:00 |
| 300065 | 15 December | 15 December | 29 cm | by 15 December, 08:00 |
| 300066 | 15 December | 15 December | 43 cm | by 15 December, 08:00 |
| 300069 | 15 December | 15 December | 40 cm | by 15 December, 08:00 |
| 300071 | 16 December | 16 December | 21 cm | by 15 December, 08:00 |
| 300077 | 15 December | 15 December | 31 cm | by 15 December, 08:00 |
| 300079 | 15 December | 18 December | 20 cm | by 15 December, 08:00 |
| 300084 | 15 December | 16 December | 24 cm | by 15 December, 08:00 |
| 300087 | 15 December | 15 December | 54 cm | by 15 December, 08:00 |
| 300093 | 15 December | 15 December | 69 cm | by 15 December, 08:00 |
| 300094 | 15 December | 15 December | 20 cm | by 15 December, 08:00 |
| 300100 | 15 December | 15 December | 26 cm | by 15 December, 08:00 |
| 300104 | 15 December | 15 December | 27 cm | by 15 December, 08:00 |
| 300106 | 15 December | 15 December | 28 cm | by 15 December, 08:00 |
| 300108 | 15 December | 15 December | 40 cm | by 15 December, 08:00 |
| 300110 | 15 December | 15 December | 38 cm | by 15 December, 08:00 |
| 300113 | 15 December | 15 December | 25 cm | by 15 December, 08:00 |
| 300116 | 15 December | 15 December | 38 cm | by 15 December, 08:00 |
| 300118 | 15 December | 15 December | 53 cm | by 15 December, 08:00 |
| 300121 | 15 December | 15 December | 24 cm | by 15 December, 08:00 |
| 300122 | 15 December | 15 December | 27 cm | by 15 December, 08:00 |
| 300124 | 15 December | 15 December | 53 cm | by 15 December, 08:00 |
| 300125 | 15 December | 20 December | 19 cm | by 15 December, 08:00 |
| 300127 | 15 December | 15 December | 24 cm | by 15 December, 08:00 |
| 300137 | 15 December | 15 December | 73 cm | by 15 December, 08:00 |
| 300139 | 15 December | 15 December | 36 cm | by 15 December, 08:00 |
| 300141 | 15 December | 15 December | 27 cm | by 15 December, 08:00 |

## Cost

Simulating October before the first day takes 32 to 36 ms in a Release build and 0.13 to 0.22 s in Debug (Ryzen 9 9955HX).

## Open for the owner

The [depths](content-definitions.md#pisterule), the estimate and the exact spot of the start
area are proposals, judged at a playtest. In the 7% of winters without a run the player still builds higher, makes snow
or borrows; the game must tell a beginner so before the money runs out.
