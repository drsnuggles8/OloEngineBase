# CP0 headless fixture and population ladder

The [CP0 fixture](../../Fixtures/cp0-probes.json) starts one calendar and ledger and
populates a scene with deterministic probe IDs. The guest RNG domain draws one probe
rate per ID at setup. The ordinary probe, calendar and ledger view systems run on
every step. The fixture queues one scheduled event and makes an opening ledger
posting through the ledger rules. Each probe stands in for an entity for scale
measurements. The fixture has no skier behavior.

Build `OloServer` and `Kestrel-Tests` with `OLO_GAME_PROJECT=KestrelProject`.
From `OloEditor/`, run the shipped two-configuration batch.

```powershell
../bin/Release/OloServer/OloServer.exe --project KestrelProject/Kestrel.oloproj `
  --run-fixture KestrelProject/Fixtures/cp0-probes.json --seeds 42,43,42 `
  --config KestrelProject/Fixtures/cp0-batch.json --report ../build-cached/cp0-batch.json
```

The two configurations share identical seeds, draw order, and entity IDs. The
second reduces probe rates to 50%. The report records probe count and actual probe
updates, ledger posting count, and the guest RNG's final state. The rate change
changes the digest while preserving the guest RNG sequence.

From the repository root, run the [ladder](../../Fixtures/cp0-ladder.json) with each population
in a fresh process. Choose an idle host and a Release build when measuring scale.

```powershell
python OloEditor/KestrelProject/Fixtures/run_headless.py `
  --server bin/Release/OloServer/OloServer.exe --output build-cached/cp0-ladder --ladder 42
```

The 16-probe correctness rung and the 1k, 5k, 10k and 20k rungs check invariants.
The 16-probe run uses 1,200 engine steps so the process clock can measure its CPU time.
The other rungs use 120 steps. Compare rates over the reported simulated interval.
The 50k, 100k and 200k rungs record achieved work, rates, process memory and the
slowest measured scheduler system. These are synthetic technical measurements.
See the [engine runner guide](../../../../docs/guides/headless-game-fixtures.md) for all report fields.

In CI, the 1k rung also runs inside `Kestrel-Tests`. The verification driver
compares the server's baseline digest with the editor-style fixed-step test, then
compares repeated seeds within a batch and across separate server processes.
The fixture and the KESTREL descriptor are loose development inputs.
