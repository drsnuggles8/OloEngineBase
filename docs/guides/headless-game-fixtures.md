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

## Fixture and configuration schema 1

A fixture has `schema_version: 1`, a nonempty string `id`, a positive integer `version`, and
an object `data`. The module defines which fixture IDs, versions, and data it accepts.
A configuration file has `schema_version: 1` and a nonempty array `configurations`.
Each entry has a unique string `id`, integer `engine_steps` from 1 to 1,000,000,
boolean `stress`, and object `data` for the module's configuration.

Seeds are unsigned decimal 64-bit integers. The runner executes every configuration in
file order for each seed in argument order. Use the same seed across configurations for
common random numbers. The module controls the mapping from seeds to random draws.
Repeating a seed runs a fresh sample with the same initial conditions.

Register `GameFixtureHooks` with `GameModuleRegistry::SetFixtureHooks` and register the
module's state digest. `Prepare` assembles a fresh scene from fixture data, configuration,
and seed. The engine starts and stops that scene with the normal runtime lifecycle.
It advances by one application fixed timestep per call to `Scene::OnUpdateRuntime`,
which shares the gameplay scheduler with the editor and runtime fixed-timestep path.
`ReadWork` exposes cumulative counters, and `Inspect` reports final metrics and invariants.

## Report schema 3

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

Unavailable readings are JSON null, including CPU time below the process clock's resolution.
Run each measured rung in its own process when comparing
peak resident memory. The profiler ranks instrumented scheduler systems, so the top entry
describes that part of the step. It can be null in a build without scheduler instrumentation.
Performance readings are environment-dependent. The report contains technical observations only.
