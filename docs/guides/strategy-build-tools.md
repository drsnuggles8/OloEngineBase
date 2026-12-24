# Strategy camera and build tools

Open `OloEditor/KestrelProject/Kestrel.oloproj` and enter Play. This scene uses the slice's real mountain: a 10 x 10 km Copernicus GLO-30 crop at true scale, world Y = 0 at 800 m elevation ([real-terrain-import.md](real-terrain-import.md)). Its entity keeps the tag `Prototype Massif`, the name `StrategyBuildMode` finds it by.

| Input | Action |
| --- | --- |
| Right drag | Turn and tilt round the place under the pointer |
| Wheel | Zoom to the place under the pointer, between 20 m and the full mountain view |
| Middle drag | Move the ground with the pointer |
| WASD, arrow keys, or viewport edges | Move over the mountain, faster the further away |
| Q/E, Page Up/Down | Turn and zoom round the middle of the view |
| 1–5 | Select ticket office, ski school, restaurant, parking, or hut |
| T | Start drawing a piste |
| L | Select the lift tool's next unlocked lift type; past the last, put it away ([lift tool](#lift-construction)) |
| **Build** in the dock | Open the build menu: choose a building by name and price ([kestrel-game-ui.md](kestrel-game-ui.md#build-menu-and-map-overlays)) |
| **Slope**, **Runs** in the dock | Show the slope or run-difficulty overlay on the whole mountain |
| Left click / Esc | Confirm the green preview or cancel the active tool |
| Ctrl+Z / Ctrl+Y | Undo the selected building, or the newest step that can still be undone; redo the last correction |
| Space, - / = | Pause or resume, slower or faster ([kestrel-game-ui.md](kestrel-game-ui.md)) |
| Left click a lift (no tool active) | Open its info panel |

While a tool is active, one line at the lower left says what to do next or why it cannot be done here. Rest the
pointer on it for the numbers and the tool's keys. A command refused without a tool's line is a notice at the top.

## Trail construction

Choose **Build → Pistes → Draw a piste** or press **T**. Click the top station of a lift, a few places down the mountain, and the bottom station. A band on the snow follows the pointer in the difficulty colour. The game adds the short curves at the stations and leads the piste beside the lift, round towers and buildings. A card beside the pointer shows length, drop and the steepest part. What cannot be bent into place is marked red, and the card stands there and says what to do.

| Input | While a piste is drawn |
| --- | --- |
| Click | Add a point. A ring shows that the pointer has caught a station or a point of a piste |
| **F** | Finish at the bottom station, from any point |
| Drag a round handle | Move that point |
| Drag a small handle at the side, or **[** and **]** | Change the width at the selected point |
| Click the finished piste | Add a point there |
| **X**, **Shift-click** | Select the next point; move the selected one |
| **Backspace**, **Delete** | Take back the last point; remove the selected one |
| **R** | Sign the piste with the difficulty it turns out to have (first), or with one you choose |
| **F2** | Name it |
| **Enter** / **Esc** | Build it as far as you have clicked / put the tool away |

Press **F2**, type a name and press **Enter** to keep it. Text follows the active keyboard layout. Hold Backspace to delete repeatedly. A rejected purchase keeps its reason visible until the next edit or retry. Editing a sketch is free. One piste has at most 12 clicked points; build it and start the next one from its end to go on. **Slope** helps to plan a descent.

The run's markers and signposts appear by themselves with its name, number and colour, and a rope hangs across it until you open it ([signs](../../OloEditor/KestrelProject/docs/gameplay/piste-network.md#signs)). **Build → Pistes → Move or remove signs** changes one: click picks it up and puts it down, Delete removes it, R puts all of them back.

Open **Runs** to inspect the named piste. To branch, press **T** again and click a point of a piste or a station when the ring shows. End at a point farther down to rejoin. Two pistes that cross need a common point. A piste may pass under a chairlift where the chairs run high enough above the skiers. **Ctrl+Z** refunds an eligible placement, **Ctrl+Y** rebuilds it. Undo a dependent branch first.

Select a piste on the ground or in **Build → Built**. Choose **Open** (Ctrl+G) without a test or **Close** (Ctrl+L). On a closed piste, **Edit piste** brings its points back, to be changed in the same way. Enter buys the replacement. Esc leaves the piste as it is. A piste built before curves is offered in its smooth form. Before first opening use **Undo build**. After opening, **Demolish** (Ctrl+Delete) is paid and closing never restores the refund.

On a lift, choose **Test**, watch the simulated time remaining, then choose **Open return piste** for each closed section and **Open** for the lift. The test costs money. Ctrl+T, Ctrl+G and Ctrl+L remain shortcuts. Esc cancels the tool or closes the active panel. With neither active, the packaged game opens its pause menu ([shipping.md](../ops/shipping.md#kestrel-playtest-candidate)); Editor Play has no pause menu, so there that Esc does nothing.

Building a piste cuts the trees on it in every tree layer, on the start valley as on a test parcel, and an undo plants them again ([construction transactions](../../OloEditor/KestrelProject/docs/gameplay/construction-transactions.md#records)). Grass layers that set `ExclusionSplatmapChannel: 7` on a terrain with a CPU splatmap also follow the coarser trail mask. Grading as a tool is a separate task (#1855).

To reproduce the forest check, run `python OloEditor/KestrelProject/Fixtures/make_trail_lab.py` from the repository root. Open the printed scene path in the KESTREL editor and enter Play. This 768 m test parcel uses the sandbox pines and a synthetic 30% descent. Choose Blue with R and draw down the fall line, read the refusal, choose Red and build. Branch between two interior points, then undo twice to restore the forest. The generator writes only into `build-cached/`.

## Toboggan run

Choose **Build → Pistes → Draw a toboggan run** or press **B** (#2185). Click where it starts, each curve down the hill, and the finish. The line on the snow is turquoise where it is easy, yellow where it is fast, and red with arrow heads where it is too fast or too steep; a card says why, at that place. A run that is too fast can be built. Drawn from the bottom up it is the same run.

| Input | While a run is drawn |
| --- | --- |
| Click | Add a point. On a run that is being changed: add one on the line, or take hold of one |
| Drag a point | Move it; a wider corner is a faster curve |
| Drag the outer handle, `[` `]` | Height of the wall outside the curve |
| **V** | None, low or high waves on the stretch after the point |
| **X**, **Del**, **Backspace** | Next point, remove it, take back the last one |
| **F2**, **Enter**, **Esc** | Name, build, cancel |

Test and open the run from its panel, which then says how many of ten ride again. To change it, close it first and choose **Change the run**. How it works: [fun runs](../../OloEditor/KestrelProject/docs/gameplay/fun-runs.md).

## Lift construction

Press L (or choose a row on the build menu's **Lifts** tab) to pick a lift type. Click the bottom
station; the line follows the cursor, the native engineering places the towers, and the tool's line
shows the price, length, rise and capacity (its tooltip adds the towers and the least rope clearance), or the reason it
cannot be built and what to do about it. A second click on a
valid line submits `Kestrel.BuildLift`, which builds the lift's construction record, its two stations
and its segment in the piste network and the operated lift in one transaction; an invalid line is
never sent. Shift+click fixes the top station instead, then each Shift+click pins a tower where the
cursor meets the line (up to four) and a plain click builds; ] and [ raise and lower every tower a
metre; Backspace takes back the latest pin, then the top station, then the bottom station; Esc puts the
tool away. The built lift follows the same lifecycle as a building (Ctrl+T, Ctrl+G, Ctrl+Z before
opening, Ctrl+Delete after). The preview and the built lift are drawn as stand-in boxes for the
stations, towers and rope until #1744 draws the models. The contract, the refusals and the crossing
check: [lift tool](../../OloEditor/KestrelProject/docs/gameplay/lift-tool.md).

## Building construction

Select a building tool and click a site to submit `Kestrel.PlaceConstruction`. The preview reads the
native placement validator for its pose, price and refusal reason, and names the grading and forest
clearing the footprint lies on; the tool sends the price as `QuotedCost` and those as the command's
`Uses`, so the module's checks run on the game's own path. On a slope the placement
[levels the ground](../../OloEditor/KestrelProject/docs/gameplay/construction-transactions.md#level-ground):
a string around four stakes marks the level ground at its height, and the price names its earthworks
("Cost 710 (earthworks 260)"). The lift tool shows both stations the same way and also names the trees it clears there. The command checks the current price, land rights,
terrain, footprint, dependencies and ledger again before committing the building. When both funds
and terrain would prevent a placement, the quote reports the terrain, since the price depends on it. A refusal shows
its reason on the tool's line. The HUD reads cash from the resort ledger.

Press Esc to leave placement mode and click a building to select it. Ctrl+T starts a paid test
run, Ctrl+G opens the building after the test duration, and Ctrl+L closes it. A temporary daily,
weather or safety closure is tracked independently. Ctrl+Z can undo a safe placement before the
first opening; with no building selected it undoes the newest step that can still be undone,
passing over opened steps and steps another relies on. The **Undo** button at the lower left does the
same and is dimmed while there is no such step. That pays back the configured share of its recorded payment. Test-run expenses
stay in the ledger. Ctrl+Y quotes the current definition and checks the site again.

After the first opening, select a replacement tool and press Ctrl+M to pay for a replacement at
the selected building's site. Ctrl+Delete demolishes the selected building, posting a fee and
any configured recovery. Availability and the first opening survive closures and save/load.
Each building records `BuiltAt`, the simulated second of its last build: placement, redo or a paid
replacement. Undo clears it. The HUD's info panel shows it as the build date, with the lifecycle
in words (`Closed`, `Test run`, `Open`, `Closed for now: <cause>`).

The module publishes `Kestrel.ConstructionRecords` (`Id`, `Kind`, `DefinitionKey`, `Center`, `Size`, `Paid`,
`Lifecycle`, `Closures`, `BuiltAt`), `Kestrel.ConstructionHistory` (`Undo`, `Undoable`, `Redo`) and
`Kestrel.ConstructionSite` (`ResortId`, `OwnerId`: the ledger book the site pays from). The save
block is version 9 (version 5 introduced generic records); any other
version fails the load. Buildings are one kind of [construction record](../../OloEditor/KestrelProject/docs/gameplay/construction-transactions.md#records);
lifts, trails, grading and clearing use the same commands.

The construction site is authored in the start scene (`KestrelConstructionComponent` on its own
entity). A new world's opening book comes from the site's `OpeningCapital`, opened by the module's
NewWorld when the world starts ([native-game-module.md](native-game-module.md#new-world)). The
migration of pre-construction prototype checkpoints, which scanned the scene's cube meshes into
reserved footprints, is retired (#1849): saves of other versions are refused (D-6).

## Add a build tool

A tool submits decisions through `GameCommands` and reads state views. The module owns all places,
removals, history, undo, redo and postings, so they are journalled, saved and replayed with the rest of
its state. The engine's build helpers (`OloEngine-ScriptCore/src/OloEngine/Gameplay/BuildCommands.cs`)
follow that shape:

- **`BuildRequest`** follows one command from its receipt: submitted, then `Pending`, then `Applied`
  or `Refused` with the module's reason. Hand it the receipt from `GameCommands.Submit` with the text
  to show on success, and call `Poll()` each frame. `Message` is what the player is told. A tool
  submits one decision at a time: `Track` refuses a second while the first is pending.

  ```csharp
  private readonly BuildRequest m_Request = new BuildRequest();

  void Confirm(BuildingDefinition hut, Vector3 site)
  {
      if (m_Request.IsPending)
          return; // one decision at a time: never submit what Track would not follow
      ConstructionCommands.PlacementRefusal(hut, site, out _, out ConstructionCommands.Uses uses);
      m_Request.Track(ConstructionCommands.Place(hut, site, uses), $"{hut.Name} placed");
  }

  void OnUpdate(float dt)
  {
      m_Request.Poll();          // Queued -> Applied, or Refused with GameCommands.GetRefusalReason
      status.Text = m_Request.Message;
  }
  ```

- **`BuildFootprint`** checks an axis-aligned footprint against terrain normals and other footprints and
  answers a `FootprintFit`: `Fits`, `NoGround`, `TooSteep` or `Occupied`. It covers geometry only.
  Whether the player can pay, holds the land or has unlocked the definition is the game's rule; the
  game's command reports it as a refusal reason. A lift can supply a footprint for each tower, and a
  trail can supply pieces along its route. Grading and clearing are #1855.

`Scene.CreateBuildBox` is used by C# only to show the tool's transient ghost. Native presentation
rebuilds the placed meshes from the construction register. The build menu chooses tools through
`StrategyBuildMode.SelectBuilding` and never submits anything itself.

## Camera and picking

`StrategyCamera` drives an unparented perspective camera. How it should feel, and why:
[camera-and-pointer.md](../../OloEditor/KestrelProject/docs/experience/camera-and-pointer.md). Supply XZ focus
limits, zoom limits, and upper and lower bounds that enclose the terrain and colliders, place it with
`LookFrom` (a cut), and call `Allow` each tick to say what belongs to the camera: the keys and the
screen's edge, the pointer, the wheel. The engine does the rest once per **displayed** frame, not on the
script's 60 Hz step, so the camera answers in the same frame and the same at every frame rate.

Four native parts under `OloEngine/Gameplay/Strategy/`, each tested on its own:

| Part | What it does |
| --- | --- |
| `StrategyCameraRig` | The math. An **anchor**, the place under the pointer, keeps its position in the camera's own frame while the camera turns, tilts, zooms or slides, so it cannot drift on the screen. Everything that settles uses the exact solution over the frame, never a share per frame. |
| `StrategyCameraControls` | Buttons, pointer, wheel and keys to one intent per frame. Angles are shares of the screen's height. `StrategyCameraBindings` holds every key and button in one place, for rebinding (#2083). |
| `StrategyCameraDriver` | Reads the input, steps the rig over the scene's physics, writes the camera's transform and holds the pointer during a turn. |
| `SceneViewDriver` | The scene's hook: stepped at the top of `Scene::RenderRuntime`, before the game module's presentation; its camera is drawn where it is, not between two steps. |

The camera stays clear of the ground (a sphere sweep around the whole near plane) and of
**obstacles** the game hands over (`SetObstacles`), for what it draws without physics bodies. KESTREL
sends its buildings and lift stations (`Kestrel/Presentation/CameraObstacles.cpp`). In the way, the camera
tilts up round its anchor by as little as it takes and comes back down afterwards; zooming in ends
where that would take more than 12 degrees. Over the ground it follows the mean height of what is
in view, so bumps do not shake it.

Supply focus and ground limits in the scene frame of the first step. When floating-origin rebasing
shifts the scene, the driver moves the camera, its anchor and those limits by the same amount.
KestrelStart keeps a fixed origin. Tools in a rebasing scene should store placement positions in
absolute coordinates and resolve them into the current scene frame when applying or reverting.

The KESTREL controller queries `Camera.RenderedScreenToWorldRay` against the displayed primary
camera, including its interpolated pose. It converts the top-left viewport input Y to the ray API's bottom-left
coordinate. The ray origin follows a rebase between render and click, and the controller accepts
placement ray hits only from the prototype terrain. The preview rejects
occupied footprints and slopes over 18° across the terrain cells that intersect a footprint. The engine's async GPU editor picker remains available
for authoring tools.

## Verify placement and refund

Launch with `OLO_KESTREL_CONSTRUCTION_TRACE=1` to log the published ledger cash, building count
and history counts alongside the HUD checks.

1. Enter Play and check the HUD funds against Cash in the `Kestrel.LedgerBalances` view for the
   book `Kestrel.ConstructionSite` names (resort 1, owner 1). The start scene contributes 10,000 whole units (1,000,000 ledger hundredths) once.
2. Select the hut and place it on flat ground. Check for one row in `Kestrel.ConstructionRecords` and cash
   of 975,000, shown as 9,750 in the HUD. Undo with Ctrl+Z and check for zero rows and HUD funds of
   10,000. Redo with Ctrl+Y and check
   for the same building ID, a new ledger payment at the current quote and a build date of now.
3. Cancel the tool, select the hut and press Ctrl+T. Funds decrease by the test fee. After one
   simulated minute under the prototype defaults, press Ctrl+G. Ctrl+Z now leaves the building
   and cash in place and shows the reason for the refusal.

The `KestrelConstruction.*` and `KestrelConstructionScript.*` suites cover the command point,
accounting, failure stages, save and digest, time modes and managed binding.
