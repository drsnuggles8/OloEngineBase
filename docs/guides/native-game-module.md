# Native game modules

**Anything another game could use goes in `OloEngine/`. A game's rules, content, balancing and data go
in its project, and its simulation code goes in the project's native game module: `OloEditor/<Project>/Source/`.**
[ADR 0027 §3–§4](../adr/0027-kestrel-lives-in-the-engine-repo-as-a-second-project.md#3-the-enginegame-boundary)
decides this; [#1731](https://github.com/drsnuggles8/OloEngineBase/issues/1731) built it. KESTREL's
module is `OloEditor/KestrelProject/Source/`.

## Which side does a piece belong on?

Ask whether a second, different game (a city builder, a survival game) would want the piece
**unchanged**.

| It is… | It goes in | Example |
|---|---|---|
| a capability with no game rule in it | `OloEngine/` | the command queue, state views, the scheduler, a snowpack grid, crowd rendering |
| a rule, a number someone balances, a named thing in the game | the module | which rate a probe may have, lift capacity, what a skier wants |
| data a designer edits | the project's `Assets/` | the valley's climate table, building definitions |
| presentation and input glue | the project's C# assembly | HUD, menus, build-mode input |

Three checks that settle most doubtful cases:

- **Does the type name a game concept?** `LiftComponent` is the module's. `GameCommandQueue` is the
  engine's.
- **Would the engine's tests need the game to test it?** Then it is game code. `OloEngine-Tests`
  never links a module and never depends on KESTREL code. One opt-in renderer evidence test reads
  KESTREL content: `CrowdVisualEvidenceTest` loads `KestrelCrowd.olo` only when `OLO_CROWD_MATRIX=1`
  is set and a GPU is present; it skips otherwise.
- **Is it generic but only one game uses it today?** It still goes in `OloEngine/`. Moving code out of
  `OloEditor/KestrelProject/` also changes its licence from KESTREL's to the engine's BSD, so name the
  move in the PR body ([AGENT_GUIDE.md](../../OloEditor/KestrelProject/docs/AGENT_GUIDE.md#when-this-guide-applies)).

## Building with a module

```powershell
cmake --preset dev-cached -DOLO_GAME_PROJECT=KestrelProject   # the option is sticky in the build tree
```

`OLO_GAME_PROJECT` is the name of a project directory under `OloEditor/`; the default is empty. With
it set, `OloEditor/<Project>/Source/CMakeLists.txt` is built as a static library and linked into
`OloEditor`, `OloRuntime` and `OloServer`. Engine objects do not change, so the compiler cache is
shared with a tree configured without it. Targets, for a module named `Kestrel`:

| Target | What |
|---|---|
| `Kestrel-GameModule` | the static library |
| `Kestrel-GenerateBindings` | OloHeaderTool in module mode over the module's headers |
| `Kestrel-Tests` | the module's GoogleTest binary (`BUILD_TESTS` on) |

Build the tests (and the apps, which now link the module) through the build lock, as for any target:

```powershell
pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command `
  'cmake --build build-cached --target Kestrel-Tests --config Debug --parallel 6'
```

The project file names the module it needs:

```yaml
Project:
  Name: KESTREL
  GameModule: Kestrel
```

**A binary that was not linked with that module refuses to open the project**, with an error naming
the module and the configure option, and exits non-zero (the editor shows the same sentence in a
dialog when it stays open). The reason is data loss, not tidiness: a scene's game components are
unknown keys to a binary without the module, they would be skipped on load and missing from the next
save. A scene saved with a module records it (`GameModule:` at the top of the `.olo`) and is refused
the same way if loaded without it.

The other direction is allowed: a binary built with a module opens a project that names none
(SandboxProject), and there the module contributes nothing: no Add Component entries, no serializer
blocks, no systems.

## What a module is made of

`Source/CMakeLists.txt` is one call, `olo_add_game_module(<Name> NAMESPACE … SOURCES … TEST_MAIN … TEST_SOURCES …)`
([cmake/GameModule.cmake](../../cmake/GameModule.cmake)). The directory is the module's header scan root
and its include root.

The module implements one function and registers four kinds of thing through it, plus an optional state digest,
optional content definition types and an optional app shell
([GameModule.h](../../OloEngine/src/OloEngine/Project/GameModule/GameModule.h)):

```cpp
void OloEngine::RegisterGameModule(GameModuleRegistry& registry)
{
    RegisterGeneratedGameComponents(registry);   // every `struct *Component` under Source/
    Kestrel::RegisterProbe(registry);            // systems, commands, state views, save-game behaviour
}
```

### Components

Declare a `struct *Component` in a header under `Source/`, in the module's namespace. OloHeaderTool
generates the rest into the module's **own** output root, never into the engine's generated files or
`OloEngine-ScriptCore`:

- `Source/Generated/GameModuleComponents.Generated.cpp`: scene-YAML serializer, the inspector field
  table, read-only C# accessors and the registration.
- `Assets/Scripts/Source/Generated/*.cs`: a getter-only C# class per component, in the project's
  assembly.

Both are tracked in git. Rules that differ from an engine component:

- **Every member must be serializer-trivial** or carry `OLO_SERIALIZE(Skip)`. There is no hand-written
  serializer fallback in a module; the tool stops with an error naming the member.
  `OLO_SERIALIZE(Clamp/Reject, …)` work as in the engine
  ([component-serializer-codegen.md](../agent-rules/component-serializer-codegen.md)).
- **What the tool refuses besides that:** a `Ref<T>` member (store an `AssetHandle` and resolve it at
  run time), a base class (inherited members would be left out of the scene), `class` instead of
  `struct`, a component declared outside the module's namespace or inside another type, and an empty
  struct (EnTT stores no instance for an empty type; give a tag component an
  `OLO_SERIALIZE(Skip) u8 Tag = 0;`). Engine types are spelled qualified in a module header:
  `OloEngine::AssetHandle`, `OloEngine::UUID`, `OloEngine::TArray<T>`.
- **The scan is line-based, so a header keeps to its shapes:** `struct <Name>Component` starts its own
  line (not the line of its `namespace`), a component is not defined inside `#if`/`#ifdef` (an include
  guard is fine), two members may not map to one scene-file key (`Rate` and `m_Rate`), a member whose
  struct type shares its name with another struct (a module `Settings` beside an engine
  `Settings`, qualified or not) is refused rather than guessed, and an `alignas(...)` member is
  refused. Each is an error naming the component, before any file
  is written.
- **Generated accessors are checked too:** an `OLO_PROPERTY` name may not be a C# keyword, two
  properties may not produce the same accessor name, and a custom `Get=` expression sees the component
  `const`. The generated files never go inside the engine's sources or `OloEngine-ScriptCore`, and
  the project's `.csproj` must compile both generated C# files (checked before each build of that assembly, on the Compile items MSBuild evaluates).
- **Every source file includes `"OloEnginePCH.h"` first**, like an engine source: the module target has
  no precompiled header of its own, and the engine headers parse only in that include order on
  Windows.
- **`OLO_PROPERTY()` exposes a field to C# read-only.** There are no generated setters.
- **Every component declares its save-game behaviour** in `RegisterGameModule`:
  `registry.SetSaveGameSerializer<T>(fn)` or `registry.ExcludeFromSaveGames<T>("why")`. A component
  with neither fails the module's registration at start-up. A checkpoint holding a module component
  the active module cannot restore (the save was copied into a project without the module) fails to
  load instead of coming back without that state.
- A name that collides with an engine component is refused by the tool, and by the registry for a
  component registered by hand.

The editor draws a module component from its field table: authored fields are editable with their
clamp bounds and undo, `OLO_SERIALIZE(Skip)` fields exposed with `OLO_PROPERTY()` are shown read-only
(so Play is observable), and a field whose type the generic drawer has no widget for is listed as not
editable. An edit on a prefab instance marks the component overridden, as for an engine component.
Scene copy for Play, entity duplication, prefabs, scene YAML, streamed regions (`.oloregion` files
record the module like a scene and are refused without it), save-games and the editor's structural
automation commands all carry module components.

Not wired, on purpose or not yet:

| Touch-point | State |
|---|---|
| C# property setters, visual-script Set Field | never: both would write module state without a command |
| Lua | not wired; KESTREL scripts are C# |
| MCP `olo_entity_set_field` on a module component | not wired; the inspector and scene files are the edit paths |
| Network replication | not wired; the engine replicates a fixed component set |
| `.scenebin` typed binary records | an entity carrying a module component is stored as a YAML record inside the sidecar, which is correct and unaccelerated |

### Systems

```cpp
registry.AddSystem("Kestrel.Probe", &SimulateProbes).Reads(Clock::kClockChannel).Writes(Probe::kStateChannel);
```

A system that changes authoritative state reads simulated time from the module's clock, never the
step's `Timestep`: the state at a simulated instant must not depend on how many engine steps reached
it (D-4), which the foundation invariance suite checks ([command-traces.md](command-traces.md)).

Module systems join the gameplay schedule after the engine's and run once per simulation step, only
while a project that names the module is open. They are checked against the engine's schedule when the
module registers: an `After`/`Before` naming a system that does not exist, an engine system's name or a
cycle refuses the whole module at start-up, with the scheduler's reason in the log. The rules of
[.claude/rules/gameplay-scheduler.md](../../.claude/rules/gameplay-scheduler.md) apply unchanged:
declare the real reads and writes, and mark nothing `Parallelizable()` without the audit. Engine
channel names are in [GameplayChannels.h](../../OloEngine/src/OloEngine/Scene/GameplayChannels.h);
a module prefixes its own system and channel names with the module name.

**Render state built from simulation state goes in the frame presentation, not a system.**
`registry.SetFramePresentation(&Present)` runs once per displayed frame, inside `Scene::RenderRuntime`,
with the frame's real seconds; a system runs zero or more times a frame at the fixed step, so render
state it writes moves at the step rate and its previous-frame transforms (motion vectors) are wrong on
frames that run no step or several. The callback reads the module's state and writes only its own
runtime-owned render entities. The editor's render throttle skips the call, so a callback that moves
something in real time measures the time since its last call. KESTREL's guest crowd is the worked example
([guests.md](../../OloEditor/KestrelProject/docs/gameplay/guests.md#on-screen)).
A module that measures real time itself, or skips a host with no window, asks
`GameModuleHost::IsHostTimeFixed()` first: while a [film](play-and-film.md) plays it is true, the
callback works from the `frameSeconds` it is given, and no wall-clock budget cuts a step short.

**A game's own simulated time is the game's.** The gameplay schedule runs once per engine step, so it
advances with engine time and no faster. The editor, the runtime and the headless server step it at the
fixed step (`Scene::OnUpdateRuntimeFixed`: `Application::GetFixedTimeStep()` of engine time, at most 15
steps in one frame to catch up after a slow frame); a caller that drives `Scene::OnUpdateRuntime(ts)`
itself (the tests) steps it by the timestep it passes. A game that needs faster time, or time with a calendar, runs its own clock
from one system: the step's `Timestep` is the engine time that step covers, never a wall-clock
measurement, and the game decides how much simulated time that is. KESTREL's clock is the worked
example ([simulation-clock.md](../../OloEditor/KestrelProject/docs/validation/simulation-clock.md)):
its speed changes how many of its own ticks one engine step covers, never what a tick does.

### Commands and state views

**Nothing outside the module writes its authoritative state.** C# input and presentation submit a
command; UI reads a state view. A script (C#, Lua or a visual-script graph) that asks to destroy an
entity carrying a module component, or to instantiate a prefab that holds one, is refused with an
error: spawning and removing game entities are module commands too.

- A **command** is a named, trivially copyable payload struct with a validator and an apply function
  ([GameCommands.h](../../OloEngine/src/OloEngine/Project/GameModule/GameCommands.h)). `Submit` runs the
  validator at once and returns a receipt: accepted and queued, or refused with a reason. The scene
  applies the queue in submission order at the start of every simulation step, and once per frame
  while paused; each command is validated again there, and one that no longer holds is refused,
  logged, and its reason kept for `GetOutcome`.
  A transactional apply can also return a refusal, leaving state unchanged. A void apply reports
  success. KESTREL construction stages the site and ledger together so either both changes land
  or the command returns a refusal.
  `GetOutcome` answers `Queued` for every command still waiting, however many there are; the
  bounded history (`kOutcomeHistory`, 1024) holds finished outcomes only.
  `SetObserver` hooks the command point: the observer sees each finished command with its id,
  payload, verdict, command point and whether a step followed it. The trace recorder is built on it
  ([command-traces.md](command-traces.md)). Besides C#, a command can be submitted from OloServer's
  console (`submit <name> <payload hex>`) and from MCP (`olo_game_submit_command`).
- A **state view** is a named table the module publishes: a row count and one packed array per column
  ([GameStateViews.h](../../OloEngine/src/OloEngine/Project/GameModule/GameStateViews.h)). A reader
  takes a whole column with one call. KESTREL's slice simulates at least 20 000 skiers, so there is no
  per-entity call and no managed object per row anywhere in this interface. Column types are `f32`,
  `i32`, `u32`, `u64`, `i64` (money: KESTREL's ledger publishes balances in it) and `vec2` to `vec4`.
  `GameState.GetVersion(view)` rises by one per publish and never repeats across a save-game restore
  (the store drops its views but keeps counting), so a reader may cache columns until it changes.

From C# (`OloEngine-ScriptCore`): `GameCommands.Submit(name, payload)` and
`GameState.ReadColumn(view, column, ref buffer)`. The project's assembly wraps them with typed
helpers; `Kestrel.KestrelProbes` and the `Kestrel.ProbeSelfTest` script are the worked example. A C#
payload struct mirrors the C++ one field for field; a payload of the wrong size is refused.
The building preview uses a read-only KESTREL binding to the same validator the placement command
runs, so the input tool can draw the native quote and explain a refusal before the click.

### State digest

A module may register one digest of its authoritative state:
`registry.SetStateDigest(fn)`, where `fn(const Scene&)` returns a `GameStateDigest` (scheme, version,
64-bit value, NaN count). The engine never looks inside it. It only carries the value to the places
that show it: the editor's MCP tool `olo_game_state_digest`, OloServer's console command `digest`
(also logged after each scene load), and `GameModuleHost::ComputeActiveStateDigest` for tests. Two
digests compare equal only with the same scheme, version and value.

Build the digest with `CanonicalHasher` (`OloEngine/Core/CanonicalHasher.h`). It writes typed values
little-endian, folds `-0` into `+0` and every NaN into one canonical NaN, frames strings and sections
so adjacent values cannot be re-split, and hashes with XXH64 (`Hash::XXH64`, checked against the
reference values). Which state is covered, in which order, is the game's definition. KESTREL's is
[deterministic-core.md](../../OloEditor/KestrelProject/docs/validation/deterministic-core.md).

### Save version

A module versions its saves with one number, `registry.SetSaveVersion(n)` (1 when never set),
bumped once per change to the layout of any save block it writes. A save records the module's name
and save version twice: in the file header (`GameModuleHash`, `GameModuleSaveVersion`, and
`GameContentHash` for the content the world is pinned to), so the load
list shows an incompatible save and why without reading the payload, and at the head of the payload,
with the module's state digest. Loading:

- **Another module, or another save version, is refused before anything is restored.** There are no
  migrations ([binary-format-versioning.md](../agent-rules/binary-format-versioning.md)).
- **A save pinned to other content is refused** unless the module names that content's fingerprint
  (`registry.AddLoadedContent`): then the world goes on with today's content, and the log says so. Name
  one only when every ID it had is still there and means the same.
- **The restored state must reproduce the saved digest, when the module registers one.** A module
  without a state digest saves none, and its loads skip this check. It is computed on the staged world before
  the commit, so a mismatch is refused with the scene untouched and both digests in the log.
- **A refused save is backed up** to `Saves/Incompatible/<slot>-<crc32>.olosave` before anything can
  overwrite it, and `SaveGameManager::GetLastLoadFailure()` holds a message for the player that names
  the versions and the copy (scripts: `SaveGame.LastLoadFailureMessage`, Lua
  `SaveGame.GetLastLoadFailure()`). A save about to overwrite a file this build cannot load backs
  that file up first, and is refused if the copy cannot be made. A file whose header matches the new
  save (same module, save version and content: an older state of the same world) needs no copy, so a
  world pinned to content the project no longer offers ([D-1](../../OloEditor/KestrelProject/docs/content/modding-and-sharing.md#d-1))
  does not copy its previous save on every autosave; saving it logs that it loads only where its
  content is present.

### Content definitions

A module declares its gameplay definition types with `registry.SetContentScheme("<game>-content")` and
`registry.AddContentType(schema)`; the definitions themselves are `.olocontent` data files in the project.
`GameModuleHost::GetActiveContent()` loads and checks the definitions for the project. Each world
pins that snapshot at runtime start. Module systems use `GameModuleHost::GetSceneContent(scene)`
and C# reads its scene's pin through `GameContent`. Checkpoints carry the pin's fingerprint and
require matching project content before replacing the world.

A module can register a `SetWorldStart` callback to initialize authoritative inputs from the
loaded scene before script startup. Terrain consumers that require authored heights can pass
`Scene::TerrainHeightSource::Authored` to `Scene::CpuTerrainHeights`.
The schemas, the file format, the validator and the fingerprint are in
[content-definitions.md](content-definitions.md).

### New world

A module builds its starting state in one place: `registry.SetNewWorld(fn)`, where
`fn(Scene&, const GameNewWorldParams&)` reads the authored scene and the parameters (a seed, and
module-defined data) and creates what the scene does not author
([GameWorld.h](../../OloEngine/src/OloEngine/Project/GameModule/GameWorld.h)). Hosts call it through
`Scene::PrepareNewGameWorld`, once per scene: `Scene::OnRuntimeStart` calls it with no parameters
(the editor's Play, a new game in `OloRuntime` or `OloServer`), the fixture runner calls it first
with the sample's seed and the fixture's `data`, and `OloRuntime` calls it first with the parameters an
[app shell](#app-shell) opened the scene with. So a fixture and a new game begin the same way, and
a fixture's `Prepare` adds only its own content. Create the entities it adds on fixed ids, so two
runs of one scene hold the same world. KESTREL's is
[KestrelWorld.h](../../OloEditor/KestrelProject/Source/Kestrel/Simulation/KestrelWorld.h).

### Command traces and replay

`registry.SetReplayHooks(hooks)` lets the engine record and replay the module's command traces:
its simulated instant, a drive that caps and paces its clock, and descriptions of its pacing,
seeds and digest parts. See [command-traces.md](command-traces.md).

### Headless fixtures

A module with a state digest can register fixture setup, work counters and diagnostics via
`registry.SetFixtureHooks(hooks)`. See [headless-game-fixtures.md](headless-game-fixtures.md)
for the OloServer command and report schema.

### App shell

A module can put a front end around its scenes in `OloRuntime` (a launcher, a title menu, a playtest
harness) with `registry.SetAppShell(hooks)`, a table of plain functions
([GameAppShell.h](../../OloEngine/src/OloEngine/Project/GameModule/GameAppShell.h)). `OloRuntime`
names no game: it calls the table only through `GameModuleHost::GetActive()`, so a project without
the module, or a module without a shell, runs exactly as it would without one. The editor and the
server never call it.

| hook | when `OloRuntime` calls it |
|---|---|
| `Start` (required) | once, after the project and its scripts are ready, before the start scene opens. Answers `Active`, `Inactive` (no other hook is called) or `Refused` with a reason (the runtime exits with it). Under `--verify-package` it is called with `Interactive == false` and may refuse the package, but must not start. |
| `SceneChanged` | after a scene becomes the running one (after its `OnRuntimeStart`, before its first update, with the scene), and when a scene the shell asked for was refused (with no scene) |
| `Frame` | each frame after the scene's update; returns nothing, open a scene (with a save slot, or as a new game with the parameters `NewWorld` reads: `GameAppShellRequest::OpenNewGame`), quit, or fail. A scene whose parameters `NewWorld` refuses is a refused scene |
| `Draw` | in the ImGui pass, while a scene runs and no other is opening |
| `DrawOverlay` | in each running scene's UI pass, after the scene's own UI, with `UIRenderer` begun at framebuffer pixels (`Scene::SetUIOverlay`): the game's own styled screens, over any scene, paused or not. It only draws what `Frame` or `Draw` prepared |
| `KeyPressed` | on each non-repeat key press, before the runtime's own keys |
| `MouseEvent` | on each mouse button and wheel event, before the runtime's own handling; true marks it handled. For screens that hold a `ScopedGameplayInputCapture` (which hides polled input from the game) and so read the mouse as events |
| `TextTyped` | on each character the player types, for a text field on such a screen (the game's own typed text is empty while a screen captures its input); true marks it handled |
| `CloseRequested` | when the player closes the window; false keeps the game open (KESTREL: until a save has been written), and the shell quits through `Frame` when it is ready |
| `Close` | once, when the runtime shuts down, before the running scene stops |

The shell's state is the module's own (file-static in the module); the registry holds only the
table, so it goes away with its module. KESTREL's playtest launcher is one
(`Kestrel/Playtest/PlaytestShell.cpp`), built only on Windows like the package that ships it. The
`runtime-names-no-game` pre-commit check fails if anything under `OloRuntime/` names a game module.

## Tests

`<Name>-Tests` is built only with the module configured. Run it directly:

```powershell
build-cached\GameModule\KestrelProject\Debug\Kestrel-Tests.exe --gtest_filter=KestrelProbe*
```

Its `main` registers the module and opens the real `.oloproj`, so every test runs with the module
active through the same path the apps take. The engine half (the registry, the project refusal, the
touch-points, commands and views) is tested in `OloEngine-Tests` with a module the tests define
(`OloEngine/tests/GameModule/`), in the default configuration every CI job builds.
