# Run native game fixtures in OloServer

Build `OloServer` with `-DOLO_GAME_PROJECT=<Project>`. Run it from `OloEditor/`
with a loose project descriptor, a fixture, one or more seeds, and the run configurations.

```text
OloServer --project <project.oloproj> --run-fixture <fixture.json> --seeds 42,43 --config <config.json> --report <out.json>
```

Paths are relative to the working directory. The report directory must already exist.
Fixture mode exits when the batch finishes and opens no window or network listener. The
report is written before returning a failing exit status for a correctness invariant.
Invalid inputs, unavailable declared content, and I/O failures also return a failing exit status.

## Fixture and configuration schema 2

A fixture has `schema_version: 2`, a nonempty string `id`, a positive integer `version`, and
an object `data`. The module defines which fixture IDs, versions, and data it accepts.
A configuration file has `schema_version: 2` and a nonempty array `configurations`.
Each entry has a unique string `id`, integer `engine_steps` from 1 to 1,000,000,
boolean `stress`, and object `data` for the module's configuration.

Two fixture fields are optional:

- `scene`: a scene file, relative to the project's asset directory. The sample starts from it
  instead of an empty scene.
- `commands`: an array of `{ "instant": <unsigned>, "command": "<name>", "payload": "<hex>" }`,
  listed in the order of their instants. Each command is submitted when the module's simulated
  instant reaches `instant`, and the next step's command point applies it. The runner caps the
  module's clock at the next command's instant (the module's replay hooks), so no command is
  stepped over. The invariant `fixture_commands` fails when a command was refused or not
  reached within `engine_steps`.

Version 1 inputs are refused with an error that names the version this build reads. Version 2
only added the optional fields, so a version 1 file is updated by changing its `schema_version`.

Seeds are unsigned decimal 64-bit integers. The runner executes every configuration in
file order for each seed in argument order. Use the same seed across configurations for
common random numbers. The module controls the mapping from seeds to random draws.
Repeating a seed runs a fresh sample with the same initial conditions.

Register `GameFixtureHooks` with `GameModuleRegistry::SetFixtureHooks` and register the
module's state digest. Each sample's scene is built by `PrepareGameFixtureScene`: the fixture's
`scene` (or an empty scene), then the module's `NewWorld` with the seed and the fixture's `data`
(the starting-state path the editor and a new game take, [native-game-module.md](native-game-module.md#new-world)),
then `Prepare`, which adds only the fixture's own content. The sample's seed replaces a seed the scene authors: the seed is the run's variable. The engine starts and stops that scene
with the normal runtime lifecycle. It advances by one application fixed timestep per call to
`Scene::OnUpdateRuntime`, which shares the gameplay scheduler with the editor and runtime
fixed-timestep path. `ReadWork` exposes cumulative counters, and `Inspect` reports final metrics
and invariants.

## Command traces

`--record-traces` puts each run's command trace under `runs[].trace` in the report. A trace is
replayed in its own process with

```text
OloServer --project <project.oloproj> --replay-trace <trace.json> --report <out.json> [--pace fast|own|<level>]
```

which writes the replay report and exits with failure on the first diverging checkpoint. The
trace format and the replay report are in [command-traces.md](command-traces.md).

## Report schema 4

| Field | Meaning |
|---|---|
| `schema_version`, `module`, `fixture`, `configuration` | Report version, active module and exact input documents |
| `build`, `hardware` | Binary build ID and commit, host OS, logical processors and physical memory |
| `fixed_step_seconds` | Engine timestep used in all samples |
| `runs[].config_id`, `seed`, `digest` | Sample identity. Seed is a decimal string to preserve all 64 bits. Compare digests including their scheme and version. |
| `runs[].content_fingerprint` | The content pinned for this sample, or null for a module without content |
| `runs[].work` | Actual engine steps, start and end of the simulated interval, elapsed simulated seconds, simulation ticks, and delivered events |
| `runs[].invariant_results`, `invariant_violations` | A condition maps to `true` when it passes, a nonempty diagnostic string when it fails, or null when it was unevaluated. A correctness run with a failed or unevaluated condition records a diagnostic and exits with failure. Stress samples leave `invariant_results` null and report observed violations in `invariant_violations`. |
| `runs[].performance` | Wall time and process CPU time across the stepping loop only, corresponding rates, peak process resident bytes through the sample, and the slowest instrumented scheduler system by inclusive wall time |
| `runs[].metrics` | Module-specific observations |
| `runs[].pacing` | The module's pacing configuration at the end of the sample (KESTREL: tick length, speed rates, the wall-clock step budget, the drive), or null for a module without replay hooks. It decides how far each step gets, never what happens at an instant |
| `runs[].commands` | Fixture commands `listed`, `injected`, `applied` and `refused` |
| `runs[].trace` | The run's command trace, with `--record-traces` only |

Unavailable readings are JSON null, including CPU time below the process clock's resolution.
Run each measured rung in its own process when comparing
peak resident memory. The profiler ranks instrumented scheduler systems, so the top entry
describes that part of the step. It can be null in a build without scheduler instrumentation.
Performance readings are environment-dependent. The report contains technical observations only.
