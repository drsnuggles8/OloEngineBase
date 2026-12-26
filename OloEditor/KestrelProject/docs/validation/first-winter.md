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

Measured by `KestrelGuestNumbers` over five of the offered winters, the middle one of each (#2293). One tow and one run, nothing built after that:

| | One tow | Two tows |
|---|---|---|
| First open weekday: guests | 168 | 196 |
| the wait at noon | 10 min | 8 min |
| First Saturday: guests | 222 | 254 |
| the wait at noon | 16 min | 14 min |
| The next tow is paid for | after 6 open days | |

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

Food decides how that goes on. A hut beside the bottom station can be paid on the first morning (1,390 are left), and serves guests as a
restaurant does:

| One tow | No food | A hut |
|---|---|---|
| Guests who go home hungry or cold, first three days | nearly all | about 5 in 100 |
| Word of mouth after four weeks | about 46 % | about 69 % |
| Guests inside at once, first three days | none | 20 to 35 |

Over a whole season with one tow and no food word of mouth settles at about 41 % of the region. A resort known to everybody that builds nothing
falls to about half in six weeks, while 200 to 380 guests a day still come; one with a bad name (15 %), two tows and a restaurant is back at
45 % after four weeks.

## The first game

The owner decided on 2026-12-23 that the first winter of a new game is an easy one. So the New game page offers a random
number whose first winter is good, in every new game. A number the player types counts as it is, and the winters after
the first are left to chance.

**Good** means: the seed's own weather, falling on one column of level ground at 1,543 m, gives twice the snow the run
needs by New Year and holds it for 80 days of the season (`Snow::IsGoodFirstWinter`). The test takes about 1 ms in Debug, and three
numbers in ten pass. It needs twice the snow because the column has no wind, no sunny slope and no skiers.

What the full simulation makes of the winters the rule accepts:

| | 35 of the 131 winters it was set with | 42 winters it had not seen |
|---|---|---|
| Run opens | by 25 December | by 26 December, 31 of them on 15 December |
| Open days, worst and middle | 82 and 113 | 50 and 114 |
| Lowest cash | 4,736 | 4,577 |

The game opens at 08:00 on 1 November, in daylight. The launcher runs the clock through the night as the game opens.

## Cost

Simulating October before the first day takes 32 to 36 ms in a Release build and 0.13 to 0.22 s in Debug (Ryzen 9 9955HX).

## Open for the owner

The [depths](content-definitions.md#pisterule), the rule for a good winter, the estimate and the exact spot of the start
area are proposals, judged at a playtest. In the 7% of winters without a run the player still builds higher, makes snow
or borrows; the game must tell a beginner so before the money runs out.
