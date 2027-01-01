# Simulation clock and calendar

Status: implemented by [#1842](https://github.com/drsnuggles8/OloEngineBase/issues/1842) in the native game module (`OloEditor/KestrelProject/Source/Kestrel/Time/`). This is a technical contract, not a design decision. It implements [T-01](../gameplay/time-and-history.md#t-01), [T-04](../gameplay/time-and-history.md#t-04), [T-10](../gameplay/time-and-history.md#t-10), [T-11](../gameplay/time-and-history.md#t-11) and [AUD-02](../gameplay/time-and-history.md#aud-02) under [G-17](../gameplay/guests-and-networks.md#g-17). Every number below is a tunable default ([EXP-01](../OPEN_QUESTIONS.md)), not a pacing decision.

**Simulated time is KESTREL's own: a whole number of seconds since the world's start date, moved only by `Clock::Advance`. The engine's frame rate and fixed physics step decide how often the clock is asked to move, never what happens at a simulated instant.**

## The tick model

- **Every instant the simulation stops at lies on the tick grid**: multiples of `TickSeconds` (default 60 s) from 00:00 on the start date. The tick divides a day, so every midnight is on the grid.
- **One engine step of the `Kestrel.Clock` system** turns the step's engine time into simulated time (the fixed step in the editor, the runtime and the headless server, `Scene::OnUpdateRuntimeFixed`; the timestep the caller passes when it drives `Scene::OnUpdateRuntime` itself, as the tests do): those seconds times the speed's rate are owed; whole ticks of what is owed are advanced. The engine supplies the step and nothing else (T-11). The fractional tick still owed is kept for the next step and for presentation.
- **Moving from one instant to the next** accrues the time spent in each operating phase exactly, runs per-tick work for the ticks that need it, then delivers every event that came due. An event is delivered at the first instant at or after its due second.
- **The world's first instant is delivered too**: the boundaries that fall on second 0 (`Day`, and `Month`, `Season`, `Year` and `SkiSeasonOpen` when the start date begins them), so a world that starts inside the ski season opens it.
- **Delivery order is canonical**: by due second; at one due second the calendar's events first (`MonthEnd`, `Year`, `Season`, `Month`, `Day`, `SkiSeasonClose`, `SkiSeasonOpen`, `LiftsOpen`, `LiftsClose`), then queued events by sequence number. `MonthEnd` closes the outgoing month at the first midnight of the incoming month. It never fires at second zero. A handler may queue more events, including for the current instant. A handler that keeps doing so is a bug: past 4 194 304 deliveries at one instant (counted in the state, however many calls land on it) the clock logs it once and the rest wait for the next instant.
- **How far one call advances never changes the outcome.** The state at instant T is a function of the start state and of what was done at the instants before T. A speed, a frame's length, a pause or a saturated budget changes only how many instants one call covers.
- **Event-driven advance.** When no per-tick work is due, the clock jumps straight to the next instant where something happens (a calendar boundary, a queued event, the target). `ElementaryTicks` forces the step-by-step reference instead; tests prove the two agree at matched instants.

A simulation system joins through `Clock::ListenerRegistry` (`KestrelClockSystem.h`). Each named
listener declares its scheduler writes and RNG domains. The composite dispatches events and due ticks
in registry order and uses the earliest next elementary tick among its listeners. The ledger consumes `MonthEnd` before weather consumes `Day`, and the guests tick after the lifts: the lifts' listener opens its tick, and the guests' runs it through second by second and ends it, so the two meet in the order of the seconds ([the machine](../gameplay/lifts.md#the-machine)). The [ski patrol](../gameplay/patrol.md) and the [ski school](../gameplay/ski-school.md) tick after the guests, so a crash is answered and a lesson posted in the tick they happen in. At midnight the guests close the [reputation](../gameplay/reputation.md)'s day once whatever is due by then has happened, before they reset theirs and the patrol after them resets its own; the reputation has no listener. A system needing per-tick work declares `NextTick` and `Tick`. An event the tick
queues for the current instant (an alert) is delivered when the tick ends. Gameplay state advances
in simulated time. The clock jumps over every tick no listener needs.

The [snowpack](../gameplay/snowpack.md) consumes completed hours in the last tick
of each hour. It integrates the last hour of the outgoing day before the next
`Day` event updates the weather.

The ledger closes the outgoing month before the boundary's events are delivered. If posting
depreciation fails, the clock pauses at the boundary with the events still pending. Presentation
keeps the previous date and weather, and construction payments wait for the ledger. Resuming time
retries the pending boundary. A persistent failure leaves the simulation paused.

## The calendar

One continuous proleptic Gregorian calendar, from the start date onward, with no player-selectable compression (T-10, AUD-02).

| field | default | meaning |
|---|---|---|
| start date | 1950-01-01 | simulated second 0 is 00:00 on it |
| `TickSeconds` | 60 | the grid; must divide 86 400 |
| ski season | December 15 to April 15 | first day of the season, and first day after it; may wrap the new year |
| operating day | 08:30 to 16:30 | lifts open and close on every ski-season day |

Every simulated second is in exactly one **operating phase**: `LiftsOpen` (ski season, within the operating day), `Night` (ski season, outside it) or `OffSeason`. The **season** is meteorological for the Northern hemisphere (winter = December to February). Opening monthly work uses `Month`, the ledger charges depreciation and closes the outgoing month on `MonthEnd`, and a system that grooms at night handles `LiftsClose`.

The calendar fields are rules: they are in the state digest and in every save. An unusable calendar (a date that does not exist, a tick that does not divide a day, lifts that open at midnight) stops the clock with one error in the log rather than running on a guess. So does a tick changed during play that leaves the current second off the new grid.

### The start of a world

`Scenes/KestrelStart.olo` authors the day a new game starts: 1 November 1950 ([D-25](../gameplay/time-and-history.md#d-25)), 44 days before the lifts can open, on the snow of a [simulated October](../gameplay/snowpack.md#before-the-first-day). A world without an authored clock keeps the default above, so a synthetic fixture or test scene is unaffected.

`NewWorld` can start a scene on another day. Its parameters are a fixture's `data`, or what the playtest launcher passes with the scene:

| parameter | range | meaning |
|---|---|---|
| `clock_start_month`, `clock_start_year` | 1 to 12, 1900 to 2100 | replace the authored month and year; the day stays |
| `snow_from_month` | 0 to 12 | replaces the authored `SnowFromMonth`: 0 for bare ground, or the month whose first the snow is simulated from |

`World::MidwinterStart()` is 1 January 1950 with the snow since October: the First Descent lab and the start view of the launcher's benchmark. The fixtures on the start scene state 1 January and bare ground, as they have played since they were written. Both parameters apply only to a clock that has not started. A save carries its own calendar, so a game begun in January goes on from January.

## Speeds

Pause and five speeds (T-01). A speed is a rate of simulated seconds per real second and nothing else (T-04):

Below speed 1 stands the **watch speed** (#2182, owner decision of 2026-12-22): one simulated second per real second,
to look at people and lifts. `Clock::kWatchSpeed` (6) is its ID in the speed command, the view and the save; its rate is
no tunable. A player's speed only: an advance and a replay's drive run at 1 to 5. The clock still ticks once a minute;
between ticks people and lifts are shown from [a look ahead](../gameplay/guests.md#at-the-watch-speed). Numbers and the
clock on screen are those of the last whole minute.

The numbered speeds:

| speed | rate | one operating day (8 h) | one year |
|---|---|---|---|
| 1 | 10 | 48 min | 876 h |
| 2 | 30 | 16 min | 292 h |
| 3 | 60 | 8 min | 146 h |
| 4 | 600 | 48 s | 14.6 h |
| 5 | 3 600 | 8 s | 2.4 h |

Rates of 1 and 3 by the owner on 2026-12-25, after a playtest in which speed 1 ran at 60 ("The difference between watch
speed and 1 is massive"); 2, 4 and 5 are first guesses ([#2283](https://github.com/drsnuggles8/OloEngineBase/issues/2283)).
A longer way is what an advance is for. At speed 1 a tick takes six real seconds, so what the game shows only at the end of a tick can
wait that long: numbers and the clock. People do not: they are shown from the [look ahead](../gameplay/guests.md#at-the-watch-speed)
at speed 1 too.

The rates, the start speed, the tick and the step budgets are developer configuration on `KestrelClockComponent` (T-10). The player chooses only a speed, with the command `Kestrel.SetSimulationSpeed` (`Speed` 0 to 5, or 6 to watch; `StopMask`, [the season's end](#the-seasons-end)). `Borrowed` 1 in it is picture mode's: the mountain runs at that speed for a while, and the speed a pause resumes at stays the player's. One real hour per simulated year ([T-02](../gameplay/time-and-history.md#t-02)) remains a playtest hypothesis, not a pacing decision. What is measured is throughput: with 20 000 synthetic agents waking every 1 to 31 minutes, the clock and its scheduler sustained about 300 000 simulated seconds per real second (Release, i7-14700KF, 2026-12-06, [#1960](https://github.com/drsnuggles8/OloEngineBase/pull/1960)). One hour per year needs 8 760. That figure is the scheduler alone: the systems that will run on it (skiers, lifts) are not in it.

**In a pause the weather's picture stands still** (owner decision of 2026-12-25, #2281): clouds, their shadows, drifting
fog, snowfall, the snow cover, trees and water. The clock's presentation says so with `Scene::SetWeatherPaused`. Flakes hang in the air and
go along with the camera, which passes them at 3 m/s at most and never so that they climb the picture (#2308); where the view leads into other weather, it is there at once. An advance is no
pause.

**Which frames are slow.** `KESTREL.exe --playtest-frame-trace=<file>` writes one CSV row for each frame: the speed state (a
pause carries the speed it was entered from), the frame time, the steps it ran to catch up, the looks ahead, and every
processor scope and graphics pass from 0.05 ms. `--playtest-speed-tour=<seconds>` plays the comparison by itself and
quits: the newest save, or a new game, at the watch speed, at 10 and 60 simulated seconds a second (where a speed has that rate) and in a pause of each, near and far, on the day it
finds and on a day with snowfall. Frame times are timings: read them from a quiet computer only.

## Advance to a target

`Kestrel.AdvanceTo` (`Target`, `StopMask`, `Speed`) runs until the first instant at or after `Target` (0 = no date), or until an event whose class is in `StopMask` is delivered, then pauses and reports why. `Speed` 0 runs as fast as the step budgets allow. A stop happens after the whole instant is delivered, so stopping and resuming is the same as never stopping.

- Stop conditions are event classes (`ClockEventBit`): any calendar boundary, `Scheduled` events and `Alert`. An alert is an event a system raises with `Clock::RaiseAlert(state, code)`; its code reaches the report.
- The default is `kDefaultStopMask`: an alert, the ski season opening, and the ski season closing. It is a tunable (`DefaultStopMask`). The HUD takes from it what its panel shows (#2288): something serious, money below an amount, the end of a month.
- While an advance runs, the state view's `AdvanceSpeed` is the speed it runs at; `Speed` stays the player's own, which an advance that ends sets to 0 (paused).
- `LastRunningSpeed` tracks the last numbered speed used by ordinary play or an advance. A pause or maximum-rate advance leaves it alone. The HUD uses it to resume, and `MaxSpeed` sets the number of available speed buttons.
- The report (`KestrelClockPacing::LastStop`, and the `Kestrel.Clock` state view) contains the stop instant and its reason: `Target`, `Event` (with the event's class, code and due second) or `Cancelled` (the player chose a speed while it ran). A new advance or a speed choice outside an advance clears the previous report.

Some targets of the panel are more than one command. **Start of the season** goes to the season's opening, which is at
midnight, and from there to the first morning. **First piste opens** stops on every morning of the season until a piste the
player has opened [has enough snow](../gameplay/snowpack.md#runs-need-snow), and at once when a run gets it during the
day: the snow raises an alert (`Snow::kFirstRunOpenAlertCode`) when no other run is open. The dialog sends the next command when the
clock stops for the event it asked for (`AdvanceDialog.Follow`); any other stop, or the player's pause, ends the way
there. The clock knows neither the money nor the list of problems. An advance that watches one of them, or goes **until I have** an
amount, therefore goes from evening to evening (18:00, `AdvanceDialog.EveningSecond`) and looks at both there: the same evening ends it at every
speed. A problem counts when it is serious and was not there at the start, funds when they fall below the amount, not when they started below it.
**Until I have** ends with the season at the latest. Before a season the panel offers its opening first, and a new game's [goals](../experience/advisors-and-onboarding.md#the-goals-of-a-new-game) say what to build until then.
`KestrelNovemberStart.WhatIsBuiltInNovemberIsOpenOnTheOpeningDayAFewSecondsLater` measures how long that takes.

## The season's end

When the last skiing day is over, at the midnight of `SkiSeasonClose`, the player's clock stops once and the HUD shows how the season went ([D-38](../gameplay/time-and-history.md#d-38), #2179). A speed command says so itself: `StopMask` may name `SkiSeasonClose` (`Clock::kSpeedStops`) and nothing else. The HUD and a new game always name it; a lab, a fixture or a trace that does not runs on, and so does a clock a host drives. An advance of the HUD names the event when its way crosses it. A stop happens after the instant is delivered, so the clock goes on from there and does not stop again.

`SeasonEnd::Summarize` reads what the game keeps anyway, so nothing about the page is saved: guests, income, costs and the best and the worst day from the business days, interest from the ledger's months, the rating before the season and at its end from the rated days, and what was built since the season before ended from the construction records that still stand. A new resort has no rating on its first opening day; the page then names the first one the season brought. `Kestrel.SeasonSummary` publishes it in one row, from the end of a season until the next one ends. A save of a build that kept fewer days can hold only a part of the season: every total is then of that part, and the page says how many days it is of. The state digest holds the newest 400 business days and 60 rated days, however many are kept.

**What the months until the next season cost** is part of it. Lifts, patrol and ski school cost nothing outside the season, so that is what loans take: `Economy::LoanPaymentsUntil` runs the month closes ahead, until 1 November and until the next opening. The page shows the money there is, the loan until the opening and what is left. Snow guns and groomers work whenever the weather lets them, and have a line there if there are any.

Two ways lead on (`AdvanceDialog.Go`). **1 November** is one target, the morning a new game starts on. **The first snow** goes to 1 October and from there from morning to morning until it snows in the valley (`Kestrel.Weather`, `Kind`), or until the next season opens. Both watch what the Advance panel watches, over the summer on one evening a week. `KestrelSeasonEnd` plays two winters and checks the page against the ledger, and both ways in a loaded game.

## Achieved rate and saturation

Each engine step is bounded by `MaxInstantsPerStep` (default 4 096) and `StepBudgetMicroseconds` of wall-clock time (default 8 000; 0 = none; none either in a host that steps time itself, a [film](../../../../docs/guides/play-and-film.md)). The clock reports the simulated seconds it achieved per real second, over windows of one real second of fed time, beside the rate asked (`TargetRate`, `AchievedRate`, `Saturated` in the state view).

**When a budget stops a step short at a speed, the clock is saturated:** it reports the achieved rate, logs `The simulation is saturated at speed N: R simulated seconds per real second achieved of the T asked` when saturation starts (and every ten seconds while it lasts), and lets go of the real time it could not keep up with. It never skips an instant or an event: everything is delivered, later in real time. An advance at `Speed` 0 always spends its budget; that is its speed, and it is reported but not logged as saturation.

## Replays and the drive

A host can drive the clock (#1849): `KestrelClockRate::DriveLimit` caps simulated time at one
instant, and `DrivePace` runs it at the world's own pacing, as fast as the step guards allow, or at
one speed (`DriveLevel`), whatever the world's speed is. A trace replay caps the clock at every
checkpoint and command instant (D-4: checkpoints are keyed by simulated time). The fixture runner
caps it only at the next fixture command's instant: a trace it records takes its periodic
checkpoints at the end of the first step that reaches or passes each simulated day, wherever that
step stopped, so a fixture's checkpoint instants depend on its pacing, while a replay of them does
not. A cap off the tick grid is floored onto the grid, so the clock never passes it; a fixture
command at such an instant is reported as reached late. A
driven clock still honours what changes state at an instant: an advance's target and stop
conditions end it there, and a month close that failed stays stuck until the next speed command,
as it did when recorded. It ignores only how fast the world got there, which the step budget, the
speed and the frame rate decide and the digest does not see. The foundation invariance suite
replays one trace at every speed and with step budgets of 0, 1 and 8 000 µs to the same digest at
every checkpoint ([deterministic-core.md](deterministic-core.md#command-traces-and-the-foundation-invariance-suite)).
The fixture runner and every report record the pacing configuration (`runs[].pacing`).

## Presentation

`Kestrel.ClockPresentation` publishes the `Kestrel.Clock` state view (one row with date, phase, speed, advance, last stop and rates, plus the ski season's first and last days and the calendar's origin `StartYear`, `StartMonth`, `StartDay` and `LiftsOpenSecond`, so a reader converts any simulated second to a date and back) before scripts read it in the same step. The HUD's advance dialog uses it to build `Kestrel.AdvanceTo` targets: the next morning or a chosen date (each at lifts-open), the ski season's opening event, the first piste with enough snow, or an amount of money ([kestrel-game-ui.md](../../../../docs/guides/kestrel-game-ui.md)). If the calendar becomes unusable, it publishes zero rows. When `DriveTimeOfDay` is set, it writes the time of day and day of year into the scene's first enabled `TimeOfDayComponent` and pauses that component's own clock. Turning `DriveTimeOfDay` off hands it back. The sun shows the calendar's own hour at every numbered speed, night included (D-13), and includes the part of a tick owed but still waiting to run, so it moves smoothly between ticks. An advance as fast as possible runs whole days in one frame, so there the sun runs through day and night at six game hours per real second instead, and afterwards catches up with the calendar's hour, always forward, at least six game hours per real second and twice the clock's own rate. The day of year it writes is the one that goes with the shown hour, so a catch-up crosses midnight like a running clock and meets the calendar's date when the sun does. The engine paints the sky again when it has changed visibly and blends its ambient light between keyframe bakes, so day and night pass without lighting steps at any speed ([time-of-day sky](../../../../docs/guides/time-of-day-sky.md)). The scene's rebake quantum is 10 game minutes. Nothing the presentation writes is read by the simulation.

## Saving and the digest

- **Authoritative state** (`ClockState`): the current second, how far the calendar has been delivered (and whether its first instant has), the deliveries at the current instant, the event queue and its next sequence number, the seconds accrued per phase, and the count of events delivered per class (the operating history). It is saved, restored and covered by the [state digest](deterministic-core.md#the-state-digest) section `Kestrel.Clock`.
- **Pacing** (`KestrelClockPacing`): the speed, the simulated time owed (real time × the speed's rate, less than one tick), an advance in progress and the last stop. Saved, so a game resumes as it was left, but not digested, because none of it changes what happens at an instant.
- The rate report is diagnostic: neither saved nor digested.
- The save block is version 2 and includes the last numbered running speed. Use the originating build to load a version 1 prototype checkpoint. A load refuses an unusable calendar, a current second off its grid, a calendar cursor past the clock, an event queue out of heap order or with a calendar class, and out-of-range pacing.

## Not in this contract

Off-season presentation and acceleration stay open (AUD-02); the clock processes the off-season's consequences either way. Climate and weather are #1735, command traces and replay #1849, and the HUD that shows speeds and stop reasons #1753.

## Evidence

`Kestrel-Tests`: `KestrelCalendar.*` (dates against a day-by-day walk from 1950 to 2100, accruals against per-second sampling), `KestrelClock.*` (event-driven against step-by-step at matched instants over a year, chunking invariance, stop conditions, saturation), `KestrelClockScene.*` (speed and frame-rate invariance of the full state and the digest, stop reasons, saturation log, save round trip, editor Play copy against the server's scene load, the sun) and `KestrelClockCost.*` (20 000 scheduled agents; timings with `OLO_KESTREL_CLOCK_COST=1` on a Release build).
