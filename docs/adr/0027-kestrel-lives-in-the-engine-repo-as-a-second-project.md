# KESTREL lives in the engine repo as a second project

Issue [#1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727) set the project's north star
([north-star.md](../process/north-star.md)): **KESTREL**, a photoreal ski resort management game on real
mountains, with the milestone *KESTREL: vertical slice* (mid-2027). The user decided on 2026-11-21 that the
game is developed in the open, in this repository, beside `SandboxProject`, and that game and engine issues
share one queue ([decisions comment](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7060665000)).

This ADR records that layout, the codename policy and the engine/game boundary (§1–§3), and
answers the question the layout left open: where the game's simulation code lives (§4).

## Status

- §1–§3: **Accepted** (the user's decisions on #1727).
- §4: **Accepted** 2026-11-27 (option C, the user's decision on
  [#1819](https://github.com/drsnuggles8/OloEngineBase/pull/1819)). It was proposed in the PR that added
  this file. [#1731](https://github.com/drsnuggles8/OloEngineBase/issues/1731) implements it; it sits in
  the milestone (the simulation issues list it in `blocked_by`) but not on north-star.md's critical-path
  checklist, which holds only lines the user confirmed.

## 1. Layout

```
OloEditor/
  SandboxProject/   the engine's demo and test project (Sandbox.oloproj), unchanged
  KestrelProject/   the game (Kestrel.oloproj)
    Assets/         scenes, terrain, models, data tables, Scripts/ (Kestrel-Scripting C# assembly)
    Source/         the native game module (§4)
```

- One repository, one CMake tree, one CI. The editor, `OloRuntime` and `OloServer` open either project, and
  the selected descriptor provides the asset root, start scene and C# assembly.
  [#1730](https://github.com/drsnuggles8/OloEngineBase/issues/1730) defines the shared selection
  order: a `--project` flag, the project inferred from a scene path on the command line,
  the editor's recent project, and finally SandboxProject. A shipped runtime uses its manifest
  when launched from the game directory without a project override.
- `SandboxProject` stays the engine's project: engine tests and fixtures keep mounting it
  ([ADR 0003](0003-functional-tests-mount-editor-asset-root.md)). Engine tests (`OloEngine-Tests`) never
  depend on KESTREL content or code; KESTREL's own tests live in a separate target.
- Drift content stays in SandboxProject. Drift work waits until after the milestone (north-star.md, *Out of
  scope*).

## 2. Codename policy

The game has no public title yet. Paths, targets, the milestone and labels use the codename:
`OloEditor/KestrelProject/`, `Kestrel.oloproj`, `Kestrel-Scripting`, the milestone `KESTREL: vertical slice`, the
label `kestrel`. The concept is not secret: the #1727 comment and the issues stay public. When a title is chosen,
user-facing strings change; the paths and identifiers do not need to.

## 3. The engine/game boundary

**Anything another game could use goes in `OloEngine/`. Game rules, content, balancing and data go in
`KestrelProject`.**

| Goes in `OloEngine/` | Goes in `KestrelProject` |
|---|---|
| elevation import (GeoTIFF, reprojection), terrain LOD and streaming, forest far-field | the chosen mountain's data, tree species and tree line |
| calendar clock, climate-driven weather generator | the valley's climate table |
| a generic snowpack grid (accumulation, settling, melt, wind drift) | skier traffic, snow-quality effects on guests, opening rules |
| strategy camera rig, build-command framework with undo, rope sag helper, terrain overlays | buildings, lift types, trail rules, the overlay set |
| crowd rendering, agent-LOD scheduling if it generalises | guests, staff, economy, the tech-tree data, lifts as machines |
| runtime UI capabilities (binding, tables, theming) | HUD, menus, panels, the KESTREL style |

A critical-path issue says which of its parts is engine and which is game. When in doubt, the test is whether a
second, different game (a city builder, a survival game) would want the piece unchanged.

## 4. Where the game's simulation code lives

The slice simulates thousands of skiers (at least 20 000 concurrent on a busy day since the owner's decision of
2026-11-28, [AUD-21](../../OloEditor/KestrelProject/docs/gameplay/guests-and-networks.md#aud-21); the target was 5 000 when
this ADR was accepted, [#1747](https://github.com/drsnuggles8/OloEngineBase/issues/1747)), lifts, a whole-mountain snowpack and an
economy, inside a 16.6 ms frame on a 6-core CPU, next to the renderer. That budget decides the question.

| | A. Engine C++ systems in `OloEngine/` | B. The project's C# assembly | C. A native game module in `KestrelProject/Source/` |
|---|---|---|---|
| Per-tick cost for thousands of agents | native | every component read or write from C# is a Mono internal call; per-entity `OnUpdate` dispatch; GC pressure from per-agent objects | native |
| Task system and `SystemScheduler` (declared reads/writes, parallel systems) | yes | no: scripts run on the main thread inside the script update | yes |
| Boundary (§3) | broken: game rules compiled into every engine consumer, SandboxProject and the tests | clean | clean, by directory and target, provided the module's generated bindings get their own output root (below) |
| Iteration speed | engine rebuild for each rule change | hot reload | rebuild of one static library and relink |
| Serialization, inspector, bindings | OloHeaderTool, as today | hand-written C# fields | OloHeaderTool, once it scans the module's headers |
| New engine work | none | none | a CMake convention, a registration entry point, OloHeaderTool scanning a second source root |

**Decision: C, a native game module, with C# kept for scenario scripting, tutorials and UI glue.**

- B fails the deciding constraint: the per-agent update must be data-oriented and parallel on the task system,
  and C# scripts reach neither the scheduler nor the worker threads. This is reasoning from the engine's
  structure, not a measurement made here; revisiting B would start by measuring 20 000 agents updated
  through internal calls against the same loop in C++.
- A meets the budget but puts ski-resort rules into the engine library every other consumer links, which is the
  boundary §3 exists to prevent.
- C costs one engine task, [#1731](https://github.com/drsnuggles8/OloEngineBase/issues/1731): a project with
  `Source/CMakeLists.txt` builds a static library that the three apps link when that project is configured
  (`OLO_GAME_PROJECT`), a `RegisterGameModule` entry point, and OloHeaderTool scanning the module so game
  components get serialization, the inspector and the script bindings the same way engine components do. Static
  linking first; a hot-reloadable DLL is a later, separate decision.
- C keeps §1's runtime project selection honest with three rules. The `.oloproj` names the module it needs, and
  a binary built without that module refuses to open the project with an error naming it, instead of loading
  scenes whose game components it cannot read and would drop on save. OloHeaderTool writes the module's generated
  sources and its C# bindings (into `Kestrel-Scripting`) to an output root of their own, so no game type enters
  `OloEngine`'s generated files or `OloEngine-ScriptCore`. KESTREL's tests are a `Kestrel-Tests` target built
  only when the module is configured.

[#1731](https://github.com/drsnuggles8/OloEngineBase/issues/1731) is implemented. How to decide what goes in the
module and what goes in `OloEngine/`, how to build with a module, and the command and state-view interfaces
every simulation system uses: [guides/native-game-module.md](../guides/native-game-module.md).

The game-simulation issues ([#1743](https://github.com/drsnuggles8/OloEngineBase/issues/1743),
[#1745](https://github.com/drsnuggles8/OloEngineBase/issues/1745),
[#1751](https://github.com/drsnuggles8/OloEngineBase/issues/1751),
[#1752](https://github.com/drsnuggles8/OloEngineBase/issues/1752),
[#1755](https://github.com/drsnuggles8/OloEngineBase/issues/1755)) list #1731 in `blocked_by`.
