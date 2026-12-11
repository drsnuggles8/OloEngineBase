# KESTREL game UI: HUD, lift panel and notifications

Open `OloEditor/KestrelProject/Kestrel.oloproj` and enter Play. The UI runs on the engine's runtime UI
widgets ([ui-system.md](ui-system.md)); its widgets are authored in `Scenes/KestrelStart.olo` under the
`Kestrel HUD` canvas, and `Kestrel.UI.KestrelHud` fills them.

| Element | What it shows | Input |
| --- | --- | --- |
| HUD bar, top left | Date and time, weather, funds, guests, rating. A value the simulation has not published reads `unavailable` (`Funds unavailable`), never a default such as 0 | Each indicator switches off with the `ShowDate` … `ShowRating` fields on the script |
| Speed controls, top right | Pause and speed levels 1–5, the active one underlined; the clock state in words and the key hint below them, on the same panel (`Speed 2`, `Paused`, `Stopped: <reason>`) | Click a button; Space pauses or resumes (at the speed that ran before the clock stopped, whoever stopped it); `-` and `=` (or keypad `-` `+`) step a running clock and do nothing while it is paused or stopped |
| **Advance** button on the speed panel; its dialog left of the status feed | Advance to a target: **Next morning**, **In a week**, **Ski season opens** or **Chosen date** (with day, month and year steps), and the stop conditions as `[x]`/`[ ]` text, one per clock event class. Morning is when the lifts open. The chosen target is marked `>` in its text, and reopening keeps the ticked conditions. The status line names the plan, or why it cannot run | **Advance** opens and closes the dialog; **Go** sends one `Kestrel.AdvanceTo` at the maximum rate and closes it; **Cancel** or Esc closes it. The clock names the stop's cause (`Stopped: lifts closed`, `Stopped: target reached`) |
| Status feed, under the speed controls | Speed and advance refusals with the clock's reason (`Advance refused: …`), the lifts' operation (`Lifts 3 of 4 running, 2,140 riders/h of 2,860, longest queue 312 at T-bar 1002 (24 min)`) or that lifts are unavailable, and whether notifications are | Status rows are informational |
| Info panel, left | A placed building's name, lifecycle in words (`Closed`, `Test run`, `Open`, or `Closed for now: weather`), build date and cost, with **Show details** for its footprint. Operating hours are unavailable until buildings publish them | Click a placed building with no build tool selected. A click on bare ground, **x**, or Esc closes the panel |

Lifts, runs and guests will get the same panel as their simulation entities become available.

Status is never told by colour alone: every badge has a glyph and a text label, and the active speed is
underlined and named.

## The state seam

The UI reads one interface and sends one: `IResortStateView` (date, the clock's second and calendar,
weather, money, guests, rating, speed, stop reason, refusals, lifts, buildings, notifications) and
`IResortCommands` (`RequestSpeed`, `RequestAdvance`). Nothing in the UI writes
simulation state; a speed button queues a request that the simulation applies on its own tick.
`NativeResort` is the adapter in `KestrelStart`. The native clock publishes before the HUD script
in the same simulation step, including the step that restores or stops the clock. The adapter reuses
column buffers and advances its revision when the visible state changes.

