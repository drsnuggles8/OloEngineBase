# Input action maps & contexts

Gameplay reads input through **named actions** ("Jump", "Fire") rather than raw
keys, so bindings can be remapped without touching gameplay code. The runtime API
lives in `OloEngine/src/OloEngine/Core/InputActionManager.h`; persistence lives in
`InputActionSerializer.{h,cpp}`. Author maps in the editor's **Input Settings** panel.

## Model

- `InputBinding` — one physical source (keyboard / mouse / gamepad button / gamepad
  axis). Axis bindings carry a `Threshold` + `Positive` direction.
- `InputAction` — a name plus a list of bindings (any of which triggers it).
- `InputActionMap` — a named set of actions.
- **Context** (`InputContextType`: `Gameplay`, `Menu`, `Vehicle`, `Custom`) — each
  context owns its own map. Exactly one context is active at a time (the top of the
  context stack). `SetInputContext` hard-switches; `PushContext` / `PopContext` nest
  (e.g. push `Menu` over `Gameplay`, pop to restore). The first `Update()` after a
  context change suppresses just-pressed/just-released so a key still held from the
  previous context doesn't immediately fire a same-key action in the new one.

`IsActionPressed` / `IsActionJustPressed` / `IsActionJustReleased` /
`GetActionAxisValue` all query the **active context's** map.

**Scripts get edges per simulation step, not per frame.** C# and Lua scripts run on the
fixed simulation step. Their `IsKeyJustPressed` / `IsKeyJustReleased`, `IsActionJustPressed` /
`IsActionJustReleased` and gamepad `IsButtonJustPressed` / `IsButtonJustReleased` report an
edge latched since the previous step ended (`Input::WasKeyPressedSinceScriptTick`). An edge
that was latched counts once, even if it happened between two steps, and several steps inside
one rendered frame see it only in the first. The latch is global, not per script: it clears at
the end of each step (`Scene::SimulateRuntimeStep`), after every system has run, so
visual-script bridges into C# and Lua see the same edges, and a script that did not run in that
step does not see it later.

What gets latched depends on the query:

- **Raw keys** (`IsKeyJustPressed` / `IsKeyJustReleased`) are latched from the per-frame
  snapshot and from the window's key callback (`Input::OnKeyAction`), so a key tap sets the
  latch even when it starts and ends between two frame polls.
- **Actions and gamepad buttons** are latched from the per-frame samples only: a tap sets the
  latch if it is held across at least one frame poll, and a press and release that both fall
  between two polls is missed. A sampled press produces an edge only when the previous sample
  was released, so a release and a new press that both fall between two polls produce none. An
  action edge appears only when the action's aggregate state changes: tapping one binding while
  another binding of the same action is held produces none.

A latch is a flag, not a count: several taps between two steps reach the next step as one
edge. Switching the active input context (`SetInputContext`, `PushContext`, `PopContext`) clears
the action latches too, so an action edge latched before the switch and not yet read by a
script is dropped, along with the first post-switch update's suppressed edges.

A paused frame that runs no step drops the latches: input made while Play is paused is not
replayed on resume. Engine C++ that runs once per frame keeps the per-frame
`Input::IsKeyJustPressed`.

**A script that acts on a shared key consumes it.** Some keys also mean something to the game's
front end around the scene: Escape opens KESTREL's pause menu (#1759). A script that closes a
panel or cancels a tool on such a press calls `Input.ConsumeKeyPress(KeyCode.Escape)` (Lua
`Input.ConsumeKeyPress(key)`) in the same step. Other scripts still see the press. After the step,
the front end asks `Input::TakeUnconsumedTickPress(key)`: true once when a step saw the press
and no script consumed it. A press is answered only after a step has seen it, so a frame
without a step never decides before the scripts could. A front end that paused the scene calls
`Input::DiscardPendingKeyPresses()` when it resumes: it drops the presses latched for the next step
and those nobody took, without publishing them. Presses made while an overlay holds the keys
(`ScopedGameplayInputCapture`) are never published either, and taking or returning the keys
discards what is pending.

## Persistence (`Config/InputActions.yaml`)

Every authored context's map is saved together under an `InputActionContexts`
sequence, so per-context bindings survive a reload. The editor Save button writes
all contexts via `InputActionSerializer::SerializeContexts`; project load restores
them all via `DeserializeContexts` + `InputActionManager::SetActionMap(ctx, map)`.

