# KESTREL game UI: HUD, lift panel and notifications

Open `OloEditor/KestrelProject/Kestrel.oloproj` and enter Play. The UI runs on the engine's runtime UI
widgets ([ui-system.md](ui-system.md)); its widgets are authored in `Scenes/KestrelStart.olo` under the
`Kestrel HUD` canvas, and `Kestrel.UI.KestrelHud` fills them.

| Element | What it shows | Input |
| --- | --- | --- |
| HUD bar, top left | Date and time, weather, funds, guests, rating | Each indicator switches off with the `ShowDate` … `ShowRating` fields on the script |
| Speed controls, top right | Pause and speed levels 1–5, the active one underlined; the clock state in words and the key hint below them, on the same panel (`Speed 2`, `Paused`, `Stopped: <reason>`) | Click a button; Space pauses or resumes (at the speed that ran before the clock stopped, whoever stopped it); `-` and `=` (or keypad `-` `+`) step a running clock and do nothing while it is paused or stopped |
| Notification feed, under the speed controls | Up to four notifications, newest first: a glyph badge (`!` problem, `?` warning, `i` info) and text naming the cause | Click a row, or press **N** for the newest one, to open the lift it is about and dismiss it |
| Info panel, left | A lift: name, type, status badge and cause, riders, queue; **Show details** adds condition, revenue, cost, staff and geometry. A placed building: open or closed, hours, built date, build cost; details add its footprint | Click a lift or a placed building with no build tool selected; a click on bare ground or **x** or Esc closes it |

Runs and guests get the same panel once they exist as simulation entities; today there are no runs or
guests to click.

Status is never told by colour alone: every badge has a glyph and a text label, and the active speed is
underlined and named.

## The state seam

The UI reads one interface and sends one: `IResortStateView` (date, weather, money, guests, rating, speed,
stop reason, lifts, notifications) and `IResortCommands` (`RequestSpeed`). Nothing in the UI writes
simulation state; a speed button queues a request that the simulation applies on its own tick.
`PlaceholderResort` implements both until the native module's read-only state views and command interface
exist (#1731): replacing it is one adapter class, and no presenter or widget code changes.

The placeholder is not tuning. It runs a calendar from 16 December 1950, two lifts, a guest curve, and a
scripted breakdown of the Weisshorn T-bar at 09:40 on the first day. The breakdown is a stop condition: the
clock stops at that instant at every speed and the HUD reads `Stopped: The Weisshorn T-bar has broken
down`. The funds figure is the build mode's balance.

`HudFormat` formats everything a player reads, `NotificationFeed` picks the visible rows and `SpeedControl`
turns a key or a click into a command. They make no engine calls, so `KestrelHudSeam.*` drives them in the
real Mono runtime:

```powershell
$env:OLO_KESTREL_HUD_SEAM = 1
build-cached\OloEngine\tests\Debug\OloEngine-Tests.exe --gtest_filter=KestrelHudSeam.*
```

It needs `Kestrel-Scripting.dll` built (`OloProjectScripts`) and runs alone in its process, like the other
managed checks.

The build mode's content rules (`BuildToolCatalog`, #1843) have a check of the same kind,
`KestrelBuildMode.*` with `OLO_KESTREL_BUILD_MODE=1`. It drives the catalog with a fake content revision and
a placement that charges a ledger: a click before the next content poll charges the current cost, refused
content clears the tools, a redo after an undo that follows a cost change or a refusal is refused, and keys
past nine reach every building.

## Style and layout

`KestrelStyle` holds every colour; the scene's widgets carry neutral colours and the script applies the
style at start, so #1929's theme asset can replace that one file. The style and the layout are a UX
experiment (AUD-14), not settled design. The canvas uses `ScaleWithScreenSize` at a 1280×720 reference, so
the HUD is 1.5× at 1080p and 2× at 1440p.

Today's widgets have no click event, visibility flag or pointer-over-UI query for scripts. `UiWidgets.cs`
works around each one; #1929 tracks the engine side.
