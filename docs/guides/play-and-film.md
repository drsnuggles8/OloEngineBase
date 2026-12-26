# Play and film: one check for motion

**Use this for every "captured in motion, looked at" line, instead of a capture script of your own.**
It plays an input at fixed steps, moves the camera along a planned path, and saves numbered pictures,
one contact sheet and one data row per picture (issue #2161). It opens no window.

```bash
python scripts/film/film.py check kestrel-lift-ride            # no GPU: files, names, camera
python scripts/film/film.py run kestrel-lift-ride --backend both
```

The tool reports facts about the files. It never says that a film looks right: open the sheet, then
the pictures that matter, and say what you saw.

## The order that saves a GPU slot

1. `check` the plan. It needs no GPU claim and no GPU.
2. On the owner's PC, claim the GPU ([task-loop §2c](../process/task-loop.md#2c-claim-the-gpu-box-before-you-measure-on-it)).
   A film is a correctness run. Its frame times are not a benchmark: every picture is read back.
3. `run` it. `run` checks again first and films nothing when the check finds a problem.
4. Release the claim, then look.

The binary is `OloEngine-Tests`, from `build-cached`'s Release configuration. `--config Debug` or
`--exe` names another. A plan that opens KESTREL needs a tree configured with
`-DOLO_GAME_PROJECT=KestrelProject`.

## What a run proves

| fact | how |
|---|---|
| Two runs of one plan are the same | Every step is a fixed step of the engine and of the game's clock, with the engine's time mocked and its random stream seeded. `--repeat 2` films twice and compares every row, the draw counts included. |
| Taking pictures did not change the run | The check plays the same steps with rendering off. `run` compares each film's rows, state digests included, with the check's. |
| Both backends played the same thing | Both are compared with the same check. |

A world without a game module has no state digest. Its rows still compare the camera, the clock and the
columns, and the tool then says that the game's state was not compared.

Not compared: frame times and pixels. Both are in the row (`timing`, `image`) for you to read. A row's
draw counts and CPU time are those of its own step, all its `views` together. The GPU's time comes back some frames
late, so it is named `gpu_ms_of_an_earlier_frame`.

## Commands

| command | what it does |
|---|---|
| `check PLAN` | The dry run. Reports missing files (the plan's, and every asset its scene names), entities that do not exist, with the closest name, and a camera inside the ground, a tree or an object's box, with the step and place. |
| `run PLAN [--backend opengl\|vulkan\|both] [--path P] [--repeat N]` | Check, film, compare, contact sheet. |
| `pair PLAN --before EXE --after EXE` | The same plan with two builds, each with the shaders and assets of its own checkout. The sheet has them side by side, and the rows say whether the two play it differently. Both builds must contain this tool. |
| `live PLAN --port N` | The same poses in a running editor, through MCP. See below. |
| `compare DIR DIR` | Compares the rows of two runs. |
| `sheet DIR` | Makes a contact sheet again. |

Output goes to `OloEditor/assets/tests/visual/films/<id>/`, which is git-ignored: `check/`,
`opengl_Deferred/` and so on. Each folder has `frames/0000.png`, `sheet.png`, `rows.jsonl`,
`film.json` (the build, the problems, the notes) and `run.log`. A sheet holds up to 48 pictures,
evenly spread, and says when it leaves some out. A run replaces the folders an earlier run wrote, and
refuses a folder that holds anything else.

## A plan

A plan is a JSON file, for example [kestrel-zoom.json](../../scripts/film/plans/kestrel-zoom.json).
Plans worth running again live in `scripts/film/plans/` and are named without a path. An unknown key
is refused, so a misspelt one cannot film something else.

| field | meaning |
|---|---|
| `project` | An `.oloproj`. Every path is relative to `OloEditor/`, except a `scene` in a project, which is relative to its `Assets/`. |
| `input` | Exactly one of: `scene`; `fixture` with `configuration`, `configuration_id` and `seed` ([headless fixtures](headless-game-fixtures.md)); `save` (an `.olosave`); `trace` ([command traces](command-traces.md)). |
| `start_instant` | Play without pictures to this instant of the game's clock first. |
| `pace_level` | The clock's speed level while filming. Default: the world's own. In KESTREL 1 to 5 are time-lapse and 6 is the watch speed, one second a second: use 6 to judge how people move. |
| `pictures`, `steps_per_picture`, `step_seconds` | How many pictures, and the steps from one to the next (default 1 step of 1/60 s). Every step is rendered, so motion vectors and temporal effects are those of play. |
| `warmup_frames` | Frames rendered at the first pose with the world held (default 60). A KESTREL valley needs 180 until its trees, ground and exposure have settled. |
| `picture` | `width`, `height`, `path`, `quality`, `upscale`, `msaa`, `taa`, `exposure`. Absent: 1920 by 1080, Deferred (whatever the scene names) and the renderer's own sample count. The rest then stays as the scene was authored, with the project's quality setting over it. |
| `camera` | `fov`, `near`, `far` and one move, below. |
| `ground_clearance` | Metres the camera must stay above the ground (default 0.5). |
| `may_be_inside` | Objects whose box the camera may be in, such as a sky dome. |
| `entities` | Must exist. Each row records where they are. |
| `hide` | Root entities whose UI is taken off the picture. The game's C# does not run here, so a HUD it fills would stand empty. |
| `interface` | `false`: none of the scene's own interface is drawn, signs over the world included, as in KESTREL's picture mode. Then `hide` names nothing. Default `true`. |
| `views` | State-view cells for each row: `{ "view": "Kestrel.Clock", "column": "SecondOfDay", "row": 0 }`. |

Yaw 0 looks along -Z and grows to the right. Pitch is positive looking down, as in
`olo_camera_set_pose`.

- **`path`**: keys with `at` (0 is the first picture, 1 the last), `position`, and `yaw` and `pitch`
  or `look_at`. `"cut": true` jumps to a key instead of travelling to it. One key is a fixed pose.
- **`flight`**: at least two places, each with `position`, and `yaw` and `pitch` or `look_at`. One smooth
  curve through them at one speed with a soft start and stop, lifted over the ground and, between places
  over the terrain, never swinging out over its edge: the flight of
  KESTREL's [picture mode](kestrel-picture-mode.md).
- **`zoom`**: `target`, `from` and `to` in metres, `yaw` and `pitch`, each one number or two for the
  first and last picture. The distance changes by the same factor in every picture.
- **`follow`**: rides on `entity`, or on one `instance` of its instanced mesh (a chair, a skier), at
  `offset`. The camera reads where the target was drawn one step ago.

`position_above_ground`, `look_at_above_ground` and `target_above_ground` take y as a height over the
terrain. Use them: a hand-written height is how a camera ends up in a hill.

## What the check cannot see

It says so in a `note`, never by silence: plants of a layer whose mesh does not load are checked as
plain cylinders, ground cover (grass placed round the camera) is not checked, a splat map that thins a layer does not exist without a GPU, a streamed terrain is
not loaded, a tilted one has no height at a place, the distant terrain around a recipe's own height field is not checked, and neither is an
object whose mesh did not load. It cannot see a camera that looks
the wrong way or a subject that is too small. That is what looking is for.

## In a running editor

`film.py live PLAN --port N` takes the check's poses in an editor attached with write access
([run-oloengine](../../.claude/skills/run-oloengine/SKILL.md)). It pauses the game, steps it, puts the
game's own camera at each pose and takes a fresh screenshot. Use it for what only the editor shows:
the C# HUD, the present, a world you built by hand (`--as-is` films the game that is playing). The
editor has its own scripts and starting steps, so its rows are not held against the check's: each has the
editor's own clock and digest, and the statistics of a frame of the same held view. It cannot load a fixture, a save or a trace: film those
with `run`. It refuses an editor with another project open, and a primary camera that is attached to
another entity. It stops when the editor's scene changes during the film (Play started or stopped): every camera write names
the scene object the film started in (`expectSceneInstance`), so a pose never lands half in another scene. A screenshot
whose wait for fresh frames timed out (`settleTimedOut`) stops it too. `views` needs `olo_game_state_views` (#2160).
The game stays paused at the end.

## For a module and its host

A film has no Application, no window and no real time. `GameModuleHost::IsHostTimeFixed()` is true
while one plays: the module's frame presentation then works from the `frameSeconds` it is given, and
no wall-clock budget may cut a step short
([native-game-module.md](native-game-module.md)). The callback must also bring everything that a module otherwise
draws only when an application runs, from the first call on: KESTREL's buildings and snow come this way. The runner is
[FilmTest.cpp](../../OloEngine/tests/Rendering/Film/FilmTest.cpp). Its plan, camera and clearance code
is `Film.h` beside it, tested by `FilmPlan`, `FilmCamera` and `FilmClearance`.
