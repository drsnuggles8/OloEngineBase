# Guests: day visitors, routes, needs and satisfaction

Status: technical contract of the native module (#1745, #1746, #1863), updated 2026-12-14. It applies
[G-01](guests-and-networks.md#g-01) (day visitors only in the slice), [G-02](guests-and-networks.md#g-02)
(individual, continuously varying characteristics), [G-03](guests-and-networks.md#g-03) (the no-visit
alternative), [G-05](guests-and-networks.md#g-05) and [G-14](guests-and-networks.md#g-14) (safe returns
before closing), [G-06](guests-and-networks.md#g-06) (recreational route choice and destination routing),
[G-07](guests-and-networks.md#g-07) (queues and congestion), [G-08](guests-and-networks.md#g-08)
(imperfect information), [G-17](guests-and-networks.md#g-17) and [AUD-21](guests-and-networks.md#aud-21)
(20,000 individually simulated skiers from the first version, never camera-dependent). Every number is
an [EXP-05](../OPEN_QUESTIONS.md) placeholder tunable (`Guests::Tuning` in `KestrelGuests.h`); nothing
here is human-playtested. Slice-scale optimisation is #1747's,
guests on screen are [below](#on-screen) (#1863); pricing and demand live in the [resort economy](economy.md#native-module-contract-1751) (#1751); the [ski school](ski-school.md) is #1859's; surface-lift falls #2015's.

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
| stamina, fatigue | 2 to 5 hours of skiing; the day's energy used up so far ([energy](#energy)) |
| strength | how much of it is used up, gone and back within minutes ([energy](#energy)) |
| mood | 600 to 800 at arrival, 0 to 1000; unhappy below 250 |
| where | the node it decides at, the run it skis (with its start and end second, and the node it ends at as it was when the guest set off, so a corridor edited under a skier does not move its end), the lift that holds it, or a rest stop |
| committed | whether it already diverted from a queue since its last ride |
| standing | why it stands about or sits inside: it stops at the top, or waits for a queue to get shorter. With it, how many breaks a queue has cost it today ([breaks and queues](#breaks-and-queues)) |
| lateral | where across a run it skis, for presentation ([on screen](#on-screen)) |

Snow quality and scenery are wants without an input yet, so neither is in the record: #2021 adds them
once the snowpack (#1737) gives runs a condition and the game says what scenery is.

## Arrivals and the day pass

In normal play, when `KestrelEconomyComponent` is present and no manual test source is set, [economy demand](economy.md#native-module-contract-1751) (#1751) evaluates daily regional, returning and season-pass skiers across the three ability bands and admits visitors over the three-hour morning window through `Guests::AdmitDemandVisitors`. Season-pass holders enter without paying a second pass fee; day-pass buyers pay the active `PassProduct` price (which also updates `DayPassPrice`) and lose arrival mood when the price squeezes their remaining budget or exceeds the product's reference price.

In the start valley guests do not stand at a node when their day begins: they have [a way in and a way out](#the-way-in-and-out).

For isolated guest tests, an arrival source (`Kestrel.Test.SetGuestArrivals`) overrides automatic demand and names an access node
(in the start valley a station guests walk to; its visitors stand there at once),
visitors a day and the skill mix. A source whose node is no longer an access node of the network sells
nothing (logged once) until it is removed. Visitors arrive evenly over the three hours from the lifts' opening, in
the ski season only, each at a drawn second within its tick. Every visitor draws the same ten values
whatever the price. A visitor whose budget is below the day pass (`Kestrel.SetDayPassPrice`, default 500
minor units) does not come (G-03; `DeclinedToday`); the rest pay, and the pass revenue posts to the
resort book's `PassSales` every tick ([ledger](ledger.md#rules)). A refused posting stays owed
(`UnpostedRevenue`), is logged once and retried every tick.

## The way in and out

[D-29](guests-and-networks.md#d-29) (#2209). Code: `Source/Kestrel/Arrival/` (`KestrelArrival.h`), `Guests::Errand`. Only the
start valley has places to come from (`Arrival::Of`); on every other network guests begin and end at their access node.
Road, coach stop and village are fixed. `KestrelValleyPlaces.h` holds them, written by `Tools/Valley/build_valley.py` from
the height map. They stand around the shelf the game starts on ([D-28](geography.md#d-28)), far above the valley floor: the
road comes over the map's eastern edge at that height and follows the flattest ground, never steeper than a coach climbs
(about 10 %). The stop is the flattest circle near the guided first lift, clear of its run and beside its queue, a minute
and a half on foot; the road goes on below them to the village and ends there.

**A guest comes over the edge of the map in a coach or out of a house of the village, and leaves the same way. No record
begins or ends anywhere else.** Every number is an EXP-05 tunable (`Arrival::Tuning`).

| step | rule |
|---|---|
| deciding | the resort's demand runs from 40 minutes before the lifts open until three hours after, by what will run when they do; a run whose opening sweep is still to come counts as open. A visitor needs a lift it can still use after the longest way in |
| where to | 40 of 100 live in the village, the others come by coach. Each picks its valley station by what the lifts there offer it, minus a point per minute of walking |
| the coach | stops from 15 minutes before the opening, every 20 minutes, for 5 minutes; 5 minutes from the edge of the map. The evening run comes 5 minutes after the lifts close and leaves 40 minutes later, and more follow for whoever is late |
| seats | 29 a coach. When a run comes over the edge of the map it has as many coaches as its passengers need, both ways; the evening run and later ones have a seat for everybody who came by coach. Nobody is turned away for want of a seat. A guest who finds the run full takes the next |
| on foot | 4 km an hour, a minute more for ten metres of climb, never steeper than 30 %, along the flattest way and on the road where there is one. From the parcel's authored heights: what the player grades does not change it |
| the station | any valley station within 15 minutes of the stop. A lift may start anywhere; one farther up is reached by a run. The build tool says the minutes, the panel says when nobody can come |
| the ticket office | an open one is passed when that costs no more than five minutes, and takes one. Season-pass holders walk by. The pass itself is paid, and posted, when the guest decides to come |
| before the opening | whoever is early waits at the station. If its lift is taken away meanwhile, it walks back |
| leaving | from any station it could have come to, not only its own; then on foot to its house or the stop |
| hurt or stranded | the [ski patrol](patrol.md) brings it to the end of its run; from there a sled takes it to its station and on to the stop, and it goes by coach wherever it lives. Whoever is still on the mountain at 22:30 is fetched the same way, so nobody is left at midnight |

Needs count on the way in and stop on the way out. A guest leaves the day's figures (`LeftToday`) when it is off the map.
Buildings are refused on the road, the stop and the village; lifts and pistes are not. Trees keep clear of all three, and of 60 m
before each house towards the place a new game begins at, so the village shows in the first view.

Not built: a second stop, a railway, guests who stay overnight, walking from one lift to another, a queue at the ticket
office, and whether a car park brings more guests (the owner has not decided).

## The choice

**What a guest may ski (the safety bound).** Ranks are read from the named pistes' published ratings
(G-08): current conditions where posted, else the advertised rating, the highest of the pistes a segment
belongs to. The European convention gives blue 1, red 2, black 3; a ski segment on no piste counts as
black. A rank's challenge is 250, 550 and 850 on the skill scale, and a guest skis a rank only when its
challenge is at most its skill + 300. Every option below is drawn among safe ones only.

**Which lift next.** At its decision node a guest without a target, or standing at its target's bottom
station, scores every running lift it can reach by skiing safe runs, or [on foot](#on-foot):

- the best terrain the lift leads to: for each rank it may ski, the fit (-|challenge - (skill + wanted
  challenge)| / 25) less the minutes from the top to where that terrain begins. Those are 0 for the runs
  from the top down to the next lift's bottom station or a base area; beyond them, the way to that lift, its
  ride, and so on over any number of lifts (`RoutingLift::Beyond`). So a connection is worth what it leads to,
  less the time it takes. Only lifts with a way home from their top count;
- minus the minutes of skiing to the lift's bottom;
- minus the queue it expects (patience, 2 to 8 points, for every 2 minutes): the real queue (the lift view's
  wait estimate) at every lift that starts within 150 m of where it stands, the lift's posted average wait
  today everywhere else (G-08). A minute in a queue weighs 1 to 4 times as much as a minute on skis;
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
sees the real queue, and those of the lifts beside it; when it is more than 5 minutes longer than the wait the
lift posts, or longer than 2 minutes while a lift in sight is worth 4 points more, it chooses
again with the real queues in the score, and a long queue sends some guests to another lift
(`DivertedToday`). A guest diverts at most once per ride: it joins its next target's queue as it finds it,
and if that queue alone would leave it no way home, it goes home instead of changing queues again.
A closed run or lift changes the routing tables; a guest whose target is gone or unreachable chooses
again at its next node (`ReroutedToday`), and a run that closed is never started again. Guests already on
a run when it closes finish it.

<a id="on-foot"></a>

**On foot between lifts and pistes.** Two things that stand beside each other are connected also where no piste joins
them: guests step across on their skis where it is no farther than 25 m, and else carry them (`Guests::FootLinksOf`, `Errand::Across`). They walk from any station or
piste to the bottom station of a lift, and from a station or either end of a piste to where another piste begins,

- up to 60 m in a straight line, and up to 250 m between two stations of the valley, along the ways people take there;
- no steeper than 30 % anywhere on the way, as on the way from the coach: the ground is looked at every 10 m, so a ridge or a ditch
  between two level ends counts;
- not through a building or a house of the village, and not over the track of a T-bar or rope tow (they pass under a chairlift);
- not where more than 45 cm of loose snow lies anywhere on the way, but for those few steps beside a station. In the valley the ways are kept clear.

Walking takes 40 seconds for the skis, 0.9 seconds a metre and 6 seconds for each metre up; a few steps on skis 5 seconds and 1.5 a metre. In
the tables it counts as a run everybody may take, so it opens lifts, slopes, huts and ways home. Nobody likes to carry skis: a way on foot counts
as 10 minutes longer than it is (`RoutingSegment::Reluctance`: a preference; whether a guest is there or home before the lifts close
goes by the time it takes), and is taken only where nothing on skis is quicker than that, and only to a
lift worth more than every one within reach on skis.
The panel of a lift or piste names what guests walk to from it (`Problems::OnFootFrom`), and the pointer over a guest says *Goes across to
the next lift or piste*.

<a id="breaks-and-queues"></a>

**A stop at the top (#2293, #2358).** Most guests ski off at once. How many stop, and for how long, goes by the
[strength](#energy) they have left when they get off: 15 of 100 with more than 70 % left, rising to 70 of 100 at 20 %. A stop
takes about 3 minutes with all of their strength and about 7 with none, half as long to half as long again. Where a restaurant or hut
stands at the top and has a seat to spare, 3 in 10 of them sit down inside instead; nobody is sold a meal for being tired.
Hunger and cold go on. Nobody stops who could not get home after it.

**A breather on the way down (#2358).** Weak and tired guests stop now and then beside a long run for 25 seconds to 2 minutes, at
its edge, never where it is narrow or just below a crest. The chance goes by the skill, by the strength they will have left at that
place, and by the length and steepness of the run; good skiers do it rarely.

**A queue that is too long (#2293).** A guest looks at the queue of a station in sight before it joins. The longest it
joins is 16 minutes for the most impatient and 34 for the most patient (`Guests::QueueLimitSeconds`). Beyond that it does one of
these, in this order:

1. it takes another lift it can reach, as in a diversion;
2. it takes a break of 10 to 20 minutes, or of 20 in a restaurant or hut by that node that has a free seat, and looks again. Shelter is free
   and sells no meal: a queue never does (see [needs](#needs-and-breaks));
3. after two such breaks in a day it goes home (`Departure::Queue`).

A break costs 30 points of mood and going home 200, both as a `Queue` complaint with the lift's ID. Whoever goes home also counts
in the [reputation](reputation.md#how-long-the-queues-were) with the wait it saw. A guest already in a queue stays in it.
`Guest::Day.Standing` and `QueueLift` say why somebody stands where they do, and the words beside the pointer over a guest
(`PeopleAt`) tell the player: *Looks at the view*, *Rests tired legs*, *Rests, tired from the long T-bar*, *Takes a breather beside the run*, *Waits for the
queue to get shorter*, *On the way home: the queue was too long*. The panel of a single guest is G-12's (not built).

**Leaving.** A guest leaves when exhausted (`Tired`), hungry, cold or below 250 mood (`Unhappy`), or
the lifts have closed (`Closing`), or a queue stays too long (`Queue`). It then routes home (destination routing, G-06): down safe runs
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
adds at least 0 (dull, not miserable), a harder one at least -12. The first runs of a day count most: with the
[surface](#crashes-and-satisfaction) added, the points are multiplied by 8 / (8 + runs so far today), so a day on poor snow costs a guest
about as much as its first ten runs would, however many it skis (#2293).

**One run is one judgement.** Every point clicked while drawing splits a piste into another segment. Each time down, a
guest judges a piste once, at a place drawn over its whole length by visitor ID, rides so far and piste: there its mood
changes, the rating counts the run, and it may crash. So it makes no difference how many points a piste was drawn with,
and a guest who joins halfway is as likely to judge it as the part it skis. The way down takes each segment's own time.

A queue costs
one point plus patience / 2 per 10 minutes past 10 minutes. A turned-away queue costs 30.

## Needs and breaks

These are EXP-05/06/07 proposals for [G-10](guests-and-networks.md#g-10). Guests accumulate needs at
each run end and lift hand-off, including time spent waiting. Hunger measures outdoor seconds. What tires them is
in [energy](#energy).
Cold reaches its limit at six hours of mild exposure. Each hour uses the resort's weather at the
absolute origin. Temperature below −8 °C, wind above 8 m/s and precipitation above 0.1 mm each add
one exposure unit per second to the base rate of one. A world without weather has the base rate.

After three outdoor hours a visitor seeks lunch. Someone cold or tired can seek shelter independently.
An open restaurant or hut serves every open node within 80 m, so two lifts side by side share the hut between them (`Guests::FindFoodStop`, which the build tool and the building's panel ask too, so the player knows before paying; it also says when no open run or operated lift leads guests to one of them, or back from it to the access node they came in by). One reverse search from all such
nodes per tier gives each skier the shortest safe downhill route to service. They check closing time
and the way home, and reconsider at each node. A guest unable to return from the nearest stop searches
the other branches for a reachable alternative, and when no run leads to a free seat it takes a lift
and skis down to one (`ServiceAny`). A closed, testing or demolished building cannot sell.
Someone unable to get food leaves after five hungry hours. Cold or exhausted guests without shelter
also head home.

A break lasts 20 minutes. On entry guests warm up and can buy lunch. A meal gives back half of the day's energy used up, a break
without one a quarter; strength comes back nearly as far as the day allows. An ordinary meal
costs 100 minor units from the remaining budget and clears hunger. Each visitor can buy **one**.
Cold, exhaustion, crowding and crashes never set the price or unlock a meal. Shelter, rest and recovery
are free, even with no money. Sales go to the [resort book](ledger.md#rules) as direct
`FoodAndBeverage` revenue. A refused posting stays in `UnpostedFood` for retry, separately from passes.

<a id="energy"></a>

### Energy

Code: `Source/Kestrel/Guests/KestrelEnergy.h` (#2358). A guest has two values, both counted as what is used up.

- **Strength** (`Day.Spent`, 0 to 8,000) is the muscles'. It goes toward a level that what the guest does demands, half of the way every
  5 minutes, and comes back in the same way while it rests. It decides who stops at the top and beside a run.
- **The day** (`Day.Fatigue`, against six times the stamina) is what only a long break and a meal give back. It decides when a guest looks for
  shelter and when it goes home tired. Two fifths of it is the least a rest leaves used up, so in the afternoon nobody gets quite fresh.

| what the guest does | strength | the day, a second |
|---|---|---|
| rope tow, T-bar | is used up, more the longer and the steeper, and by a weak skier more than by a strong one | 2 |
| chair | comes back, half in 5 minutes | 0 |
| gondola (prepared, there is none) | comes back, half in 3.5 minutes | 0 |
| skiing | is used up toward about half of it, more on a run too hard for the guest | 5 |
| a stop | comes back, half in 5 minutes | 0 |
| in a queue, on foot, in a lesson | comes back, half in 6 minutes | 1 |

Percent of its strength that an average skier has left after a ride (`KestrelEnergy.TheRidesOfTheTable`):

| lift, slope | before | 1 min | 3 min | 6 min | 10 min |
|---|---|---|---|---|---|
| rope tow, 10 % | 100 | 94 | 84 | 74 | 65 |
| rope tow, 40 % | 100 | 82 | 54 | 23 | 0 |
| T-bar, 10 % | 100 | 96 | 91 | 84 | 79 |
| T-bar, 50 % | 100 | 89 | 70 | 51 | 34 |
| rope tow, 10 % | 70 | 68 | 65 | 61 | 58 |
| T-bar, 50 % | 70 | 63 | 50 | 38 | 27 |
| chair, any slope | 70 | 74 | 80 | 87 | 92 |

A flat T-bar gives a tired guest no rest and costs it nothing more. What a guest did is counted once, when it ends, from its first and last
second, so it comes out the same at every speed. Lack of strength never sends anybody home and never holds anybody up: a guest who has none left
stops longer, and goes on.

What each lift demands stands in a table in the code (`Energy::kLifts`) and not in `LiftTypes.olocontent`: a save loads only with the
content it was made with, so a new field there would have shut out every save. `KestrelEnergy.EveryLiftHasARow` fails for a lift type without a
row. The values are estimates from the pull and from studies of grip and recovery, which the header names.

<a id="d-36"></a>

### D-36

**Disposition:** Accepted (owner decision, 2026-12-26). Points 1, 2, 3 and 5 are built ([seats](#seats), [a good spot](#a-good-spot), [extending a hut](#extending-a-hut)). Not built yet: supplies, [#2334](https://github.com/drsnuggles8/OloEngineBase/issues/2334).

**Huts and restaurants have a limited number of seats, and the place decides how good they are.**

1. A hut seats 30 inside and 40 on its terrace, a restaurant 120 and 120. When one is full, guests go on to the next one, or home hungry.
2. The terrace only counts with sun, little wind and no snowfall.
3. Before building, the preview shows hours of sun, the view and how many guests pass.
4. Supplies come by themselves and cost more with height and distance. A goods ropeway makes them cheap; a restaurant far from any road needs one.
5. A hut can be extended to about 60 seats inside.

Left out: menus, food prices, opening hours for each hut, leasing.

### Seats

Each restaurant and hut has a number of seats inside and on its terrace (`SeatsInside` and `SeatsTerrace` in
`Buildings.olocontent`, #2318; owner, 2026-12-26): a hut 30 and 40, a restaurant 120 and 120. Whoever takes a break sits on one
of them for the 20 minutes. Buildings at the same node share its guests: the first built with a free seat takes them.

**The terrace counts in good weather only** (`Guests::TerraceIn`), read for each building where it stands and for each hour:
no more than 0.1 mm of snow or rain an hour, at most 5 m/s of wind, at least −5 °C, at most 60 % cloud, the sun above the slope, and no mountain or
tree between it and the terrace ([a good spot](#a-good-spot)). In good weather guests sit outside, except the cold ones, and take the other kind when theirs is
full. Whoever sits outside when the weather turns finishes the meal. Whoever only waits for a queue to get shorter leaves a third of
the seats free.

**Where to.** A guest looks for the nearest place with a free seat that it reaches on runs it may ski and gets home from. Without one it
looks for one it reaches by lifts and runs, the queues included: the shortest way, which is known for every node, unless the guest would
queue for more than ten minutes on it (`kQueueForFood`) or that place is full. Only then does it search the whole network, and not at all when no
seat is free anywhere. The
boards show where there is room. A seat can be gone on arrival: then the guest goes on to one more place, and not to a third. When all are
full it skis on and looks again after 20 minutes, or sits down earlier where it happens to pass a free seat. A hungry one goes home after
five hungry hours as before. A cold or exhausted one goes home when it has found everything full three times, or when it has not come past such a place again within 40 minutes.

`FoodPlaces` counts for each building the guests who looked in vain today, each once, at the nearest full one. From 10
on the building [is full at noon](problems.md#what-is-checked), or was full today when most of them came before 11:00 or after 14:00. The panel shows the seats, and what this building sold today (`Guests::SeatingOf`).

### A good spot

Before the player pays for a hut or restaurant, the tool's line shows beside the price what the place under the pointer is worth (#2318):

- **Sun on the terrace**: how many of the seven hours from 9:00 to 16:00 it gets today (`Guests::LookAtSpot`). The sun's path is that of the date. An
  hour is lost when the ground rises above the sun within 3.4 km, or when trees within 100 m hide it from most of the terrace. They are the
  trees the forest draws (`Construction::ReadStandingTrees`), so a clearing lets the sun in. Building a hut fells none around it. Clouds are the weather's business and not in it.
- **View**, from 0 to 100: 16 directions, each worth nothing where the ground rises by more than a third or a tree stands within 60 m, and all of
  it where the ground falls away. A slope always has its own hill behind it, so 70 % of the directions are a full 100. From 70 it is a wide view, from
  40 some view.
- **How often guests come by**: how often somebody reached a stop within 80 m, off a lift, off a run or from the valley, today or yesterday,
  whichever was more (`Guests::PassesNear`). One guest counts each time.

The places on the terrace whose sun is looked for turn with the building (`Record::TargetHeight`).
What the preview shows is what the building gets: open food stops ask the same function once a day and after every change on the mountain.
On a terrace in the shade nobody sits. In the sun there a break lasts 3 minutes longer and the mood gains 12, a view of 100 adds 2 minutes
and 10, a smaller one its share (`Guests::Tuning`, first values for the owner's playtest). Inside only the view cheers up, and nobody stays
longer: one hut must stay enough for the first weekend with one tow. The mood comes with the meal, so once a day; who only sits down
tired or to get out of a queue gets the longer break in the sun, and the strength that goes with it, but no better mood from the spot. Nobody stays so long that they miss the way home.

### Extending a hut

**Extend** in a hut's panel gives it 60 seats inside instead of 30 for 250, on the same spot (`Kestrel.ExtendConstruction`; `ExtendedSeatsInside`, `ExtensionCost` and
`ExtendedMesh` in `Buildings.olocontent`). It stays open, whoever sits inside stays, and its day goes on. The terrace keeps its 40
seats. It then stands there as the stone hut. How the money is booked and undone: [construction](construction-transactions.md#lifecycle).

## Lessons

A guest who wants a lesson and thinks it is worth the price goes to a [ski school](ski-school.md) (#1859), at most once a
day. It is `Learning` for an hour, then skis with the skill it gained and chooses its next lift afresh. A
resort without a staffed ski school has none of this.

## Crashes and satisfaction

Where a guest judges a run ([one place a run](#the-choice)) a local PCG uses the Guests domain state XOR visitor ID as seed and departure
second XOR segment ID as stream. It consumes no arrival or routing draws. The risk is one per kilometre: it goes by the length of the
whole piste, so ten short runs are as dangerous as one that is as long as they are together. It rises with the shortfall against the
harder of assessed and posted difficulty, surface risk and actual speed relative to the run's usual
travel time. Ice has six times the risk of packed snow. At entry the skier samples the
[actual snowpack](snowpack.md) at the central corridor sample (the midpoint of the central pair for
even counts). The routing cache holds the absolute position only. The live column and wear at the
current refinement level determine surface quality. Missing fields and off-map samples use packed
snow. A bare cell remains bare.

The surface also changes the time down and the mood of the run (`Guests::Tuning`, proposals of #2169):

| Snow | Falls | Time | Mood |
|---|---|---|---|
| Packed | 1 | 100 % | 0 |
| Powder | 2 | 115 % | +3 |
| Wet | 2 | 110 % | −2 |
| Crud | 3 | 120 % | −3 |
| Slush | 3 | 130 % | −5 |
| Ice | 6 | 110 % | −8 |

A run without [enough snow](snowpack.md#runs-need-snow) is closed, so guests plan around it.

One crash in ten causes injury under the proposed tuning, which is set so that a resort of the time has about as many as real ones had:
7.6 injuries per 1,000 skiers and day at Sun Valley from 1952 to 1957 (Earle and others, quoted in Hunter, *Skiing Injuries*) and 5.9 at Mount
Snow in 1961 (Haddon and others, 1962), when a day was about 2,400 m of descent (New England in the 1960s). An injured skier leaves occupancy at the
end of the run and receives unconditional abstract recovery (`Injured`). This keeps accident response
([G-09](guests-and-networks.md#g-09), G-14) separate from a stranded guest's recovery. In a resort with a
[ski patrol](patrol.md) (#1857) it falls part-way down instead and lies on the run until the patrol has brought
it down. A lift fall can use the same response after hand-off (#2015).

Mood is each visitor's 0–1000 satisfaction score. The day report counts each visitor once per
complaint category ([G-11](guests-and-networks.md#g-11)). The crash complaint includes one guest for each accident who only skied past:
the first who comes by while nobody has reached the injured one ([ski patrol](patrol.md#injured-guests)); `CrashesToday` counts the falls. Long waits and turned-away queues retain
the lift ID. A poor run retains the segment ID. Crowding, crashes, a pass taking over half the budget,
bad weather and unmet needs also reduce the score. A meal adds 60 points. The report retains the final
scores and complaints of guests who left, so sending unhappy visitors home cannot improve the average.

With [reputation](reputation.md) switched on (#1860), each run also reports the surface, whether it was too hard and
whether it was crowded, and midnight reads the day report before it is reset. Neither changes a guest.

## Lifts

**Guests a day.** `Guests::GuestsADay` says about how many guests a lift keeps moving in a day without a long queue: the riders
it carries an hour (the machine's seats, less those that beginners miss) times what a round takes a guest: 2 minutes of queue, the ride, a minute for
the [stops](#breaks-and-queues) (of about 5 minutes, after one ride in five), and the way down at 5 m of lift line a second. It is known before the lift is built, the same in the build tool
(`Construction_GetLiftGuestsADay`) and in the `Kestrel.Lifts` view, and it limits nothing: more guests can come, and then they wait.

Guests join a lift through `Lifts::JoinAt` at their decision second, with their loading skill
(beginner, intermediate, expert by band), so G-07's loading disruption sees them. A guest's rider ID is
its guest ID, `Lifts::kGuestRiderBit` set. The lift hands a guest rider back
(`KestrelLiftsComponent::GuestHandoffs`) when it is clear of the top station (`Delivered`) or when a shut
gate turns its queue away (`TurnedAway`) or unloads its line (`Delivered`, at once). An early unload
carries the scheduled arrival too, preserving the original queue duration. The guests' clock
listener runs the lifts through the tick second by second and takes every hand-off at its second, so a guest
who joins an empty lift has the next carrier ([the machine](lifts.md#the-machine), #2191) and the buffer never holds
anything between ticks. `Fell` is reserved for #2015 ([D-19](guests-and-networks.md#d-19)): a fallen
rider is at the bottom station and makes its own next choice there.

## Commands

| command | payload | does |
|---|---|---|
| `Kestrel.SetDayPassPrice` | price, minor units | the day pass, 0 to 100,000,000. The seam #1751's pricing sets |
| `Kestrel.Test.InjureSkier` | ski segment | injures the first uninjured guest by ID skiing it ([ski patrol](patrol.md#commands)); refused when there is none |
| `Kestrel.Test.SetGuestArrivals` | access node, visitors a day, beginner and intermediate percent | an arrival source; 0 visitors removes it, even after its node is gone. Otherwise refused for a node that is not an access node, shares above 100 %, more than 1,000,000 a day or more than 256 sources |

## State view

`OnTheWay` counts those of `Present` who are in a coach, on foot, waiting or on a sled (#2209).

`RunsToday` counts a piste once, when a guest skis its last section; who joins it halfway counts too, who leaves it at a junction
does not.

`Kestrel.Guests`, one row, published also when the world has no guests (0, so the HUD reads "Guests 0").
`PeakToday` is taken in time order, each admission counted at its own arrival second within a tick:
`Present`, `PeakToday`, `Deciding`, `Skiing`, `WithLifts` (queuing or riding), `ArrivedToday`,
`DeclinedToday`, `LeftTiredToday`, `LeftUnhappyToday`, `LeftClosingToday`, `LeftNoTerrainToday`,
`RecoveredToday`, `RunsToday`, `RidesToday`, `DivertedToday`, `ReroutedToday`, `TurnedAwayToday`,
`AverageMood`, `DayPassPrice`, `RevenueToday`, `UnpostedRevenue`, `RecoveredLastNight`. The HUD's guest indicator reads
`Present`. The same row publishes `Resting`, `Learning` (in a ski lesson), `MealsToday`, `FoodRevenueToday`, `UnpostedFood`,
`CrashesToday`, `InjuriesRecoveredToday`, `Satisfaction` (mean for all arrivals today) and a count
ending in `Complaints` for each of Queue, Run, Crowding, Crash, Price, Weather, Hunger, Cold and Fatigue, `LeftQueueToday` and `QueueBreaksToday`.
The resort's panel in the HUD shows satisfaction as a percentage, the meals and how many guests complained about what. The native read-only `FindGuest` exposes the individual reasons. Selecting a guest on screen is G-12's (not built).

## Save and digest

The guests are a save-game block (format 7, including a guest's strength (#2358), seats, full places, what each building served and how often guests came to each stop (#2318), needs, breaks because of a queue, breaks, pending injuries, complaints, the day report, each guest's way in or out and the coaches' runs): the price, the next serial, the unposted revenue, today's
figures and the last night's recoveries, the arrival sources and every guest still out, in ID order. A save from another format, or one
this module could not have written (out of order, an ID without the rider bit or beyond the next serial,
an activity, skill or mood out of range, a run that ends before it starts, a source's credit or mix out
of range), refuses the whole load with an error (D-6). The wake heap, the run occupancy and the routing
tables are rebuilt on load. The [digest section](../validation/deterministic-core.md#the-state-digest)
`Kestrel.Guests` (digest version 34) covers the same fields. `KestrelReplayTest`'s `Guests` scenario
replays guest commands to the same digest at every speed, budget, camera and preset, and on the
editor's fixed-step path.

## On screen

Presentation only ([G-17](guests-and-networks.md#g-17), [AUD-21](guests-and-networks.md#aud-21)). Code:
`Source/Kestrel/Presentation/GuestCrowd.h`. Every guest outdoors is one member of the engine's crowd renderer
(#1749), drawn with the [production bodies](../../Assets/Models/People/README.md) of #1748. A
guest's ID fixes which of the six (Loden, Garnet, Fjord, Harrow, Comet, Alpine) it wears. Bodies, clip names, the skills and the
lines of the turns are data: `Assets/Models/GuestMovement.json` lists sets of movements, each with its own
`Movement.json` (`GuestMotion.h`). A second set, such as a sideways stance for snowboarders, is a folder and a line in
that list, with the year it is first seen and its share of the guests; it needs no new build. Each body is one runtime-owned crowd
owner entity, created on the first frame of a world with guests, never saved and never digested. The
module's frame presentation (`GameModuleRegistry::SetFramePresentation`) rebuilds the members once per displayed
frame in the editor and the game, not per simulation step. A headless world
(OloServer, the tests) draws nothing.

**The seam is one function**, `GuestCrowd::MapGuest`: a guest record, read through a const reference, becomes a
position, a facing, a clip and a phase. #1928 switches it to a compact simulation-driven member stream. #1748 swaps
the skier asset and its clips without changing it. The [built lift](lift-tool.md#built-lines-on-screen)
and its riders share one grip transform (#1744).

| activity | drawn as |
|---|---|
| deciding at a node, or stopping there | standing (`Queue` clip) in its own place by the node, on the snow there: 2-6 m from a plain junction, 5-13 m from a lift station and clear of the station, its queue, its line and its way out ([at the lifts](#at-the-lifts)), and of [roads and pistes](#room-beside-roads-and-pistes). At the top of a lift they stand in groups of two to four, or alone, beside where the run begins. Now and then it looks round, stamps, beats its gloves or talks |
| skiing a run | on the run's centre line, from its own place at the upper node to its own place at the lower one: it sets off at the end of the clock tick it chose in, gets up to speed, and arrives in its simulated second, or later if that would take more than twice the run's pace (always before its next act is known). It glides off from standing (`SetOff`), rides straight for a few metres (`Straight`), turns, and at the end does the same backwards. Between, offset by its `lateral` lane and a weave of linked turns, as many whole ones as fit. How it turns depends on its skill (beginner below 250, intermediate, good from 520, expert from 820) and on the run's mean fall (steep from 26 %): eight clips of two turns each, every one with the length and width of the line it was made for (`GuestMotion::Set::TurnsOf`), a tenth more or less. The clip is held at the weave's own phase, so the lean, the edges and the swing of the pole come where the turn is. The turns are as long as the speed needs that guests ski at (6 m/s, 4.6 to 8.6 by skill): a bend pulls with a third of a beginner's weight and most of an expert's, and they lean as far. Where a run is too narrow for that, good skiers and experts make the expert's short swings instead. A turning clip is entered and left at one phase only, through `JoinGentle` or `JoinSteep`. The skis lie on the slope. No carving skis in the slice era |
| injured on a run | skis, falls part-way down (30-70 % of the run, moved to where its next turn begins) sliding on at the speed it had over the snow, and stays down, lifting its head and wiping the snow off now and then (`Lie`), for 14 to 22 s. Then it gets up (`GetUp`, `RestOnBack`, `StepBackIn`) and skis on to the run's end, all within the time the run takes, so it skis a little faster than others; the simulation knows nothing of it. On a run of less than 47 s it stays down until the patrol's recovery at the run's end. Whoever hands `MapGuest` a `Casualty` (#1857's ski patrol) keeps the guest down where it fell for as long as it takes, and can have it drawn down the run on a sled: a beginner sits down backwards (`FallBack`); a fast skier (7 m/s) goes over the front (`FallForward`) or head over heels (`FallTumble`); others go down on their side (`Fall`), slide on the back (`FallSlide`), are spun round (`FallSpin`) or lose a ski (`FallLoseSki`). Which of them is the guest's own draw; for now `Movement.json` plays `Fall` and `FallForward` for the rarer four (#1928). It rises out of the turn first, and slides on until it stops. In a resort with a [ski patrol](patrol.md#on-screen) it stays down until the sled brings it down |
| queueing for a lift, boarding, getting off | [at the lifts](#at-the-lifts) |
| riding | The arrival second and carrier phase identify the grip. A seated skier follows its chair's swing with the `Chair` clip. A chair hangs by its weight, its seat 13 degrees to the front when empty and 6 with somebody in it. T-bar and rope-tow riders use `TBar` on the snow. The clip runs in whole cycles from getting on to getting off, by the lift's own time, so it joins both and hangs still when the lift does. Network fixtures without engineered supports have the queue and an approximate station-to-station ride. |
| at work on a lift | its attendant, while the lift has hired one and takes riders: the Attendant body, which no guest wears, in boots, skis and poles stuck in the snow beside it |
| learning at a ski school | practising beside it ([the class on screen](ski-school.md#on-screen)), with an instructor: the Instructor body, which no guest wears |
| resting in a restaurant or hut | walks over from its place and back again before the break ends; inside, not drawn |
| on the way in or out | [in the valley](#in-the-valley) |
| gone home | not drawn |

The displayed instant is the clock's second plus the part of a tick it owes (kept through a pause), carried on at
the player's speed on frames that run no simulation step and never past the next tick, so skiers glide at the display's
rate instead of jumping a tick at a time. The clips play in real time while the clock runs and stop with it. The crowd renderer blends no two clips, so clips only change in a pose both have (`GuestCrowd.NoPoseJumps...`). A crash without an
injury is not shown: a guest's record keeps no per-run crash, only the pending injury. The crowd renderer picks each
member's level of detail on the GPU; the guest owners keep the mid tier down to 6 pixels (near above 28), because the
far tier's box splats turn a skier's long skis into a brown tent. The look is presentation tuning in `GuestCrowd.cpp`,
not a decision.

### At the lifts

Presentation only (#2175). Code: `Source/Kestrel/Presentation/LiftBoarding.h`, a function of the lift, the guest and
the instant, so a pause, any speed, a stop and a loaded save show the same picture. One thing the simulation does not
record is remembered from the last frames: which of two riders sat on which side, once the lift has handed them back.
A loaded save may show two who have just got off together with their
sides swapped. The simulation decides who boards which carrier and when; `LiftBoarding::Forecast` runs its loading rule over the queue it
has now, a few seconds ahead, and everything below is timed backwards from the carrier each guest really gets.

| step | drawn as |
|---|---|
| coming to the queue | in steps over the snow from where the guest stood or its run ended, round the station and not through it |
| the queue | one file (two at a T-bar or double chair) that widens to four, along a way past the station's walls and straight on for as many as there are. A guest's file comes from its number among the day's riders, so nobody changes sides. When one leaves, the rest move up a place as a wave. In between they now and then stand on the other leg, lean on their poles, stamp their skis or beat their gloves, each mostly in a way of their own. Two who have stood side by side in the inner files for a while talk: turned to each other, one telling while the other listens |
| going to the carrier | 8 to 13 s before it: past the wheel (up a ramp of packed snow to a chair's deck) to a place beside the boarding mark, and onto the mark once the riders before have gone |
| a missed seat (G-07) | the guest is beside the mark, its carrier goes by without it, and it waits there for the next one. An empty T-bar stays wound in, so it shows on the line too |
| getting on | knees bent, looking back; the carrier comes up from behind and they meet at the rope's speed |
| getting off | shortly before the notice of the station (T-bar, rope tow), so that the hand is open where the notice stands (`Summit::Notice`), or as soon as the deck is under the skis (chairs, which have no notice): up while they go straight on, then out to one side, at the rope tow in front of the notice, well away from the wheel, on bent knees, slower, upright at the end, and over to its own place once the lift has handed it back |
| the attendant | beside the mark; helps with each carrier somebody boards. A T-bar is taken by its end out of the air, drawn down behind the two riders and let go of. In between four short scenes on one leg or the other: along the queue, up the line, a mitten pulled up, back to the wheel. The last one before a carrier lasts until it comes, so the attendant never stands frozen (`AttendantDuty`) |

### Room beside roads and pistes

Nobody waits, rests or has a lesson on a road, nor, where there is any other room, on a piste (#2358, #2377). `ValleyVisuals::CollectKeepOuts` lists both as strips, without the last
12 m of a piste before a station, where people come together. A queue goes straight on for as long as there is room, then in lanes beside
each other, turned by up to 34 degrees where that finds more room. That is for some 250 people (`kQueueRoom`, 100 m); a straight queue longer than that goes straight on, whatever is there. It also keeps off the edge of the land and off the lifts beside it:
their stations, their lines, and the queues of those built before it (`LiftVisuals::LayQueue`). Where that is not
enough people stand closer, and only then a queue may go on over a piste, never over a road or through the lift beside it. Such a lift says so in the list of
[problems](problems.md). A ski class stands on a level place beside its school. Whoever stands on the bank of the road stands on its
snow, not in it (`ValleyVisuals::SurfaceRise`). Coaches stop for somebody on the road, and drive on from there when it is free, also if they are late by then.
Whoever sits in a late coach gets out when it is at the stop. It stands there until everybody is out (75 s), also after its time to leave.

### In the valley

Presentation only (#2209). Code: `Source/Kestrel/Presentation/ValleyVisuals.h`. It shows the road, the coach stop, the
village (the models of #2147), the coaches on the map and everybody between them and the lifts.

Whoever waits at the coach stop has a place of their own there, given out in the order people come. A save does not
hold that order, so after a load they stand elsewhere at the stop.

**Nobody and nothing appears or disappears in the open.** A coach comes out of a gallery at the edge of the map whose
far end is closed, and goes back into it. People step out of its door or out of a house, and leave through one. The coaches
of a run drive 11 m apart; at most 12 are drawn, and their passengers share them.

Walkers keep to the side of the road the coaches use and go round buildings. The coach is the
[post coach](../../Assets/Models/Vehicles/PostCoach/README.md): its wheels turn, its door is open while it stands, and its
roof is loaded while its passengers' skis are up there. The stop's sign is a board on a
post until its model is in the game. The road, the circle and the yard at the road's end have painted sheets
(`Tools/Valley/build_road_snow.py`), with heaps of snow beside them.

People get out of the coach on foot, take their skis from its back (`TakeSkis`), carry them to the ticket office and on to the
lift, seven of ten on the shoulder (`Walk`), the others under the arm or in the hand, and put them on there (`PutOnSkis`)
before they join the queue. In the evening it is the same backwards; whoever lives in the village carries them home.
At the stop everybody has a place of their own, about 2.8 m from the next, so that skis on the shoulder do not cross; in a
crowd of more than about 150 they stand closer.

At the ticket office they queue at its two windows (`ValleyVisuals::GiveTurns`): forward in the line, up to the window, and
aside to wait for the others. Everybody has the simulation's minute, so those who come in the same second share it, 8 to 12
seconds each; of a full coach about half buy, for themselves and a friend who stands beside. At the watch speed and at
speed 1 (there ten times as fast); from speed 2 on the minute is over at once, and they only stand there. The queue stands before the front of the model, which looks along +Z.
This is the picture only: the simulation knows the ways and their times.

A sled runs straight down to the station. The road is level across: on a hillside it lies on a bank of snow as high as
the ground at its upper edge.

`KestrelArrival.*` follows every guest of a day and checks, at the watch speed, that people appear and vanish only at a
coach or a house. One exception, only in a world without a [ski patrol](patrol.md) (labs; every new game has one): somebody
hurt on a run of less than 47 s lies where they fell until the run is over, and the sled then starts at its end.

### At the watch speed

At the watch speed (#2182) a tick takes a real minute and at speed 1 six real seconds (#2283), so nobody may wait for its end
(`Clock::LooksAhead`). What follows holds for both. `LookAhead` copies the module's
components, runs the next two ticks on the copy and notes every guest's record at each second it acts; `GuestCrowd` shows
those acts at their seconds. Who joins a lift ahead is boarded ahead: `LiftBoarding::Forecast` and the seats drawn between
ticks take those who are known to join behind the queue there is. The world is only read. A command, or the next tick, makes it run again, so an order shows in
the next frame. A guest who takes no breather skis on from run to run without a stop, ends its run in the queue (or walks to the back of a long
one) and sets off from where the lift's way out ends. Nobody moves faster than 17.4 m a second (0.29 m in a frame of
1/60 s): that only holds back guests whom an order has just moved. It is measured on the shown time, so in a pause nobody
moves or changes pose, whatever is ordered in it. Changing between these two speeds and the faster ones is a cut. A save does not record how a guest came to where it is: who is not cold at all has just arrived or comes out of a building, who is where the lift it rode last ends came up with that, and everybody else is taken to have skied there (wrong only for the seconds after a lift has turned somebody away).

At a lift with nobody waiting the next carrier is the guest's own and can come within a second. A guest who skis up to it
ends its run on the way to the mark, as far along as it has to be. One who has just arrived, or comes out of a building,
comes into the picture as near as it has to be. One who gets off another lift there hurries over.

Left for #1928: speeds 2 to 5, which still show a guest standing until its tick ends, up to two real seconds at speed 2.
A picture mode (#2183) can use `Clock::IsWatching` and the watch speed as they are.

Guests who stand about elsewhere stay longer in such a pose, and do not talk, as nobody is known to stand beside them. In the
queue a scene lasts 3 s: the forecast of the row knows 5 s ahead, and it forgets who has boarded at the next tick
(`ForgottenAfterSeconds`). At the watch speed nobody begins a scene before they came or that they could not finish before they go.

Within 130 m of the camera people stand on the ground as it is under the tips, the boots and the tails of their skis (`FollowGround`); further away on the runs' and stations' heights, which are known every few metres. "As it is" means as it is drawn (#2241): the renderer makes two flat triangles of a cell of the height map, 9.8 m wide, and the ground the rules read bends through its four corners, up to a metre away from them. Guests, their skis, the ski patrol and its sled, the ski school's class, riders on a surface lift, queues and the slopes' signs stand on the triangles (`Construction::ReadDrawnHeight`). Runs, prices, lift engineering, the state digest and saves keep `ReadGroundHeight`. The triangles are drawn like that for more than a kilometre from the camera at 1080 lines (`TerrainGPUQuadtree`'s finest level), so everywhere `FollowGround` works; only rock faces are cut finer. At the watch speed nobody is seen to ski a run of 2 s or less beside a station (`LookAhead::Trail`): whoever comes off a lift stands at the end of its way out until it is over, and whoever is to queue stops where the last real run ends and walks from there. Whoever walks to the queue goes to where its place will be when it gets there.

Between two scenes everybody stands in a way of their own: `Moment::Way` is a phase of the clip `AtEase`, which has six of them (`kWays`), another one after each scene, and as `Queue` whenever anything else begins or ends. Whoever walks takes long sliding steps of 0.9 m, two or three a second at most (`kStride`, `Steadily`).

The poses are the clips `Shuffle`, `AtEase`, `Wait`, `WaitCold`, `WaitTalk`, `BoardBar`, `BoardChair`, `Attendant`, `AttendantHelp` and `AttendantBar` of the skier, held at a phase. While the attendant has the T-bar the game puts the bar's end where the hand is (`BarInHand`). Two side by side keep their arms on their own side; on the mark they stand 28 cm further apart until the inner hand is back at the hip (`AcrossOnMark`), and at the top they slide apart as their arms open (`Leaving`): off at once and gently into the end, in 0.55 s, or 0.7 s off a chair, where the way bends soon after. When two change sides on the way to the mark, the one who crosses behind comes level with the other only in the last third of the step. The second rider of a T-bar has its stem on the right and plays `BoardBarRight` and `TBarRight`; the rope tow has `BoardRope` and `RopeTow`, a hand on its handle.
Getting off plays a quarter of `GetOff` (one for each kind of lift), then `GlideOut` while the guest slides, and `SetOff` backwards to stand. Each begins and ends in a pose of the clip next to it, because the crowd
renderer does not blend two clips of a member. The crowd bakes a clip for a body only when somebody first plays it.

Beyond 400 m from the camera a guest stands in its place in the queue until its carrier has it; nothing else changes.

`KestrelLiftFilm.*` in `Kestrel-Tests` (opt-in) films one station of one lift type at eye height, at the watch speed; `OLO_LIFT_FILM_OF=attendant` films who works there from close by, `OLO_LIFT_FILM_CLIP=20` only so many seconds of the station, at 30 pictures a second. A film needs more than 20 GB of memory that can still be reserved.
`KestrelRunFilm.*` (opt-in) films skiers of every ability on a gentle and a steep run: steep, flat, a bend, a junction
and the end at the lift, and one skier from the top to the lift, from close, normal and far.
`LiftVisualBenchmark.TwentyThousandGuestsAtBuiltStations` (opt-in) measures what all this costs. `LiftBoarding.*` and `KestrelLiftTool.*` check the motion by numbers.

What this cannot show: the clock moves in ticks of 60 s, and a guest's choice inside one is known at its end. A guest who
reaches a lift with nobody waiting joins and boards inside one tick and is first seen on its carrier. #1928's
interpolation between two ticks is where that ends. At speed 1 a second of the lift is a tenth of a second on screen,
so a boarding is over in less than a second.

**Invariance.** `KestrelInvariance` replays every scenario with the crowd presenting before each step, with the
camera still and moving (`*_GuestCrowd`, `*_GuestCrowdMovingCamera`), to the recorded digest. `GuestCrowd.*` in
`Kestrel-Tests` checks the mapping and that presenting changes no digested state.

**Cost** (#1757's ladder; RTX 4090, Release, Deferred, 1920x1080, 2026-12-14). `GuestCrowdCost.PresentingTheLadder`
(opt-in) times the mapping; `GuestCrowdLiveWorld` writes a rung as a quick save for the editor, where the rest was
measured against the same world at 06:00 with nobody on the snow:

| guests | mapping (`Kestrel.GuestCrowd`) | crowd CPU submission (`animatedSubmissionMs`) | whole frame, OpenGL / Vulkan |
|---|---|---|---|
| 1,105 | 0.16 ms | 5.9 ms | 16 / 21 ms |
| 5,299 | 0.79 ms | 23 ms | 64 / 75 ms |
| 10,611 | 2.1 ms | 47 ms | 136 / 184 ms |
| 21,313 | 5.6 ms | 98 ms | 310 / 376 ms |

The frame is CPU-bound in the engine's crowd submission, about 13 ms per 1,000 moving guests on OpenGL: every
member writes a GPU Scene record and a shadow caster per mesh part every frame (the skier has ten), and
`GPUScene::EndExtraction` alone takes 152 ms at 20k. The crowd's own GPU passes add about 2 ms at 1k and 29 ms at 20k
(OpenGL pass timings; the whole-frame GPU timer follows the CPU there). This placement path is the one the slice
cannot ship at 20,000: #1928's compact member stream replaces it, and #2040 (Vulkan's frame arena overflows from
5,000 members) and #2041 record what it breaks on Vulkan today.

## Flow overlay

Presentation only ([G-15](guests-and-networks.md#g-15), G-17,
[AUD-14](../experience/art-direction.md#aud-14); #1861). Code: `Source/Kestrel/Presentation/GuestFlow.h`, read
through const references by the **Guests** map overlay, the text under the pointer and the lift panel's queue
section. It answers why a queue forms: how full the runs are, where guests are going,
and how the riders arriving at a lift compare with what it carries.

| shown | read from |
|---|---|
| a run's band | the guests skiing it now against its capacity: quiet under 10 %, 10 to 39 %, busy from 40 %, full at 100 %, where route choice starts to avoid it. A closed run is not drawn once it is empty. Where runs meet, the fullest is on top, and the pointer reads that one |
| arrows along runs and lift lines | guests an hour: each skier on a run passes once per its own run time, so the rate is the sum of 3,600 / run seconds; a lift's is its last hour's boardings. One arrow every 240 m, every 120 m from 300 an hour, every 60 m from 900 |
| a mark at a lift's bottom station | its queue. It grows with each doubling from 10 waiting, and changes class when the wait passes the 10 minutes after which guests lose mood. A closing lift's wait is the time until the last of its queue boards |
| on their way | guests whose chosen lift it is and who are skiing to it or deciding |
| the cause | nobody waits; a wait guests accept; a lift at its limit; the same with 5 % or more of the seats missed by the riders waiting now (G-07's loading; none with the disruption off); a queue getting shorter; or a lift that takes no riders |
| joined, boarded | the riders who joined the queue and those who left it for a seat in the last five minutes, both counted from the start of a minute, so after a clock tick that ends inside one the sentence says 5 min 30 s. With under 80 joined for each 100 boarded the queue is getting shorter and nothing needs fixing |

The four run bands, the arrow steps, the mark's sizes and the 80 % are inspection aids, like the snow bands
([EXP-05](../OPEN_QUESTIONS.md) tunables); the capacity and the tolerated wait are the simulation's own.
The remedies name what the game offers today: a second lift, a type that carries more or that less skilled
riders load more easily, or a run to another lift. Whether a player finds the cause of a queue from this
without help is the human-validation question of #1867.

The pointer reads what is on top where shapes meet: a queue's mark, then a lift with arrows if its line is
nearer than the run's, then the run. The picture is drawn again at most every four seconds. Until then what
is under the pointer, and the lift a click opens, are what the picture shows, and the numbers are those of now.
After an edit of the network the pointer finds nothing until the next picture, and a demolished lift is never found.

The symbol over a station follows the wait as of the last clock tick, like the panel, while the chairs under it
fill between ticks.

`KestrelInvariance` replays every scenario to the recorded digest while the overlay is placed on the terrain
and taken off again every few frames, and its texts are read before each step (`*_GuestFlow`,
`*_GuestFlowSpeed1MovingCamera`).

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
