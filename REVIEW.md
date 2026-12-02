# Reviewing a pull request here

The rubric for any reviewer of an OloEngine PR, human or bot. CodeRabbit loads it as a code
guideline (`.coderabbit.yaml` → `knowledge_base.code_guidelines`), together with the path-scoped
rules in `.claude/rules/` and the guides in `docs/agent-rules/`. Where a finding rests on one of
those rules, cite the file.

## How to review

- **No PR summary.** The author's body says what changed; restating it buries the findings.
- **On a large PR, judge the design first.** Does the change belong in this layer (engine vs
  `OloEditor/KestrelProject`, see ADR 0027), does it duplicate an existing system, would a smaller
  shape do? Line comments come after that.
- **Check the premise against the code.** Quote the line a finding rests on. A finding that needs
  git history you could not read says so instead of guessing.
- **A decided convention is not a finding.** If a rule file decides it (GPU-mirror `Pad0` naming,
  `std::` on the binding surface, one current version per binary format), hold the code to that
  rule, not to generic C++ advice.

## What to check, in this order

1. **Correctness.** Logic, lifetime and ownership, threading (asset loads belong to the game
   thread), float comparisons (never `==` on floats or glm types; `std::isfinite` on every float
   read from YAML, JSON or the network).
2. **ECS cross-binding touch-points.** A `*Component` change updates save-game `Serialize` and
   `RegisterAll`, Lua registration, the editor inspector and Add Component menu, and every field of a
   hand-written copy constructor or `operator==`. Generated `*.Generated.inl` files come from
   `GenerateBindings` and are never hand-edited
   ([component-serializer-codegen.md](docs/agent-rules/component-serializer-codegen.md)).
3. **Serialization and save-game versions.** A format change bumps its version, the reader rejects
   every other version with a fix message, and the repo's own content is migrated in the same PR
   ([binary-format-versioning.md](docs/agent-rules/binary-format-versioning.md)).
4. **Both render backends.** A renderer or shader change works on Vulkan *and* OpenGL, on every
   render path it touches (Forward, Forward+, Deferred), and the PR body's verification matrix shows
   it ([renderer-verification.md](.claude/rules/renderer-verification.md)).
5. **Per-frame cost.** No allocation, string formatting, unthrottled logging, synchronous GPU
   readback or full-scene scan added to a per-frame path without a reason in the PR.

## What to skip

- Vendor code: `OloEngine/vendor/` and the `.patch` / `.diff` files of upstream sources under
  `cmake/overlay-ports/`.
- The style of generated code (`**/Generated/**`, `*.Generated.*`): review the generator in
  `tools/OloHeaderTool/` instead. Do check that a component change shows up there; a missing
  re-stage is only visible in those files.
- Assets: textures, models, grooms, scenes and other binary or exported data.
