# The first winter

What a new game's first winter is like, over 131 simulated winters (#2169). The method is the
[first-winter fixture](headless-fixture.md#first-winter). The seeds are the start scene's own, 1735 to 1764 and 1900 to
1999. The run is the First Descent run, a blue run on the valley floor (about 840 m), built and opened on the first
morning. Nobody builds, grooms with machines or makes snow after that.

## When a run opens

The valley run needs 20 cm of [packed snow](../gameplay/snowpack.md#runs-need-snow). The other rows are the day the median
snow depth of the altitude band first reaches 30 cm, which is about when a blue run there would open.

| Place | One winter in ten by | Middle winter | Nine in ten by |
|---|---|---|---|
| Valley run, open | 25 December | 30 January | never |
| 1,500 to 1,800 m | 27 November | 24 December | 6 February |
| Above 1,800 m | 16 November | 16 December | 25 January |

- **In 50 of 131 winters (38%) the valley run never opens.** In 59 it is open for fewer than 30 days. The middle winter has 43 open days.
- The cause is thaw, not the threshold. On seeds 1900 to 1999 the run never opens in 40 winters with 20 cm, in 29 with 15 cm and in 23 with 10 cm.
- On the first morning the run's panel estimates 19 January, 11 days before the middle winter.

## Money

| | Without a loan | With the whole bank credit line, unspent |
|---|---|---|
| Lowest cash, middle winter | 1,794 | 26,585 |
| Lowest cash, worst winter | −4,334 | 20,098 |
| Winters that go below zero | 53 of 131 | 0 of 131 |

The player starts with 5,591 left after building the tow and the run. Lifts and wages cost money from 15 December whether the
run is open or not. In every winter that opens the run by the middle of January, cash stays above 2,900.

## The first game

A player's first game offers winter 1908 (`WinterNumber::kFirst`). The valley run opens on 24 December and stays open for
94 days, cash never falls below 4,923, and 64,000 guests come. It is one of the better winters, not the middle one, so a
new player learns the game before meeting a bad winter. Every later game offers a random number.

## Cost

Simulating October before the first day takes 32 to 36 ms in a Release build and 0.13 to 0.22 s in Debug (Ryzen 9 9955HX).

## Open for the owner

The [depths](content-definitions.md#pisterule), the first winter's number and the estimate are proposals. The question is what
happens in the 38% of winters without a valley run:

1. **Keep the climate.** The valley is unreliable, as it is in the observations. The player builds higher, makes snow or
   borrows. The game must then tell a beginner to build higher before the money runs out. Recommended.
2. **Make the valley colder or snowier.** Easier, but no longer the observed climate.
3. **Need only 10 cm on a blue run.** On seeds 1900 to 1999 this still leaves 23% of the winters without a run.