```yaml
InputActionContexts:
  - Context: Gameplay
    Map:
      Name: Gameplay
      Actions:
        - Name: Fire
          Bindings:
            - Type: Keyboard
              Code: 32
  - Context: Menu
    Map:
      Name: Menu
      Actions: [...]
```

**One format:** a file without an `InputActionContexts` sequence is rejected. The
retired single-map format (an `InputActionMap` root node, no contexts) gets an error
naming the fix: wrap the old map as `InputActionContexts: [{Context: Gameplay, Map: ...}]`
or re-save it from the editor (issue #1496). Every per-map read/write goes through the
shared `EmitActionMapNode` / `ParseActionMapNode` helpers.

**Loading is a wholesale replace.** Project open and the editor's "Load from Disk"
both call `InputActionManager::ReplaceAllContextMaps`, which drops any context not
in the file — so maps never leak from a previously-open project and "Load from Disk"
is a true revert (a project with no input config resets to empty). Save persists
only non-empty context maps, so a context merely selected in the editor combo (which
lazily creates an empty map) is not written out.

**Editor edit target vs. runtime active context are separate.** The Input Settings
panel authors a chosen context via `InputActionManager::GetActionMapMutable(ctx)`
(tracked in a panel-local `m_EditContext`); it does **not** call `SetInputContext`,
so selecting a context to edit never collapses the runtime context stack or resets
live input state during Play. `SetInputContext` / `PushContext` / `PopContext` remain
purely a runtime/gameplay concern.

All floats read back from YAML are validated with `std::isfinite` (a `NaN`
`Threshold` falls back to `0.5`); unknown context names, malformed entries, and
bad bindings are skipped with a warning rather than aborting the load (see the
fuzz-regression and multi-context tests in `OloEngine/tests/InputActionTest.cpp`).

## In-game rebinding (issue #475)

A player can remap bindings from inside a running game. The rebind workflow is
factored into a **UI-agnostic controller** so both the editor panel and the
runtime menu share it:

- **`InputRebindController`** (`Core/InputRebindController.{h,cpp}`) — the
  "listen for input" state machine: `BeginCapture` / `BeginRebind` →
  `OnKeyPressed` / `OnMouseButtonPressed` / `PollGamepad` capture the next input.
  A captured binding that collides with another action is **surfaced, not
  applied** (`HasPendingConflict` / `GetPendingConflict`); the UI then calls
  `ResolveConflict(Replace | Swap | Keep | Cancel)`. `ResetActionToDefault` /
  `ResetTargetMapToDefault` restore `CreateDefaultGameActions`, and
  `Save(path)` persists every context via `InputActionSerializer`. The static
  helpers (`FindConflict` / `ApplyBinding` / `Reset*`) are the reusable pure
  logic — the editor's `InputSettingsPanel::ApplyNewBinding` calls `ApplyBinding`
  instead of duplicating the conflict scan.
- **`RuntimeInputRebindMenu`** (`UI/RuntimeInputRebindMenu.{h,cpp}`) — the
  in-game panel, built on the ECS UI toolkit (canvas / panel / text / button
  entities). `Open()` builds one row per action (bindings + Rebind / Pad / Reset
  buttons) plus Reset-All / Save / Close and modal Capture / Conflict overlays;
  `OnUpdate()` (called after the scene's UI input pass) polls button clicks and
  gamepad capture; `OnEvent()` feeds keyboard/mouse capture.
- **Runtime wiring** — `OloRuntime` toggles the menu with **F1**, pushes the
  `Menu` context while it is open (so gameplay input is suppressed; the menu
  always edits the *Gameplay* map regardless), and loads/saves
  `Config/InputActions.yaml` so a rebind **survives a restart**.

Runtime-UI gotchas worth knowing: ECS UI buttons expose only `m_State` (no
callbacks) — poll it and edge-detect clicks (the menu fires on the press→release
edge); a framebuffer readback (visual-evidence PNG) is Y-flipped vs. the live
frame. Tests: `InputRebindControllerTest` (logic + persist round-trip),
`UI/RuntimeInputRebindMenuTest` (headless click→capture through the real UI
systems), and `RebindMenuVisualEvidenceTest` (renders the panel to a PNG).