| Field | Source |
| --- | --- |
| Date and time | `Kestrel.Clock` columns `Year`, `Month`, `Day`, `SecondOfDay` |
| Calendar | `Kestrel.Clock` columns `Now`, `StartYear`, `StartMonth`, `StartDay`, `LiftsOpenSecond`. `ResortCalendar` turns a simulated second into a date and back exactly as `Calendar::DateOf`/`SecondsOf` do, for build dates and advance targets |
| Advance | `Kestrel.Clock` column `DefaultStopMask` presets the stop conditions. **Go** submits `Kestrel.AdvanceTo` (target second, stop mask, speed 0). **Ski season opens** sends no date: it adds the clock's own `SkiSeasonOpen` event to the mask. The clock refuses a target that is not in the future; the HUD itself refuses a chosen date whose morning (lifts-open) has already passed, and says so |
| Speed and resume | `Kestrel.Clock` columns `Speed`, `Advancing`, `AdvanceSpeed`, `LastRunningSpeed`, `MaxSpeed`. Pause, resume and numbered buttons submit `Kestrel.SetSimulationSpeed`. The HUD surfaces refusals from both submission and the queued outcome. |
| Stop reason | `Kestrel.Clock` columns `StopReason` and `StopClass`, for a target stop or the class of event that interrupted the advance |
| Funds | Cash of the book `Kestrel.ConstructionSite` names (`ResortId`, `OwnerId`), from `Kestrel.LedgerBalances`. Read only while `Kestrel.LedgerPublish` holds one serial before and after the read; without a site row, a complete publish or that book, funds are unavailable |
| Placed buildings | `Kestrel.Buildings` columns `Id`, `DefinitionKey` (named from the content catalog), `Center`, `Size`, `Paid`, `Lifecycle`, `Closures`, `BuiltAt`. The build date is the native `BuiltAt` on the clock's calendar, so it survives a save and load |
| Weather | `Kestrel.Weather`: the day's precipitation kind, temperature and cloud, and tomorrow's forecast |
| Guests, rating | Unavailable until guest simulation (#1745) and reputation (#1860) supply the data |
| Lifts | `Kestrel.Lifts` ([operated lifts](../../OloEditor/KestrelProject/docs/gameplay/lifts.md), #1743): one row per lift with its state and cause, rated and actual riders an hour, queue, expected wait, seats missed today and running cost today. The services line in the feed says how many run, their riders against capacity and the longest queue with its wait; the lift panel names the cause in words. Condition (#1864) and staff (#1750) show as unavailable; there is no revenue line, since passes are sold for the domain, not per lift (#1751) |
| Notifications | Unavailable until lift disruption alerts (#1864) supply the data |

`HudFormat` formats the displayed strings, `SpeedControl` converts speed input to commands and
`AdvanceDialog` turns the dialog's state into one advance request. The
native-module tests run the HUD against the real clock and Mono. The separate `KestrelHudSeam.*`
suite exercises the presenters and controls using a fixture.

```powershell
$env:OLO_KESTREL_HUD_SEAM = 1
build-cached\OloEngine\tests\Debug\OloEngine-Tests.exe --gtest_filter=KestrelHudSeam.*
build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelHudScript.*
```

It needs `Kestrel-Scripting.dll` built (`OloProjectScripts`) and runs alone in its process, like the other
managed checks.

`KestrelMoney.FormatMoney` formats ledger hundredths as whole currency units for funds and prices.
For example, the ledger balance 975,000 displays as `Funds 9,750`. The build tool and building
information panel use the same formatter.

`KestrelBuildMode.*` with `OLO_KESTREL_BUILD_MODE=1` covers catalog reload, key selection and the
engine's build-history interface. `KestrelConstructionScript.*` submits an actual placement
through Mono and compares the HUD's funds, building lifecycle and build date with the native result.

`KestrelHudScript.TheAdvanceDialogStopsWhereTheHeadlessClockStopsAtEverySpeed` drives the dialog
through Mono, checks the one command it sends, and replays it headless at every speed; the fixture
replays the same bytes in OloServer ([headless-fixture.md](../../OloEditor/KestrelProject/docs/validation/headless-fixture.md)).

## Style and layout

`KestrelStyle` holds every colour; the scene's widgets carry neutral colours and the script applies the
style at start, so #1929's theme asset can replace that one file. The style and the layout are a UX
experiment (AUD-14), not settled design. The canvas uses `ScaleWithScreenSize` at a 1280×720 reference, so
the HUD is 1.5× at 1080p and 2× at 1440p.

Today's widgets have no click event, visibility flag or pointer-over-UI query for scripts. `UiWidgets.cs`
works around each one; #1929 tracks the engine side.
