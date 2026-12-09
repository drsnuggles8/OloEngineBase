# KESTREL game UI: HUD, lift panel and notifications

Open `OloEditor/KestrelProject/Kestrel.oloproj` and enter Play. The UI runs on the engine's runtime UI
widgets ([ui-system.md](ui-system.md)); its widgets are authored in `Scenes/KestrelStart.olo` under the
`Kestrel HUD` canvas, and `Kestrel.UI.KestrelHud` fills them.

| Element | What it shows | Input |
| --- | --- | --- |
| HUD bar, top left | Date and time, weather, funds, guests, rating | Each indicator switches off with the `ShowDate` … `ShowRating` fields on the script |
| Speed controls, top right | Pause and speed levels 1–5, the active one underlined; the clock state in words and the key hint below them, on the same panel (`Speed 2`, `Paused`, `Stopped: <reason>`) | Click a button; Space pauses or resumes (at the speed that ran before the clock stopped, whoever stopped it); `-` and `=` (or keypad `-` `+`) step a running clock and do nothing while it is paused or stopped |
| Status feed, under the speed controls | Speed command refusals with their reason, and availability of lifts and notifications | Status rows are informational |
| Info panel, left | A placed building's name, built date and cost, with **Show details** for its footprint. Its operations and hours are unavailable while build mode only supplies placements | Click a placed building with no build tool selected. A click on bare ground, **x**, or Esc closes the panel |

Lifts, runs and guests will get the same panel as their simulation entities become available.

Status is never told by colour alone: every badge has a glyph and a text label, and the active speed is
underlined and named.

## The state seam

The UI reads one interface and sends one: `IResortStateView` (date, weather, money, guests, rating, speed,
stop reason, lifts, notifications) and `IResortCommands` (`RequestSpeed`). Nothing in the UI writes
simulation state; a speed button queues a request that the simulation applies on its own tick.
`NativeResort` is the adapter in `KestrelStart`. The native clock publishes before the HUD script
in the same simulation step, including the step that restores or stops the clock. The adapter reuses
column buffers and advances its revision when the visible state changes.

| Field | Source |
| --- | --- |
| Date and time | `Kestrel.Clock` columns `Year`, `Month`, `Day`, `SecondOfDay` |
| Speed and resume | `Kestrel.Clock` columns `Speed`, `Advancing`, `AdvanceSpeed`, `LastRunningSpeed`, `MaxSpeed`. Pause, resume and numbered buttons submit `Kestrel.SetSimulationSpeed`. The HUD surfaces refusals from both submission and the queued outcome. |
| Stop reason | `Kestrel.Clock` columns `StopReason` and `StopClass`, for a target stop or the class of event that interrupted the advance |
| Funds and placed buildings | Funds read Cash for resort 1, owner 1 from `Kestrel.LedgerBalances`. Placed buildings read the native `Kestrel.Buildings` view. |
| Weather, guests, rating | Unavailable until the climate (#1735), guest simulation (#1745) and reputation (#1860) supply the respective data |
| Lifts, notifications | Unavailable until native lift operation (#1743) and lift disruption alerts (#1864) supply the data |

`HudFormat` formats the displayed strings and `SpeedControl` converts input to commands. The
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
through Mono and compares the published building and cash with the native result.

## Style and layout

`KestrelStyle` holds every colour; the scene's widgets carry neutral colours and the script applies the
style at start, so #1929's theme asset can replace that one file. The style and the layout are a UX
experiment (AUD-14), not settled design. The canvas uses `ScaleWithScreenSize` at a 1280×720 reference, so
the HUD is 1.5× at 1080p and 2× at 1440p.

Today's widgets have no click event, visibility flag or pointer-over-UI query for scripts. `UiWidgets.cs`
works around each one; #1929 tracks the engine side.
