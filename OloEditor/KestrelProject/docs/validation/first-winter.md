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

| | Without a loan | With the whole bank credit line, unspent |
|---|---|---|
| Lowest cash, middle winter | 4,477 | 29,372 |
| Lowest cash, worst winter | −4,357 | 20,077 |
| Winters that go below zero | 11 of 131 | 0 of 131 |

The player starts with 5,514 left after building the tow and the run. Lifts and wages cost money from 15 December whether the
run is open or not. In every winter that opens the run by the middle of January, cash stays above 3,000.

## The first game

The owner decided on 2026-12-23 that the first winter of a new game is an easy one. So the New sandbox page offers a random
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
