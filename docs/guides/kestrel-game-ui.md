# KESTREL game UI: HUD, panels, build menu and map overlays

Open `OloEditor/KestrelProject/Kestrel.oloproj` and enter Play. The UI runs on the engine's runtime UI
widgets ([ui-system.md](ui-system.md)); its widgets are authored in `Scenes/KestrelStart.olo` under the
`Kestrel HUD` canvas, and `Kestrel.UI.KestrelHud` fills them.

| Element | What it shows | Input |
| --- | --- | --- |
| HUD bar, top left | A clock icon with the date and the time in the accent, a weather icon with the weather, `strong wind` while gusts slow or stop a lift, and the forecast, then `FUNDS`, `GUESTS` and `RATING` in small caps over their values; the bar grows with its readouts. A value the simulation has not published reads `unavailable` (`Funds unavailable`), never a default such as 0 . Beside the funds stands today's result so far, green or red with its sign (`+1,340 today`): the Result of Finance's row *Today* (`Kestrel.BusinessDays`), without what building costs | Rest the pointer on the funds for today's income and costs. Each indicator switches off with the `ShowDate` … `ShowRating` fields on the script |
| **Resort** button and panel, top bar (beside **Research**) | How today is going: the satisfaction of today's guests, what they complained about with each number's reason (`12 about the weather, 3 about queues`), the meals sold, how the lifts run (`Lifts 3 of 4 running, 2,140 riders/h …`) and how many guests to expect tomorrow and on the next Saturday (`about 100 to 300 guests`, #2293). States stand here, never in the feed (#2207) | Click **Resort** to open or close; **x** or Esc closes |
| Speed controls, top right | A segmented track of pause, `W` (watch, #2182) and speeds 1–5 with the running one filled and underlined. Beside it, only while the buttons cannot tell: a lamp and why the game stopped by itself (`Stopped: <reason>`), or that it advances | Click a button; Space pauses or resumes (at the speed that ran before the clock stopped, whoever stopped it); `-` and `=` (or keypad `-` `+`) step a running clock and do nothing while it is paused or stopped |
| **Advance** button on the speed panel; its panel (#2288) | Where to go, each with the day it leads to: **Tomorrow morning**, **Start of the season**, **First piste opens** with what it lacks, **Until I have** an amount with the likely day, or a date. **Stop earlier if** something serious happens, money falls below an amount, or a month ends. Morning is when the lifts open. A choice that is not possible is grey and says why; the button that starts it names the plan (`Go to 15 Dec`) | **Advance** opens and closes it. Click an amount to type it: Enter or a click elsewhere keeps it, Esc brings the old one back. Hold **-** or **+** and the date runs. **Go** starts at the maximum rate; **Cancel**, **x** or Esc closes. The clock names the stop's cause (`Stopped: money fell below 2,000`) |
| **Winter 1950/51**, the page at the season's end (#2179) | Opens by itself once, when the last skiing day is over and the clock has stopped. Earned, spent and the result in large figures; guests, the best and the worst day, the rating, what was built. **Until next winter**: the money there is, the loan until the opening and what is left for building, in the warning colour with what helps when that is below zero | A line with an arrow opens the panel that says more: **Earned**, **Spent** and **Result** Finance, **Rating** the rating, the loan the loans; closing it leads back to the page. **Advance to 1 November**, **Advance to the first snow** or **Go on without advancing**: with too little money none of them stands out; **x** or Esc closes, and it goes when the clock goes on. **How the last season went** in the resort's panel opens it again |
| Messages, upper left under the readouts | What happened, one short line each, the newest on top, at most five: a wait past what guests accept, a lift that stops, something built, a test passed, a refused speed or advance. Nothing that is merely so. The icon says what it is about; its shape and colour say how serious it is: a green ring for good news, a blue one for a note, a yellow diamond for a warning, a red triangle with an exclamation mark for what does not work at all. One from today shows its time, any other its date too (`1 Nov 08:32`). Good news leaves after 20 seconds; guests who go home hungry or cold are told once a day each, for a minute; any other warning or problem stays until it is opened or five newer ones push it out ([below](#messages)) | Rest the pointer on a line to open it: why, what helps, and **Show**. Click it, or **Show**, to select its place and turn the camera there, for one about several things once for each. The **bell** has the older ones, ten at a time, and **Newest** goes back. **N** goes to the newest |
| **Goals**, top right under the speeds and the problems sign | What a new game is after next, one or two lines with a count (`Build a lift 0/1`), until its guests find something to eat ([which and when](../../OloEditor/KestrelProject/docs/experience/advisors-and-onboarding.md#the-goals-of-a-new-game)). A panel that opens at the right edge, or an overlay's legend that leaves too little room, leaves them their title, which cannot be clicked meanwhile | Click its title to fold it up, which leaves the title and how many are reached, and again to show it |
| **Undo** and **Redo**, lower left | Two small buttons, dimmed while there is nothing to undo or redo | Click, or Ctrl+Z and Ctrl+Y |
| A tool's line, lower left | While a tool is active, one line with what to do next, or why it cannot be done here. Without a tool there is nothing | Rest the pointer on it for the numbers and the tool's keys |
| The card of a building or lift, same place (`BuildCard`) | While one follows the pointer: its name and price, then one short row for each fact (place, length and rise, people an hour, towers, levelling, clearing, wind, sun and view, the way from the coach), and under them, with a sign and in the warning colour, why it cannot stand there. The last line says what a click does | It is as wide as the text size asks for, and wraps. The same keys work |
| Tooltips | What a control does and the keys that do it too. A lift under the pointer: its name, its state and its queue. A person under the pointer, up to 250 m away: who it is and what they are doing or waiting for (`Ski patroller`, `Stands by here until somebody is hurt`) | Rest the pointer on it |
| Frame rate, lower left corner | Off, `144 FPS`, or `144 FPS   6.9 ms`: the average of half a second, drawn by the app shell ([below](#main-menu-settings-and-pause-menu)) | **F3** goes round the three; also **Settings > Interface** |
| `RATING` readout in the HUD bar, and its panel | With reputation switched on ([how](../../OloEditor/KestrelProject/docs/gameplay/reputation.md#switching-it-on)) the readout is a button. The panel has the stars, their trend, six categories with today's figure beside each, and the four causes that cost the most stars with their share (none for an average, such as the queues), their cost and what helps | Click the readout to open or close. A cause with a place on the mountain shows it: click for its map, click again to take it off. **Close** or Esc closes |
| Rails, left edge | A **Tools** rail with **Build** and an **Overlays** rail with **Steepness**, **Pistes**, **Snow depth**, **Snow quality** and **Guests** (**Depth** and **Quality** with large text), each an icon over its name. The active tool or map is filled and outlined in the accent | Click **Build** to toggle the menu. Click a map to show it and click again to hide it. One overlay shows at a time |
| Build menu, beside the rails | `CONSTRUCTION` over the **Build** title, the funds, a tab strip (**Lifts**, **Pistes**, **Buildings**, **Built**), then one card per row: an icon tile, the name (a `SELECTED` pill on the chosen tool), the price with its rates under it, and in the alert ink what an unaffordable row needs ([below](#build-menu-and-map-overlays)) | Click a tab; click a row to choose its tool, then click the map to place it; the close icon or Esc closes |
| **Problems** sign and list | How many things in the resort do not work, on a sign: under the speeds in the themes with signs, under the maps in Glacier Instrument. The list says for each what, why and, where the game knows it, what helps, the worst first, with a triangle, a diamond or a disc and its word for how bad it is ([below](#what-does-not-work)) | Click the sign to open or close; **Show** selects the thing and turns the camera to it; **x** or Esc closes |
| Overlay legend, bottom right | The active overlay's classes, each a swatch in its colour and pattern as the map draws them, its label and the pattern in words, and the overlay's notes, eleven lines a page: `More 1/3` steps through the pages, so every run's explanation stays readable. With a lift or building selected the notes take the room its panel leaves; the panel scrolls to leave it the least height, and where both cannot have theirs (large text) the legend waits until the panel closes | Shown while an overlay is on |
| Info panel, top right | A small-caps kind line (`LIFT`, `PISTE`, `BUILDING`), the name and subtitle. A lift or building has **Closed**, **Test** and **Open** tiles under `OPERATING STATE`, each a lamp, the state word and its shortcut, the current state filled in its colour and an unavailable one dashed. A status card in the state's colour holds the lifecycle in words and, during a test run, a segmented progress bar. A lift's line adds **Riders**, **Queue** and **Line** cards and the [queue section](#the-lift-queue). The footer holds **Show details**, which expands the selection's details in place (it then reads **Hide details**), and **Demolish** (or **Undo build** while the full price still comes back; a second click only when open pistes would close with it). Operating hours are unavailable until buildings publish them | Click a placed building with no build tool selected. Click the name or its pencil to [give it another](#names). A click on bare ground, **x**, or Esc closes the panel |
| Panel of a piste (#2288), same place | First its state in words with a sign: `Open` and how many ski there, `Waits for snow` with when it usually opens, how much it has and needs, and what helps, `Waits for the patrol`, or `Closed`. **Today**: the snow at the thinnest place, the guests there now, how much of the surface is smooth, bumpy, icy, wet or bare, and the switches for grooming and the patrol. **Facts**: the difficulty on the signs and the measured one, the piste from the side with its steepest part, length, height, width and costs (`PisteReport`, `PistePanel`) | **Open piste** / **Close piste**; the two tabs; the switches, their boxes *before the other pistes*, and the patrol's crew. **Edit piste** needs a closed one. **Demolish** is **Undo build** until it first opens, and **Keep it** while a demolished piste waits for the last people on it |

Choose a named run on **Built** to see its Piste panel. It shows the lifecycle, construction date, cost and commands. The first opening ends the refund period.

A lift has no text over it. A symbol stands over its valley station only when it needs the player: a barred
disc when it is closed, gusts when the wind stopped it, people when the wait is past what guests accept, a warning triangle when it cannot
run until something is put right. Out of its hours, out of season and in a test run it has none
(`LiftVisuals::AttentionOf`). The symbol can be pointed at and clicked like the station; where two would
overlap, the more pressing one stays, then the nearer.

**A click means what is in front.** After a symbol, `KestrelHud.PickBuilding` takes the nearest house, station or tower
before the ground; then a rope, which one sees through; then a levelled place or a clearing; then the piste under the
pointer. A lift is picked by its parts (`LiftLine::HitBy`), never by its record's published extents: those go round the
whole line and cover the houses beside it.

**Whoever stands about says why** (#2284). `PeopleAt` finds the person drawn under the pointer, in front of the ground and
the houses, before any lift, and describes them from the simulation's records. A new activity or a new kind of staff needs
its words there; staff it does not know read `Staff`, `At work here`. A click on a person opens nothing yet (#1943).

The feed announces a building only when it appears alone and its own building time is minutes ago: several at once are a
loaded game's.

Status is never told by colour alone: every badge has a glyph and a text label, every state tile its
word, the active speed is underlined and named, and every overlay class has a pattern and a label.

## Main menu, settings and pause menu

The front end around the game is the module's app shell in `Source/Kestrel/Playtest/` (#1759): the
main menu with its New game, Load and Credits pages (`PlaytestShell`), the Settings screen (`SettingsScreen`)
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
stepper, a switch, the volume slider or the tabs. A gamepad presses the same keys (`MenuGamepad`: the
D-pad or left stick, A and B), so a screen that works with the keyboard works with it. Controls grow
with the player's UI text scale; a screen taller than the window is drawn smaller to fit.

The menus' theme tokens (`MenuTheme`) mirror `KestrelThemePresets` token for token;
`KestrelMenuThemeScript.EveryMenuTokenIsKestrelThemePresetsValue` reads the C# presets and fails on any
difference, so a theme edit in `KestrelTheme.cs` must be made in `MenuTheme.cpp` too. The player's
theme is one setting, `UserSettings` `Interface.Theme`: **Settings > Interface**, from the main menu or the
pause menu, changes it, and the HUD follows on its next update (`PlayerSettings.Revision`).

**Keys and mouse** in the pause menu lists every key (`SettingsScreen::Keys`, the Controls tab's table).
A key whose control is on the screen also stands in that control's tooltip (`HudTooltips.cs`). Add a new
key to both: `KestrelKeysScript.EveryKeyIsOnTheKeysPageAndInTheTooltipOfItsControl` compares the lists,
and names the keys that have no control, such as the camera's.

**Autosave** in **Settings > Interface** is `UserSettings` `Interface.AutosaveMinutes`: Off, or every 5, 10
(the default) or 20 minutes on a game, paused or not; only a world that changed since its last save
is saved. The shell counts the time (`ResortSaves::AutoSaveTimer::Due`) and
`MenuFlow` autosaves on leaving the game; which files they go to and what the player is told:
[save-and-resume.md](../../OloEditor/KestrelProject/docs/validation/save-and-resume.md#which-file-a-save-goes-to).

**The frame rate** (`FrameRateCounter`) is averaged over half a second, so its text changes twice a second and
costs one string. The choice is `UserSettings` `Interface.FrameRate`. Until the player makes one the build
decides: shown in a playtest build, hidden in a release (`-DKESTREL_PLAYTEST_BUILD=OFF`). A benchmark never
shows it. `HudLayout.CornerBand` keeps its corner free, whether or not it is on.

**The main menu** (#2208, the owner's choice of 2026-12-23) stands on an evening over the valley: `MenuBackdrop`
draws `Assets/Menu/Evening.jpg` over the whole screen, lets it drift, runs the painted lift and lets snow fall,
all as a function of the time shown. It is a picture and not the valley itself, because opening
`KestrelStart.olo` keeps the game thread busy for seconds, and the menu must answer at once. The main, New game
and Load pages have a style of their own, `Menu::FrontTheme`: light letters in Jost, no card, large text entries
(`Ui::BeginColumn`, `Entry`, `PictureEntry`), whatever theme the player chose. Settings and Credits stand on the
same evening in the player's theme, because the pause menu shows the same Settings. While the game loads,
`OloRuntime` shows the shell's `GameLoadingStyle::Picture`, the poster in `Assets/Menu/Poster.jpg`, with the
progress in the band under it, and the plain panel until the renderer is up or when the file is missing.
How the pictures are licensed: `Assets/Menu/NOTICE.txt`.

**New game is one page** (`PlaytestShell::DrawNewGame`, #2208): one row for each choice, kept in
`NewGameSettings`. There is no second kind of game. A new choice (winters, region, difficulty) is one
more row and one more field; a start that only a check needs is a command-line argument, as
`--playtest-cp1` is, never an entry in the menu. `KestrelPlayerText` fails when a text of the game, its
content or the package guide says "sandbox" or "lab".
What each screen offers and where settings are kept:
[shipping.md](../ops/shipping.md#kestrel-playtest-candidate).

[Picture mode](kestrel-picture-mode.md) (**F9**, or its entry in the pause menu) is the shell's too. It
draws its panel with the same kit, at the top right (`Menu::Ui::Place::TopRight`), and holds the game's
input until the player leaves it. **F10** hides everything over the running game
([recording the running game](kestrel-picture-mode.md#recording-the-running-game)); the HUD's scripts run on
meanwhile and ask `InterfaceState.Hidden` before they act on a key or a click.

Esc is layered. A HUD panel or build tool that acts on Esc consumes the press
(`Input.ConsumeKeyPress(KeyCode.Escape)`, [input-action-maps.md](input-action-maps.md)); the pause
menu opens only on an Esc that nothing consumed. `KestrelHud` consumes it when it closes the build
menu, the page at the season's end, research, the resort's panel, the rating, the advance dialog or the selection's panel, one per press, and `StrategyBuildMode`
when a tool or a field that takes typing was active at the start of the step. A new panel that closes on
Esc must consume it too. The pause menu is the shell's alone; the HUD has none of its own.

## Names

The player names lifts, pistes and buildings in the title of the selection's panel (`NameField`, #2286). A click on
the name or on its pencil takes the keyboard. Enter or a click elsewhere keeps what was typed, Esc the old name, and
so does an empty field. The old name stays there, faint, until something is typed; Backspace takes it up to change it.
A name has at most 32 characters. While one is typed no key means anything else (`HudKeyboard.IsTaken`): a new
shortcut asks that first. The app shell's own keys (F1, F3, F5, F8, F9, F10) keep working. While the interface is hidden (#2347) the field takes no key and no click, and what is half
typed waits until it is seen again.

`Kestrel.Rename` stores the name outside the state digest (`Kestrel/Names/KestrelNames.h`). Native code that shows a
name asks `Names::Of`, scripts ask `GivenNames.Of`, and whatever caches one watches `Names::Revision`. Messages in the
feed follow the new name. Ctrl+Z takes back a renaming that is newer than the last thing built, or the selected
thing's own; Ctrl+Y gives it again. A piste that was renamed keeps its name when its line is edited, unless F2 in the
sketch gives it another.

## The mouse pointer

In the packaged game KESTREL has its own pointer (#2205): five shapes, drawn from outlines in the
player's theme by `Source/Kestrel/Presentation/PointerShapes.cpp`, which take their colours from the
theme's tokens. The shell registers them and shows **select** on every menu; in the game
`StrategyBuildMode` says each tick which one fits (`PointerChoice.For`):

| Shape | When |
| --- | --- |
| Select (a dart, a signpost's arrow, a brass handle or a pencil, by theme) | No tool, or over a panel |
| Build (with a plus on a disc) | A tool is chosen and a click does something here |
| Not allowed (with a bar on an octagon) | A tool is chosen and a click would do nothing here |
| Drag (four arrows) | The middle button moves the ground |
| Turn (two arrows round a dot) | The right button is down, or Q or E turns the view. While the hand turns, the pointer is hidden and held |

`KestrelPointer.*` checks contrast, that the shapes differ without colour, and every display scaling, and
writes `KestrelPointers.png`. In editor Play the editor's own pointer shows. How the camera answers the
mouse: [camera-and-pointer.md](../../OloEditor/KestrelProject/docs/experience/camera-and-pointer.md).

## Build menu and map overlays

`Kestrel.UI.KestrelBuildDock` (on the `Build Dock` widget) runs the dock, the menu and the legend (#1754).
A tab shows six rows at a time; when it has more, the footer says `Page 1 of 2`, and pressing the open
tab again turns the page.
It reads state views and the build mode, chooses tools and asks for overlays. It writes no simulation
state.

| Tab | Rows | Can it be chosen? |
| --- | --- | --- |
| **Buildings** | Each `Building` definition the build mode offers, in `MenuOrder`, with its cost | Choose a building and click to place it. An unaffordable building shows the shortfall. |
| **Pistes** | [Draw a piste](strategy-build-tools.md#trail-construction) | Choose **Draw a piste** or press **T**, click from the top station to the bottom one and click **Build** (with the price, following the last point) or double-click the last point to submit `Kestrel.BuildTrail`; **Cancel**, **Enter** and **Esc** work too, and **Edit piste** uses **Change** (#2287). While it cannot be built, **Build** is disabled with the reason beside it. Right-click without dragging deletes the pointed-at or last point; drag the yellow edge grips to set the width (shown in metres). A card beside the pointer shows length, drop and the steepest part. **Move or remove signs** changes the [signs](../../OloEditor/KestrelProject/docs/gameplay/piste-network.md#signs) the game puts up |
| **Lifts** | Each `LiftType` definition with its price (`8,000 + 20/m + 600/tower`) | Yes, unless the funds cannot pay its base price (`Needs 8,000, funds 5,000`). Choosing it selects the lift tool for that type, as the L key does; the line's own price is the tool's preview ([strategy-build-tools.md](strategy-build-tools.md#lift-construction)) |
| **Built** | Each placed building, lift and named trail with its lifecycle as glyph and words (`> Open`, `~ Test run`, `- Closed`, `= Closed for now`) and what was paid, or, when the list of problems names it, why it does not work, or, when the last command about it was refused, `Refused: <the module's reason>`. Each record keeps its own refusal until a command about it applies. Named trails show their piste name | Select a piste by name here, or a building on the map |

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
| **Steepness** | Each cell's gradient from the construction ground: the terrain's height field with every present grading and level pad applied, the same ground placement validates against | One band per rule in the selected regional convention up to its `MaxGradientPercent` (`Up to 25 %: Blue grade`), then `Over 100 %: steeper than any grade`. Colours come from the rules. A note gives the 18° building limit |
| **Snow depth** | Current [snow depth](../../OloEditor/KestrelProject/docs/gameplay/snowpack.md) on the mountain | Bare ground and six bands in cm. Settling can reduce depth without melting snow. |
| **Snow quality** | The snow surface on the same terrain | Bare, powder, packed, crud, ice, slush and wet. Each has a distinct pattern. |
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
when the wait is past what guests accept and the queue is not already getting shorter, one says what helps. The lift that holds everything up today
says that too, with the day's average wait and what helps, whatever its queue is like now (#2293). Past that limit
the symbol over the valley station shows people, at any distance.

The words come from the module (`GuestFlow::DescribeQueue`, `DescribeRemedy`), so the panel, the
overlay's notes and the pointer text cannot disagree. The skill mix is
`Kestrel.Lifts`' `QueueBeginners` and `QueueIntermediates`; the rest of the queue is experts.

### What does not work

Every lift, piste and building says in its panel why it does not work and what helps, in the module's
words ([problems](../../OloEditor/KestrelProject/docs/gameplay/problems.md), #2177). Point at one on the mountain, with no
tool active, and the pointer gives its name, its state and the same sentence. A lift also gives its queue; any other thing that
works says nothing. The **Built** tab shows the sentence under the name.

The problems sign opens the list. `ProblemList.Collect(view)` is what it draws: `ResortProblem` holds the level, what,
why, what helps and the lift or building to show. `NativeResort` reads it from the module about once a second and moves the
view's revision when it changed. The scripts add one row the module does not have, a day nobody comes. Never word a cause in C#: a state's sentence comes from `ProblemList.Describe`, or from
`About` for one thing.

### Messages

`ResortEvents` derives the feed from the state views: a problem that begins (`ProblemList`, once an hour at
most for the same one, so a queue around its limit is one event), a thing that is newly built, a test that
ended, a refused clock command. A problem is known by its cause and each thing it is about (`ResortEvents.Raise`), so a row
whose first lift was repaired is no new event. Several things that begin together are one row, and each click on it goes to the next of them. Notes and what the rating's panel adds up (`ProblemList.IsNews`) stay out of
the feed. The first look at a world, and one after an earlier save was loaded, only
learns what is there. `HudSeamChecks.TheFeedTakesOnlyEvents` runs eight hours of changing guests, money and
queues through it and expects no entry. Native alerts (#1864) will join through
`IResortStateView.Notifications`. A new kind of row must be an event: if it can be true for an hour, it
belongs in the resort's panel or the list of problems.

`MessagesPanel` shows them (#2288). `ResortNotification.Head` is the line, the first sentence of its text; `More` is what an
open one adds. `MessageText.TopicOf` gives the icon, by the problem's cause or by the thing it is wrong with, and
`KestrelChrome.MessageSign` cuts the same three shapes in every theme. A line the pointer rested on stays open until the
pointer leaves all of them, so nothing moves away under it. Where they stand is said in one place,
`KestrelHud.RoomForMessages` (#2307 moves more of the HUD): under the readouts, right of the tools, or right of a panel that is open
there. Where that leaves no room they wait, and one that had no room yet does not count as shown.

Each of the newest messages has a cross that clears it without going there, and **Clear all** under them clears all; the older
ones behind the bell have neither. By itself good news goes
after 20 seconds on the screen, what passes after 60, a warning after 90 and a serious problem after 120 (`NotificationFeed`);
the time stands still while the pointer is on a line. The bell keeps what went. Only the message goes: what is still wrong stays
in the list of problems, and the sign that opens the list counts it. A kind of warning that can last therefore needs a row there.

A problem that is still there is not told again, however far the clock jumps. What comes without the player is told with it ("Larch
Meadow lacks snow. It usually opens around New Year."), for a minute. A day nobody comes (`NobodyComes`) is told once that
day, in place of the day before's, in the words of the row it cites. Things never opened (`ForgottenThings`) have one entry
together, on the first day of the season after they were built; other notes stand in the list only.

Guests who go home **hungry**, and guests who go home **cold**, are two problems with a pop-up each (the owner, 2026-12-24):
from 20 guests and one in twenty of the day's on (`Problems::OfGoingHome`), once a day, for a minute; the list keeps the count until midnight. A
problem asks for that with `ResortProblem.DailyEvent`. The feed holds one of each, so days that pass in seconds do not
push the queue's warning out. A hut and a restaurant both feed and warm (`Serve` in `KestrelGuests.cpp`), so the advice
names both. Somebody hungry and cold at the same moment counts in both.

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
| Advance | `Kestrel.Clock` columns `DefaultStopMask`, of which the panel takes what it shows, and `SeasonOpenMonth` to `SeasonCloseDay` for the dates. **Go** submits `Kestrel.AdvanceTo` (target second, stop mask, speed 0). **Start of the season** and **First piste opens** add the clock's own events to the mask, and several commands follow each other (`AdvanceDialog.Follow`). The clock knows neither money nor problems, so an advance that watches them goes from evening to evening (18:00) and looks at both: it ends on the same evening at every speed. **Until I have** never runs past the end of the season. The clock refuses a target that is not in the future; the HUD itself refuses a chosen date whose morning has passed, and says so |
| Season's end | `Kestrel.SeasonSummary`, one row once a season is over: every figure of the page, in hundredths, seconds and thousandths of five stars. The page opens on the `SkiSeasonClose` stop, which every speed and every advance across it asks for ([contract](../../OloEditor/KestrelProject/docs/validation/simulation-clock.md#the-seasons-end)) |
| Speed and resume | `Kestrel.Clock` columns `Speed`, `Advancing`, `AdvanceSpeed`, `LastRunningSpeed`, `MaxSpeed`. Pause, resume and numbered buttons submit `Kestrel.SetSimulationSpeed`. The HUD surfaces refusals from both submission and the queued outcome. |
| Stop reason | `Kestrel.Clock` columns `StopReason` and `StopClass`, for a target stop or the class of event that interrupted the advance |
| Funds | Cash of the book `Kestrel.ConstructionSite` names (`ResortId`, `OwnerId`), from `Kestrel.LedgerBalances`. Read only while `Kestrel.LedgerPublish` holds one serial before and after the read; without a site row, a complete publish or that book, funds are unavailable |
| Placed buildings | `Kestrel.ConstructionRecords` columns `Id`, `Kind`, `DefinitionKey` (named from the content catalog; a record of another kind is named by its kind), `Center`, `Size`, `Heading`, `Paid`, `Lifecycle`, `Closures`, `BuiltAt`, `Extended`. The build date is the native `BuiltAt` on the clock's calendar, so it survives a save and load |
| Weather | `Kestrel.Weather`: the day's precipitation kind, temperature and cloud, and tomorrow's forecast |
| Guests | `Kestrel.Guests` column `Present` ([guests](../../OloEditor/KestrelProject/docs/gameplay/guests.md), #1745): the day visitors on the mountain. The module publishes the row in every world, so a world without guests reads "Guests 0" |
| Rating | `Kestrel.Reputation` ([reputation](../../OloEditor/KestrelProject/docs/gameplay/reputation.md), #1860): `Rating` as 0 to 5 stars, `not rated yet` before enough guests have been there, `unavailable` in a world without reputation, such as the First Descent lab |
| Lifts | `Kestrel.Lifts` ([operated lifts](../../OloEditor/KestrelProject/docs/gameplay/lifts.md), #1743): one row per lift with its state and cause, rated and actual riders an hour, queue, expected wait, seats missed today and running cost today. The resort's panel says how many run, their riders against capacity and the longest queue with its wait; the lift panel names the cause in words. A lift has one name everywhere, `Lift #<construction id>`; one registered without a construction record is named by type and line. Condition (#1864) and staff (#1750) show as unavailable; there is no revenue line, since passes are sold for the domain, not per lift (#1751) |
| Notifications | None yet: native lift disruption alerts are #1864. The feed's entries come from the views above |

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
(`OLO_KESTREL_GUEST_FLOW_COST=gl` or `vulkan`) times it up to 20,000 guests. `KestrelOverlayTreesVisualEvidence.*`
(`OLO_KESTREL_OVERLAY_TREES_VISUAL=gl` or `vulkan`, alone in its process) checks that no overlay paints the trees. `KestrelSkiSchoolVisualEvidence.*` (with `OLO_KESTREL_SKI_SCHOOL_VISUAL=gl` or `vulkan`, alone in its
process) captures a ski school's classes and panel there. `KestrelPatrolVisualEvidence.*`
(`OLO_KESTREL_PATROL_VISUAL=gl` or `vulkan`, alone too) captures the patrol at its posts and a rescue. `KestrelConstructionScript.*` submits an actual placement
through Mono and compares the HUD's funds, building lifecycle and build date with the native result.

`KestrelHudScript.TheAdvanceDialogStopsWhereTheHeadlessClockStopsAtEverySpeed` drives the dialog
through Mono, checks the one command it sends, and replays it headless at every speed; the fixture
replays the same bytes in OloServer ([headless-fixture.md](../../OloEditor/KestrelProject/docs/validation/headless-fixture.md)).

The [First Descent capture report](../testing/evidence/kestrel-cp1-2068.md) covers the construction
controls and Runs overlay in Play and in the cooked Windows build.

## Style and layout

`KestrelThemePresets` holds one token set per theme (`KestrelTheme`: colours, bundled font paths, type
sizes, metrics). `KestrelStyle` reads the active one, and every panel watches `KestrelStyle.Version`, so a
switch restyles the HUD at once. The choice is the player's setting (`UserSettings` `Interface.Theme`
through `KestrelThemePreferences`), never in saves or the scene; a check that must not touch it passes
`KestrelThemePreferences` a file path.

A theme also has a **form** (`KestrelForm`): how its parts are cut and laid out.

| Theme | Form | Parts |
| --- | --- | --- |
| Glacier Instrument | `Instrument` | rounded glass cards, pills, icon tiles |
| Alpine Enamel | `Signs` | enamelled signs (#2095): arrows on a signpost, notched plates, discs, triangles; the queue counted out in figures |
| Timber & Brass | `Boards` | larch boards under a snowy gable (#2095): one beam for the readouts, brass knobs on a board, a dial for the speeds, lamps for the states |
| Map & Notebook | `Notebook` | paper (#2095): a walking map with slips and a date stamp, torn pages, cloth index tabs, luggage tags for buttons, a pencil ring round what is chosen, a yellow crayon under the pointer |

This table and the rows above describe what a widget is for; how it looks is the form's. Where they name
a look (tiles, pills, small caps), they mean `Instrument`.

`KestrelForms` holds each form's cuts (`UiPart` to `PartShape`) and paints (`UiPaint` to `PartPaint`), drawn
with the engine's [outlines](ui-shapes.md#outlines). `KestrelChrome` asks it first, so a panel says what a
widget is (`Part`, `Control`, `StateTile`, `PanelFrame`) and never which theme is on. A new form adds its
cases there and, where its layout differs, in `HudTopBar`, `HudSpeed`, `HudRail` and `LiftQueueCard`.

A panel tells what lies under its words (`Paint(part, paint).Ink`, `KnobInk`, `ChosenRowInk`), so an ink
never assumes a filled row or a dark plate.

**Every panel fits every text size (#2097).** `UiText` measures labels at the size they are drawn. Panels,
icons and buttons grow up to 300 %; a minimum font size beyond that only draws the words larger, and
then the readouts and the speeds go below each other. Four parts use it:

- `HudLayout` keeps where the readouts, speeds, tools, undo buttons and a tool's line end, so panels start clear
  of them. `KestrelHud` writes it; its `Revision` tells panels to lay out again.
- `KestrelHud.ShareRoom` settles what would overlap: of two panels in one place the one opened last stays;
  a tool's line keeps left of what is open at the right edge (`FreeRight`).
- `PanelFrame` is a panel with a head, a middle and a foot. It grows with the text up to its limit, its
  words wrap, then the middle scrolls: "More below" shows there is more and turns a page. Title and
  buttons stay in view. The wheel over a scrolling panel does not zoom the camera.
- Rows, tiles and columns go below each other when they no longer fit side by side; the tools start
  another column.

Lengths and type sizes are mockup pixels at 1920×1080, converted at 1280/1920 (`KestrelChrome.Px`). The
canvas is `ScaleWithScreenSize` at 1280×720. Widgets draw in hierarchy order, so a plate listed before
its labels sits under them (`KestrelStartSceneUiOrder`). The mockups:
[2026-12-ui](../../OloEditor/KestrelProject/docs/experience/mockups/2026-12-ui/README.md) and
[2026-12-ui-shapes](../../OloEditor/KestrelProject/docs/experience/mockups/2026-12-ui-shapes/README.md).

Fonts lie in `OloEditor/assets/fonts/` with their licences: Open Sans and Roboto (Apache 2.0), the
others SIL OFL 1.1. A font a theme adds also goes into `Assets/Credits/NOTICE.txt` and `Credits.yaml`,
which the Credits page shows. The engine applies no OpenType features, so `Tools/ArtPipeline/build_fonts.py`
cuts a font whose digits are old-style to its lining figures.

A form's **materials** (wood, paper) are textures in `Assets/Materials/UI/`, made and registered by
`Tools/ArtPipeline/build_ui_textures.py`. The start scene names each on a widget outside its canvases
("UI Material Wood Dark"), so it loads with the scene and goes into a game's asset pack;
`KestrelMaterials` binds them and `KestrelChrome.Dress` puts them on a part. Without one the part shows
its plain fill.

Checks: `ThemeChecks` (tokens, contrast, live swaps), `HudSeamChecks` (problems, figures, every part and
paint of a form), `KestrelHudLayout.*` (every panel at 100 and 200 % in every theme; at 300 % the tools and some panels still overlap, only the messages are held off the speeds: labels fit,
panels stay on the screen and apart, from the messages, the undo buttons, a tool's line, the frame rate's corner and the legend too) and `KestrelUiThemeVisualEvidence.*`
(`OLO_KESTREL_THEME_VISUAL=gl` or `vulkan`, with `OLO_KESTREL_THEME_4K=1` at 3840×2160), which writes a picture of every panel.

Today's widgets have no click event, visibility flag or pointer-over-UI query for scripts. `UiWidgets.cs`
works around each one; #1929 tracks the engine side.
