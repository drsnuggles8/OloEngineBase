# KESTREL game UI: HUD, panels, build menu and map overlays

Open `OloEditor/KestrelProject/Kestrel.oloproj` and enter Play. The UI runs on the engine's runtime UI
widgets ([ui-system.md](ui-system.md)); its widgets are authored in `Scenes/KestrelStart.olo` under the
`Kestrel HUD` canvas, and `Kestrel.UI.KestrelHud` fills them.

| Element | What it shows | Input |
| --- | --- | --- |
| HUD bar, top left | A clock icon with the date and the time in the accent, a weather icon with the forecast, then `FUNDS`, `GUESTS` and `RATING` in small caps over their values; the bar grows with its readouts. A value the simulation has not published reads `unavailable` (`Funds unavailable`), never a default such as 0 | Each indicator switches off with the `ShowDate` … `ShowRating` fields on the script |
| `RATING` readout in the HUD bar, and its panel | With reputation switched on ([how](../../OloEditor/KestrelProject/docs/gameplay/reputation.md#switching-it-on)) the readout is a button. The panel has the stars, their trend, six categories with today's figure beside each, and the four causes that cost the most stars with their share, their cost and what helps | Click the readout to open or close. A cause with a place on the mountain shows it: click for its map, click again to take it off. **Close** or Esc closes |
| **Theme** button & popover, top bar (beside **Research**) | Live switcher for the three approved UI themes (#2071): **Glacier Instrument** (default), **Alpine Enamel**, and **Timber & Brass**, each marked with `>` when active so state is never colour-only. Changes the player's theme setting, the same one as **Settings > Interface > UI theme** (`UserSettings` `Interface.Theme`, per user, never in save games) | Click **Theme** to open or close; click a preset to restyle every panel at once with no restart; **x** or Esc closes |
| Speed controls, top right | A lamp (green running, amber paused) and the clock state in words (`Speed 2`, `Paused`, `Stopped: <reason>`), then a segmented track of pause and speeds 1–5 with the running one filled and underlined | Click a button; Space pauses or resumes (at the speed that ran before the clock stopped, whoever stopped it); `-` and `=` (or keypad `-` `+`) step a running clock and do nothing while it is paused or stopped |
| **Advance** button on the speed panel; its dialog left of the status feed | Advance to a target: **Next morning**, **In a week**, **Ski season opens** or **Chosen date** (with day, month and year steps), and the stop conditions as `[x]`/`[ ]` text, one per clock event class. Morning is when the lifts open. The chosen target is marked `>` in its text, and reopening keeps the ticked conditions. The status line names the plan, or why it cannot run | **Advance** opens and closes the dialog; **Go** sends one `Kestrel.AdvanceTo` at the maximum rate and closes it; **Cancel** or Esc closes it. The clock names the stop's cause (`Stopped: lifts closed`, `Stopped: target reached`) |
| Status feed, bottom centre | Speed and advance refusals with the clock's reason (`Advance refused: …`), the lifts' operation (`Lifts 3 of 4 running, 2,140 riders/h of 2,860, longest queue 312 at T-bar 1002 (24 min)`) or that lifts are unavailable, and whether notifications are | Status rows are informational |
| Rails, left edge | A **Tools** rail with **Build** and an **Overlays** rail with **Slope**, **Runs**, **Depth**, **Quality** and **Guests**, each an icon over its name. The active tool or map is filled and outlined in the accent | Click **Build** to toggle the menu. Click a map to show it and click again to hide it. One overlay shows at a time |
| Build menu, beside the rails | `CONSTRUCTION` over the **Build** title, the funds, a tab strip (**Lifts**, **Pistes**, **Buildings**, **Built**), then one card per row: an icon tile, the name (a `SELECTED` pill on the chosen tool), the price with its rates under it, and in the alert ink what an unaffordable row needs ([below](#build-menu-and-map-overlays)) | Click a tab; click a row to choose its tool, then click the map to place it; the close icon or Esc closes |
| Overlay legend, bottom right | The active overlay's classes, each a swatch with its pattern glyph, its label and the pattern in words, and the overlay's notes, eleven lines a page: `More 1/3` steps through the pages, so every run's explanation stays readable. With a lift or building selected the notes take the room its panel leaves | Shown while an overlay is on |
| Info panel, top right | A small-caps kind line (`LIFT · CONTROL`, `PISTE · ROUTE`, `BUILDING`), the name and subtitle. A lift or piste has **Closed**, **Test** and **Open** tiles under `OPERATING STATE`, each a lamp, the state word and its shortcut, the current state filled in its colour and an unavailable one dashed. A status card in the state's colour holds the lifecycle in words and, during a test run, a segmented progress bar. A lift's line adds **Riders**, **Queue** and **Line** cards and the [queue section](#the-lift-queue). The footer holds **Show details**, which expands the selection's details in place (it then reads **Hide details**), and **Demolish** (or **Undo build** before the first opening). Operating hours are unavailable until buildings publish them | Click a placed building with no build tool selected. A click on bare ground, **x**, or Esc closes the panel |

Choose a named run on **Built** to see its Piste panel. It shows the lifecycle, construction date, cost and commands. The first opening ends the refund period.

Status is never told by colour alone: every badge has a glyph and a text label, every state tile its
word, the active speed is underlined and named, and every overlay class has a pattern and a label.

## Main menu, settings and pause menu

The front end around the game is the module's app shell in `Source/Kestrel/Playtest/` (#1759): the
main menu with its Credits and Load pages (`PlaytestShell`), the Settings screen (`SettingsScreen`)
and the pause menu (`MenuFlow`). They are drawn in the game's styled UI, not ImGui: `StyledMenu`
(`Menu::Ui`) is an immediate-mode kit of the same rounded, bordered, shadowed cards and controls as
`KestrelChrome` ([ui-shapes.md](ui-shapes.md)), in the active theme's colours and fonts. The shell
records a screen each frame in its `Draw` hook and the runtime draws it in the running scene's UI
pass (`GameAppShellHooks::DrawOverlay`, `Scene::SetUIOverlay`), over any scene and while a paused
scene runs no scripts. Nothing is added to the scene, so the menus never reach a save or a state
digest. While a screen with controls is up the shell holds a `ScopedGameplayInputCapture`, so the
game under it sees no click, key or wheel, and the screens read the mouse as events
(`GameAppShellHooks::MouseEvent`): a click between two frames still counts. Up, Down and Tab move a
focus ring over the controls, Enter or Space activates the focused one, and Left and Right step a
stepper, a switch, the volume slider or the tabs. Controls grow with the player's UI text scale; a
screen taller than the window is drawn smaller to fit.

The menus' theme tokens (`MenuTheme`) mirror `KestrelThemePresets` token for token;
`KestrelMenuThemeScript.EveryMenuTokenIsKestrelThemePresetsValue` reads the C# presets and fails on any
difference, so a theme edit in `KestrelTheme.cs` must be made in `MenuTheme.cpp` too. The player's
theme is one setting, `UserSettings` `Interface.Theme`: the Settings screen's Interface tab and the
HUD's Theme popover both change it (the HUD through the engine's C# `PlayerSettings.SaveUiTheme`,
which saves the theme alone), and the HUD follows a change made in Settings on its next update
(`PlayerSettings.Revision`).
What each screen offers and where settings are kept:
[shipping.md](../ops/shipping.md#kestrel-playtest-candidate).

Esc is layered. A HUD panel or build tool that acts on Esc consumes the press
(`Input.ConsumeKeyPress(KeyCode.Escape)`, [input-action-maps.md](input-action-maps.md)); the pause
menu opens only on an Esc that nothing consumed. `KestrelHud` consumes it when it closes the build
menu, research, finance, the rating, the theme switcher, the advance dialog or the selection's panel, one per press, and `StrategyBuildMode`
when a tool or the piste name field was active at the start of the step. A new panel that closes on
Esc must consume it too. The pause menu is the shell's alone; the HUD has none of its own.

## Build menu and map overlays

`Kestrel.UI.KestrelBuildDock` (on the `Build Dock` widget) runs the dock, the menu and the legend (#1754).
A tab shows six rows at a time; when it has more, the footer says `Page 1 of 2`, and pressing the open
tab again turns the page.
It reads state views and the build mode, chooses tools and asks for overlays. It writes no simulation
state.

| Tab | Rows | Can it be chosen? |
| --- | --- | --- |
| **Buildings** | Each `Building` definition the build mode offers, in `MenuOrder`, with its cost | Choose a building and click to place it. An unaffordable building shows the shortfall. |
| **Pistes** | [Draw a piste](strategy-build-tools.md#trail-construction) | Choose **Draw a piste** or press **T**, add up to 16 points and press **Enter** to submit `Kestrel.BuildTrail`. The preview quotes the line and explains refusals |
| **Lifts** | Each `LiftType` definition with its price (`8,000 + 20/m + 600/tower`) | Yes, unless the funds cannot pay its base price (`Needs 8,000, funds 5,000`). Choosing it selects the lift tool for that type, as the L key does; the line's own price is the tool's preview ([strategy-build-tools.md](strategy-build-tools.md#lift-construction)) |
| **Built** | Each placed building, lift and named trail with its lifecycle as glyph and words (`> Open`, `~ Test run`, `- Closed`, `= Closed for now: weather`) and what was paid, or, when the last command about it was refused, `Refused: <the module's reason>`. Each record keeps its own refusal until a command about it applies. Named trails show their piste name | Select a piste by name here, or a building on the map |

**Availability.** A definition locked by research is hidden from the menu and the number keys. The
seam is `IBuildAvailability` (`LockedReason(definitionId)`, `Revision`), passed to `BuildToolCatalog`.
Research provides it: `ResearchAvailability` reads the `Kestrel.Unlocks` view, so a building or lift
type whose technology is not yet researched (the ski school in a new world) is left out, and the
next frame after an unlock brings it in. `AllBuildable` offers everything, for tools and checks
without research.

**Overlays** are presentation only (G-17). They are not commands, they are not journalled or saved,
and they change nothing the simulation reads. The native module builds each one from authoritative
state ([terrain-data-overlay.md](terrain-data-overlay.md)):

| Overlay | Field | Legend and notes |
| --- | --- | --- |
| **Slope** | Each cell's gradient from the construction ground: the terrain's height field with every present grading applied, the same ground placement validates against | One band per rule in the selected regional convention up to its `MaxGradientPercent` (`Up to 25 %: Blue grade`), then `Over 100 %: steeper than any grade`. Colours come from the rules. A note gives the 18° building limit |
| **Depth** | Current [snow depth](../../OloEditor/KestrelProject/docs/gameplay/snowpack.md) on the mountain | Bare ground and six bands in cm. Settling can reduce depth without melting snow. |
| **Quality** | The snow surface on the same terrain | Bare, powder, packed, crud, ice, slush and wet. Each has a distinct pattern. |
| **Guests** | How full each open run is, arrows the way guests move, and a mark at each lift's queue ([flow overlay](../../OloEditor/KestrelProject/docs/gameplay/guests.md#flow-overlay)). Point at a run or lift for its numbers; click a queue's mark or a lift's line to open that lift | Four bands of a run's comfortable number (`Quiet run: under 10 % full` to `Full: guests avoid it`), the queue mark up to and over the 10 minutes guests accept, and the arrows. The notes name the three longest waits with their cause, and what helps the longest |
| **Runs** | Hover to read a piste name. Each named run's corridors where they lie in plan view (on a tilted terrain too), in its assessed grade's class when it is as advertised. Otherwise in `Invalid`, `Advertised easier than it is` or `Advertised harder than it is`, or, when it is advertised as a different grade of the same rank, `Advertised as another grade of the same rank` (only a rank orders grades). A problem paints over a shared segment | One note per run: `Panorama: advertised Blue, assessed Red. Advertised easier than it is: guests expect an easier run.` An invalid run names its first three reasons from the network's validation, with segment and sample, then `And N more.` Constructed runs use at least 4 m (EXP-05), or more if their rule requires it. A note lists unbound runs whose rules supply no minimum width |

The active snow map checks once a second for a new weather hour or skier traffic.
The guest map reads its notes again once a second and is drawn again at most every four seconds, and only
when a run, a queue or a flow has changed its class: on a busy mountain one does every simulated minute.
The run overlay redraws itself about once a second when the network or the content changes. The
module only reads: `Overlay_GetDescription`, `Overlay_GetField` and `Overlay_GetRevision`
(`Source/Kestrel/Presentation/KestrelOverlays.cpp`) return the legend, the class field and its terrain,
and a revision. `Overlay_GetTextAt` and `Overlay_GetLiftAt` answer for a point on the map, and
`Overlay_GetQueue` for a lift's queue. `MapOverlayControl` hands the field to the engine's `TerrainOverlay.Show`, which draws
it. Every module script binding stays a getter (`KestrelBoundary.EveryScriptBindingTheModuleRegistersIsAGetter`).

### The lift queue

A selected lift's panel explains its queue (#1861). **Queue** gives the length and the wait, **Riders** the
throughput of the last hour against the rating. Under them, **Who is waiting** splits the queue into
beginners, intermediates and experts, as a bar and as numbers with percentages, beside the guests
who chose this lift and are still on their way. Then one sentence says why the queue is what it is and,
when the wait is past what guests accept and the queue is not already getting shorter, one says what helps. The sign over the valley station gives the
lift's name, its queue and wait at any distance, with `!` and a red ground past that limit; where signs
would overlap, one with a `!` keeps its place.

The words come from the module (`GuestFlow::DescribeQueue`, `DescribeRemedy`), so the panel, the
overlay's notes, the pointer text and the sign cannot disagree. The skill mix is
`Kestrel.Lifts`' `QueueBeginners` and `QueueIntermediates`; the rest of the queue is experts.

### What does not work

Every lift, piste and building says in its panel why it does not work and what helps, in the module's
words ([problems](../../OloEditor/KestrelProject/docs/gameplay/problems.md), #2177). Point at one on the mountain, with no
tool active, and the pointer gives its name and the same sentence; it says nothing about a thing that works. The
**Built** tab shows it under the name. A serious new problem gives one short notice; what was wrong when the game was
loaded gives none.

`ProblemList.Collect(view)` is the list for a panel to draw: `ResortProblem` holds the level, what, why, what helps
and the lift or building to show. `NativeResort` reads it from the module about once a second and
moves the view's revision when it changed. Draw it, and never word a cause in C#: a state's sentence comes from
`ProblemList.Describe`, or from `About` for one thing.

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
| Placed buildings | `Kestrel.ConstructionRecords` columns `Id`, `Kind`, `DefinitionKey` (named from the content catalog; a record of another kind is named by its kind), `Center`, `Size`, `Paid`, `Lifecycle`, `Closures`, `BuiltAt`. The build date is the native `BuiltAt` on the clock's calendar, so it survives a save and load |
| Weather | `Kestrel.Weather`: the day's precipitation kind, temperature and cloud, and tomorrow's forecast |
| Guests | `Kestrel.Guests` column `Present` ([guests](../../OloEditor/KestrelProject/docs/gameplay/guests.md), #1745): the day visitors on the mountain. The module publishes the row in every world, so a world without guests reads "Guests 0" |
| Rating | `Kestrel.Reputation` ([reputation](../../OloEditor/KestrelProject/docs/gameplay/reputation.md), #1860): `Rating` as 0 to 5 stars, `not rated yet` before enough guests have been there, `unavailable` in a world without reputation, which is every world until it is switched on |
| Lifts | `Kestrel.Lifts` ([operated lifts](../../OloEditor/KestrelProject/docs/gameplay/lifts.md), #1743): one row per lift with its state and cause, rated and actual riders an hour, queue, expected wait, seats missed today and running cost today. The services line in the feed says how many run, their riders against capacity and the longest queue with its wait; the lift panel names the cause in words. A lift has one name everywhere, `Lift #<construction id>`; one registered without a construction record is named by type and line. Condition (#1864) and staff (#1750) show as unavailable; there is no revenue line, since passes are sold for the domain, not per lift (#1751) |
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

`KestrelBuildMode.*` with `OLO_KESTREL_BUILD_MODE=1` and `KestrelConstructionScript.*` run
`BuildModeChecks.Run`. It covers catalog reload, key selection, the availability filter, the menu's
greyed-out rows and their reasons, the overlay control, and the engine's `BuildRequest` and
`FootprintFit`. `KestrelOverlays.*` builds both overlays from a scene with runs and checks their
classes, notes and revision. `KestrelGuestFlow.*` does the same for the Guests overlay against the
simulation's own counts, `KestrelGuestFlowVisualEvidence.*` (with `OLO_KESTREL_GUEST_FLOW_VISUAL=gl` or `vulkan`,
alone in its process) captures it with the lift panel on the real valley, and `KestrelGuestFlowCost.*`
(`OLO_KESTREL_GUEST_FLOW_COST=gl` or `vulkan`) times it up to 20,000 guests. `KestrelSkiSchoolVisualEvidence.*` (with `OLO_KESTREL_SKI_SCHOOL_VISUAL=gl` or `vulkan`, alone in its
process) captures a ski school's classes and panel there. `KestrelPatrolVisualEvidence.*`
(`OLO_KESTREL_PATROL_VISUAL=gl` or `vulkan`, alone too) captures the patrol at its posts and a rescue. `KestrelConstructionScript.*` submits an actual placement
through Mono and compares the HUD's funds, building lifecycle and build date with the native result.

`KestrelHudScript.TheAdvanceDialogStopsWhereTheHeadlessClockStopsAtEverySpeed` drives the dialog
through Mono, checks the one command it sends, and replays it headless at every speed; the fixture
replays the same bytes in OloServer ([headless-fixture.md](../../OloEditor/KestrelProject/docs/validation/headless-fixture.md)).

The [First Descent capture report](../testing/evidence/kestrel-cp1-2068.md) covers the construction
controls and Runs overlay in Play and in the cooked Windows build.

## Style and layout

`KestrelTheme` and `KestrelThemePresets` define one central token set (surface, border, ink, accent, Closed/Test/Open state colours with soft and border variants, bundled font paths, typography sizes, and layout metrics) with three built-in presets approved in `#2071`: **Glacier Instrument** (default), **Alpine Enamel** (light porcelain), and **Timber & Brass** (dark smoked timber with brass accent). `KestrelStyle` reads from the active theme instead of literal colours; every KESTREL panel (HUD bar, speed controls, Advance dialog, Build dock, Build menu, Overlay legend, Info/Lift panel, Research panel, Theme popover, and Build readout) watches `KestrelStyle.Version` and restyles live with no restart when the player switches themes.

The chosen theme is the player's setting (`UserSettings` `Interface.Theme`, read and written through `KestrelThemePreferences`), never in save games or scene YAML; a check that must not touch it passes `KestrelThemePreferences` a file path instead. All three presets use bundled engine fonts under `OloEditor/assets/fonts/` (`OpenSans` and `Roboto` under Apache 2.0, plus `Caladea` transitional serif under SIL OFL 1.1 for Timber & Brass display headings), applied at runtime through `UITextComponent.SetFont`. `ThemeChecks` (run alongside `HudSeamChecks`) checks token completeness, contrast, live swaps, and preference round-trips. The canvas uses `ScaleWithScreenSize` at a 1280×720 reference, so the HUD is 1.5× at 1080p and 2× at 1440p.

`KestrelChrome` turns the theme into shapes on the engine's styled primitives ([ui-shapes.md](ui-shapes.md)):
floating panels are rounded, bordered, gradient cards with a drop shadow; inner cards, tabs, rows and
state tiles use the control radius; badges and the speed track are pills; the rails, close buttons, build
rows and state tiles carry vector icons from the instrument atlas, and the test run is a segmented bar.
Theme lengths and type sizes are the mockups' pixels at 1920×1080, converted once at 1280/1920 canvas
units per pixel. The layout follows the 2026-12 mockups
([mockups README](../../OloEditor/KestrelProject/docs/experience/mockups/2026-12-ui/README.md)); widgets
draw in hierarchy order, so a card listed before its labels sits under them. The runtime has no text
measurement for scripts, so the top bar estimates label widths (`KestrelChrome.EstimateWidth`).

Today's widgets have no click event, visibility flag or pointer-over-UI query for scripts. `UiWidgets.cs`
works around each one; #1929 tracks the engine side.
