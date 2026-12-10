# Command traces and deterministic replay

A command trace records what a game module's world cannot regenerate, so that a replay from the
same initial state reaches the same state digest at the same simulated instants (issue #1849).
The engine owns the trace container, the recorder and the replay driver
([GameTrace.h](../../OloEngine/src/OloEngine/Project/GameModule/GameTrace.h)). The module owns
what its commands mean, its simulated time and its digest.

## What a trace holds

| field | what |
|---|---|
| `initial` | The initial state. `{"kind":"save","save_base64":...}` is a save-game captured when recording began. `{"kind":"fixture","fixture":...,"configuration":...,"seed":"42"}` is a fixture the runner rebuilds exactly, with `scene_yaml`, the text of the scene the fixture names as it was when recorded: a replay loads that, not today's file. |
| `commands` | Every command applied after recording began, from any source (C#, UI, console, MCP, a fixture). Each carries its `sequence` (1, 2, 3 ...), the module's simulated `instant` at its command point, the command `point` (commands sharing one were one batch), `stepped` (false for a paused frame's command point, where no system ran after it), the `payload` as hex, and the recorded verdict (`applied`, or the refusal `reason`). |
| `checkpoints` | The digest and its named parts at an `instant` and `phase`, after the command `after_sequence`. The first is the start. Then one every `CheckpointInterval` instants reached (a simulated day in KESTREL), and the end. The last follows the last command; a reader refuses a trace whose commands no checkpoint checks. |
| `phase` | On commands and checkpoints: where the world was within its instant (`GameReplayHooks::Phase`). KESTREL's is 0 before its world's first instant is delivered and 1 after, so a command applied before the start events at second 0 replays before them, and one applied after replays after. |
| `module`, `build`, `content_fingerprint` | The module, the build ID and configuration, and the content fingerprint (#1843). |
| `seeds`, `pacing` | The module's seeds and RNG state at the start, and its pacing configuration while recording. |
| `external_inputs` | External nondeterministic input. None exists yet; a reader refuses a trace that lists any. |
| `format_version` | 1. A reader refuses every other version. |

Unsigned 64-bit values are decimal strings, so a reader that holds numbers as doubles loses nothing.

Deterministic internal events (a guest's decision, an accrual, a lift arrival, a weather change)
are not in a trace: the replay regenerates them. Diagnostic logging is separate and optional.

**Equality is guaranteed for the same build, configuration and content.** A trace replayed by
another build, or with other content, is best effort. The report says so (`same_build`,
`same_content`, `equality`).

## Checkpoints are keyed by simulated time

Checkpoints and commands are keyed by the module's simulated instant, never by engine step
(D-4). The replay driver caps the module's clock at the next instant it needs, through the
module's `SetDrive` hook, and paces it any way it likes in between. A module's state at an
instant must not depend on how fast it got there. The foundation invariance suite checks this:
the same trace at every speed, with and without the wall-clock step budget, with a moving camera,
under the rendering presets, and through the editor's fixed-step path, reaches the same digest
at every checkpoint.

## A mismatch report

`ReplayGameTrace` stops at the first divergence and reports its `kind`:

- `digest`: a checkpoint's digest differs. The report names the checkpoint, its instant, and the
  digest parts that differ: KESTREL's sections (`Kestrel.Probe`, `Kestrel.Ledger` and so on) and
  its random streams (`rng:Kestrel.Weather` and so on), which name the subsystem or RNG domain.
- `command_verdict`: a command was applied in the recording and refused in the replay, or the
  other way round.
- `overshot`: the clock passed an instant the replay needed.
- `stalled`: the clock stopped short of one.
- `world_replaced`: a save-game was restored during the replay. A recorder refuses to finish such a
  trace, so only a hand-made one reaches this.
- `unsupported`: the replay could not start: no module with replay hooks, another module, a scene
  that is being recorded, or a pacing level the module does not have.

While a replay drives a world it is the world's only source of commands. Anything else that submits
(a script's `OnCreate` or `OnUpdate`) is refused, because the trace already holds what it submitted
when the world was recorded.

## Recording and replaying

| where | record | replay |
|---|---|---|
| editor (MCP) | `olo_game_trace` with `start`, then `save` and a `path` (a name under `OloEditor/assets/mcp-captures/`) | `OloServer --replay-trace` |
| OloServer console | `trace start`, then `trace save <path>` (`trace cancel` drops it) | `OloServer --replay-trace` |
| fixture runner | `--record-traces`: each run's trace in the report | `OloServer --replay-trace` |
| code | `GameTraceRecorder::Start`, then `Finish` | `CreateGameTraceScene`, then `ReplayGameTrace` |

A recording from the editor or the console starts from a save-game of the playing world, so it can
begin at any moment of play. `save` writes the file before it stops recording, so a failed write loses nothing: save again
or cancel. Restoring a save-game while recording ends it with an error: the
world it started from is gone. A restore that stops the runtime (the editor's Quick Load between
frames) drops the recorder by itself. A restore requested from inside a tick (a script, a command)
leaves it attached but unable to save: `status` still says it is recording, and `save` names the
restore. `cancel` it, then `start` again from the restored world.

The queue's journal takes any number of observers (`AddObserver`, `RemoveObserver`), each told
after the command's outcome is committed: a recorder, a replay and the fixture runner (which keeps
every fixture command's verdict, however many exceed the 1024-outcome history) watch at once.

Commands are submitted the same way from every source: `GameCommandQueue::SubmitBytes`. The
console's `submit <command> <payload hex>` and MCP's `olo_game_submit_command` take the payload
struct as hex, two digits per byte. `outcome <id>` and `olo_game_command_outcome` report the
outcome.

```text
OloServer --project <project.oloproj> --replay-trace <trace.json> --report <out.json> [--pace fast|own|<level>]
```

`--pace` is `fast` (default: as fast as the module's guards allow), `own` (the world's recorded
speeds), or a pacing level from 1 to the module's `MaxPaceLevel` (0, a pause, is refused). The report holds `matched`, `checkpoints_compared`,
`checkpoints_total`, `commands_injected`, `engine_steps`, `pacing` and the `mismatch`.

## Attaching a trace to feedback

A trace is one JSON document (#1852). Attach the file `SaveGameTrace` writes, or the text
`GameTraceToBlob` returns; `LoadGameTrace` and `GameTraceFromBlob` read either back, and a reader
replays it with `OloServer --replay-trace`.

## What a module registers

`registry.SetReplayHooks(hooks)` ([GameWorld.h](../../OloEngine/src/OloEngine/Project/GameModule/GameWorld.h)):

| hook | what |
|---|---|
| `Instant` (required) | The simulated instant, in the module's units, never decreasing. |
| `Phase` | Where the world is within its instant, rising as the module processes it without time moving. Optional; 0 without it. |
| `SetDrive` (required) | Cap the clock at `Limit` and pace it `Own`, `AsFastAsPossible` or at `Level`. The default drive restores normal play. A driven clock honours what changes state at an instant (an advance's stop conditions in KESTREL) and ignores only how fast it gets there. |
| `CheckpointInterval` | Instants between periodic checkpoints. |
| `MaxPaceLevel` | The highest pacing level a drive accepts; a replay at another level is refused. |
| `DescribePacing`, `DescribeSeeds` | What the trace and the fixture report record. |
| `DigestParts` | Named parts of the digest, for the mismatch report. |

`registry.SetNewWorld(fn)` builds the starting state ([native-game-module.md](native-game-module.md#new-world)).
A fixture trace rebuilds its initial state through it.

## The foundation invariance suite

KESTREL's suite is `KestrelInvariance` in
[KestrelReplayTest.cpp](../../OloEditor/KestrelProject/Source/Tests/KestrelReplayTest.cpp). To add a
system to it, add a row to `kScenarios` whose recorder drives that system through its commands.
Every variant then replays the new scenario. `run_headless.py --verify` replays the recorded traces
in separate OloServer processes, which is the interactive-versus-headless check
([headless-fixture.md](../../OloEditor/KestrelProject/docs/validation/headless-fixture.md)).
