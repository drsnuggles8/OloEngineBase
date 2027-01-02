# KESTREL picture mode

**F9, or *Picture mode* in the pause menu, stops the mountain, takes every panel away and gives the
player a free camera** (issue #2183), for pictures and films to share. It changes nothing in the game:
no simulation state, no save, no state digest.

To record the running game with another program, use [**F10**](#recording-the-running-game) instead.

## For the player

| | |
| --- | --- |
| Move | `W A S D`, `Q` and `E` down and up; `Shift` fast, `Ctrl` slow. The higher the camera, the faster it goes. It never goes under the ground or off the map |
| Look | Right mouse button. The wheel zooms the lens |
| `P` | Take the picture |
| `F` | Focus on the middle of the view. On the sky nothing is blurred |
| `H` | Hide or show the panel, and the pointer with it: a clean view for a recording program |
| `Esc`, or B on a gamepad | End the film; then show the panel; then leave. `F9` leaves at once |

The panel has four tabs.

- **Picture**: field of view, tilt, blur with a focus distance, *Piste lines* (the built pistes' marks
  on the snow, on by default), and the size: the screen's, twice or
  four times that. *Open the folder* shows the pictures: `KESTREL-0001.png` and so on, in a `KESTREL`
  folder in the player's own Pictures. The file holds the picture and nothing else, and its name says
  nothing about the player, the resort or the day.
- **Light**: brightness, another time of day and another weather. Both are only for the picture and end
  with the mode. *The mountain runs* lets the game go on while the player looks: at the watch speed
  (#2182), the pace of life. The player's own speed comes back afterwards.
- **Film**: a *flight* through up to 32 views the player added, at one speed; a *turn* round what is in
  the middle; and *following* a skier or a chair (`N` takes the next one). A flight and a turn stand
  still for three seconds first, so a recording begins cleanly. The game records no video itself: any
  recording program does, and the screen holds nothing but the mountain.
- **Places**: views to come back to, kept for the next time and for every resort on the same mountain.
  Two KESTRELs open at once share them: each saves or deletes its own place in the file as it is then.

## Recording the running game

**F10, or *Hide the interface* in the pause menu, takes away everything the game draws over the mountain
while the game goes on** (issue #2347): panels, messages, signs, name labels, map overlays, piste lines, the
marks of a tool in hand, the frame rate and the pointer. The signposts at the pistes stay: they stand there.

| | |
| --- | --- |
| Camera, `Space`, `-` and `=` | Work as always |
| `F5` | Makes a quick save. It says nothing unless it fails |
| `F10` or `Esc`, B on a gamepad | Brings everything back as it was, and does nothing else |
| `C` | While the camera follows somebody ([following](../../OloEditor/KestrelProject/docs/experience/camera-and-pointer.md#following-somebody)): from behind, or through their eyes |
| `F8`, `F9` | Bring everything back, then open the feedback form or picture mode |
| Clicks and all other keys | Do nothing |

The first time after the game is started, a line names the key for two seconds. A save that failed, and a
clock that stopped by itself, bring the interface back, so that the player sees why.

`Source/Kestrel/Playtest/HiddenInterface` does it with the same override as picture mode, without a view of
its own (`ScenePresentationOverride::OwnView` off). The HUD's scripts run on and ask `InterfaceState.Hidden`:
**a new key or click in the HUD or a build tool must do nothing while that is true.** What picture mode leaves
out (`Picture::WorkingMarks`) goes here too.

## How it works

| part | where |
| --- | --- |
| The camera: limits, turning, following | `Source/Kestrel/Picture/PictureCamera` |
| The mode: choices, film, pictures, places | `Source/Kestrel/Picture/PictureMode` |
| File names, the pictures folder, the places file | `Source/Kestrel/Picture/PictureFiles` |
| Panel, keys, mouse, pointer | `Source/Kestrel/Playtest/PictureScreen`, called by the shell (`PlaytestShell.cpp`) |

The engine's half is generic and knows no game:

- **`Scene::SetPresentationOverride`** (`Scene/ScenePresentationOverride.h`) draws a running scene from
  another camera, with its own time of day, weather, brightness and blur, without its interface and
  without the entities named in `HiddenEntities`. The scene applies it round the drawing of each frame
  and puts everything back before that call returns. "Without its interface" is every UI canvas, the
  signs the game puts over a lift or a building included. Only the piste lines are the player's choice.
  `KestrelPictureMode.NoSignOfTheGameIsInAPicture` lists every kind of entity in a presented valley as
  the mountain's or left out; a new kind fails there until it is put in one list. A simulation step, a script or a save never sees
  it, so there is nothing to undo. **Put a new option for pictures there or in the camera, never in a
  component, a scene setting or a renderer global.**
- **`ScenePictureCapture`** draws the picture into a view of its own
  ([ADR 0026](../adr/0026-a-scene-view-is-one-struct-and-a-frame-is-one-step-of-the-world.md)). The window,
  its size and the display mode are never touched. It takes the whole picture at once when the memory
  budget allows it, and otherwise cuts it into tiles with a margin that fade into each other. The scene
  and the engine's time stand still meanwhile, so all tiles show one instant. When the memory governor
  left an effect out of the picture, the player is told, also when memory was short before it began. A
  scene that stops drawing for 60 frames in a row ends the capture with a reason.
- **`CameraPath`** (`Renderer/Camera/CameraPath.h`) is the flight: a curve through its points, travelled
  at one speed, climbs included, lifted over the ground and drawn in where it would swing out over the map's
  edge. The ground is looked at cell by cell (`GroundLines`), not at fixed distances, so no narrow ridge is
  missed; the look for the ground in the middle of the view does the same. The
  play-and-film check has the same flight as its [`flight` move](play-and-film.md#a-plan), so one can be
  filmed again without a window.

Rules for a change here:

- **The camera follows what is drawn this frame.** `Mode::PresentFrame` runs after the skiers and chairs
  are placed and before the scene is drawn. A camera moved earlier trails its subject by a frame.
- **What a save holds follows the game's camera, never the picture's**: the weather director, the
  floating origin and scene streaming. So the weather is the one at the place the game's camera looks
  at, wherever the picture's camera goes; the player can choose another for the picture.
- **What is drawn by its distance to the eye asks `ShownView::Eye`** (`Source/Kestrel/Presentation/ShownView.h`),
  not the game's camera: signs, piste marks, how people move at a station. Else they are missing where
  the picture looks.
- **A build tool's drawing on the mountain is named in `kNotInThePicture`** (`PictureMode.cpp`). What a
  script draws on the ground has a name of its own (`kScriptGroundMarkName`) and is out already; the marks
  of built pistes (`PisteMarks::kMarkName`) stay in unless *Piste lines* is off.
- **Creating and releasing the picture's view happens between frames** (`Mode::BetweenFrames`, from a
  game-thread task), never while a scene draws.
- **A picture has the exposure the player sees, and no vignette or chromatic aberration.** The capture
  reads what the window's view has measured and fixes it for every tile. A view of its own would keep what
  its first frame measured, because time stands still, and each tile another value. The two effects are
  measured from the middle of a frame, which a tile does not have.
- **A picture is composed for SDR, whatever the window shows** (`PostProcessSettings::ComposeForSdr`). Read
  back from an HDR window's composition, every highlight over UI white would be the same white.
- **A film goes by real seconds, the keys by a tenth of a second a frame at most** (`Mode::kLongestMove`): a
  slow computer films a flight of 20 seconds in 20 seconds.
- **Borrow the clock's speed** (`SetSimulationSpeedCommand::Borrowed`): the speed a pause resumes at is the
  player's. When the clock stopped by itself during the picture, it stays stopped and keeps its reason.
- **No path on the screen.** The player may be recording, and a path can hold their name. Reasons that
  name a file go to `OloEngine.log`.

## Checking it

`KestrelHiddenInterface` and `KestrelHiddenHud` cover F10, the second with the real HUD. For its look, run
`KestrelUiThemeVisualEvidence` with `OLO_KESTREL_THEME_VISUAL=gl` or `vulkan` and `OLO_KESTREL_THEME_HIDDEN=1`.

`KestrelPictureCamera`, `KestrelPictureFiles` and `KestrelPictureMode` (`Kestrel-Tests`) need no GPU; the
last one holds the state digest and the bytes of a save after a long use of everything against a game
nobody took pictures of. `CameraPath`, `PictureTiles`, `PngWriter`, `ScenePresentationOverrideTest` and
`AllPaths/ScenePictureCaptureTest` cover the engine's half. For the look, in a process of its own per
backend:

```powershell
$env:OLO_KESTREL_PICTURE_VISUAL = 'gl'      # or 'vulkan'
Kestrel-Tests.exe --gtest_filter=KestrelPictureVisualEvidence.*
```

It opens no window and writes the pictures at all three sizes, the panel in every theme, twelve frames
of a flight, and the game against a picture at a lift with guests waiting (`FullLift/`: the game's sign
over the station is not in the picture) to `OloEditor/assets/tests/visual/KestrelPicture_<Backend>/`. Look at them. How a flight
moves is judged in a film of it, on both backends
([play-and-film.md](play-and-film.md)):

```powershell
python scripts/film/film.py run kestrel-picture-flight
```

The film draws its own camera rather than picture mode, so its plan says `"interface": false` to leave
out the same interface.
