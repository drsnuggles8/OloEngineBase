# Guests: day visitors, routes, needs and satisfaction

Status: technical contract of the native module (#1745, #1746), updated 2026-12-13. It applies
[G-01](guests-and-networks.md#g-01) (day visitors only in the slice), [G-02](guests-and-networks.md#g-02)
(individual, continuously varying characteristics), [G-03](guests-and-networks.md#g-03) (the no-visit
alternative), [G-05](guests-and-networks.md#g-05) and [G-14](guests-and-networks.md#g-14) (safe returns
before closing), [G-06](guests-and-networks.md#g-06) (recreational route choice and destination routing),
[G-07](guests-and-networks.md#g-07) (queues and congestion), [G-08](guests-and-networks.md#g-08)
(imperfect information), [G-17](guests-and-networks.md#g-17) and [AUD-21](guests-and-networks.md#aud-21)
(20,000 individually simulated skiers from the first version, never camera-dependent). Every number is
an [EXP-05](../OPEN_QUESTIONS.md) placeholder tunable (`Guests::Tuning` in `KestrelGuests.h`); nothing
here is human-playtested. Slice-scale optimisation is #1747's,
guests on screen #1863's; pricing and demand live in the [resort economy](economy.md#native-module-contract-1751) (#1751); the ski school is #1859's; surface-lift falls #2015's.

**A guest is a record in one contiguous array that acts only at its decision instants: when it arrives,
when a run or break ends, and when a lift hands it back. Each decision is one weighted draw from
the `Kestrel.Guests` random domain over integer utilities; eight points halve an option's weight.**
Code: `Source/Kestrel/Guests/` (`KestrelGuests.h` is the API).

## A guest

| field | meaning |
|---|---|
| skill | 0 (first day) to 1000, drawn within its arrival band: beginners 0-299, intermediates 300-649, experts 650-1000 |
| wants | the challenge it likes relative to its skill (-150 to +150), patience (points per 10 minutes of queue, 2 to 8), variety (points for a lift it did not just ride, 0 to 8) |
| budget | 300 to 3,000 minor units at arrival; the day pass is paid from it |
| stamina, fatigue | 2 to 5 hours of skiing; outdoor time and skiing effort since rest |
| mood | 600 to 800 at arrival, 0 to 1000; unhappy below 250 |
| where | the node it decides at, the run it skis (with its start and end second, and the node it ends at as it was when the guest set off, so a corridor edited under a skier does not move its end), the lift that holds it, or a rest stop |
| committed | whether it already diverted from a queue since its last ride |
| lateral | where across a run it skis, for presentation (#1863) |

Snow quality and scenery are wants without an input yet, so neither is in the record: #2021 adds them
once the snowpack (#1737) gives runs a condition and the game says what scenery is.

## Arrivals and the day pass

In normal play, when `KestrelEconomyComponent` is present and no manual test source is set, [economy demand](economy.md#native-module-contract-1751) (#1751) evaluates daily regional, returning and season-pass skiers across the three ability bands and admits visitors over the three-hour morning window through `Guests::AdmitDemandVisitors`. Season-pass holders enter without paying a second pass fee; day-pass buyers pay the active `PassProduct` price (which also updates `DayPassPrice`) and lose arrival mood when the price squeezes their remaining budget or exceeds the product's reference price.

For isolated guest tests, an arrival source (`Kestrel.Test.SetGuestArrivals`) overrides automatic demand and names an access node,
visitors a day and the skill mix. A source whose node is no longer an access node of the network sells
nothing (logged once) until it is removed. Visitors arrive evenly over the three hours from the lifts' opening, in
the ski season only, each at a drawn second within its tick. Every visitor draws the same ten values
whatever the price. A visitor whose budget is below the day pass (`Kestrel.SetDayPassPrice`, default 500
minor units) does not come (G-03; `DeclinedToday`); the rest pay, and the pass revenue posts to the
resort book's `PassSales` every tick ([ledger](ledger.md#rules)). A refused posting stays owed
(`UnpostedRevenue`), is logged once and retried every tick.

## The choice

**What a guest may ski (the safety bound).** Ranks are read from the named pistes' published ratings
(G-08): current conditions where posted, else the advertised rating, the highest of the pistes a segment
belongs to. The European convention gives blue 1, red 2, black 3; a ski segment on no piste counts as
black. A rank's challenge is 250, 550 and 850 on the skill scale, and a guest skis a rank only when its
challenge is at most its skill + 300. Every option below is drawn among safe ones only.

**Which lift next.** At its decision node a guest without a target, or standing at its target's bottom
station, scores every running lift it can reach by skiing safe runs:

- the terrain the lift serves it: the best fit among the ranks it may ski from the top down to the next
  lift's bottom station or a base area (fit = -|challenge - (skill + wanted challenge)| / 25); a top that
  only transfers to other lifts serves what they serve;
- minus the minutes of skiing to the lift's bottom;
- minus the queue it expects (patience x minutes / 10): the real queue (the lift view's wait estimate)
  at the bottom station it stands at, the lift's posted average wait today everywhere else (G-08);
- plus its variety, unless the lift is one of the two it rode last.

A lift is a candidate only if the guest reaches its bottom before the lifts close and can get home from
its top: by safe runs, or by a way whose every lift it boards before closing, with 10 minutes to spare
(G-05, G-14). The routing tables keep, per node, the latest moment to leave it and still get home that
way, over every way home, at the speed of the least skilled guest of its ability tier (1.3, 1.15 and 0.97
times a run's time for tiers 1 to 3); queues on the way home are not foreseen. A target already chosen is checked again the same
way at every decision, and dropped when it fails. With no candidate, it heads
home (`NoTerrain`, or `Closing` after the lifts close).

**Which run toward it.** Among the safe runs leaving the node that bring the guest closer to the target
(so it never wanders off or loops), and that at their own timing still reach the lift before it closes
with a way home from its top (with none left, it chooses another lift): the run's fit, minus the detour in minutes, minus 8 points when the run
holds its capacity (G-07).

**Diversion and reroute.** A guest keeps its target while it can reach it. At the target's bottom it
sees the real queue; when that is more than 5 minutes longer than the wait the lift posts, it chooses
again with the real queue in the score, and a long queue sends some guests to another lift
(`DivertedToday`). A guest diverts at most once per ride: it joins its next target's queue as it finds it,
and if that queue alone would leave it no way home, it goes home instead of changing queues again.
A closed run or lift changes the routing tables; a guest whose target is gone or unreachable chooses
again at its next node (`ReroutedToday`), and a run that closed is never started again. Guests already on
a run when it closes finish it.

**Leaving.** A guest leaves when exhausted (`Tired`), hungry, cold or below 250 mood (`Unhappy`), or
the lifts have closed (`Closing`). It then routes home (destination routing, G-06): down safe runs
whenever it can ski home from where it stands, each run shortening the ski-only way home; otherwise among
the ways that still get it home with every lift boarded before closing (the latest-moment table, a lift
at its station counted with the queue the guest sees there), each
step lowering that latest moment, the shortest first. Each measure falls with every step, so it never
goes round in circles, and no working way home is passed over. With no such way, staff bring it back at
once (`Recovered`, G-14; fees and attribution stay open). At midnight a run or decision due at midnight
itself happens first, so a guest reaching home then leaves normally; anyone still out after that, a guest still
queuing for or riding a lift that could not clear its queue included, is taken off the lift and recovered
and logged; that night's count is kept past the reset of the day's figures (`RecoveredLastNight`). A day
visitor never stays the night.

**Moving.** A run takes its `TravelSeconds` x (1300 - 0.6 x skill) / 1000: beginners 1.3 times as long,
experts 0.7. A run adds up to 6 mood points, less one per fit point: a run easier than the guest wants
adds at least 0 (dull, not miserable), a harder one at least -12. A queue costs
one point plus patience / 2 per 10 minutes past 10 minutes. A turned-away queue costs 30.

## Needs and breaks

These are EXP-05/06/07 proposals for [G-10](guests-and-networks.md#g-10). Guests accumulate needs at
each run end and lift hand-off, including time spent waiting. Hunger measures outdoor seconds. Fatigue
accumulates five units per second skiing and one otherwise, with a threshold of six times stamina.
Cold reaches its limit at six hours of mild exposure. Each hour uses the resort's weather at the
absolute origin. Temperature below −8 °C, wind above 8 m/s and precipitation above 0.1 mm each add
one exposure unit per second to the base rate of one. A world without weather has the base rate.

After three outdoor hours a visitor seeks lunch. Someone cold or tired can seek shelter independently.
An open restaurant or hut serves the nearest open node within 80 m. One reverse search from all such
nodes per tier gives each skier the shortest safe downhill route to service. They check closing time
and the way home, and reconsider at each node. A guest unable to return from the nearest stop searches
the other branches for a reachable alternative. A closed, testing or demolished building cannot sell.
Someone unable to get food leaves after five hungry hours. Cold or exhausted guests without shelter
also head home.

A break lasts 20 minutes. On entry guests warm up, halve fatigue and can buy lunch. An ordinary meal
costs 100 minor units from the remaining budget and clears hunger. Each visitor can buy **one**.
Cold, exhaustion, crowding and crashes never set the price or unlock a meal. Shelter, rest and recovery
are free, even with no money. Sales go to the [resort book](ledger.md#rules) as direct
`FoodAndBeverage` revenue. A refused posting stays in `UnpostedFood` for retry, separately from passes.

## Crashes and satisfaction

At the start of a run a local PCG uses the Guests domain state XOR visitor ID as seed and departure
second XOR segment ID as stream. It consumes no arrival or routing draws. Risk rises with the shortfall against the
harder of assessed and posted difficulty, surface risk and actual speed relative to the run's usual
travel time. Ice has six times the risk of packed snow. At entry the skier samples the
[actual snowpack](snowpack.md) at the central corridor sample (the midpoint of the central pair for
even counts). The routing cache holds the absolute position only. The live column and wear at the
current refinement level determine surface quality. Missing fields and off-map samples use packed
snow. A bare cell remains bare.
One crash in ten causes injury under the proposed tuning. An injured skier leaves occupancy at the
end of the run and receives unconditional abstract recovery (`Injured`). This keeps accident response
([G-09](guests-and-networks.md#g-09), G-14) separate from a stranded guest's recovery. Staffed patrol
is #1857. A lift fall can use the same response after hand-off (#2015).

Mood is each visitor's 0–1000 satisfaction score. The day report counts each visitor once per
complaint category ([G-11](guests-and-networks.md#g-11)). Long waits and turned-away queues retain
the lift ID. A poor run retains the segment ID. Crowding, crashes, a pass taking over half the budget,
bad weather and unmet needs also reduce the score. A meal adds 60 points. The report retains the final
scores and complaints of guests who left, so sending unhappy visitors home cannot improve the average.

## Lifts

Guests join a lift through `Lifts::JoinAt` at their decision second, with their loading skill
(beginner, intermediate, expert by band), so G-07's loading disruption sees them. A guest's rider ID is
its guest ID, `Lifts::kGuestRiderBit` set. The lift hands a guest rider back
(`KestrelLiftsComponent::GuestHandoffs`) when it is clear of the top station (`Delivered`) or when a shut
gate turns its queue away (`TurnedAway`) or unloads its line (`Delivered`, at once). An early unload
carries the scheduled arrival too, preserving the original queue duration. The guests' clock
listener runs after the lifts' and takes every hand-off in the same tick, so the buffer never holds
anything between ticks. `Fell` is reserved for #2015 ([D-19](guests-and-networks.md#d-19)): a fallen
rider is at the bottom station and makes its own next choice there.

## Commands

| command | payload | does |
|---|---|---|
| `Kestrel.SetDayPassPrice` | price, minor units | the day pass, 0 to 100,000,000. The seam #1751's pricing sets |
| `Kestrel.Test.SetGuestArrivals` | access node, visitors a day, beginner and intermediate percent | an arrival source; 0 visitors removes it, even after its node is gone. Otherwise refused for a node that is not an access node, shares above 100 %, more than 1,000,000 a day or more than 256 sources |

## State view

`Kestrel.Guests`, one row, published also when the world has no guests (0, so the HUD reads "Guests 0").
`PeakToday` is taken in time order, each admission counted at its own arrival second within a tick:
`Present`, `PeakToday`, `Deciding`, `Skiing`, `WithLifts` (queuing or riding), `ArrivedToday`,
`DeclinedToday`, `LeftTiredToday`, `LeftUnhappyToday`, `LeftClosingToday`, `LeftNoTerrainToday`,
`RecoveredToday`, `RunsToday`, `RidesToday`, `DivertedToday`, `ReroutedToday`, `TurnedAwayToday`,
`AverageMood`, `DayPassPrice`, `RevenueToday`, `UnpostedRevenue`, `RecoveredLastNight`. The HUD's guest indicator reads
`Present`. The same row publishes `Resting`, `MealsToday`, `FoodRevenueToday`, `UnpostedFood`,
`CrashesToday`, `InjuriesRecoveredToday`, `Satisfaction` (mean for all arrivals today) and a count
ending in `Complaints` for each of Queue, Run, Crowding, Crash, Price, Weather, Hunger, Cold and Fatigue.
The feed shows satisfaction as a percentage, meals and the leading complaint with its affected guest
count. The native read-only `FindGuest` exposes the individual reasons. Selection is #1863's and G-12's.

## Save and digest

The guests are a save-game block (format 2, including needs, breaks, pending injuries, complaints and the day report): the price, the next serial, the unposted revenue, today's
figures and the last night's recoveries, the arrival sources and every guest still out, in ID order. A save from another format, or one
this module could not have written (out of order, an ID without the rider bit or beyond the next serial,
an activity, skill or mood out of range, a run that ends before it starts, a source's credit or mix out
of range), refuses the whole load with an error (D-6). The wake heap, the run occupancy and the routing
tables are rebuilt on load. The [digest section](../validation/deterministic-core.md#the-state-digest)
`Kestrel.Guests` (digest version 18) covers the same fields. `KestrelReplayTest`'s `Guests` scenario
replays guest commands to the same digest at every speed, budget, camera and preset, and on the
editor's fixed-step path.

## Scale

The `kestrel.cp1.guests` [headless fixture](../validation/headless-fixture.md#guest-fixture) builds a
representative busy region of lift groups around one base area and runs the 1k to 20k ladder and the 50k
to 200k stress rungs for an operating day, and the 20k day at each speed under the editor's step
budget. `KestrelGuestsScale` runs the 1k rung in `Kestrel-Tests`.

## Open and not built

- Every tunable above (EXP-05), the integer utility and its 8-point halving, unrated segments as black,
  and the posted average wait as the information about lifts out of sight. The guest choice model in code
  is a default, not a decision, like the [piste network model](piste-network.md).
- Holiday guests and groups (G-01, G-04), skill progression (#1859), the
  per-guest view and inspection (G-12), and a guest leaving a queue it has already joined (reneging).
