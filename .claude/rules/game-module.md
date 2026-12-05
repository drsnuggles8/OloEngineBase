---
paths:
  - "OloEditor/*Project/Source/**"
  - "OloEngine/src/OloEngine/Project/GameModule/**"
  - "cmake/GameModule.cmake"
---

# Native game modules (issue #1731)

- **Engine or module?** Anything another game could use unchanged goes in `OloEngine/`; a rule, a
  balanced number or a named game thing goes in the project's module (`OloEditor/<Project>/Source/`).
  The test and the doubtful cases: [native-game-module.md](../../docs/guides/native-game-module.md).
- **Nothing outside a module writes its state.** C# and UI submit a command and read a state view;
  generated C# component classes are getter-only. Never add a C# setter, a generic C# add or
  remove, or a visual-script write path to a module component. (The editor inspector edits authored
  fields; that is authoring, not gameplay.)
- **Size for 20 000 or more.** No call per entity across the C# boundary, no managed object per row:
  a state view is columns, read one column per call.
- **A module component must be serializer-trivial** (or `OLO_SERIALIZE(Skip)`) and must declare its
  save-game behaviour in `RegisterGameModule`. Generated files (`Source/Generated/`,
  `Assets/Scripts/Source/Generated/`) are tracked: build `<Name>-GenerateBindings` and re-stage them,
  never hand-edit.
- **Build and test with the module**: configure with `-DOLO_GAME_PROJECT=<Project>`, run
  `<Name>-Tests`. A default tree cannot open the project and does not build the module, so a green
  default build says nothing about module code.
- A name ending in `Component` under `Source/` (tests included) is swept into the generated
  registration, like in the engine.
