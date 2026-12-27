# Operated lifts: the machine, queues, gates, costs, views and save

Status: technical contract of the native module (#1743), implemented 2026-12-11. It applies
[G-07](guests-and-networks.md#g-07) (visible queues; skill mix and lift type set actual throughput; the
disruption is toggleable), [AUD-21](guests-and-networks.md#aud-21) (scale evidence from the first lift
work), [G-17](guests-and-networks.md#g-17) (camera, rendering and speed never change it) and the
construction lifecycle of [construction transactions](construction-transactions.md#lifecycle). Every
number in the lift content is a placeholder tunable; nothing here is human-playtested. Strong wind
slows and stops lifts ([below](#wind), #1864); breakdowns and repair are the open part of #1864; [guests](guests.md) are #1745's; staff are #1750's; lift construction is the
[lift tool](lift-tool.md)'s (#1741).

**A lift is a machine with a queue at its bottom station: carriers pass the loading point at a fixed
interval, each offers its seats to the front of the queue, and a rider takes a seat when its skill's
loading share has added up to a whole seat.** Code: `Source/Kestrel/Lifts/` (`KestrelLifts.h` is the API).

## The machine

A `LiftType` definition (schema 6, [content definitions](../validation/content-definitions.md#lifttype))
describes the machine. In integers only:

| quantity | rule |
|---|---|
| carrier interval | `CarrierSpacing / RopeSpeed`, rounded once to whole milliseconds |
| carriers in a time | `(phase + time) / interval`; the remainder is the phase from then on |
| seats per carrier | `CarrierCapacity`, offered to the front of the queue in turn: to whoever joined before the carrier passes |
| a seat taken | the lift's load credit gains the front rider's loading share (`BeginnerLoading`, `IntermediateLoading`, `ExpertLoading`, percent); at 100 the rider boards and 100 is spent, below it the seat leaves empty |
| ride time | `ceil(LengthMetres / RopeSpeed) + UnloadSeconds` from the carrier's pass until the rider is clear of the top station |
| power | `PowerKilowatts`, published as `PowerWatts` and shown in the lift panel; the energy cost is its own field, not derived from it |
| capacity | `CarrierCapacity x 3600 / interval` riders an hour; `RatedCapacity` is the catalogue figure the machine must deliver within 5 % |

**Lifts and guests go by the seconds, also inside a clock tick (#2191).** A guest who walks up to an empty
lift has the next carrier (owner, 2026-12-23: "guests shouldn't wait for nothing"). Until then a tick loaded
its carriers from the queue as it stood when the tick began, and whoever joined inside it watched up to a minute
of them go by empty, half a minute on average. Now the lifts' listener only opens the tick; the
guests' listener runs the lifts on second by second (`Lifts::RunTo`), lets the guests act who act in that second, and
ends the tick (`Lifts::FinishTick`), also in a world without guests. In one second the carriers that pass
up to it come first, then the guests in the order of their IDs: who joins in second *s* has the
first carrier after *s*, behind everybody who joined before, and sees the queue, its wait and the posted average
as they are then. A ride shorter than what is left of the tick ends inside it, and the guest acts on. Running to a
second and on from there gives the same as running through at once, so neither the length of a tick nor
the player's speed is part of the result ([G-17](guests-and-networks.md#g-17)). A lift with a queue
carries what it did before; only an empty one takes riders on carriers that used to leave without them.
`KestrelGuests.AGuestHasTheFirstCarrierAfterItsSecondBehindThoseWhoCameBefore` checks every boarding of four mornings against
a queue worked out from the seconds the guests joined in.

A queue of beginners with a 60 % share fills three seats in five. A mixed queue's throughput is about
the machine's capacity divided by the seats its riders need (`share_s / loading_s`, summed): an
estimate, because the credit a rider leaves over passes to the next one, so the order of skills in
the queue moves the result slightly (alternating 60 % and 85 % riders use 1.43 seats each, not 1.42). The loading
shares are G-07's disruption: `Kestrel.SetLiftLoadingDisruption` switches it off, and then every rider
takes the seat offered. On is the designed default. The deterministic credit replaces a random draw per
seat, so a test measures the exact rate and two runs never differ; whether that feels right is a
playtest question.

## Gates

A lift runs when every gate is open. The first shut one, in this order, is its `Cause`:

| cause | gate |
|---|---|
| `UnknownType` | its `LiftType` is in the world's pinned content |
| `NotInNetwork` | its segment is a lift segment of the [piste network](piste-network.md) |
| `LineRebound` | its line still names the construction object it was registered with, or names none (a line with no construction binding leaves the lift on its own registered object). A line rebound to another object stops the lift; restoring the binding resumes it, and to use the new object, remove the lift once it is empty and register it again with that object |
| `NotBuilt` | its construction object exists |
| `UnderConstruction` | the object is not red |
| `TestRun` | the object is not yellow. A yellow lift is in state `TestRun`: no public riders, nobody may join, no running cost (the test run's cost is the construction test expense) |
| `TemporaryClosure` | the object has no daily, weather or safety closure |
| `NoOperators` | the staffing policy is satisfied |
| `OutOfSeason`, `AfterHours` | the clock is in the operating day of the ski season |
| `Wind` | the gusts across its line are below the type's `WindStopKmh` ([wind](#wind)) |

**Operator coverage (#1750).** A new game hires one operator per eligible lift automatically.
A lift qualifies when its machine resolves, its line matches the construction record and the
record is green with no temporary closure. Testing a line pays only the construction test fee.
Permission to open a record does not guarantee public service. The resort fills its pool up to
the hiring limit, in ascending segment ID order. A closure or removal frees the slot immediately.
A reopened line competes in the same order. No individual roster work is required.

Select a lift and choose **Show details** to see its assignment, the resort's hiring limit,
the number hired and on duty, and the hourly wage. **-** or Page Down lowers the limit by one,
starting from the number hired when automatic. **+** or Page Up raises it by one. **As many as needed** or Home returns
to automatic hiring. They apply to the whole resort while lift details have focus.

The limit applies resort-wide. Zero suspends service and the maximum (4,096) restores automatic
hiring. When coverage is lost, the lift refuses new riders immediately. At the next simulated
tick the queue returns to the bottom and riders on the line are handed back at the top, just
as for other hard stops. Changing a policy while paused moves no riders and spends no money.
Only the explicit test command selects `FixtureSatisfied`. It warns, bypasses the operator
gate and supplies no paid workers. Clearing it restores the saved hiring limit.

A contract reserves a slot outside opening hours. Pay accrues only during public operation,
including the time to finish the closing queue. Each operator earns the pinned economy model's
`OperatorHourlyWage` (initial tuning of 5 whole units per hour). The resort carries the remainder
of minor-unit seconds divided by 3,600 across shifts, removals and saves. Each tick posts whole
minor units to [Wages](ledger.md#time) separately from the machine costs. A refusal keeps the
debt until a successful retry, even after the last lift is gone. Rate and priority are tuning
assumptions for EXP-07 and EXP-14, subject to owner playtesting.

**The end of the day.** After the operating day the queue closes to newcomers and the lift, in state
`Closing`, serves the riders already in it, then stops once its line is empty. It costs its running
cost until its last rider is off. The season's end is not such a day: at its midnight, as at any other
shut gate, the lift turns its queue away and unloads its line at once. Operating hours need not lie on
the tick grid: a tick is run in parts at the opening, the closing and midnight, and the lift wakes for
the tick that holds its opening.

## Wind

**Strong wind slows a lift, then stops it, and it starts again by itself** (owner, 2026-12-25, #1864). It makes an open
ridge a risk to build on; there is nothing to click during the day. Code: `KestrelLiftWind.h`.

| question | rule |
|---|---|
| which wind | the day's strongest gust from the game's weather (`Climate::SampleLocal`), at the ground every 100 m along the line: more of it higher up, on a ridge and on a slope that faces the wind. The most exposed place decides for the whole lift |
| which direction | wind from the side counts in full, wind along the line half |
| when | gusts change every ten minutes. They grow to one peak at some hour of the day and drop again, down to about half (`LiftWind::GustShare`). The hour follows from the day's weather, with no random draw |
| slower | from `WindSlowKmh` the lift runs at `WindSlowPercent` of its speed. Whoever is on it keeps their place, and the rest of the ride takes longer |
| stopped | from `WindStopKmh` nobody boards, and the queue is turned away as at any shut gate. The riders on the line are brought to the top (state `Closing`), then the lift stands still (`Stopped`) and costs nothing |
| again | the lift goes by the strongest gust of the last hour, so a stop lasts an hour at least and does not flicker |

First guesses, fields of the lift type: chairlifts slow at 50 km/h and stop at 65; T-bars at 65 and 80; rope tows at 75
and 95, because their riders stand on the ground. All run at half speed when slowed.

The wind is worked out from the day's weather and the time, never stored: a save made during a stop goes on the same, and
neither speed nor tick length changes it. Trees give no shelter, because the wind field does not know them. The game's
daily forecast does not name the wind, so the guests expected tomorrow do not count on a stop.

**While placing** a lift the tool says on about how many days a winter the wind would stop it. It counts them in 40
winters drawn from the same climate, not in the player's own weather to come (`LiftWind::EstimateStopDays`).
`KestrelLiftWind.ARidgeLosesDaysAShelteredTowDoesNotAndTheEstimateSaysSo` holds that number against 60 other winters and
prints this table: days a winter with a stop, in the start valley's season of 15 December to 15 April (measured 2026-12-26).

| line | type | average of 60 winters | calmest to windiest winter | days slower |
|---|---|---|---|---|
| first slope | rope tow | 0.0 | 0 to 0 | 0.3 |
| first slope | T-bar | 0.1 | 0 to 1 | 1.2 |
| first slope | single chairlift | 1.2 | 0 to 5 | 6.6 |
| open ridge, 2071 m | rope tow | 0.6 | 0 to 5 | 3.6 |
| open ridge, 2071 m | T-bar | 2.6 | 0 to 9 | 6.8 |
| open ridge, 2071 m | single chairlift | 6.8 | 2 to 14 | 14.3 |

The tool names the windiest of its winters too when that is three days or more above the average. A stop is one message
in the feed; running slower is none, only a line in the lift's panel.

## Riders

A rider is an ID, a skill and a time: when it joined (in the queue) or when it arrives at the top
(on the line). Queues and lines are FIFO. `Lifts::JoinAt(scene, lift, rider, skill, at)` is the seam
[guests](guests.md) join through, at their decision second, the one the lifts have run to; it is refused, with
the cause, unless the lift is `Running` at that second. A rider whose ID has `Lifts::kGuestRiderBit` set is a guest: the lift hands it
back (`KestrelLiftsComponent::GuestHandoffs`) when it is clear of the top station, or at the bottom when a
shut gate turns its queue away; riders put off a stopped line are handed back at the top at once. The hand-off names the
second the guest got on, where its wait ended. The
guests' clock listener takes every hand-off at the second it is made, so the buffer is
neither saved nor digested. `HandoffKind::Fell` is reserved for #2015.

In tests and fixtures, `Kestrel.Test.SetLiftDemand` drives a lift's queue without guests: riders an hour, and the
beginner and intermediate shares (experts are the rest). Owed fractions of a rider carry over, so
the demand never drifts. Each tick's riders join at its start, beginners first.

## Costs

A running or closing lift accrues `EnergyCostPerHour` and `MaintenanceCostPerHour` per second of
operation, whether or not anyone rides ([D-18](economy.md#d-18): closing idle lifts or setting hours is the
player's lever); whole minor units post every tick to the resort book as `Energy` and `Maintenance` expense
([ledger](ledger.md#rules)), in the tick's month. The part below one minor unit carries over per lift,
so an hour posts exactly the hourly rate. A refused posting stays owed (`UnpostedCost` in the policy
view), is logged once and retried every tick.

## Commands

| command | payload | does |
|---|---|---|
| `Kestrel.RegisterLift` | segment, `LiftType` handle, construction object, length and rise in metres | registers a lift for operation. Refused for a type not in the content or not researched (the [research](research.md) reason), a segment that is not a lift segment, a missing construction object or one that is not a lift-kind [construction record](construction-transactions.md#records), a type other than the record's, a length or rise more than 1 m from the record's line on the ground, or a record another lift already runs on (#1990), a length outside 1 to 20 000 m, a rise above the length, or a segment already registered |
| `Kestrel.RemoveLift` | lift | refused while riders queue or ride |
| `Kestrel.SetLiftLoadingDisruption` | 1 or 0 | G-07's toggle |
| `Kestrel.SetOperatorLimit` | unsigned limit, 0 to 4,096 | set resort-wide coverage |
| `Kestrel.Test.SatisfyLiftStaffing` | 1 or 0 | test-only staffing policy |
| `Kestrel.Test.SetLiftDemand` | lift, riders an hour, beginner and intermediate percent | the test rider source |

The [lift tool](lift-tool.md)'s `Kestrel.BuildLift` (#1741) registers the lift in the same command that
builds its construction record and its stations and segment in the network. A test or fixture may still
place the record, bind its own network line and register the lift with these commands.

## State views

`Kestrel.Lifts`, one row per lift by ID: `LiftId`, `TypeKey`, `ConstructionObject`, `Built` (1 when the
object exists) and `BuiltAt`,
`Kind` (0 surface, 1 aerial), `State` (`Running`, `Closing`, `TestRun`, `Stopped`), `Cause`,
`RatedPerHour`, `ActualPerHour` (boarded in the whole-minute buckets of the last 60 minutes: exact on
the 60 s grid; at a sub-minute instant the oldest bucket counts whole), `QueueLength`, `QueueBeginners`, `QueueIntermediates` (the rest are experts),
`WaitSeconds` (0 unless the lift is running or closing; then an estimate for a rider joining now, or while closing for the last rider in the
queue: the next carrier, then the seats the queue ahead needs at its loading shares; the joining rider's own missed seats and the lift's loading credit are not
counted), `OnLine`,
`LengthMetres`, `RiseMetres`, `RideSeconds`, and today's `BoardedToday`, `TurnedAwayToday`,
`SeatsOfferedToday`, `SeatsMissedToday`, `AverageWaitSecondsToday` and `CostToday`, with `CostPerHour` and
`PowerWatts`, `Staff` (0 or 1 assigned) and `GuestsADay` ([about how many guests](guests.md#lifts) it keeps moving in a day without a long queue, #2293),
and `WindKmh`, the last hour's strongest gust across the line while that slows or stops the lift (else 0).
`Kestrel.LiftPolicy` publishes `Staffing`, `OperatorLimit`, `Hired`, `OnDuty` (currently paid),
`HourlyWage`, `UnpostedWages`, `LoadingDisruption` and `UnpostedCost` (machine costs only). The day's figures
reset at midnight. The [Guests overlay and the panel's queue section](guests.md#flow-overlay) (#1861) show the same figures.

The resort's panel in the HUD reads them: lifts running, riders an hour against capacity, and the longest
queue with its wait. The lift panel gives the queue's skill mix, the guests on their way, the cause in
words (at its limit, or the share of seats the less skilled riders in the queue miss when it is 5 % or
more, or getting shorter, each with the riders who joined and boarded in the last five minutes), whether it is the lift
that [holds everything up today](problems.md#the-lift-that-holds-everything-up), and what helps. Condition (#1864) remains unavailable.
The lift has no revenue line because passes are sold for the domain (#1751).

## Save and digest

Block format 4 stores the policies, wage remainder and unpaid wages, and per lift its speed in the wind, the second each
rider on its line got on (#1864), and the seat its front rider missed
(`FrontOfferedMs`, `FrontOfferedSeat`: when its carrier passed and which one it was), so that a loaded game shows that guest
by the mark ([at the lifts](guests.md#at-the-lifts)). Operator slots and counts
are rebuilt from the eligible lift IDs, policy and pinned definitions. Each lift keeps its demand, accumulators,
queue, line, remainders, today's figures and the last hour's boardings. A save from another format, or
one this module could not have written (out of order, a line not in arrival order, an accumulator or a speed out of
range, a skill outside the enum, a rise above the length), refuses the whole load with an error. The
[digest section](../validation/deterministic-core.md#the-state-digest) `Kestrel.Lifts` (added in digest version 13)
covers the same fields. `KestrelReplayTest`'s `Lifts` scenario replays lift commands to the same
digest at every speed, budget, camera and preset, and on the editor's fixed-step path.

## Operator controls in Play

To repeat the #1750 check, start a fresh KestrelStart in Release OloEditor, build a rope tow
from **Build → Lifts**, close the menu, press Escape to leave the tool and select the bottom
station on the map. Use Ctrl+T to pay for a test and Ctrl+G to open. Choose **Show details**.
Advance into service hours and pause. Use Page Down twice, Page Up and Home.

On 16 December 2026 both OpenGL and Vulkan started with one hire and nobody on duty before
opening hours. At 09:52 and 09:50 respectively the lift was running with one operator on duty
at 5 per hour. The input sequence applied limits 0, 1 and 4096 (automatic). The second Page Down
at zero submitted nothing. The lift stopped with the no-operator explanation at zero and ran
again at one. Page Down also submitted nothing in the summary, Build menu, Advance dialog,
Research panel, lift tool and piste name field. With the pointer over the world the page keys
also zoomed the camera, an input conflict still to fix.

The two command traces used world seed `5423832947860261937` and content
`kestrel-content-v1:42a031abd40dc37e`. Neither used fixture staffing. These runs had no guests.
The boarding refusal and recovery check with passengers is
`KestrelGuests.GuestsRideALiftTheLiftToolBuilt`.

The expanded panel previously covered the Build button. After moving the panel below the bar
and fitting the details into seven lines, the gap to the dock measured **5 px at 1280×720 and
8 px at 1920×1080** in all 216 live captures on a Windows RTX 4090. Measure the two facing
edges on the left of the dock in the runtime camera image. Each row covers both resolutions,
1× and 4× MSAA requests and nine settings per pair (native, then spatial and temporal requests
at Quality, Balanced, Performance and Ultra Performance). Values below are effective scene
samples and resolved techniques. The last column gives the largest absolute RGB channel
difference out of 255 in the translucent panel against native at the same sample setting,
at 720p and 1080p respectively.

| Backend and path | Play frames | Samples | Temporal request | Max difference |
| --- | --- | --- | --- | --- |
| OpenGL Forward | 16533–17684 | 1 | Temporal | 4 / 7 |
| OpenGL Forward+ | 21580–22481 | 1 | Temporal | 4 / 7 |
| OpenGL Deferred | 25453–26752 | 1, 4 | Temporal at 1×, spatial at 4× | 4 / 7 |
| Vulkan Forward | 8668–9873 | 1 | Spatial | 3 / 7 |
| Vulkan Forward+ | 13167–14114 | 1 | Spatial | 5 / 7 |
| Vulkan Deferred | 18273–19182 | 1, 4 | Spatial | 4 / 6 |

The MSAA control affects the deferred G-buffer. The editor reported temporal reconstruction
unavailable on Vulkan and after MSAA resolve. Both logs had zero errors and zero Vulkan
validation IDs. This checks technical behavior. The owner still needs to judge whether the
staffing controls and cost are understandable without coaching.

## Scale

The `kestrel.cp1.lifts` [headless fixture](../validation/headless-fixture.md#lift-fixture) runs 48
lifts of all four types at 110 % of their rated capacity with a mixed-skill queue for an operating
day. `KestrelLiftsScale` runs it in `Kestrel-Tests`; the CPU per simulated hour comes from OloServer.

## Open and not built

- The tunables: every `LiftType` number (G-07's rate is experimental), the deterministic credit as
  the loading model, the demand source's ordering, the disruption starting switched on (G-07 says
  only that it is toggleable), and a lift serving its last queue at running cost after closing time.
- The rest of G-07's disruption, decided by [D-19](guests-and-networks.md#d-19) and owed by #2015 after
  guests (#1745): falls on surface lifts only, a slow unload causing a brief rope stop, both rates
  EXP-05 tunables. A guest leaving a queue it already joined (reneging) is not built ([guests](guests.md#open-and-not-built)).
- Revenue per ride: passes are sold for the domain, not per lift ([economy](economy.md)).
