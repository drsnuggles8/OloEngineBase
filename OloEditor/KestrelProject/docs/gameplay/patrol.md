# Ski patrol

Status: implemented by #1857 for checkpoint CP4. The tuning (EXP-05, EXP-07, EXP-14) is proposed, not
decided, and no human has played it. Code: `Source/Kestrel/Patrol/`. Applies [G-09](guests-and-networks.md#g-09),
[G-11](guests-and-networks.md#g-11), [G-14](guests-and-networks.md#g-14) and [AUD-15](snow-and-weather.md#aud-15);
prepares [W-10](snow-and-weather.md#w-10) and [AUD-24](snow-and-weather.md#aud-24).

The patrol sweeps the runs before they open, stands by at the lift tops, reaches injured guests and does the
avalanche rules' field work. It draws no random numbers.

## Switching it on

**A player's new game has one, with the automatic crew** (owner, 2026-12-23): **New sandbox** in the launcher switches it on together with the
[reputation](reputation.md#switching-it-on) (`World::OpenResort`). A loaded save keeps what its game had. **A world has a patrol when it has a
`KestrelPatrolComponent`.** The other ways to give it one:

- start a new world with the parameter `"patrol": 1` (`World::NewWorld`);
- author the component in a scene (`KestrelPatrolComponent: {}` on the construction site's entity, all fields at their defaults);
- send `Kestrel.SetPatrol`, which creates it;
- `"patrol": 1` in a [guest or business lab](#lab)'s configuration.

`KestrelStart.olo` has none, so the CP1 First Descent and CP2 First Business labs play as before: injured
guests get the abstract recovery at the run's end, runs open unswept, and the HUD shows no patrol.

## The crew

The crew is a staff count, not named people. Automatic hiring takes one patroller for each started 3.6 km of
open run (600 s of a typical guest's skiing). The player may set a number from 0 to 256 instead. The shift runs
from 90 minutes before the lifts open to 90 minutes after they close, on ski-season days. A patroller earns 120 %
of the lift operator's hourly wage in `Economy.olocontent`, posted each tick to `Wages`; a refused posting is
retried and settles before the month closes, as the lifts' does. When the shift ends or the player cuts the crew,
everybody who is free goes home at once, wherever they stand in the crew. Whoever is on a call or a sweep finishes it,
paid, takes no new one, and goes home then. Both hold to the second, also when a shift ends inside a clock tick.

**Posts.** Patrollers stand by at the tops of the lifts, placed one at a time where each shortens the ways to all
open runs together the most. When nobody can shorten them further, the next patrollers start a second layer.
Without a lift they stand at run tops.

**Ways.** A patroller skis a run in 70 % of a typical guest's time and rides any lift whose only shut gate is the
hour, without queuing. Straight across on foot (2 s a metre) is taken whenever it is faster, so every place can
be reached.

## Injured guests

A crash injures one guest in ten, as [before](guests.md#crashes-and-satisfaction). With a patrol the guest falls
30 to 70 % of the way down (fixed by its ID and the run's start), and lies there, still counted on the run:

1. The free patroller who can be there first takes the call. A slide comes before a crash, then the longest wait.
2. Treating takes 10 minutes. The sled then takes twice a typical guest's time for the rest of the run.
3. At the foot of the run the guest leaves as `Injured`: in the start valley by sled to the coach stop and by coach
   ([the way out](guests.md#the-way-in-and-out)). Nobody is billed, whatever they have left (G-14).

**Nobody waits longer than 40 minutes.** A guest no patroller can reach by then is reached by the mountain rescue
from the valley, with a crew, without one and outside the shift. Anyone still out at midnight goes home with the
[other guests still out](guests.md), and the wait until then counts.

**What the wait costs.** After five minutes a casualty loses one mood point per 10 seconds, at most 300. A guest
who is the first to ski past a casualty nobody has reached yet loses 40, once for each accident. "Yet" goes by the second help arrives. The patrol
answers calls after the guests of the same clock tick, so whoever passes in the very minute a call is answered still finds
nobody coming. Both count as the `Crash` complaint.

### Response time

`Patrol::ResponseOf(scene)` returns today's and yesterday's `ResponseDay`: guests reached, how many of them by
outside help, all waits together, and the longest. `AverageSeconds()` is the mean. It is the only record of the response
time: the [safety category](reputation.md#how-long-the-injured-waited) of the reputation (G-11) is worked out from it, and
the patrol keeps no reputation of its own. `DayEndingAt` is the day with everybody still waiting counted up to an instant,
which is how midnight closes it. It is empty without a patrol, and a day with `Reached` 0 says nothing about safety either way.

## Opening sweeps

Each run waits for a sweep every morning, and again whenever it reopens. Guests' routes and the resort's demand
leave it out until then. A sweep takes three times a typical guest's run, more on the snow it finds: twice that
in powder, half as much again on ice or chopped-up snow, a quarter more in slush. A patroller finishes its sweep
before it answers a call.

- **Policy.** `Automatic` holds runs for their sweep; `Off` opens them unswept.
- **Order.** Each run is swept in turn, first, or is waived: it opens at once and is swept last.
- **Nobody hired.** Runs open unswept, so a resort without a crew is riskier, never shut.
- **Unswept runs.** A crash is half as likely again.
- **Switched on during opening hours.** Runs guests already ski count as swept.

## Avalanche duties (#1739)

The interface only: there are no avalanche rules or visuals here.

| call | does |
|---|---|
| `Patrol::OrderControl` | control work in a sector, before the sweeps; one open order a sector, kept overnight |
| `Patrol::ControlledAt` | when control work in a sector was last finished; how long it lasts is #1739's rule |
| `Patrol::ReportAvalanche` | a rescue before every crash, with the same 40-minute limit; counts in the response time |
| `Patrol::FindTask` | a call's progress, by the ID the two orders return |

A guest named in a rescue must be down (`Guests::kDown`) on a run, and goes home through
`Guests::EvacuateInjured`. Closing runs with a reason is #1739's.

## Commands

| command | payload | refused |
|---|---|---|
| `Kestrel.SetPatrol` | automatic crew (0 or 1), patrollers, sweeps (0 automatic, 1 off) | more than 256, or a number with the automatic crew |
| `Kestrel.SetRunSweep` | ski segment, order (0 in turn, 1 first, 2 waived) | no patrol, or not a ski run |
| `Kestrel.Test.InjureSkier` | ski segment; injures the first guest by ID skiing it | nobody uninjured is skiing it |

## On screen

A hurt skier nobody has reached is a serious problem: the list names the run and the minutes until help and can show the
place, and a message says it once ([messages](../../../../docs/guides/kestrel-game-ui.md#messages)). While no patroller is on the way,
the minutes are those until the mountain rescue comes (`Valley rescue in 38 min.`), so they count down from the fall. Late in
the evening they are the minutes until midnight, when everybody still out is taken home. The resort's panel has the patrol at
its work: the runs still to be swept, else the day's average. A piste's panel says whether it is checked, when it opens and how soon help
reaches its middle (`PatrolView.Details`). Its switch **Patrol checks it first** lets it wait or not, the box under it puts it before the other
pistes, and **-**, **+** and **As many as needed** set the crew of the whole resort. For the player a sweep is a *check*.

Patrollers stand by all day, six metres from the lift's top. The owner took one for a stuck guest (#2284), so the
pointer over a patroller says who it is and what they do there (`PeopleAt`).

On the mountain (`GuestCrowd::MapPatroller`, `MapRescuer`) every patroller wears the
[Patroller body](../../Assets/Models/People/README.md), which no guest does: ochre jacket with a navy yoke, a rucksack with a blanket and a rope. They stand at their posts, ski the run they sweep, come
down to a casualty, stand beside it and lead it to the foot of the run. A patroller on its way over lifts and
other runs is not drawn, because the state holds no route. In the start valley the casualty lies in the rescue
sled, on the back, the skis and poles strapped to its sides (`OnSled`), and the patroller holds its front grips (`Sled`);
elsewhere it slides without one. The patrol makes no sound of its own.

State views: `Kestrel.Patrol` (one row), `Kestrel.PatrolTasks` (a row per open call) and `Kestrel.PatrolRuns` (a
row per run, with its cover in seconds). `KestrelPatrol.h` lists the columns.

## Save and digest

One save block, format 1, and one [digest section](../validation/deterministic-core.md#the-state-digest),
`Kestrel.Patrol`. Ways and posts are rebuilt on load. The save refuses a crew and calls that do not name each
other, times out of order and response times that do not add up.

## Lab

[`cp4-ski-patrol.json`](../../Fixtures/cp4-ski-patrol.json) runs the [guest fixture](../validation/headless-fixture.md#guest-fixture)'s
5k day with no crew, 4, 16 and the automatic crew. `metrics.patrol` reports the response times, wages and sweeps;
the invariant `injured_guests_reached` holds when no casualty was lost or waited past the limit.

The [resort services lab](../validation/headless-fixture.md#resort-services-lab) runs whole winters with and without patrollers,
next to the ski school and the reputation.
