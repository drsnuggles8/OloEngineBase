# MCP diagnostics server (read-only)

OloEditor can host a **localhost-only, read-only [MCP](https://modelcontextprotocol.io)
server** so you can point your own LLM agent (Claude Code, Claude Desktop, …) at the
*running editor* and get grounded help debugging your game — using the diagnostics the
engine already collects (logs, scene/ECS state, scripting errors and API, performance,
memory, shaders, assets, crash reports, and a live screenshot) — plus a Tier-0
rendering-dev harness (camera control, viewport sizing, intermediate render-target
capture, golden-image comparison, and ephemeral render-override A/B; issue #316).

Strategy is **"expose, don't embed"**: OloEditor does not ship a chat panel, an API key,
or a model. It exposes data over a standard protocol; you bring your own agent. (Issue #285.)

## CPU scope recording

Use `olo_perf_cpu_scope_ring` to collect natural frames without polling
`olo_perf_cpu_scopes` once per frame:

```json
{"action":"arm","frames":512,"eventsPerFrame":1024}
```

Let the editor run at the chosen camera, then call `{"action":"disarm"}` and
`{"action":"dump","thresholdMs":300,"contextFrames":2,"path":"hitches.json"}`.
Omit `path` for inline JSON; `status` inspects counters without copying events.
The file is written under `assets/mcp-captures/`, with the same traversal and
symlink containment checks as screenshots. `arm` starts a new recording and
discards the previous one. `disarm` preserves completed frames for later dumps.

Arm allocates and initializes all frame/event slots, up to 256 MiB. Steady
recording performs bounded copies under a lock and grows no storage. The
default retains 512 windowed application frames, with up to 1,024 scope events each.
`framesOverwritten`, `partialFramesDiscarded`, per-frame `droppedEvents`, `lateCompletions`, and scope
`complete`/`nameTruncated` expose loss. Names are copied into 96-byte slots;
truncated names are marked; JSON export drops an incomplete trailing UTF-8 character. An unfinished event has `durationMs: null`.

`frameTimeMs` is the whole application-loop wall interval, including event
polling, task dispatch, UI, rendering, swap and pacing. Scope `startMs` is
relative to that loop's start. Scope durations nest and overlap across threads;
do not add them. `rendererCpuMs` describes the narrower renderer interval,
identified by `rendererFrameId`; it is null when the renderer did not advance
(for example an edit-mode throttled frame). GPU samples resolve later and carry
`gpuMeasurementFrameId` and `gpuStatus`; unmeasured GPU time is null.
`gpuMs` preserves that raw delayed observation. `sameFrameGpuMs` and
`sameFrameGpuStatus` join available observations to the originating issue at
dump time, using all retained frames before threshold filtering. They stay null
and pending when a measurement has not been retained, or unavailable when no
GPU frame was issued in that loop (`gpuFrameAdvanced: false`). The
GPU timer pool advances independently of scene rendering, so a UI-only loop
can have a measured GPU time while `rendererCpuMs` stays null. The
recorder's local `frameId` starts at 1 on each arm and is a separate identity.

Dumping copies the retained snapshot at a game-thread boundary. JSON encoding
and disk writes run on the handler thread. Keep arm, dump and status calls
outside measurement windows when evaluating recorder overhead. Distribution
builds report `unavailable`, since their scope macros are compiled out.

## Security model

- Binds **`127.0.0.1` only** — never a routable interface.
- **Off by default**; you start it explicitly (panel button or an env var).
- Every request must carry a **bearer token** the editor generates and displays. A fresh
  token is minted each time you start the server.
- The `Origin` header is validated (DNS-rebinding defence) and the dispatch layer is
  **read-only with respect to your project by default** — no tool writes scenes, assets,
  or files unless you explicitly enable the consent-gated write tier (below).
  The Tier-0 inspection tools (issue #316) may adjust *editor-only viewport state* — the
  editor camera pose and the viewport capture size — which is never persisted. The
  render-override tools (`olo_render_toggle_pass` / `olo_render_set_debug_view`) likewise
  edit only the renderer's *session-global* post-process / fog settings, never the loaded
  scene's own copy, so the change is ephemeral (a scene reload restores it) and never
  written to disk. The **(consented write)** tools behind the Agent-writes gate go one
  step further than those ephemeral overrides: `olo_entity_set_field`,
  `olo_scene_set_time_of_day`, `olo_scene_set_sun_angle`, and `olo_scene_set_weather`
  mutate **serialized components of the loaded scene in memory** — undoable in the
  editor, discarded on reload, and reaching disk only if you save the scene yourself;
  no tool ever writes a file. The gate is off by default and never persisted (see
  [Write consent](#write-consent--disabled--prompt--allow-all-issue-306)).
- Optional **path redaction** scrubs absolute filesystem paths from text output (toggle in
  the panel) for when you don't want project layout / usernames leaving the process.

## Enabling it

**From the editor UI:** `Window ▸ MCP Server`, set a port (default **7345**), click
**Start server**. The panel then shows the endpoint URL, the auth token, and a ready-to-paste
`claude mcp add` command (with copy buttons).

**For automation / headless:** set `OLO_MCP_AUTOSTART=1` (optionally `OLO_MCP_PORT=<port>`)
before launching OloEditor; the server starts during editor init. Add
`OLO_MCP_ALLOW_WRITES=1` if the session needs the **write** tools (`olo_scene_open`,
`olo_renderer_settings_set`, …) — without it they are refused, because the write
consent control is an ImGui toggle nobody is there to click. See
[Write consent](#write-consent--disabled--prompt--allow-all-issue-306).

`OLO_MCP_TOOL_PROFILE=full` (or `=toolset` with `OLO_MCP_TOOLSETS=render,physics`)
widens what `tools/list` advertises; the default lists a core set plus the discovery
gateway. Every tool stays callable by name under every profile — see
[Exposure profiles](#exposure-profiles--toolslist-shows-a-core-set-by-default-issue-1124).

When running, the server writes a **discovery file** containing the host, port, token, and
URL — handy for scripts/agents that read it instead of copy-paste. It's removed when the
server stops. The path is resolved in this order:

1. **`OLO_MCP_DISCOVERY_FILE`** (verbatim, when set & non-empty) — the launching tool picks
   the exact path it will read back, so **parallel worktree editors never collide** even
   when several run at once.
2. Otherwise `oloengine-mcp-<port>.json` in the OS temp dir (`%TEMP%`, `$TMPDIR` on
   POSIX) — every port, the **default port (7345)** included, so two editors on distinct
   ports don't overwrite each other's host/token.

The `run-oloengine` skill's `attach` action automates this end-to-end: it picks a stable
per-worktree port + `OLO_MCP_DISCOVERY_FILE`, launches the editor with the server
auto-started, then runs `claude mcp add` so the `olo_*` tools attach to the session.

## Headless attach — the offscreen framebuffer (issue #316)

The editor host above reads a **live viewport**. But the renderer's real verification
happens **headless**: the test harness renders into an *offscreen* render-graph
framebuffer (`RendererAttachedTest::RunEditorFrames` → the `UIComposite` RT the visual
evidence tests read back — `WaterVisualEvidenceTest`, `SceneRenderEvidenceTest`). CLAUDE.md
requires every rendering change to be *visually* verified, and a renderer worktree often has
no editor running — just the test binary. The **headless attach** path makes the read-only
visual tools (`olo_screenshot`, `olo_shader_errors`, and `olo_render_capture_target`) work
against that offscreen framebuffer, so an agent can screenshot exactly what the headless
pipeline drew.

The seam is that `McpServer` is already decoupled from the editor — it only reads an
`EditorMcpContext` (a struct of hooks) and marshals main-thread work onto the engine
**GameThread** task queue. The test-side host
([`OloEngine/tests/Rendering/PropertyTests/McpHeadlessHost.h`](../../OloEngine/tests/Rendering/PropertyTests/McpHeadlessHost.h))
wires that context to the offscreen composite framebuffer + an `EditorCamera`, starts the
server, and **pumps the GameThread queue itself** (`FNamedThreadManager::ProcessTasks`) from
the GL-context thread while a tool call runs on a worker thread — preserving the
`MarshalRead` contract (handlers run on a non-game thread; the pumping thread services their
jobs). It captures the same `UIComposite` RT0 the editor viewport samples, so the screenshot
is byte-for-byte the headless frame.

Two entry points, both in
[`McpHeadlessAttachTest.cpp`](../../OloEngine/tests/Rendering/PropertyTests/McpHeadlessAttachTest.cpp):

- **`ScreenshotAndShaderErrorsOverMcp`** — the CI regression guard. Renders a lit cube into
  the offscreen FB, hosts the server in-process, issues real JSON-RPC `tools/call`
  dispatches, and asserts `olo_screenshot` returns a decodable PNG of the offscreen frame
  and `olo_shader_errors` a well-formed report. It **SKIPs** (not fails) without a GL 4.6
  context, exactly like the other visual-evidence tests.
- **`HostUntilDetached`** — the interactive headless-attach mode. It **SKIPs** in normal CI;
  set `OLO_MCP_HEADLESS_ATTACH=1` (plus the usual `OLO_MCP_PORT` / `OLO_MCP_DISCOVERY_FILE`)
  and it renders + hosts the server live, pumping until a stop signal, so an external agent
  attached over the bound socket can screenshot the offscreen FB from a renderer worktree's
  headless loop:

  ```bash
  # Host the offscreen frame over MCP from the test binary (port + discovery file
  # land where `claude mcp add` expects them):
  OLO_MCP_HEADLESS_ATTACH=1 OLO_MCP_PORT=21000 \
  OLO_MCP_DISCOVERY_FILE="$TMPDIR/oloengine-mcp-21000.json" \
    build/OloEngine/tests/Debug/OloEngine-Tests.exe \
    --gtest_filter='McpHeadlessAttachTest.HostUntilDetached'
  # …then `claude mcp add` with the token from the discovery file (see "Attaching an agent").
  ```

  The session runs for `--olo-mcp-attach-seconds=<n>` (default 600, capped 7200), or stops early
  when the sentinel file `<discovery-file>.stop` is created and then removed.

Honesty boundary: the headless host wires the read-only/inspection hooks, plus the two
Tier-0 camera/viewport hooks the Part-1 follow-on closed out — `olo_camera_frame_entity`
(shares `OloEngine::FrameCameraOnEntity`, the same bounds-computation + fit logic
`EditorLayer::FrameEditorCameraOnEntity` uses, pointed at the fixture's `Scene`/`EditorCamera`)
and `olo_viewport_set_size` (resizes the fixture's `Scene` viewport + the Renderer3D render
graph via `RendererAttachedTest::ResizeRenderTarget`, wired through `Hooks::SetViewportSize`).
The consented project-write tools (`GetCommandHistory` and friends) remain null by design —
no project writes in the headless host; that's Tier 2 / #306-C, out of scope. The screenshot,
shader, scene, perf, physics, and render-capture/override tools all work.

## Attaching an agent

### Claude Code

```bash
claude mcp add --transport http oloeditor http://127.0.0.1:7345/mcp \
  --header "Authorization: Bearer <TOKEN-FROM-THE-PANEL>"
```

(The panel's "Copy command" button produces this exact line with the live token/port.)
Then in a Claude Code session the `olo_*` tools, the `olo://…` resources, and the prompts
are available.

### Claude Desktop

Add the server to `claude_desktop_config.json` (Settings ▸ Developer ▸ Edit Config). For a
build with native Streamable-HTTP MCP support:

```json
{
  "mcpServers": {
    "oloeditor": {
      "url": "http://127.0.0.1:7345/mcp",
      "headers": { "Authorization": "Bearer <TOKEN-FROM-THE-PANEL>" }
    }
  }
}
```

If your Claude Desktop build only speaks stdio, bridge with
[`mcp-remote`](https://www.npmjs.com/package/mcp-remote):

```json
{
  "mcpServers": {
    "oloeditor": {
      "command": "npx",
      "args": ["-y", "mcp-remote", "http://127.0.0.1:7345/mcp",
               "--header", "Authorization: Bearer <TOKEN-FROM-THE-PANEL>"]
    }
  }
}
```

Restart Claude Desktop after editing the config. The token changes every time you restart
the server, so update the config (or re-copy from the panel) accordingly.

## What's exposed

### Tools

Since the #673 schema sweep, tools whose result is a JSON document declare a real
`outputSchema` in `tools/list` and return it as typed `structuredContent` alongside the
spec-required text mirror — parse that instead of scraping the text blob. The exceptions are
deliberate: `olo_log_tail` returns raw log lines (free text an `outputSchema` cannot
constrain), and the `format:"markdown"`/`"mermaid"` paths of the dual-format tools stay
text-only (their schemas describe the json format).

Fourteen table-shaped tools additionally return **audience-tagged content blocks** — see
[Audience-tagged content blocks](#audience-tagged-content-blocks-673) for the list
and for what to do when adding a tool.

| Tool | What it returns |
|---|---|
| `olo_log_tail` | recent engine log lines, filterable by `minLevel` and `tag` |
| `olo_debug_levers` | the engine's debug/diagnostic levers and their current values (`activeOnly` to see just the non-default ones). **Call this first when a session renders or performs unlike a clean one** — a lever left set is otherwise invisible, and explains a whole class of "it only misbehaves on this machine". Each seeds from an environment variable of the same name; `source` says whether the environment or code set it |
| `olo_cvar_set` | **(consented write)** set any of those levers BY NAME against the running editor — the generalisation of `olo_render_debug_set`'s two special cases (issue #821). `name` + `value`, both strings; booleans take `on`/`off` (also `1/0`, `true/false`, `yes/no`), a tristate additionally takes `unset` (= "leave the hardware-derived default alone", **not** off), an int/float also takes `unset` to clear it. Out-of-range and non-finite values are refused with the reason rather than clamped; the read-only text levers are refused explicitly (they are consumed once at init). Subsystems that cached the value are re-notified at the **top of the next frame**, so re-capture with `olo_screenshot { forceFrame: true }` rather than trusting the frame you already have. Calling again with the reply's `previous` puts it back. Gated behind **Agent writes** |
| `olo_events_tail` | unified "what just happened?" timeline — scene load/save/dirty, play/stop, entity spawn/destroy, asset import/reload, script error, compile finished, automation command completed — newest last with a monotonic `id`; incremental polling via `sinceId`, a `categories` filter, and `dropped` (how many records above your cursor were evicted before you read them) |
| `olo_events_wait` | **the subscription** of the automation event bus (issue #1131): block until the next event matching `categories` with `id` above `sinceId`, or until `waitMs`; returns the matches, the `lastId` cursor for the next call, `dropped`, `timedOut` and `cancelled`. Read-only, never stalls the editor, cancellable. See [The automation event bus](#the-automation-event-bus-olo_events_wait) |
| `olo_scene_summary` | active scene name, play state, entity count, the open project's .oloproj (`projectFile`, absolute, only with `includeProjectFile: true`: scripts copy whole summaries into their output) the floating `worldOrigin` (absolute position = stored world position + origin) and `sceneInstance`, the active scene object (Play runs a copy under the same name): `olo_entity_set_field` with `expectSceneInstance` writes only into that one |
| `olo_game_state_digest` | the active game module's digest of its authoritative simulation state for the open scene (the playing copy in Play), with the simulation tick and the game clock's `instant` it describes; the same `<scheme>-v<version>:<hex>` string OloServer's `digest` command prints. Unavailable, with a reason, when no scene, module or digest is active ([native-game-module.md](native-game-module.md#state-digest)). Also the fingerprint of the active module's content definitions (`contentFingerprint`, or `contentReason`) ([content-definitions.md](content-definitions.md#the-fingerprint)) |
| `olo_game_submit_command` | **(consented write)** submit a command to the active game module in the playing world: `command` and its payload struct as `payload` hex. Validated now, applied at the next command point; returns `accepted` with the `id`, or the refusal `reason` ([command-traces.md](command-traces.md#recording-and-replaying)) |
| `olo_game_command_outcome` | the outcome of a submitted command by `id`: `queued`, `applied`, `refused` with its reason, or `unknown` |
| `olo_game_trace` | **(consented write)** record a command trace of the playing world: `start` (its state now is the initial save-game), `status`, `cancel`, or `save` with a `path` (a name under `assets/mcp-captures/`, `.json` forced; absolute paths and `..` refused); replay the file with `OloServer --replay-trace` ([command-traces.md](command-traces.md)) |
| `olo_scene_load_status` | whether the active scene has finished loading: `groomsAwaitingBuild` (bound coats not built, and not drawn, yet) and `loaded`; `answered:false` means the main thread did not take the poll within 2 s, during a load usually a long frame (#1591), so poll again; only `framesSinceOpen` or `groomsAwaitingBuild` moving between answered polls shows progress; `windowMinimized:true` means no frame renders until the window is restored: a load still running makes no progress, one that finished before stays loaded. Pass the `load.installation` that `olo_scene_open` returned: when another scene has replaced that one, the answer is `loaded:false`, `superseded:true` instead of the other scene's state |
| `olo_terrain_voxel_load` | **(consented write)** replace an enabled terrain's voxel override from a VOX1 file using `entity` and `path` (absolute or relative to the editor working directory). Reports `entity`, `chunks`, `undoable`, and `scenePersisted`; invalid data preserves the existing volume. Undoable in Edit mode; the imported volume remains in memory and scene YAML does not persist it |
| `olo_scene_simulate` | **(consented write)** enter Simulate through the real editor toolbar path, running physics/runtime systems with the editor camera; reports `mode`, `playing`, and `simulating` and settles frames before returning |
| `olo_reflection_probe_bake` | **(consented write)** synchronously run the real reflection-probe baker for one exact, uniquely named probe entity; non-undoable |
| `olo_groom_bind` | **(consented write)** bind the groom on `entity` to the animated surface of `target` (omitted = the entity's own mesh), cook the `.ologroombinding` next to the groom, import it and point the entity's `GroomBindingComponent` at it — the automation surface for the Groom Binding inspector's **Build Binding** button, and literally the same code path (issue #1249). Returns the QUALITY of the bind, not just a handle: `rootsExact` / `rootsClamped` / `rootsDistant`, `maxRestDistance` and `meanRestDistance` are how a groom bound to the WRONG body is a number rather than a look — a large `rootsDistant` means the coat does not sit on that surface at all. `searchRadius` (default 0.25, object space) is where Exact/Clamped ends and Distant begins; roots past it are still bound, because dropping them would leave a bald patch. Edit mode only and deliberately so: a binding records the body's BIND POSE, so building one from an animated pose is correct for that frame and wrong for every other, which nothing downstream can detect. **Irreversible** — it writes an asset file and imports it, so Ctrl-Z would take back the component assignment while leaving the cooked binding on disk; rebind instead, which is deterministic |
| `olo_editor_panel_list` / `olo_editor_panel_set` | enumerate all 35 controllable ImGui panels and open/close one by stable name. `olo_editor_panel_set` is a **(consented write)** that changes session UI state and is gated behind **Agent writes** |
| `olo_editor_actions` | the editor command registry (issue #1131): every menu, toolbar and shortcut action the editor declares, each with the registry command that performs it — plus that command's `available`, `projectWrite` and `undo` on this host — or a `note` saying why none does. `automatedOnly:true` lists only the rows that have a command. See [The editor command registry](#the-editor-command-registry-olo_editor_actions) |
| `olo_editor_pause` / `olo_editor_step` | the toolbar Pause/Resume and Step buttons: pause or resume the running Play/Simulate session (idempotent, `changed:false` when already there; an error in Edit mode) and advance a **paused** session by `frames` (1..60, default 1), after which it stays paused. Ephemeral runtime control of the session, like `olo_viewport_set_size`, so neither needs write consent. Both report `mode` and `sceneName` |
| `olo_editor_gizmo_set` | select the viewport gizmo — `none` / `translate` / `rotate` / `scale`, the Q/W/E/R shortcuts in order. Session UI state, not project data, so no write consent; refused while a gizmo drag is in progress |
| `olo_editor_build_shader_pack` | **(consented write)** the Build > Build Shader Pack menu item: write `assets/ShaderPack.osp` from the live 2D and 3D shader libraries and report `ok` + `outputPath`. Synchronous; overwrites the previous pack; not undoable. Gated behind **Agent writes** |
| `olo_accessibility_get` / `olo_accessibility_set` | read or set all nine process-global subtitle, text-scale, and color-vision settings. `olo_accessibility_set` is a **(consented write)**; writes return `previousValue` (set it back to restore), and color-blind mode changes rebuild the render graph. Setter gated behind **Agent writes** |
| `olo_lightmap_bake` | **(consented write)** start/poll or block on the editor's actual baked-GI lightmap pipeline, with stable operation id, progress, counts, errors, and optional scene save after attachment |
| `olo_editor_debug_draw_set` | **(consented write)** toggle eight editor overlay categories (`grid`, `component_gizmos`, `world_axis`, `camera_frustums`, `light_gizmos`, `physics_colliders`, `bounding_boxes`, `selection_outline`) or the non-destructive `all` master across Edit/Play/Simulate; `all:false` produces a clean viewport capture. The reply's `state` is read back from `RendererSettings`, which `EditorLayer` pushes into the scene every frame, so a toggle holds across frames |
| `olo_asset_open` | **(consented write)** open a file in the panel that edits it, through the same `EditorLayer::OpenAssetInEditor` dispatch as a Content Browser double-click: Sound Graph, Skill Tree, Visual Script (`.olovs`), Shader Graph, Dialogue, Cinematic, Shader, or a scene. `handle` or `path` (asset-relative; anything resolving outside the project's asset directory is refused, since the panels save back to the file they loaded). A type the Content Browser does not open (`.olomaterial`, `.olomat`) is refused with its type named. Unsaved changes in the target refuse unless `discardUnsaved:true` (the Content Browser asks with a native modal instead). `ok` is the panel's own readback: open AND reporting the requested file as loaded, after its deferred load had frames to run. See [Opening assets](#opening-assets-olo_asset_open) |
| `olo_terrain_pick` | asynchronous read-only TerrainGPUPicker cast from a viewport pixel, normalized coordinate, or explicit world ray; reports pending vs miss, ray id, local/world hit, latency, and overflow flags |
| `olo_scene_open` | **(consented write)** open / switch the active scene by `path` (a `.olo` file, relative paths resolve against the project asset directory) — the scriptable scene switch. Loads directly, bypassing the auto-save recovery modal a remote agent can't click; stops Play mode first; **cancels any pending auto-save recovery** (an armed recovery modal used to be able to swap the freshly opened scene back out when its button was clicked later, issue #607). Reports the loaded scene name + entity count, then **waits out the load** (its first frames build its bound coats a few a frame; polled, so a long frame is not a timeout) and reports it under `load`; `wait:false` returns once the scene is installed, for a caller that polls `olo_scene_load_status` (#1591). Gated behind **Agent writes** |
| `olo_scene_play` / `olo_scene_stop` | **(consented write)** enter / leave Play mode — the same as the editor's Play/Stop buttons, so an agent can verify anything that only runs in Play (physics, cloth, scripts). Transient + fully reversible (stop restores the authored scene); idempotent (`changed:false` when already in that state); **settles rendered frames after a real transition** so an immediately following `olo_screenshot` shows the new state, not the last pre-transition frame (the uniform-grey trap, issue #607); `olo_scene_summary` reports `isPlaying` to confirm. Gated behind **Agent writes** |
| `olo_editor_select_entity` | **(consented write)** select (or `clear`) the entity in the editor's Scene Hierarchy / Properties panels — the only way to drive the Properties inspector onto a given entity over MCP, unblocking screenshot verification of its rendered component UI. (Until issue #854, `olo_input_inject` could not reliably land a Scene Hierarchy row click — the hardware cursor reasserted over the synthetic position; that is fixed, so this tool is now a convenience rather than the only way.) An unknown `entity` UUID leaves the current selection untouched (`ok:false`), never silently clearing it. Not undoable (selection isn't project data). Gated behind **Agent writes** |
| `olo_scene_list_entities` | paginated entity list (id, name, parent, child count) + name filter |
| `olo_scene_get_entity` | one entity's full component data (YAML) by UUID |
| `olo_entity_create` / `olo_entity_destroy` / `olo_entity_duplicate` | **(consented write)** create, destroy, or duplicate one entity in Edit mode. Results carry stable decimal-string `entity` UUIDs; undo/redo preserves identity and authored components. Destroy keeps children and unparents them. Duplicate copies one entity without descendants. See [Structural scene authoring](#structural-scene-authoring) |
| `olo_entity_reparent` | **(consented write)** change an entity's `parent` (`"0"` detaches), optionally placing it at `siblingIndex`. Rejects cycles and invalid indices before editing; undo restores the previous parent, exact sibling order, and relationship-component presence |
| `olo_component_list_types` / `olo_component_get` | discover the generated structural component set and query one entity's component by canonical `component` name. Discovery reports protected types and unsupported states explicitly; it does not construct components or load their default assets |
| `olo_component_add` / `olo_component_remove` | **(consented write)** add or remove a component by `entity` and canonical `component` name in Edit mode, with one undo entry. Identity, transform, and relationship invariants are protected. Use the entity/hierarchy commands to change structure |
| `olo_scene_status` | read the active scene's name, path, dirty state, and available undo/redo state without opening a dialog |
| `olo_prefab_instantiate` / `olo_prefab_unpack` | **(consented write)** instantiate a prefab asset into the active scene (optionally under `parent`, with a `name` override), or break an instance's link. Instantiate returns the root plus every child UUID; one undo removes the whole hierarchy and redo restores it under the same UUIDs. Unpack breaks one level by default — a nested instance keeps its own link and is reported — and `recursive:true` unpacks those too. See [Prefab automation](#prefab-automation-olo_prefab_) |
| `olo_prefab_overrides` | **what has this instance diverged on**, field by field, against its source prefab — without opening the editor. Per component: `added` / `removed` / `modified` plus the differing fields' instance and prefab values, with `comparedFields`/`uncomparedFields` so a partial comparison is never read as a clean one (a component with no reflected fields reports `unknown`, never `identical`). `untrackedComponents` names authored components a prefab does not carry at all; `nestedInstances` the children belonging to another prefab; `markedOverridden`/`markedAdded`/`markedRemoved` the editor's own marks |
| `olo_prefab_apply` / `olo_prefab_revert` | **(consented write)** move divergence between an instance and its source prefab — one `field`, one `component`, or everything when neither is given. Apply rewrites the prefab's entity, re-writes the `.oloprefab` (atomically, refused if the file changed in the meantime) and re-syncs every OTHER instance of that prefab entity **at the same granularity** — a single-field apply moves that one field, so a peer's divergence in the component's other fields survives — except a peer that overrides the component itself (`skippedInstances`). **All as ONE undo entry.** A bare apply on an instance root leaves `TransformComponent` out and reports it under `skippedComponents`. Revert moves the other way and touches only the instance. Apply is refused when the source entity is itself a nested prefab instance; revert is not, because it only reads the source |
| `olo_prefab_create` | **(consented write)** write an entity and its descendants to a new `.oloprefab` inside the asset directory, register it, and link the source subtree so it becomes a live instance. Never overwrites. Refused when the subtree already contains a prefab instance — that would nest a prefab, and a nested apply cannot be resolved; unpack first. One undo entry removes the links, the registry entry and the file |
| `olo_scene_new` | **(consented write)** install an empty scene in Edit mode as one undoable operation; undo restores the previous scene and document state |
| `olo_scene_save` / `olo_scene_save_as` | **(consented write)** persist the active scene with checked file writes; save-as requires an explicit `path`. Changed saves are undoable, including prior file contents and document metadata. Undo/redo refuses to overwrite an externally modified destination |
| `olo_editor_undo` / `olo_editor_redo` | **(consented write)** move the real editor command history by one operation in Edit mode; the same history is used by Ctrl-Z/Ctrl-Y. Not usable as a step of `olo_transaction_apply` — they walk the stack a transaction is grouping |
| `olo_transaction_apply` | **(consented write)** apply several commands as ONE atomic step: all of them apply or none do. A failing step rolls the whole batch back and a successful batch commits as a single undo entry, so one Ctrl-Z takes it back. A step argument of the exact form `"${id.field}"` is replaced by an earlier step's result — the entity id step 1 minted, used by step 4, with no round trip. Only commands that declare how they are taken back may be steps; an irreversible one (asset import, bake, build) and undo/redo itself are refused **before anything runs**. `dryRun:true` validates the whole batch and applies nothing. See [Transactions](#transactions-olo_transaction_apply) |
| `olo_entity_list_fields` | the writable (component, field) pairs of one entity with each field's type, current value, and — for a range-validated field — its `min`/`max`. The read-only discovery half of `olo_entity_set_field`; optional `component` filter. See [Component field writes](#component-field-writes-olo_entity_set_field) |
| `olo_entity_set_field` | **(consented write)** set one component field by (`component`, `field`, `value`) — undoable (a single Ctrl-Z), UUID-keyed. The registry is **generated from every component definition** (issue #607), so it spans the whole ECS surface (meshes/materials/VirtualMesh, lights, fog/probes, physics bodies + colliders, text/UI, nav, water, terrain, …), not a curated handful. Out-of-range values are **clamped** to the serializer's own range (`clamped:true` + `requestedValue`); the result echoes `value` **read back from the component** plus `changed:true/false`. Gated behind **Agent writes**. See [Component field writes](#component-field-writes-olo_entity_set_field) |
| `olo_material_set` | **(consented write)** set `baseColorFactor` (RGBA), `alphaMode`, `blend` (`MaterialFlag::Blend`) and `twoSided` on an entity's MaterialComponent. `olo_entity_set_field` can also edit RGBA through `AlbedoColor` with undo; blending flags require this tool. An `alphaMode` implies the matching `blend` flag unless `blend` is given. Edits the loaded scene in memory and is not undoable. A scene save keeps `baseColorFactor` RGB only: alpha reloads as 1.0, and `alphaMode`, `blend` and `twoSided` are not serialized. Read back with `olo_material_get`, which reports `blend` |
| `olo_scheduler_graph` | the gameplay `SystemScheduler`'s **derived** dependency DAG as JSON / Mermaid / DOT: execution order, the full derived edge set (including the read/write hazard edges no source file shows), every named channel with its readers and writers, and — per `Parallelizable` system — `mayOverlapWith`, the other marked systems it can genuinely race. Sibling of `olo_render_graph_topology_export`. See [Looking at the two DAGs](#looking-at-the-two-dags-olo_scheduler_graph--olo_render_graph_topology_export) |
| `olo_streaming_stats` | scene streaming's byte accounting and admission (#1365): resident and pending **bytes** (each total carries `unknownCount` — an unknown size is never counted as zero), the byte budgets (`null` = none), deferred / rejected regions and requests, cancellations, and evictions for count vs bytes; per region, its estimated size and the last admission outcome with its reason. `runtimeAssets` covers a `RuntimeAssetManager`'s async queue and is unavailable in the editor |
| `olo_perf_snapshot` | `renderFrameNumber` identifies the finalized renderer frame and advances only when rendering runs (unlike editor-update `liveness.frameIndex`); compare it and `renderFrameGeneration` (changes when history is cleared) across a camera window before selecting history. fps, frame/CPU/GPU time (real whole-frame GPU timer; since #1337 `gpuMs` is `null` with a `gpuStatus` when no measurement exists — never 0 for an unmeasured frame), `gpuWaitMs` = `fenceWaitMs` (CPU blocked on the GPU fence — the direct GPU-bound signal) + `presentWaitMs` (the SwapBuffers span: a vsync wait on OpenGL, but on Vulkan the frame renders inside SwapBuffers so it is not a pacing signal there), `displayWidth`/`displayHeight`/`renderScale`, draw calls, instancing, triangles, the CPU side of animated draws apart from `gpuMs` (`crowdMembersSubmitted`, `animatedSubmissionMs`: CPU time submitting crowds and other skinned meshes, #1863) and, with `crowd: true` only, `crowdVisible` (the active scene's crowd members kept per LOD tier by the GPU culling: a synchronous readback, so never inside a timing loop; members drawn one by one instead, a part whose material blends, transmits or names its own shader, are not culled there and not counted), plus `renderWidth`/`renderHeight` — the ACTUAL SceneColor render resolution; cross-check it against any `olo_viewport_set_size` override before trusting timings. **Also the liveness probe**: the `liveness` block (`ticking`, `frameIndex`, `msSinceLastFrame`, `iconified`, `focused`) answers "is the editor actually running frames?" in one call — see [Editor liveness](#editor-liveness--is-it-actually-running-frames) |
| `olo_perf_bottlenecks` | CPU/GPU/Memory/IO bottleneck + confidence + recommendations (uses real cpu/gpu/gpuWait numbers) |
| `olo_perf_frame_history` | downsampled recent-frame time series; p50/p95/p99 over every frame in the ring; `worst: N` lists the N slowest frames with their CPU/GPU/fence/present split; `raw: true` returns every frame in the ring (up to 1024, oldest first), each with that split: the data a percentile claim rests on (#1533 E1) |
| `olo_perf_capture_frame` | triggers a real frame capture: stats + top-K draw commands by GPU time (per-draw times resolve via a deferred commit one-plus frames after the capture; draws carry their submesh debug names) |
| `olo_perf_pass_timings` | whole-frame GPU time split by render-graph pass (Shadow vs Scene vs GTAO vs Bloom vs ToneMap…): per-pass GPU (always-on timestamp queries) + CPU dispatch ms, frame totals incl. `gpuWaitMs` (split into `fenceWaitMs`/`presentWaitMs`), and `unattributedGpuMs`. Since #1337 every `gpuMs` is a number or `null` with a `gpuStatus` beside it (`valid|pending|dropped|notStamped|outOfOrder|notTimed|unavailable`); `passGpuTotalMs` sums measured top-level passes only, so read `passGpuTotalIsComplete`/`unmeasuredPasses` first; `unattributedGpuMs` is `null` unless the frame span and every pass were measured; `gpuMeasurementFrameId`/`currentFrameId` say which frame each half describes; `gpuDroppedSlots`/`gpuUnstampedFrames` count frames the ring lost and frames the backend refused to stamp; `recordingBreakdown` labels each frame measurement ELAPSED or SUM. `ScenePass` carries `subPasses` splitting its GPU time into `DepthPrepass` vs `Color` (no DepthPrepass entry = prepass off; sub times are inside the parent's `gpuMs`, not additional). Since issue #806 the response also carries a `parallelRecording` block for the same frame: `regions` (`RecordParallel` calls that forked onto task workers), `inlineRegions` (calls that ran on the render thread), `secondariesExecuted` (secondary command buffers executed into the primary at the join), and `mergeConflicts`; the frame's recording times are in `recordingBreakdown` (`summedWorkerCpuMs` = summed per-item worker recording time, a SUM; `elapsedRecordingWallMs` = summed fork-to-join wall time; `joinWaitMs`; `summedCpuPrepareMs`), each published once. All zero on OpenGL, whose facade default reports nothing, while on Vulkan with `OLO_VK_PARALLEL_RECORDING` off only `inlineRegions` counts. `mergeConflicts` > 0 means two `RecordParallel` items transitioned the same subresource differently (ADR 0011 amendment (92) rule 5); that is a bug in the pass that forked, never a driver condition |
| `olo_perf_cpu_scopes` | per-scope CPU time from `PerformanceProfiler` (every system in `Scene.cpp` wrapped in `OLO_PERF_SCOPE`/`OLO_PERF_SCOPE_AUTO`), sorted descending by time — mirrors the editor's PerformanceLayer CPU Scopes table. `OLO_PERF_SCOPE` is compiled out entirely in Distribution builds, so `status` reports `"unavailable"` there instead of a misleadingly empty list (`"ok_no_data"` = build supports it but nothing ran last frame; `"ok"` = real data). Optional `limit` truncates the returned list; `totalTimeMs`/`scopeCount` always reflect the full set |
| `olo_perf_pipeline_readiness` | **(issue #1345)** PSO precaching and first-use hitches. On Vulkan: `pipelines.preparedFirstUses` (draws that found a pipeline prepared ahead: the complete-PSO hits) against `pipelines.misses` split into `neverRequested`, `tooLateQueued`, `tooLateInFlight` and `retriedAfterFailure`; `blockingCreateMs` / `blockingCreateMaxMs` (draw-thread time spent creating or waiting); `failedCreations`; `driverCache` hits/misses from creation feedback; `queued` / `inFlight` / `jobsPerFrame` (the per-frame budget); and `readiness` for the selected configuration tag (`renderReady`, `pendingShaders`, `unknownShaders` the manifest has never seen, `unsupportedSignatures` this device cannot create and so never requests, `readyClaimViolations`). On every backend `shaders` counts source compiles, SPIR-V cache hits, module creates, program links, program-binary hits/rejects and `linksForcedAtUse`. OpenGL reports `model: opengl-program-link`, `pipelines: null` and lists `firstDrawDriverCompile` under `unmeasurable`. Since #1669 `declarations` (Vulkan; `null` on OpenGL) reports what the render passes declared: `declaredDraws`, `declaredLaneTargets`, `contentShaders` (shaders content submitted to a render stream), `declaredRequests`, `declaredPending` (declared keys, and every live compute shader's pipeline, requested and not created yet: what the packaged runtime's scene pipeline gate waits for, #1886), and `undeclaredDraws` with the first 64 listed under `undeclared` by `pass`, `shader` and `targets` (a draw inside a render-graph pass whose pipeline no pass declared: add the declaration to that pass's `Setup()`). Since #1651 `skips` (every backend) reports the skip-while-compiling gate: `policy` (`create-synchronously` in the editor, `skip-component` in a packaged runtime; `OLO_PSO_SKIP_WHILE_COMPILING` overrides either), `meshFramesSkipped`, `meshesSkipped`, `meshesWaitingNow`, `maxFramesSkipped` and `longestWaits` (`entity` and `framesSkipped`, longest first). `reset: true` zeroes the counters and the skip counts after the read. Hitch frames name the creation as `Vulkan::PipelineBlockingCreate` in `olo_perf_cpu_scope_ring`. A first session on a machine (empty `OLO_SHADER_CACHE_DIR`, no manifest) requests its pipelines from the pass declarations, so `neverRequested` stays at zero there; a non-zero count is a draw no declaration covers, named under `declarations.undeclared` when it is inside a render-graph pass and by a `never requested` log line otherwise. A draw requested in its own frame counts as `tooLateQueued`. See [pso-precache-readiness.md](../agent-rules/pso-precache-readiness.md) and [pso-pass-declarations.md](../agent-rules/pso-pass-declarations.md) |
| `olo_perf_cpu_scope_ring` | Explicitly arm/disarm an in-process per-frame scope recorder, inspect its status, or dump retained complete frames. No per-frame MCP polling is needed. See [CPU scope recording](#cpu-scope-recording) for bounds, loss counters and the capture sandbox. |
| `olo_render_frame_breakdown` | triggers a real frame capture and returns its **per-command / per-pipeline-stage** structural breakdown (the granularity `olo_perf_capture_frame` omits): pipeline stats + the ordered command list (type, debug-name pass label, draw key shader/material/depth, group, execution order, static flag, GPU time) + a command-type histogram, at the chosen `viewMode` (`presort`/`postsort`/`postbatch`); `format:"markdown"` returns the Command Bucket Inspector's LLM-analysis report (sort/state-change/batching analysis + optimization hints) |
| `olo_memory_report` | **(issue #1342)** the physical renderer memory report: separate GPU and CPU totals (live, retiring, peak; committed vs format estimate), views/aliases counted once, per-owner attribution, capacity vs active demand per owner, and the backend reconciliation (Vulkan/VMA to the byte; OpenGL `notObservable`) and residency status (`osReported` / `allocatorHeuristic` / `unknown`, never 0). `admission` (issue #1343) is memory admission against the device budget: per view the `requested` quality beside the `realized` one, with `reduced`, the `reason`, `level` of `floorLevel`, the `activeRungs` of the reduction ladder, the budget and its source, and the transition counters; `null` when no renderer is admitting. See [renderer-memory-accounting.md](../agent-rules/renderer-memory-accounting.md) |
| `olo_memory_budget_set` | **(issue #1343)** inject a device memory budget into the renderer's memory admission, to drive a quality reduction and its recovery on a live editor: `megabytes` (MiB, finite, > 0, at most 1048576) replaces whatever the device reports, `clear: true` removes it (`OLO_RENDERER_MEMORY_BUDGET_MB` applies again when set, otherwise the device's own budget); exactly one of the two. Replies `overrideBytes` (`null` once cleared), the `admission` block of `olo_memory_report` and a `note`: the decision is taken at the next frame, so read `olo_memory_report` a few frames later for the result. Session-global and ephemeral runtime state, not a project write: no consent gate, no undo-stack entry, nothing saved |
| `olo_gpu_resources` | **(issue #810)** the GPU objects that exist RIGHT NOW — textures, cubemaps, buffers, framebuffers, vertex arrays, shader programs — each carrying **both** identities: the RHI handle (index+generation, which survives a hot-reload and tells a recycled native name from a reused one) and the native id a RenderDoc / RGP capture shows. Textures report extent / mips / storage format, buffers their size. Works on **both backends**: under Vulkan the list is discovered from `RHI::ResourceRegistry` and enriched from the image / root-object registries, and `memoryHeaps` adds VMA's own per-heap usage-vs-budget — the number that answers "am I about to run out of VRAM?". Where `memoryHeaps` and `trackedBytes` disagree, believe the heaps: `trackedBytes` sums per-resource ESTIMATES that ignore tiling padding and suballocation slack. Sibling of `olo_memory_report`, which reports engine-tracked totals by category rather than the live object list. Debug-build instrument: a Release/Dist editor returns an empty list with a note |
| `olo_shader_list` | inventory of all registered shaders (id, name, hasErrors) |
| `olo_shader_errors` | shaders with compile/link errors |
| `olo_shader_get` | one shader's uniforms/buffers/samplers/instructions (+ optional GLSL) |
| `olo_shader_reload` | reload + recompile one shader from disk by name; returns post-reload status + the compile/link log (the shader inner loop) |
| `olo_asset_pack_build` **(consented write)** | GUI Edit-mode asynchronous pack build `{output, compress}`; auto-saves scene/registry, polls or cancels with `operationId`, and reports serialized asset records, actual cooked texture format/sRGB, and interval warning/error logs. Output stays under the project, including junction checks. Headless attach lacks document-save hooks. Project switching is refused until the worker finishes, and editor detach cancels and drains the build. Builds a pack only; Build Game assembles the manifest, shaders and binaries needed to launch OloRuntime. |
| `olo_assets_list` | paginated registered assets (handle, type, path); filter by `typeFilter`, `namePattern` (filename substring) and `pathPattern` (path substring), combined with AND |
| `olo_assets_problems` | assets that failed to load or are missing/invalid |
| `olo_asset_get` | one asset's registry metadata by `handle` or `path` — type, project-relative path, on-disk state, size. Answers for an unregistered file too, which is exactly when somebody is about to delete it |
| `olo_asset_references` | **what references this asset** (`direction: referrers`, the default) or what it needs (`dependencies`), without opening the editor. Derived by scanning the project's text asset files — `AssetRegistry.oar` is binary and the AssetManager dependency graph covers neither scenes nor unloaded assets. **Always read `coverage`**: an empty list means nothing was found in the scanned set, not that nothing references the asset. See [Safe asset operations](#safe-asset-operations) |
| `olo_asset_create` | **(consented write)** create a default-valued asset of a supported type at a project path and register it. Destination must be inside the asset directory, must not exist, and its extension must map back to the requested type; `createDirectories:true` creates a missing parent folder. Not undoable |
| `olo_asset_move` | **(consented write)** move or rename an asset **and rewrite every reference to it**, each in the style its own file used, so referring scenes and materials keep resolving. All-or-nothing; the asset keeps its handle. `createDirectories:true` creates a missing parent folder — there is no directory command, so without it moving into a new folder is impossible rather than two-step. One editor undo step when the host has an editor history (the result says `undoable`); undo refuses if a referring file changed in the meantime |
| `olo_asset_delete` | **(consented write)** delete an asset and drop it from the registry. **Refused by default when anything references it**, naming every referrer; `force:true` proceeds and reports exactly which references it broke. A truncated reference scan is refused regardless of `force`. Not undoable |
| `olo_asset_import` | **(consented write)** register a file on disk as a project asset, minting its handle. Idempotent. Not undoable, and deliberately not pretending to be — an import mutates the persisted registry |
| `olo_asset_reimport` | **(consented write)** reload a registered asset's data from disk. Reports `reimported:false` with an explanation when the reload fails, because a failed reload leaves the previously loaded data live and is invisible in the editor. Not undoable |
| `olo_asset_import_settings` | **(consented write)** read (omit `settings`) or merge (provide `settings`) a **texture's or model's** import settings in the `<image>.oloimport` sidecar the texture cook reads at pack build: `Format`, `ColorSpace`, `GenerateMips`, `AlphaMipChain` (spellings in the tool description, same as `TextureImportSettings.h`); a null value resets a field to Auto. A misspelt field or value, a sidecar the cook cannot parse, and an asset that is neither a texture nor a model are all refused. For a **model** source (glTF, FBX, OBJ) the same sidecar holds its auto-LOD settings (#1930): `AutoLOD`, `PruneIslands`, `MaxStepError`, `MinTriangleCount` (`MeshImportSettings.h`), null for the process default, applied when the model is next placed, and `SoakingMaterials` and `StonyMaterials` (#2266), the material names that stay matte in rain or shine only a little, applied at the next import. `appliedByImporter` is true. Before #1453 this wrote JSON, which the cook rejected. Not undoable |
| `olo_script_get_api` | C# / Lua scripting API digest (types + members), with a type filter |
| `olo_script_get_last_errors` | recent C# (Mono) / Lua (Sol2) script exceptions |
| `olo_reload_script` | **(consented write)** reload the C# script assembly — the editor's *Script ▸ Reload assembly* (Ctrl+R) path — so a rebuilt game assembly is picked up without restarting the editor; reports whether scripting is available, whether the reload ran, and the post-reload script-class count. Gated behind **Agent writes** (Disabled/Prompt/Allow all) |
| `olo_crash_list` / `olo_crash_get` | crash reports under `CrashReports/` |
| `olo_screenshot` | the viewport rendered to a PNG image block; optional one-shot camera pose (`camera`/`orbit` + `settleFrames`) with automatic save/restore of the user's camera. In **Play mode** the frame comes from the runtime's primary `CameraComponent`, so poses are refused there (they could only move the unused editor camera) and the reply's `sceneState`/`camera` meta says which camera produced the frame. `delivery:"resource_link"` publishes the PNG as an ephemeral `olo://capture/...` resource + `resource_link` block instead of inline base64 (see [Resources](#resources)). `region`:{x,y,w,h} captures a sub-rect at **native resolution** instead of the whole viewport rescaled to `maxWidth` — see [Native-resolution region capture](#native-resolution-region-capture-region). `path` **also** writes the PNG under `assets/mcp-captures/` and returns its resolved absolute location — the ergonomic route for a raw-HTTP session; absolute paths and `..` are rejected, see [Writing a capture to disk](#writing-a-capture-to-disk-olo_screenshot--path-) |
| `olo_camera_get` | the editor camera's pose (position, focal point, yaw/pitch, FOV, clips, viewport size) |
| `olo_camera_set_pose` | move the editor camera: `position` + (`target` \| `yaw`/`pitch`), optional `fov` |
| `olo_camera_orbit` | orbit-frame the camera around a world point: `target`, `yaw`, `pitch`, `distance` |
| `olo_camera_frame_entity` | point the camera at an entity (by UUID) and fit it in view |
| `olo_camera_freeze_culling` | **(observer camera, issue #726)** freeze the camera used for **culling, LOD selection and Hi-Z occlusion** at its current pose while the viewport keeps rendering from the live camera. Fly away with `olo_camera_set_pose` / `olo_camera_orbit` and everything the frozen camera culled is *visibly missing* — the instrument for "is that object culled, or just not there?", and the only way to judge a cull from outside the camera that made it. The frozen frustum draws as a wireframe box, but **only** while shader debug draws are on, which is why the reply carries `shaderDebugDrawEnabled` (turn it on with `olo_shader_debug_draw {enabled:true}`). Freezing snapshots the pose **at the instant of the call**, so freeze first and pose afterwards. The reply's `cullFrustumCorners` are the 8 world-space corners, so an observer pose that actually contains the frozen volume can be computed rather than guessed. Call with no arguments to read state; **unfreeze when done** or every later screenshot keeps showing a stale cut. See [observer-camera.md](../agent-rules/observer-camera.md) |
| `olo_viewport_set_size` | override the viewport's logical render size for deterministic captures (`reset` to clear). The override wins over window/panel resizes (the editor reasserts it after any OS window-resize event); verify with `olo_perf_snapshot`'s `renderWidth`/`renderHeight` before perf measurements |
| `olo_window_get` / `olo_window_set` | the OS window (#1353): position, client and framebuffer size, fullscreen, and the display last diagnosed. `set` resizes, moves (a position on another monitor moves it there) or switches fullscreen on the monitor holding the window. The swapchain is recreated only when the driver reports it out of date (a resize or fullscreen switch usually does), when the selected output mode changes, or when the display poll reports a display change. That poll is Windows-only (the window's monitor or the DXGI adapter set changed); on Linux it always reports no change, so a move to another monitor does not re-diagnose the output there. This drives the resize / fullscreen / monitor-change cells of HDR display output. Ephemeral, no write consent |
| `olo_display_output_get` / `olo_display_output_set` | HDR display output (#1353): the preference (Auto/SDR/HDR10/scRGB) and paper-white / UI-white / peak nits, the mode the backend selected and its `reason`, the OS HDR state and reported luminances, and the mapping in use. `set` applies in memory only (the panel's Save writes `config/display.yaml`); the backend re-selects at its next frame, so read `get` after a frame |
| `olo_render_list_targets` | the render graph's live texture/framebuffer resources (name, kind, format, size, producers) |
| `olo_render_capture_target` | read back one intermediate render target (depth, normals, G-buffer, shadow map, AO, the DDGI atlases, the froxel-fog volumes, post-process stages, …) as a PNG image block; depth is min-max normalised by default. `layer` picks one slice of an **array / cube / 3D** target (CSM cascade 0–3, cubemap faces, froxel z-slices); out-of-range is an error, never a silent layer-0 capture. `afterPass` captures the resource **as of that pass's execution** (mid-frame snapshot) instead of end-of-frame — see [Mid-frame state & exact texels](#mid-frame-state--exact-texels-afterpass-texel-space-stats-validate). `region`:{x,y,w,h} reads back a sub-rect at **native resolution** rather than the whole target rescaled to `maxWidth` — the only way to measure a pixel-scale artifact; the reply's `meta.region.nativeResolution` says whether the PNG is genuinely 1:1 |
| `olo_gpu_readback_stats` | **(read; consented write with `enabled`)** the structured **GPU readback-stats channel** (issue #721) — per-frame counters that GPU-driven passes publish by atomic (instance-cull decisions split by which test rejected them; virtual-shadow page allocations / evictions / failures), plus **capacity-overflow flags** naming any pass that silently truncated its output. Read `overflows` FIRST: a raised flag means the frame rendered wrong and the counters say by how much. Sibling of `olo_shader_debug_draw` below — that one draws what a GPU pass decided, this one counts it. Numbers arrive a few frames late by design (fenced device-to-host ring, never a synchronous readback and never a `ClientWaitFence`), so `frameIndex` / `latencyFrames` say which frame they describe and `ringSaturated` warns when captures are being skipped and they are staler still. Passing `enabled` switches the channel off/on — the only way to A/B the instrument's own cost against frame time, which is the first thing to ask of a diagnostic that ships on by default |
| `olo_virtual_shadow_map_stats` | the VSM's cached previous-frame page-request/allocation/failure/draw/residency counters, including local-light subsets and cull overflow, plus physical-pool resolution/page count and owned VRAM bytes. The response distinguishes disabled/unavailable/no-data from a valid idle sample whose counters are zero |
| `olo_particle_stats` | **Did the particle renderer submit any draws this frame?** — the question a blank-particle bug asks first, and one nothing else could answer. `ParticleBatchRenderer::GetStats()` draw-call / instance counts alongside every emitter's live state (CPU `aliveCount`, on-device `gpuAliveCount`, the raw `gpuCounters` block, `gpuIndirectInstanceCount`, `deadGpuStages`, playing, render mode, distance vs `LODMaxDistance`), plus a `verdict` that names which side of the submit/rasterise line a blank frame failed on. **`olo_perf_snapshot` cannot substitute**: its `drawCalls`/`instancedDrawCalls`/`triangles` do not attribute particles at all — the same scene reads `0/14/256` on Vulkan and `24/6/127` on OpenGL while only OpenGL shows particles. Everything an investigation checks next (shaders, bindings, blend and depth state) is downstream of a draw that may never have happened, and a GPU-driven emitter's CPU counters are empty BY DESIGN, so the verdict says so rather than calling it a missing draw. Reads the counter and indirect SSBOs back, so it costs a frame flush. Issues #607, #1171 |
| `olo_render_lod_stats` | Renderer3D's session-cumulative classic-mesh `lodSwitches` counter and `objectsPerLODLevel` histogram; these are not a single-frame sample |
| `olo_groom_budget_stats` | What the groom pass DREW this frame beside what the multi-animal budget DECIDED before it (#1258), plus the rolling 600-frame time window. Before this, reading either from outside the process meant grepping the log for `built strand geometry ... (stride N)` — lines that only appear on a geometry CACHE MISS, so a steady-state frame reports nothing and the numbers depend on session length. `animalBudget.enabled` is the first field to read: `false` means the population budget is not involved and a thinned coat is its own distance ladder's doing, which has a completely different fix. `heroesCoarsened` must be 0 while `AnimalProtectHero` is set — the hero contract as a number. `budgetExceeded` means everything that could give way is at its cap and the frame still does not fit, with the hero deliberately left at full rate; it is the only way that state is visible from outside. `maxStarvedFrames` measures PRESSURE, not unfairness — it grows for every animal when nothing can be served. `frameTime` reports the TAIL because amortising a population's work does not remove it, and badly phased it makes p99 worse while every average improves; `overBudgetFrames` sits beside the percentiles because at 600 samples p99 is six frames and cannot tell one bad frame from six. `strandCache` reports the strand-buffer cache every frame (`cachedBytes`, `cachedGrooms`, `budgetBytes`, `overBudgetBytes`, `evictions`); non-zero `overBudgetBytes` means every resident coat was in use, which the log says only on entry and on material growth (#1431). `cachedBytes` is the budget's aggregate and INCLUDES the coat volumes, so `coatShadow.residentBytes` is part of it, never an addend. `coatShadow` also reports the shared rest bakes and the per-frame rebuild budget (#1594): `sharedBakesReused` coats took a rest bake another coat of the same asset, build, resolution and body had made, `sharedVolumes` such bakes are resident, and at most `rebuildBudget` bakes run a frame (0 is no limit); `rebuildsDeferred` were deferred this frame, `rebuildsForced` rebakes were due on drift and ran regardless (a deferred one is a shadow sliding off a moving coat), `drawnFromDeferredVolume` coats drew the stale volume they hold while waiting, and `rebuildsWaiting` / `oldestRebuildWaitFrames` are the queue, oldest first, so a wait that climbs without bound is starvation. `bakeSegmentMicroseconds`, `bakeBinMicroseconds`, `bakePackMicroseconds`, `bakeUploadMicroseconds` and `bakeBodyMicroseconds` split `bakeMicroseconds` by stage, so a slow bake says whether it is the CPU binning or the upload; `restWalksReused` rest bakes took a kept walk an earlier bake of the same coat made instead of walking it again, and `maxRestBakeStride` is the largest subset stride a rest bake took. `strandCache.memory` breaks it down by allocation (#1533): five `gpu` rows (strand vertices, main indices, caster indices, deformation buffers, coat volumes) that sum to `cachedBytes`, each shared rest stream counted once however many entities draw it, and `cpu` rows for the retained host arrays (pose segments, deformation mirrors, bake inputs, root tables, the pass's scratch) by allocated capacity, outside the budget. All of it is logical bytes requested, not a driver VRAM reading. `sceneShadow` is what the coats cast into the scene's shadow maps (#1323): draws per technique, and `segmentsCast` against `segmentsWhole` -- each view casts the share of a coat its one-texel width floor allows (#1533), so the ratio is that subset's saving and equal means whole coats were cast. All counts are LAST-FRAME; availability follows the groom pass |
| `olo_skeletal_deformation_stats` | The shared skeletal deformation output (#1226): skinned skeletons advanced last frame, bone matrices covered, and history resets by cause. The advance counts are LAST-FRAME; the `historyResets` block is a session total. `skeletonsWithoutHistory` is the number emitting zero bone motion because their previous pose was dropped rather than because nothing moved — persistently non-zero means something drops history every frame, which looks like animation that never reaches the motion vectors |
| `olo_rt_scene_stats` | The hardware ray-tracing scene (#978): whether ray query is usable and why not when it is not, resident BLAS population by geometry class, TLAS instances, acceleration-structure and scratch memory, compaction savings, and this frame's build/refit/compaction/retire counts. `unavailable` (no RT on this device) and `noData` (RT live, no TLAS) are distinct. `consumers` names what traces rays this frame, whatever the status is: empty means nothing does, so no structure exists by design (#2167), while `noData` with a consumer means that the scene offered nothing traceable or that the TLAS build failed (`gpuScene` says what was offered; `OloEngine.log` says `a TLAS build could not be recorded`). `sceneComplete: false` means a structure could not be built, so the TLAS is held back and the effects fall back until every one has been built for several frames in a row. The `gpuScene` block — emitted whatever the status is — reports the canonical scene the structures are BUILT FROM: live instance/geometry/material records and `notStagedTotal`, the renderable geometry that produced none. The `vegetation` block — also emitted whatever the status is, because a producer that refuses its work is exactly what makes the scene report `noData` — carries representation split, reuse, dispatch batches, memory, refusals, history reset and readiness. Read it first: a small `tlasInstances` beside a large `notStagedTotal` means most of the scene is not in the acceleration structure at all (#1065) |
| `olo_gpu_scene_stats` | The canonical GPU Scene's **registry accounting** for the last completed frame (#607): per record kind (instances, geometries, materials, lights, environments) live records, slots, GPU buffer capacity, free-list and retirement-queue depth, generation-exhausted slots, upload bytes this frame and the bytes the table occupies; the frame's total upload bytes, buffer growth events and extraction time; draw links resolved/unresolved and draws that read a record versus fell back; the not-staged geometry by category; the foliage and animated censuses. `olo_rt_scene_stats.gpuScene` carries only the live counts. Everything is read from ONE finalized profiler frame (`renderFrameNumber`), so the numbers describe the same frame. `invariantViolations` lists any slot partition (`live + free + retiring + exhausted = slots`) or upload sum that does not add up: a producer bug, not a scene. `recent` sums uploads over the profiler's last frames (up to 1024) in bytes and in records, because an edit uploads on one frame that a single sample has almost always moved past: three edits to one light, made on separate frames, read `recent.uploadFrames.lights: 3` on both backends (edits applied in one frame share one upload frame, and growth or GPU initialisation also upload). `uploadRecords` is bytes over record size and backend-shaped: OpenGL writes the dirty records. Vulkan republishes all `publishedSlots` on any edit. That index bound includes interior holes and omits trailing instance tombstones retained in CPU `slots`. `uploadFrames` counts only nonzero byte writes. Removing the last instance writes a tombstone on OpenGL and publishes zero bytes on Vulkan. Use it to confirm that a scene's materials, lights and environment reached the registry and that an edit reached the GPU |
| `olo_rt_trace_ray` | Trace up to 64 deterministic world-space rays, **or one camera ray from a viewport pixel** (`viewportPixel` / `viewportNormalized`, exactly one source per call, reply carries `raySource` and a `replay` world ray), against the LIVE scene's TLAS and get, per ray: hit/miss, distance, world position, all three barycentrics, the hit instance's world origin, the GPU Scene instance/primitive/material/geometry slots of the traced frame, the interpolated UV, and the world shading normal with its winding sign (#607, running #978's `RayTracingProbe.comp`). This is what separates *the TLAS was built* from *the TLAS is correct* — `olo_rt_scene_stats`' counters look the same whether an instance transform transposed or everything is right. A **miss is a first-class answer** with its ray echoed beside it. `terminateOnFirstHit` makes a visibility ray; `instanceMask` is ANDed with each instance's mask. **Vulkan only** — see [Tracing a ray you know the answer to](#tracing-a-ray-you-know-the-answer-to-olo_rt_trace_ray) |
| `olo_rt_vegetation_diagnostic` | **(consented write)** force every wind-aware vegetation group to a detailed update instead of its distance-selected temporal snapshot, so a detailed-versus-proxy A/B is measurable on one running editor (#1240). Omit `forceDetailed` to read the current state; `false` restores automatic distance selection. It changes UPDATE FREQUENCY ONLY — not plants, wind, camera, raster LOD or budgets — and is render-thread state that no scene, save-game or asset owns, so it is never persisted. Restore it when the benchmark ends; a session left forced keeps paying for refreshes it does not need. Read the result against `olo_rt_scene_stats.vegetation`, whose `detailedGroups`/`proxyGroups` split is what the override moves. Gated behind **Agent writes** |
| `olo_pathtracer_stats` | The GPU reference path tracer's counters for the last completed frame (#1055): `status` (`unavailable` / `disabled` / `fallback` with the reason / `active`), the accumulation state (samples per pixel, samples added, `consecutiveRestarts` — a climbing count means the image can never converge), the scene as the tracer saw it (emissive triangles and area, punctual and sphere-area lights, lights past the shader's slot bound), the texture path (`texturesAvailable`, and the counted limits `hitsShadedUntextured` / `maskedGeometryTracedAsSolid` / `materialTexturesUnresolved` where it is not), and the settings the frame ran with. Read it before trusting a traced frame as ground truth: every `true` limit names a term the frame is missing |
| `olo_restir_stats` | The ReSTIR DI tier's verdict and counters for the last completed frame (#1140): `status` (`unavailable` / `disabled` / `fallback` with the reason named / `active`), the MEASURED engagement criterion's own inputs (emitter count, the per-pixel candidate budget it must exceed, the hysteresis margin), the light census, and what the estimator actually did — which normalisation ran, the reservoir layout version, `historyPlanesAvailable` against `historyPlanesRequired`, and whether temporal and visibility reuse ran at all. Read it before trusting a resampled frame: `visibilityReuseRan` false means light leaks through occluders, `temporalReuseRan` false means every pixel restarted this frame, `lightsBeyondShaderBound` and `emittersBeyondEncodableIndex` name emitters the tier cannot reach, and `settingsClamped` means the frame did LESS than was asked. This is the tool that turns "the frame is black" into a named cause; it found `TargetUnavailable` and an unbound GPU Scene during bring-up. Directional lights are deliberately absent from every count — the clustered loop keeps them so they keep their cascades, their ray-traced shadow mask channel and their cloud shadow |
| `olo_restir_gi_stats` | The ReSTIR GI tier's verdict and counters for the last completed frame (#1169): `status` (`unavailable` / `disabled` / `fallback` with the reason named / `active`), and the four blocks that answer a different question each. READ `indirectDiffuse` FIRST when a room looks twice as bright or has lost its indirect light: it names which mechanism added the term at the primary vertex, at which vertex the probe cache was read, and whether SSGI was stood down (`ssgiStoodDown`, which is what makes "my SSGI slider does nothing" answerable). The cache is read at exactly ONE vertex per path and enabling this tier MOVES which one - never both, which is what keeps this tier and DDGI from double-counting. `engagement` carries the measured criterion's inputs, and unlike the DI tier's it is not a count comparison: this tier stands down only when the scene has no light, no emissive triangle and no environment, because DDGI is a coarser CACHE of the same integral rather than an enumeration of it. `estimator` says what the frame actually did - `reconnectionVisibilityRan` false means reuse is lighting surfaces through walls, `temporalReuseRan` false means every pixel restarted this frame, `historyPlanesAvailable` against `historyPlanesRequired` says why, `settingsClamped` means the frame did LESS than was asked, and `maskedGeometryTracedAsSolid` true (with `texturesAvailable` false) means hits shade from material factors and cutouts block as solid. Sibling of `olo_restir_stats` above; the two tiers are independent and either can stand down without the other |
| `olo_restir_pt_stats` | Restricted ReSTIR PT availability, stand-down reason, initial-only history state, allocation bytes, and measured GPU ray/acceptance/rejection counters (#1211). Read `countersValid` and `counterFrame` before interpreting counts. Enable through `olo_postprocess_settings_set` with `ReSTIRPTEnabled`; `ReSTIRPTMappingMask` selects reconnection (1), replay (2), hybrid (4), or their bitwise union. This deferred Vulkan tier owns both indirect diffuse and specular, suppressing GI, SSGI, SSR and RT reflections while active. `ReSTIRPTDebugView` selects radiance (0), raw initial (1), selected temporal ancestry (2), raw candidate variance (3), lineage (4), conditioning (5), or clamp (6). The variance is not the final estimator's variance. `ReSTIRPTRadiance` and its attachments can be captured with the generic target tools. Radiance clamp defaults to zero; enabling it is biased. |
| `olo_ddgi_probe_stats` | one synchronous DDGI diagnostics readback: live/active/relit/captured/blended probe counters, active-probe bounce coverage, and each active cascade's origin/spacing/lattice bounds. `bounceCoverage:null` means no active probe had a measurable bounce hit; numeric zero remains valid data |
| `olo_perf_pass_timings` SSGI row | SSGI is independently GPU-timed as top-level `SSGIPass`; its cost is not folded into `DeferredLightingPass` |
| `olo_render_probe_pixel` baked GI | G-Buffer mode includes decoded `bakedGI` irradiance/coverage and raw `GBufferBakedGI` RT5 values |
| render-setting topology writes | `olo_renderer_settings_set` now includes deferred MSAA, per-sample lighting, and all seven VSM debug views. Both renderer and post-process setters explicitly invalidate render-graph caches for topology gates |
| decal visibility facts | `olo_render_why_not_visible` recognizes `DecalComponent`, its rendering route/mode/required texture, and distinguishes not-submitted, draw-not-issued, and zero-fragment results using a targeted, double-buffered any-samples-passed query around the real draw |
| `olo_render_graph_schedule` | the render graph's **out-of-band schedule** (#1331): every pass in execution order with its side effects and why, its out-of-band declarations (a TLAS, the retained occlusion pyramid, a command bucket or texture id another pass consumes) and its incoming edges flagged `orderingOnly`; every boundary with its producers, consumers, previous-frame consumers and allowed prologue / epilogue use; the frame prologue / epilogue work; the frame-epilogue reads; and the last frame's `ledger` of recorded accesses with any `ledgerHazards`. See [render-graph-out-of-band-work.md](../agent-rules/render-graph-out-of-band-work.md) |
| `olo_render_transient_plan` | the render graph's **transient plan + pool state** — the layer under `olo_render_graph_topology_export` where aliasing is decided. Per entry: alias group/slot, `willAllocate` + the planner's `skipReason`, `firstPass`→`lastPass` lifetime, resolved `identity` + `nativeTexture`, `versionAliasOf` (what a `WriteNewVersion` rename aliases), and its poison hue. Per pool: bucket descriptors with free counts, byte totals, and this frame's unsorted `acquireOrder` (two entries sharing an `identity` shared one GPU object). See [Transient plan & pool introspection](#transient-plan--pool-introspection-olo_render_transient_plan) |
| `olo_render_debug_set` | **(consented write)** flip the two transient-corruption instruments LIVE instead of via env var + editor restart: `poisonTransients` (clear every pool-acquired transient to a per-resource hue at materialize time — turns a stochastic stale-read artifact into a deterministic per-resource-coloured one; the reply carries the whole resource→colour map up front) and `disableAliasing` (every transient gets its own backing; the pool is evicted on the flip so the A/B isn't mixed). Omitting a flag leaves it unchanged; calling again with the reply's `previous` puts both back. Gated behind **Agent writes** |
| `olo_shader_debug_draw` | **(consented write)** drive the GPU-pushable shader debug-draw channels (issue #725) — the instrument for GPU-driven passes, whose cull decisions and bounds are computed on the GPU and otherwise never come back. Any shader that includes `include/DebugDrawCommon.glsl` can atomic-append a line / circle / rectangle / AABB / box / cone / sphere; this draws every channel with one indirect call at the end of the SceneColor chain, depth-tested against the real scene. `enabled` is the master switch — off means no uploads, no readback and no draw, and every push site collapses to a single scalar guard read (the header-only channel buffers stay allocated and bound, because reading an unbound SSBO is undefined in GL), `lineWidth` the screen-space quad width, `clusterBounds` a bit field turning on the shipped virtual-geometry consumer (1 drawn / 2 frustum-culled / 4 cone-culled / 8 Hi-Z occluded, Deferred path only) and `clusterStride` its sub-sampling. The per-channel counters in the reply ARE the overflow flag: `requested` is unclamped and `drawn` is capped at `capacity`, so `overflowed`/`dropped` distinguish "I pushed nothing" from "I pushed too much and the rest was thrown away". Counters are one frame behind by design (DeviceToHost staging copy, no stall). `pushedAfterDraw` (per channel and summed) counts pushes outside the window the pass draws: from passes that run **after** it (tone mapping, later post-processing, UI), or from work dispatched at scene-submission time before `EndScene` resets the counters. Those are never drawn and never reach `requested`, so before #607 they read as 0 on both backends, which looks like "the shader did not run". The reply's `message` says so when it is non-zero. Verified on OpenGL and Vulkan, all three paths |
| `olo_render_probe_pixel` | the exact NUMBERS under one pixel: every decoded G-Buffer channel (albedo, metallic, decoded world normal, roughness, AO, emissive, baked-GI irradiance/coverage, velocity, integer entityID, raw + linearized depth) plus the final presented colour — or, with `target`, the raw channels of ONE named resource. Every reply echoes `mappedCoord` (the exact texel read); `space`:"texel" + `mip` address an exact texel of a padded resource (the HZB pyramid), `layer` picks an array slice, `afterPass` probes mid-frame state . **Both backends since #810** — the readback goes through the facade spine (`RenderCommand::ReadTextureSubImage`) rather than raw GL, `afterPass` included: the mid-frame clone allocates through `CreateMatchingTextureHandle` and copies into the current frame's command buffer |
| `olo_render_target_stats` | exact float min/max/mean + a **bit-exact unique-value histogram** over a `rect` of one target at a `mip` — the 1-ULP instrument an 8-bit PNG cannot be (1.0 and 0.99999994 both encode as 255). Per channel: finite/NaN/Inf counts, distinct-bit-pattern count, most frequent values with exact counts. Supports `layer` and `afterPass`. **Both backends since #810**, same facade readback as `olo_render_probe_pixel` |
| `olo_render_validate` | on-demand render-graph frame validation: the compiled resource-hazard sweep, barrier/build diagnostics, execute-path resolve failures, consumed-but-unbacked resources, and versioned-name physical-id groups; optional `compare` checks two targets **bit-exactly** (channel 0), e.g. `compare:{a:"SceneDepth", b:"HZB", afterPass:"GTAOPass"}` — both sides snapshotted in the SAME frame |
| `olo_froxel_fog_probe` | sample the volumetric-fog **froxel volume** at one cell (`froxel`:[x,y,z] or `worldPos`:[x,y,z]) — returns the RAW scatter (in-scatter + extinction) **and** the INTEGRATED values (accumulated in-scatter + transmittance) plus the cell's world bounds, so "scatter pass wrong" and "composite tap wrong" separate without a PNG round trip |
| `olo_render_compare_golden` | capture the viewport (optional `camera`/`orbit` pose) and diff it against a golden PNG (`goldenPath`): returns a numeric `similarity`/`rmse`/`ssim` + `pass` verdict; missing golden or `rebase`:true writes the capture as the new baseline (the `--olo-golden-rebase` workflow), but never from a stale frame: a minimized editor, or a frame that does not show the requested pose and scene in time (another capture, the user or a scene switch took the view), is an error and leaves the file alone |
| `olo_benchmark_capture` | **(consented write)** run an issue-#974 benchmark capture manifest in the LIVE editor: open its scene, apply its renderer settings/exposure, pose each declared camera, warm the declared frames, capture every declared attachment (beauty + AOVs, PNG and Radiance `.hdr` at native resolution, including CPU-side `Derive:` lanes such as linear depth / roughness / metallic) and write the self-describing result directory (`manifest` path + optional `outDir`; default `assets/benchmark/captures/<Id>-editor-<backend>/`). This editor front door exists mainly to run manifests under `--rhi=vulkan`; the **deterministic** run-twice product is the test binary's `--olo-capture-manifest=` front door — this host pins the scene clock to the manifest's `Determinism` block like the test binary (issue #1470), but the editor owns its frame pacing and viewport-helper/tiering state per frame, and per-attachment dims in `result.json` record what was actually captured. A window minimized for 2 s during the capture ends it with an error that names the camera, and no result is written (#1871); a frame that misses its 120 s deadline ends it at that camera with `warmupTimedOut: true`. Every exit, a cancelled call included, puts back the camera, the viewport override and the renderer settings it found; an `olo_camera_*` or `olo_viewport_set_size` call made during the capture comes back instead of the older camera or size. Schema + products: [docs/guides/renderer-benchmarks.md](renderer-benchmarks.md). Gated behind **Agent writes** |
| `olo_render_toggle_pass` | flip a post-process / fog feature on/off (`name` + optional `enabled`) — the ephemeral A/B loop: toggle off → `olo_screenshot` → toggle on → `olo_screenshot`. No `name` lists every pass + its live state |
| `olo_render_set_debug_view` | switch the viewport to a raw AO/SSR/SSGI buffer, the overdraw heatmap, or a virtualized-geometry visualization (`mode`: none/ssao/gtao/ssr/ssgi/overdraw/**vgclusterid/vglod/vgoverdraw**); reports whether the backing pass is actually running, and (for the vg\* modes) the `captureTarget` to read back. No `mode` lists the modes + current state |
| `olo_renderer_support` | read-only: the active backend, render path and device capabilities, and whether the current static-mesh configuration and each production preset are eligible, evaluated through `RendererSupport`. The requested / capable / selected / produced / consumed stages are reported separately; selected, produced and consumed stay null until their own runtime oracles observe them, and presets for the inactive backend have unknown eligibility |
| `olo_renderer_settings_set` | **(consented write)** set any of the multi-valued, session-global renderer settings, including render path, deferred MSAA/per-sample lighting, depth/culling, shadow/VSM debug, DDGI, HZB, upscale, `technique` (`spatial`/`temporal`: FSR1 vs FSR2; the reply's `upscaler` block reports the **resolved** technique and why a temporal request fell back), tonemap and `scenetemporalresolve` (`honour`/`ignore`: whether a scene holding a stochastic groom gets the TAA it requests, #1429; `ignore` reproduces the bald fallback) and `groomdeformation` (`gpu`/`cpu`: where a bound coat is deformed, #1427; `cpu` is the per-frame rebuild kept as the A/B reference) and `oit` (`on`/`off`: weighted-blended OIT for transparent decals and particles, #1417; the only way a detached session reaches the OIT path). The enum-valued sibling of `olo_render_toggle_pass`; topology-affecting writes rebuild the graph and every write reports `previousValue` for restore-prior-value (no undo stack). No args lists every setting + current value + allowed values. Gated behind **Agent writes** (Disabled/Prompt/Allow all) |
| `olo_postprocess_settings_get` | read the live post-process / AO / fog parameters — the whole Post Processing panel as JSON, which nothing else exposes. No args lists every field with value, type, range and description; `group` narrows to one block (ao, bloom, ssr, ssgi, contactshadow, fog, exposure, dof, …); `field` returns one. Read-only, so it is **not** behind the write gate — parameter values no longer have to be read off a screenshot of the panel. See [Post-process / AO / fog parameters](#post-process--ao--fog-parameters-olo_postprocess_settings_get--_set) |
| `olo_postprocess_settings_set` | **(consented write)** write one post-process / AO / fog parameter — the part of the renderer `olo_renderer_settings_set` never reached. `ActiveAOTechnique` (none/ssao/gtao) makes the same-scene same-pose GTAO-vs-SSAO A/B one call; it is **not** scene-serialised, so before this it could not be driven at all. Also every GTAO/SSAO parameter, the `*DebugView` flags, bloom, DOF, TAA, SSR, SSGI, contact shadows, exposure and the whole fog block. Numerics **clamp** to the serializer's own range (`clamped:true` + `range`); reports `previousValue` for restore-prior-value. Gated behind **Agent writes** |
| `olo_scene_set_time_of_day` | **(consented write)** set the scene's time-of-day clock — writes the **serialized `TimeOfDayComponent`** (the single authoritative sun source since issue #633; the old ephemeral override is retired): `hours` [0,24) and/or `dayOfYear`, `latitudeDegrees`, `timeScale`, `paused`, `enabled`. TimeOfDaySystem drives the sun/sky from it next frame, edit and play alike; returns the component state + derived sun elevation / isNight / sun+moon directions. In-memory edit (persisted on scene save); errors with guidance when the scene has no `TimeOfDayComponent`. Gated behind **Agent writes** |
| `olo_scene_set_sun_angle` | **(consented write)** aim the sun from a `yaw` (azimuth) / `pitch` (elevation) pair — SOLVES for the time of day whose ephemeris sun best matches and writes the solved hours into the `TimeOfDayComponent`. Pitch is matched exactly when the day/latitude can reach it (else clamped, reported via `clamped` + note); yaw is honoured for its east/west side only (east = morning, west = afternoon). Returns the component state + `achievedElevationDeg`/`clamped`. Gated behind **Agent writes** |
| `olo_scene_set_weather` | **(consented write)** drive the weather director — writes the `WeatherStateComponent`'s target `state` (Clear \| Overcast \| Rain \| Storm \| Snow \| FogBank, case-sensitive) with optional `transitionSeconds` (0–600) and `immediate`:true snap; applies the blend to the scene + renderer immediately (edit-mode preview). Returns currentState/targetState/transitionDuration/transitionProgress/wetness; errors with guidance when the scene has no `WeatherStateComponent`. Gated behind **Agent writes** |
| `olo_scene_get_atmosphere` | read the scene's atmosphere in one call — `timeOfDay` block (hours, dayOfYear, latitude, paused, derived sun elevation / isNight / sun+moon directions), `weather` block (current/target state, transitionProgress, wetness, blended cloud coverage), `cloudscape` block (enabled, coverage, layer bottom/top, castCloudShadows). Blocks for absent components are omitted; the note lists which components were found |
| `olo_render_why_not_visible` | explain why one entity (`entity`) is NOT on screen — the "why can't I see my mesh?" debugger: root-cause `reasonCode`, summary, ordered checks, and the raw render facts |
| `olo_physics_layer_matrix` | the collision-layer matrix the sim uses: built-in object layers + user-defined layers, with pairwise collide/no-collide (works in Edit mode) |
| `olo_physics2d_list_bodies` | paginated Box2D entity-backed rigidbodies; authored values in Edit, live pose/velocity/shapes in Play or Simulate |
| `olo_physics2d_list_colliders` | paginated Box/CircleCollider2D entities (including collider-only authoring), live fixture shape/material/filter data when a body exists; tilemap bodies are counted separately, not enumerated |
| `olo_physics2d_raycast` | live Box2D closest-hit ray `{origin:[x,y], translation:[dx,dy]}`; point, normal, fraction, shape and entity UUID (null for tilemap/unmapped shapes). GUI and headless attach supported. |
| `olo_physics_list_colliders` | paginated entities with a rigidbody: authored body type / layer / trigger / collider shapes, plus live object layer, position, awake/asleep when playing |
| `olo_physics_contacts` | entity pairs whose bodies are touching right now (live active-contact set, deduplicated); requires Play mode |
| `olo_physics_raycast` | cast a ray (`origin` + `direction`\|`to`) through the live physics world: closest hit, or up to `maxHits` ordered hits (entity, position, normal, distance) |
| `olo_physics_overlap` | bodies overlapping a sphere (`radius`) or box (`halfExtents`) at `origin`; requires Play mode |
| `olo_physics_why_no_collision` | explain why two entities (`a`, `b`) are NOT colliding — the "player falls through the floor" debugger: root-cause `reasonCode`, summary, ordered checks, and per-entity facts |
| `olo_set_collision_layer` | **(consented write)** set an entity's rigidbody collision layer (`entity`, `layer`). The counterpart to `olo_physics_why_no_collision`: that one explains why two bodies do not collide, this one fixes the common cause. Routed through the editor's undo stack, so an applied change is a single Ctrl-Z |
| `olo_input_inject` | **(consented write)** inject synthetic mouse/keyboard input — `click` / `move` / `drag` / `mouseDelta` / `key` / `text` / `wheel` — into the editor's own input stream, so you can verify that an interactive handler actually FIRES (a viewport click selects the right entity; a panel button does what it claims), not merely that the editor renders. Synchronous: returns once the injected frames have been rendered, with the resulting selected/hovered entity in `after`. `mouseDelta` drives **delta-integrating** consumers (mouse-look rigs) that absolute injection provably cannot — see [Relative mouse movement](#relative-mouse-movement-mousedelta). Refuses loudly when the editor's loop is parked. Gated behind **Agent writes**. See [Interactive UI verification](#interactive-ui-verification-olo_input_inject) |
| `olo_tests_list` | the GoogleTest cases `OloEngine-Tests` holds, each with source file, line and its `OLO_TEST_LAYER` classification (the renderer pyramid L1–L11 and the Functional / unit axes), plus a per-layer count. Filter by gtest expression, `suite`, explicit `cases` or `layer`. A selection that matches nothing is an **error**, not an empty list |
| `olo_tests_run` | run a filtered selection as a child process and get **structured** per-case results — pass/fail/skip/disabled, the verbatim gtest failure text, per-case timings, each case's layer — with no console parsing. Runs the binary, not the editor's renderer, so the CPU-only suites inherit no GPU skip condition. Failures only by default (`includePassed` for the whole set). Never silently partial: a zero-match selection, a child that crashed / timed out / was cancelled, and a report that does not account for every selected case are all errors that **name** what is missing. See [Structured test execution](#structured-test-execution-olo_tests_list--olo_tests_run) |
| `olo_project_validate` | every project validator in one call — asset-registry problems, shader compile/link errors, recent script errors, and the live render graph's hazard sweep — as one structured report. Each section invokes the standalone command's own handler, so it reports exactly what the editor panels show. A validator that cannot run here comes back `unavailable` **with its reason** and makes the report's `ok` false: an unrun check is never a clean bill of health |
| `olo_build_list` | the CMake targets `olo_build_run` can build, each with its artefact path, size and **build timestamp**, plus whether the tree is configured and whether a build-lock slot is free right now. Builds nothing. This is how you answer *is the binary I am about to run older than my change?* — an exit code cannot tell a fresh artefact from last week's, a timestamp can. Targets the editor holds open (`OloEditor` itself, `OloEngine-ScriptCore`) are listed with `buildable:false` and the mechanism that refuses them |
| `olo_build_run` | build one or more targets and get **structured** per-target results: outcome, exit code, wall time, the artefact's path and timestamp, and every compiler/linker diagnostic as a record with file, line, column and code — no console scraping. Always goes through `build-lock.ps1`. A build that could not start is an **error** naming the reason, never an empty success; so is exit 0 with no artefact, and so is the lock **stand-down** that exits 0 having built nothing. `up-to-date` is reported separately from `rebuilt`. See [Structured build invocation](#structured-build-invocation-olo_build_list--olo_build_run) |
| `olo_frame_graph_declaration_stats` | the render-graph declaration cache's counters (issue #1333): frames, compiles, cache hits, redundant compiles (over-invalidation), and, only under the `OLO_RG_VERIFY_DECLARATION_CACHE` lever, verified hits and stale-cache detections (under-invalidation: a declaration input missing from `FrameGraphDeclarationConfig`). Read `anyStale` first and `verifyMode` before trusting a zero: with verify mode off nothing is checked, and the reply's `note` says so. `lastCompileCause` names what moved the key last; `timing` carries totals and per-outcome means (null over nothing). `reset:true` clears the counters after the read, for an A/B window. See [Resource probes](#resource-probes-olo_texture_probe--olo_gpu_buffer_read--olo_frame_graph_declaration_stats) |
| `olo_texture_probe` | read texels of an **asset** `Texture2D` on the GPU, which the render-target tools cannot reach: `handle` or `path`, optional `mip`, a region `x`/`y`/`w`/`h` of at most 256 texels. Reports format, sRGB flag, dimensions, mip count and the backend's storage format; an 8-bit texel carries `raw`, `encoded` and (sRGB only) `linear`, so the reply says which value it is. **Block-compressed (BCn) textures are refused by name**, never read as zeros. Rows default to source-image top-left (`origin:"image"`). See [Resource probes](#resource-probes-olo_texture_probe--olo_gpu_buffer_read--olo_frame_graph_declaration_stats) |
| `olo_gpu_buffer_read` | read a byte range of a live **storage buffer** back from the GPU: select by `binding`, `name` (an `SSBO_*` constant, prefix optional) or `id`; `offsetBytes`, `lengthBytes` (≤ 4096) and `format` (`u32`/`i32`/`f32`/`vec4`/`hex`). Several live buffers can share a binding (one per particle system): the call then fails and lists them as candidates, and `id` picks one. Pooled (`TransientPool`) buffers carry a nominal binding, so only `id` reaches them. An unknown name, a binding with no live buffer and a range past the end are errors, never an empty read. Synchronous and fenced. See [Resource probes](#resource-probes-olo_texture_probe--olo_gpu_buffer_read--olo_frame_graph_declaration_stats) |

### Write consent — Disabled / Prompt / Allow all (issue #306)

Every tool marked **(consented write)** above is gated in the MCP panel by a
three-way **Agent writes** control. That per-tool marking is the source of truth
and is checked against the code by `McpDocsCoverageTest` — an enumeration
repeated here would be a second copy free to drift, and it did: it listed 9 of
the 14 gated tools for several releases, so anything absent from it (the
sun/time-of-day/weather setters, `olo_postprocess_settings_set`,
`olo_render_debug_set`) read as ungated.

Note that not every gated tool mutates the *project* — some, like
`olo_editor_select_entity`, only mutate editor-only UI state — but all cross the
read-only line the same way and are gated identically.
It is **off by default and never persisted**, so every editor launch starts read-only
and the human at the editor opts in for the session:

- **Disabled** (default) — a write tool is refused at dispatch with a clean JSON-RPC
  error; the server is read-only with respect to your project. The read-only
  diagnostics and the ephemeral editor-only tools (camera / viewport / render
  overrides) are unaffected by this control.
- **Prompt** — each write pops a **per-action consent modal** in the editor showing the
  tool and the exact arguments the agent wants to apply. The agent's `tools/call`
  **blocks** until you click **Approve** (apply this one), **Deny** (reject it — the
  call returns a "denied by the editor user" error), or **Approve all this session**
  (apply it and switch to *Allow all* for the rest of the session). An unanswered
  prompt times out (120 s) and the call returns a timeout error. The modal renders even
  when the MCP panel window is closed, so a write is never left silently blocked. A
  `notifications/cancelled` for the call's request-id (issue #610) aborts the wait
  promptly — the parked call returns a cancelled response, runs **no** write, and drops
  its pending prompt — so an agent that gives up on a write it left waiting on the modal
  isn't stuck at the human's decision or the timeout.
- **Allow all** — writes auto-apply for the session with no prompt (the legacy
  "Allow writes" behaviour). Use it when you're actively driving a batch of edits and
  don't want to click through each one.

**Headless / automated sessions: `OLO_MCP_ALLOW_WRITES=1`.** The three-way control is
an ImGui radio group, so a non-interactive launch has nobody to click it and would
refuse every write tool. Set `OLO_MCP_ALLOW_WRITES=1` **before launching the editor**,
alongside `OLO_MCP_AUTOSTART=1`, and the session starts at *Allow all*
(`EditorLayer::OnAttach`). Two constraints follow from where the hook lives:

- It is read **only inside the autostart block**, and only after `Start()` succeeds.
  Setting it without `OLO_MCP_AUTOSTART=1`, or exporting it after the editor is
  already running, does nothing — arming write consent on a server that never began
  listening would be meaningless state to carry.
- It is still **opt-in and never persisted**. An interactive user who launches the
  editor normally is unaffected; you have to have deliberately launched an automated
  session for it to apply. That is the same spirit as `OLO_MCP_AUTOSTART` itself.

`scripts/perf/run-perf-battery.ps1` is the worked example, and the `run-oloengine`
skill's `attach -AllowWrites` passes it for you.

Every entity/component write still routes through the editor's **undo stack** — an
approved change is a single **Ctrl-Z** — so *Prompt* and *Allow all* differ only in
whether you confirm each action up front, not in reversibility. (The renderer-settings
writes are session-global and restore-prior-value instead; see that section. The
sun/time-of-day and weather tools edit serialized components since issue #633, so
they behave like any other component write.)

Threading: the write handler runs on a cpp-httplib worker thread and blocks there
while the main (UI) thread renders the modal and records your decision — the same
main-thread-marshal discipline the read tools use, so the editor's render loop never
blocks on an agent.

### Safe asset operations

Deleting a referenced asset is data loss with a **delayed symptom**: the scene still
loads, the mesh renders untextured, and nothing says why. So the whole asset command set
is built on one question -- *what references this?* -- and every destructive command
answers it first.

**Where the answer comes from.** `AssetRegistry.oar` is binary, and the
`EditorAssetManager` dependency graph cannot answer it either: no serializer registers a
scene's references, and an edge only appears once an asset has been deserialized. So
`olo_asset_references` **derives** the answer by scanning the project's text asset files
(`.olo`, `.olomaterial`, `.oloprefab`, the rest of the YAML-shaped set, plus `.lua`/`.cs`)
and resolving each candidate against the same anchors the engine itself uses -- project
root, asset directory (`Project::GetAssetFileSystemPath`), then the working directory.

**Always read `coverage`.** It names what was *not* searched: formats skipped because
nothing here can read them, unreadable files, references that resolve to nothing, and
whether the walk finished. An empty referrer list means *nothing was found in this set*,
never *nothing references this asset*.

`coverage.scanCompleted` is the gate: it is true when the walk started, finished and read
every text asset file it found. Those are **fixable** conditions, so every destructive
command refuses when it is false and `force` does not waive it. It is deliberately *not*
called "reliable" — it says nothing about formats this scan cannot read at all, which is a
**permanent** boundary rather than a fault to repair. Every real project contains such
files, so refusing on their mere presence would mean no asset is ever movable; they are
reported instead, as `coverage.binaryFilesSkipped` and as `unscannableFiles` on each
destructive result.

Known boundaries, all stated rather than silent:

* a handle under a key whose name is not handle-shaped is not collected;
* a bare filename with no directory separator counts only when it resolves (a scene's
  `Scene: Courtyard.olo` is its title, not a path), and a file naming itself is never a
  reference;
* `.gltf` **is** scanned, minified or not — it is JSON and names its textures by URI
  relative to itself, which is how Assimp loads them. It is the only format resolved
  that way; a `.olo` naming `Local.png` does **not** resolve against its own directory,
  because `EditorAssetManager::ImportAsset` has no such anchor and the index must not
  claim something resolves that the engine will not load.
* Beyond `key: value` scalars, every scanned file is also swept for **quoted string
  literals** ending in an asset extension, which is what reads a minified glTF, a
  `AssetManager.Load("Assets/…")` in a script, and a YAML flow sequence. `.glb` and the
  other binary formats are never scanned and are reported as `unscannableFiles`.
* A file naming **itself** — a scene's title, a script's header comment quoting its own
  path — is not a reference and is dropped.

A safe sequence is:

1. `olo_asset_references` on the asset. Read `count` **and** `coverage`.
2. To relocate it, `olo_asset_move`. Every reference is re-spelled in the style its own
   file already used, so a project-relative path stays project-relative and an
   asset-directory-relative one stays asset-directory-relative. It is all-or-nothing: if any reference cannot
   be rewritten, nothing is written. The asset keeps its handle, so handle-shaped
   references need no change and are reported separately as
   `handleReferencesUnchanged`.
3. To remove it, `olo_asset_delete`. With referrers it refuses and names them; `force:true`
   proceeds and lists exactly what it broke under `brokenReferences`. A **truncated**
   reference scan is refused regardless of `force` -- that is a claim about the quality of
   the list, not about the risk you are accepting, and no flag waives it.

`olo_asset_move` is one editor undo step when the host has an editor history, and it
takes the reference rewrites back with it. Undo refuses -- loudly -- if a referring file
changed in the meantime, rather than clobbering that change. A headless caller has no
history and gets `undoable:false` rather than a promise of a Ctrl-Z that does not exist.

Everything goes through `AssetManager`, never a raw filesystem edit, so the registry,
the hot-reload watcher and handle identity stay consistent. Writes commit through a
sibling temporary file and one atomic replace, which is what stops the watcher caching a
half-written asset; the `.tmp` suffix is absent from the extension map, so dropping one
next to an asset cannot trigger a spurious auto-import. The same is true of the
`.oloimport` settings sidecar.

### Structural scene authoring

Structural commands run through the transport-independent automation registry and the
editor's main-thread queue. Each write requires the current caller's write consent and
an Edit-mode command history. A timed-out job that has not started is cancelled before
it can touch the scene. Once a job starts, the caller receives its actual outcome.

Use decimal strings for UUIDs: the `entity` returned by create/duplicate can be passed
straight to component commands and `olo_entity_set_field`. `parent:"0"` means a root
entity. `siblingIndex` is the final zero-based position under a nonzero parent, after
excluding the moved child. A no-op reparent does not add an undo entry.

An authoring sequence is:

1. Read `olo_scene_status`, then call `olo_scene_new`.
2. Create a parent and child with `olo_entity_create`; retain their returned UUIDs.
3. Call `olo_entity_reparent` with the child's `entity` and the parent's `parent` UUID.
4. Add a `SpriteRendererComponent` with `olo_component_add`, then inspect its fields
   with `olo_entity_list_fields` and change them with `olo_entity_set_field`.
5. Call `olo_scene_save_as` with a concrete `.olo` path. Verify `olo_scene_status` is
   clean, then reopen that path with `olo_scene_open` and inspect the saved entities.

Each changed authoring operation occupies one history entry. Component snapshots are
typed values driven by OloHeaderTool's generated component set; they do not depend on
inspector equality comparisons or a manually maintained deletion list. Undo preserves
authored state; runtime systems are inactive during structural editing. A component or
state whose restoration cannot be guaranteed is rejected before mutation with a reason.
For example, populated terrain resources, generated LOD assets and mutable animation
graphs can be retained through remove/destroy undo, but cannot be shared by a duplicate.

Saving retains the previous destination bytes/existence for undo and refuses a later
undo/redo if another application has changed that file. The editor's Save and Save As
actions use the same history, so keyboard and automation saves can be interleaved.
Reopening a file uses the existing
scene-open path and starts a fresh history. A saved scene remains a normal `.olo` asset.

### Prefab automation (`olo_prefab_*`)

**The engine already had the prefab operations; what it had no notion of was undo.** An
apply is the one editor operation here that mutates state in three places at once — the
source prefab's own `Scene` (which is not the active scene), the `.oloprefab` on disk, and
every other open instance that re-syncs from the source. One Ctrl-Z has to take all three
back together, so the memento behind these commands is keyed by *(scene, entity)* and the
file write rides in the same undo entry.

That is deliberately **not** what [`olo_transaction_apply`](#transactions-olo_transaction_apply)
does. A transaction makes N automation *calls* one undo entry. This is one call whose single
entry spans several objects — and no registry command writes into a prefab's private scene,
so a transaction over per-entity commands could not express it at all.

A working sequence:

1. `olo_prefab_create { entity, path: "Assets/Prefabs/Turret.oloprefab" }` — the source
   subtree becomes a live instance, each entity linked to *its own* copy inside the prefab.
2. `olo_prefab_instantiate { prefab }` twice. Retain both `entity` values.
3. Change a field on the first instance with `olo_entity_set_field`.
4. `olo_prefab_overrides { entity }` — the change is reported as a `modified`
   `TransformComponent` with `fields: [{ field: "Translation", instance, prefab }]`, even
   though nothing in the editor marked it.
5. `olo_prefab_apply { entity, component, field }` — the prefab, the file and the second
   instance all move. One `olo_editor_undo` puts all of them back.

#### What the override query can and cannot see

The comparison walks the same registry `olo_entity_set_field` writes through, so a
divergence it reports is one that tool could have caused. Two limits, both reported rather
than implied:

- **`uncomparedFields`** counts fields the walk could not compare — today, map-keyed ones
  such as `MorphTargetComponent.Weights`, whose keysets can differ as well as their values.
- **`state: "unknown"`** is what a component present on *both* sides reports when none of
  its fields are reflected at all. It is not `identical`; nothing here can make that claim.

A prefab also only carries the component set `Prefab::CopyableComponentNames()` lists — 65
of the ~150 generated types. Anything else an instance carries is listed under
`untrackedComponents` instead of being silently ignored, and naming one as `component` to
apply or revert is refused by name.

#### Two carve-outs in `olo_prefab_apply`

Both are reported, never silent:

- **A bare apply on an instance ROOT skips `TransformComponent`** and names it under
  `skippedComponents` with the reason. A root's transform is where somebody placed *this*
  copy; sweeping it into a whole-instance apply would teleport every other instance to
  wherever this one happens to stand. Pass `component: "TransformComponent"` to apply it
  anyway, and note that a *child* entity's transform is prefab data (it is the prefab's
  internal layout) and is never skipped. `olo_prefab_revert` has no such carve-out — putting
  one instance back where the prefab says is exactly what revert means.
- **An override mark is per component**, because `PrefabComponent` has no finer unit. So a
  field-scoped apply or revert clears the mark only once the whole component has stopped
  diverging; while other fields still differ the mark stays, or the next apply from another
  instance would stomp the values it was protecting.

#### Nested prefabs

*A silently wrong nested apply is the worst outcome here*, so the refusals are explicit:

| Situation | Behaviour |
|---|---|
| The instance's source entity inside the prefab is itself an instance of another prefab | `olo_prefab_apply` is **refused**, naming the nested handle: the write would land in that prefab instead. `olo_prefab_revert` still works — it only reads the source |
| The subtree handed to `olo_prefab_create` already contains a prefab instance | **refused**; unpack it first |
| An instantiated hierarchy nests other prefabs | allowed, and `nestedPrefabs` lists their handles — those children are instances of *their* prefab |
| `olo_prefab_unpack` reaches a nested instance | left linked and reported under `nestedInstancesKept`, unless `recursive:true`. A second instance of the *same* prefab parented under the first counts as nested too |
| An instance whose `m_PrefabEntityID` no longer resolves | reported as `linkBroken`, never resolved to the prefab root — a fallback there would apply a child's override onto the root |

### Transactions (`olo_transaction_apply`)

**Batch a multi-step edit and it applies atomically or not at all.** Without one, building
anything non-trivial is N independent calls, and a failure at call 7 leaves a scene that is
neither the before nor the after — discovered much later, which is the damage this exists to
stop.

```json
{ "description": "Rig a turret",
  "steps": [
    { "id": "base", "command": "olo_entity_create",   "arguments": { "name": "Turret" } },
    { "id": "gun",  "command": "olo_entity_create",   "arguments": { "name": "Gun", "parent": "${base.entity}" } },
    {               "command": "olo_component_add",   "arguments": { "entity": "${gun.entity}", "component": "SpriteRendererComponent" } }
  ] }
```

**Symbolic outputs.** A step argument whose value is the *whole* string `"${id}"` or
`"${id.field}"` is replaced by that earlier step's structured result — above, the UUID
`base` minted, with no call in between. The whole-string rule is what removes escaping
entirely: `"cost: ${5}"` is a literal, because it is not the whole value. A reference may
only read a step that has **already** run, so a forward or self reference is refused at
build time, as is a field the source command's `outputSchema` says will not be there. The
wiring is even type-checked before anything runs: the value does not exist yet, but its
declared type does.

**What may be a step.** Only a command that has DECLARED how it is taken back —
`AutomationCommand::Undo`. An irreversible one (`olo_asset_import`, `olo_asset_create`, a
bake, `olo_build_invoke`), undo/redo itself, a nested transaction, and anything that never
declared are all **refused at build time**, before the first step runs. So is a command
registered `MainMarshaled:false` (the asset and build-listing commands), whose whole-project
scan must not be dragged onto the game thread. 12 of the 121 registered commands qualify
today — the whole structural-authoring surface; the measured split and the reasoning are in
[docs/analysis/automation-transactability-boundary.md](../analysis/automation-transactability-boundary.md).

**Failure.** The batch stops, every applied step is taken back in reverse, and the report
says which step failed and why. `applied:false`, `rolledBack:true`, and every step carries
its own `rolledBack` / `failed` / `skipped` status. If a rollback is itself incomplete — a
guarded scene-save restore can refuse an externally modified file — `rollbackError` says so
loudly rather than reporting a clean failure.

**Success is ONE undo entry**, not N: Ctrl-Z takes the whole batch back as a unit. A batch of
read-only steps commits no entry at all.

**Authority is decided once, for the whole batch**, at the highest tier any member needs
(ADR 0005). `olo_transaction_apply` is itself a consented write and is classed by what it
*can* do, never by what one call's arguments ask for — so `dryRun:true` is gated too. A
caller without consent is refused at the registry door and never builds a batch, which is
what stops a high-authority command being laundered into one.

**Limits.** 64 steps, refused by the declared schema above that. The whole batch runs inside
a single main-thread critical section, so no editor frame runs between steps and nothing
unrelated can land inside the undo group.

### Component field writes (`olo_entity_set_field`)

`olo_entity_set_field` mutates one component field on one entity, through the
editor's undo stack (`ComponentChangeCommand<T>`, UUID-keyed — a single Ctrl-Z).
`olo_entity_list_fields` is its read-only discovery half, available in GUI and headless attach with an active scene. `olo_entity_set_field` requires the GUI's command-history hooks; project field writes are unavailable in headless attach.

`MaterialComponent` exposes setter-backed `AlbedoColor`, `Metallic`, `Roughness`, `Emissive`, `NormalScale`, `MaterialKind`, `SkinProfile`, `Transmission`, `IOR`, `Thickness`, `AttenuationColor` and `AttenuationDistance`, plus `ShaderGraphHandle`. Edit writes and undo call the same material setters; Play writes apply directly without undo. The per-instance material is consumed on both GL and Vulkan. `MCPOnly` annotations keep diagnostics fields separate from the scripting API; scene/save-game layouts are unchanged.

See the [material, Box2D and pack validation](../testing/mcp-capability-gaps-607.md) for live captures, returned records and regression coverage.

**The registry is generated, not curated (issue #607).** It used to be a
hand-written list of nine components, so most of the engine — `VirtualMeshComponent`,
`MeshComponent`, the physics bodies, `TextComponent`, the fog/probe volumes — was
simply unwritable, and a live debugging session had to fall back to hand-editing
scene YAML and reloading. OloHeaderTool now emits the registry
(`OloEditor/src/MCP/Generated/McpFieldRegistry.Generated.inl`) from the **same
component data-member scan that drives the scene serializer**, so a new component is
MCP-writable the moment it compiles — no touch-point to forget.

What is writable:

- **Every public data member** of every `struct *Component` whose type has a scalar
  JSON shape: `bool`, `int`/`uint`/small ints, `float`, `glm::vec2|3|4`, an `enum`
  (as its integer value), `std::string`, and `AssetHandle` (a decimal-digit **string**
  — a u64 exceeds JSON's safe-integer range).
- **Sub-object addressing**: a component whose authored surface lives inside a public
  nested struct/class member is still reachable — the field name is a dotted
  member-access chain (`System.Emitter.RateOverTime` for `ParticleSystemComponent`,
  whose entire authored surface lives inside its `System` member). The descent stops
  at a container (`std::vector`/`set`/`map`) — there is no static field name for an
  element — and respects `OLO_SERIALIZE(Skip)` on a nested runtime field the same way
  a top-level one is respected.
- **Setter-expression-based fields** (issue #607's `AudioSourceComponent` slice): a
  field behind a **private** member — reached only through an `OLO_PROPERTY`
  `Get`/`Set` expression pair, no public member/nested-member chain exists at all —
  is reachable too, via a small OloHeaderTool allowlist that reuses the SAME
  `OLO_PROPERTY` expressions Lua/C# scripting already compiles
  (`AudioSourceComponent`'s 16 parameters, all behind `private
  std::unique_ptr<AudioSourceColdData> m_Cold`). Unlike every other field above, a
  write here calls the `Set` expression **directly on the live component** instead of
  copying the whole component and swapping it in — `AudioSourceComponent::operator=`
  cannot be trusted to preserve `ActiveEventID` or to push the new value into the
  live `Ref<AudioSource> Source`, so the ordinary copy+swap path would silently
  detach a playing sound. See `McpGenericFieldWrite.h`'s `MakeSetterField` doc
  comment and OloHeaderTool's `EmitMcpSetterFields` for why this stays a narrow
  allowlist rather than "every `OLO_PROPERTY` component" (most of those already have
  their field reachable as a plain public member, so routing them through this path
  too would just double-register the same field).
- **Map-key addressing** (issue #607's `MorphTargetComponent::Weights` slice): a
  MAP-typed field (`std::unordered_map<std::string, f32> Weights` — target/bone name
  -> weight) has no compile-time-known key, so no static registry entry could ever
  name one ahead of time. ONE `MakeMapKeyField` entry is registered per map field
  (hand-written in `McpFieldRegistry.cpp`, not codegen'd — there is exactly one such
  field in the engine today), addressed by a **dotted runtime key**:
  `{ "field": "Weights.Smile", "value": 0.75 }` writes the `Smile` target's weight.
  The bare prefix (`"Weights"` with no key) is deliberately **not** writable — it
  names the container, not a value — so `olo_entity_list_fields` expands the field
  into one dotted entry **per current key** instead of listing `Weights` itself.
  The write goes through `MorphTargetComponent::SetWeight`/`GetWeight` directly on
  the live component (never a whole-map copy+swap), and the registered range mirrors
  `SetWeight`'s own `[0, 1]` clamp.
- **Not** writable, by design: per-tick runtime state (the `*StateComponent` family,
  `AnimationStateComponent`, `UIResolvedRectComponent`, `WorldTransformComponent`),
  entity identity (`IDComponent` — its UUID is the addressing key), any field marked
  `OLO_SERIALIZE(Skip)` (e.g. `NavAgentComponent`'s pathfinder state), any non-public
  member with no `OLO_PROPERTY` Get/Set pair. `TransformComponent.Rotation` is the
  exception: its annotated accessor pair exposes the stored Euler radians while
  keeping the authoritative quaternion synchronized. Also excluded is any
  field with no scalar JSON shape (a `Ref<T>`, a container other than a
  string-keyed scalar map, a `glm::quat`/`mat4`/`ivec*`).

**Ranges are enforced, and a clamp is reported.** A field whose scene-load path
clamps or rejects out-of-range values carries the same bounds here — from its
`OLO_SERIALIZE(Clamp, Min=…, Max=…)` annotation, or (for a component whose serializer
is hand-written) from the generator's `kHandWrittenFieldClamps` table. So MCP can never put a
component into a state a scene load could not produce. Bounds are visible up front in
`olo_entity_list_fields` (`min`/`max` per field). `LightProbeVolumeComponent::Spacing`
and `ReflectionProbeComponent::InfluenceRadius` — previously a hand-written strict
`> 0` guard approximated by nothing here — are now `OLO_SERIALIZE(Clamp, Min=0.01f)`
annotated, so MCP inherits their range the same way any other annotated field does
(no `kHandWrittenFieldClamps` entry needed); both components still keep their hand-written
`SceneSerializer.cpp` block for unrelated reasons (cross-field invariants a
single-field `Clamp` can't express), so the two components did not flip to
fully-generated serialization, only the two named fields' range semantics changed
from reject-and-reset-to-default to clamp-to-floor.

**The response is verifiable — do not trust "the call returned".** `value` is read
back **out of the live component after the write**, not echoed from the input, and
`changed` says whether anything actually moved:

```jsonc
// olo_entity_set_field { "entity": "12345…", "component": "VirtualMeshComponent",
//                        "field": "ErrorThresholdPixels", "value": 1000 }
{ "entity": "12345…", "component": "VirtualMeshComponent", "field": "ErrorThresholdPixels",
  "type": "float", "previousValue": 1.0,
  "value": 64.0,             // ← READ BACK from the component; the clamped result
  "requestedValue": 1000.0,  // ← what you asked for
  "clamped": true,           // ← it was out of range
  "changed": true, "undoable": true }

// A no-op write says so instead of looking like a success:
{ …, "value": 2.0, "changed": false, "undoable": false, "clamped": false }
```

An unknown component or field is a **tool error** that lists the valid alternatives
(`Editable components: …` / `Editable fields: …`), so a typo self-corrects in one
round-trip rather than looking like a write that quietly did nothing.

### Toolsets & on-demand tool discovery (`tools/search`)

The tool surface is large enough (102 built-in tools; the full `tools/list` measures
281 836 bytes ≈ 70k tokens) that paging the whole flat list to find the right one is
wasteful. Every tool is tagged with a **toolset** (grouping category), and a custom
`tools/search` JSON-RPC method lets an agent discover tools by keyword and/or
category instead of pulling the entire list (project Lua script tools additionally
appear under the `script` toolset — see "Script-defined tools" below):

| Toolset | Tools |
|---|---|
| `diagnostics` | `olo_log_tail`, `olo_events_tail`, `olo_events_wait`, `olo_debug_levers`, `olo_cvar_set`, `olo_crash_list`, `olo_crash_get` |
| `scene` | `olo_scene_summary`, `olo_scene_list_entities`, `olo_scene_get_entity`, `olo_entity_list_fields`, `olo_entity_set_field`, `olo_scene_open`, `olo_scene_load_status`, `olo_scene_play`, `olo_scene_simulate`, `olo_scene_stop`, `olo_reflection_probe_bake`, `olo_editor_select_entity`, `olo_scheduler_graph`, `olo_streaming_stats`, `olo_prefab_instantiate`, `olo_prefab_unpack`, `olo_prefab_overrides`, `olo_prefab_apply`, `olo_prefab_revert`, `olo_prefab_create`, `olo_groom_bind`, `olo_terrain_voxel_load` |
| `perf` | `olo_memory_report`, `olo_memory_budget_set`, `olo_perf_snapshot`, `olo_perf_bottlenecks`, `olo_perf_frame_history`, `olo_perf_capture_frame`, `olo_perf_pass_timings`, `olo_perf_cpu_scopes`, `olo_perf_cpu_scope_ring` |
| `render` | `olo_render_frame_breakdown`, `olo_render_list_targets`, `olo_render_graph_topology_export`, `olo_render_graph_schedule`, `olo_render_capture_target`, `olo_render_probe_pixel`, `olo_render_target_stats`, `olo_render_validate`, `olo_render_toggle_pass`, `olo_postprocess_settings_get`, `olo_postprocess_settings_set`, `olo_render_transient_plan`, `olo_render_debug_set`, `olo_render_set_debug_view`, `olo_renderer_settings_set`, `olo_renderer_support`, `olo_scene_set_time_of_day`, `olo_scene_set_sun_angle`, `olo_scene_set_weather`, `olo_scene_get_atmosphere`, `olo_render_compare_golden`, `olo_render_why_not_visible`, `olo_froxel_fog_probe`, `olo_cluster_grid_stats`, `olo_virtual_shadow_map_stats`, `olo_render_lod_stats`, `olo_groom_budget_stats`, `olo_skeletal_deformation_stats`, `olo_rt_scene_stats`, `olo_gpu_scene_stats`, `olo_rt_trace_ray`, `olo_rt_vegetation_diagnostic`, `olo_pathtracer_stats`, `olo_restir_stats`, `olo_restir_gi_stats`, `olo_restir_pt_stats`, `olo_ddgi_probe_stats`, `olo_shadow_atlas_layout`, `olo_virtual_geometry_set`, `olo_virtual_geometry_stats`, `olo_particle_stats`, `olo_material_get`, `olo_material_set`, `olo_shader_debug_draw`, `olo_terrain_virtual_texture_stats`, `olo_gpu_readback_stats`, `olo_gpu_resources` |
| `shader` | `olo_shader_list`, `olo_shader_errors`, `olo_shader_get`, `olo_shader_reload` |
| `assets` | `olo_asset_pack_build`, `olo_assets_list`, `olo_assets_problems`, `olo_asset_get`, `olo_asset_references`, `olo_asset_create`, `olo_asset_move`, `olo_asset_delete`, `olo_asset_import`, `olo_asset_reimport`, `olo_asset_import_settings` |
| `scripting` | `olo_script_get_api`, `olo_script_get_last_errors`, `olo_reload_script` |
| `camera` | `olo_screenshot`, `olo_camera_get`, `olo_camera_set_pose`, `olo_camera_orbit`, `olo_camera_frame_entity`, `olo_camera_freeze_culling`, `olo_viewport_set_size`, `olo_window_get`, `olo_window_set`, `olo_display_output_get`, `olo_display_output_set` |
| `physics` | `olo_physics2d_list_bodies`, `olo_physics2d_list_colliders`, `olo_physics2d_raycast`, `olo_physics_layer_matrix`, `olo_physics_list_colliders`, `olo_physics_contacts`, `olo_physics_raycast`, `olo_physics_overlap`, `olo_physics_why_no_collision`, `olo_set_collision_layer` |
| `input` | `olo_input_inject` |
| `editor` | `olo_editor_panel_list`, `olo_editor_panel_set`, `olo_asset_open`, `olo_accessibility_get`, `olo_accessibility_set`, `olo_lightmap_bake`, `olo_editor_debug_draw_set`, `olo_terrain_pick`, `olo_editor_actions`, `olo_editor_pause`, `olo_editor_step`, `olo_editor_gizmo_set`, `olo_editor_build_shader_pack` |
| `tests` | `olo_tests_list`, `olo_tests_run` |
| `build` | `olo_build_list`, `olo_build_run` |
| `validation` | `olo_project_validate` |

Also in `render`: `olo_frame_graph_declaration_stats`, `olo_gpu_buffer_read`; in `assets`: `olo_texture_probe` (issue #607, registered from `McpToolsResources.cpp`).

`tools/search` params (both optional):

- `query` — free text; whitespace-separated terms are ANDed and matched
  case-insensitively against each tool's name, title, description, and toolset.
- `toolset` — restrict to one category (case-insensitive exact match).

It returns `{ "tools": [...], "toolsets": [{ "name", "count" }, ...] }`. The `tools`
entries are the same shape as `tools/list` (so a tool can be called straight from a
search hit), plus a convenience top-level `toolset` field. The `toolsets` array is the
full category catalogue (every toolset + its tool count, regardless of the active
filter) so an agent can discover categories and refine. With no `query` and no
`toolset`, it returns every tool plus the catalogue.

This is **additive**: `tools/list` is unchanged in *shape* (a standard MCP client that
never calls `tools/search` keeps working) — it carries each tool's toolset under the
spec's `_meta` extension key `io.oloengine/toolset`, which strict clients ignore. What
it lists is decided by the exposure profile below.

### Exposure profiles — `tools/list` shows a core set by default (issue #1124)

**Fetch detailed inspection schemas when needed.** At #1604 the builtin `core`
catalogue lists **7 tools / 12 922 bytes / ~3.2k tokens**, down about **72%** from
17 tools / 46 101 bytes. The full registry has 162 tools / 455 798 bytes / ~114k
tokens; core costs about 3% of that. `McpExposureProfileTest` prints current byte
counts and enforces a **16 000-byte ceiling** for builtin core tools. User-provided
script and bridged tools are additional and remain listed. Token counts are bytes/4
estimates; byte counts measure the compact JSON catalogue.

**Nothing is deleted, and nothing is unreachable.** Exposure filters the *listing*
only:

- `tools/call` resolves against the **full** registry under every profile, so a client
  that already knows a tool's name — from these docs, a prompt, or a previous session
  — keeps working exactly as before.
- `tools/search` is deliberately **profile-blind**: it always searches everything, or
  the narrowed default would be a dead end.
- The four gateway tools are listed under every profile.

| Profile | Lists | Set it with |
|---|---|---|
| `core` | **default.** The core set below + the gateway. | — |
| `toolset` | Core + every tool in the enabled toolsets. | `OLO_MCP_TOOLSETS=render,physics` |
| `full` | Everything — the pre-#1124 behaviour. | `OLO_MCP_TOOL_PROFILE=full` |

Both env vars are read at editor launch. Naming toolsets without naming a profile
selects `toolset` for you; an unrecognised profile name logs a warning and keeps the
default rather than failing silently. The **MCP Server panel** has the same three
choices as radio buttons for a running editor — switching there fires
`notifications/tools/list_changed`, so a connected agent picks the wider listing up
without reconnecting. The panel also reports the measured payload size, and the same
numbers are logged once at server start.

**The core set** (`OloEditor/src/MCP/McpExposure.h`, `CoreToolNames()`) provides
scene orientation, frame liveness and engine errors before discovery:

| Why | Tools |
|---|---|
| orientation | `olo_scene_summary` |
| engine errors | `olo_log_tail` |
| is it running frames? | `olo_perf_snapshot` |

The four discovery tools complete the seven-tool default. Entity details, events,
shader errors, screenshots, intermediate captures and camera controls are fetched
through `olo_tool_search` and `olo_tool_describe`; their full descriptions, schemas
and annotations are preserved. Known names remain directly callable. Enable the
relevant toolsets or `full` to list them up front. No write tool is core.

### The discovery gateway (`olo_capability` / `olo_tool_search` / `olo_tool_describe` / `olo_tool_execute`)

Four tools, always listed, that let a session find and call the tools the profile hid
without materialising all their schemas.

| Tool | Does |
|---|---|
| `olo_capability` | Start here. The active profile, the toolset catalogue with per-toolset counts, how many tools are hidden, and the measured size of `tools/list` under this profile versus `full`. |
| `olo_tool_search` | Find tools by `query` and/or `toolset` across the **full** registry. Returns names + short summaries, **not** input schemas — that omission is the entire saving. Each hit says whether it is currently `listed`. `includeSchemas: true` returns full entries when you really want them. |
| `olo_tool_describe` | The full `tools/list` entry — description, `inputSchema`, `outputSchema`, annotations — for the `names` you ask for. Byte-identical to what `tools/list` emits, so a tool can be called straight from a describe hit. |
| `olo_tool_execute` | Run a tool by `{tool, arguments}`. An **alias** for `tools/call`: the target's input-schema validation, write-consent gate, progress and cancellation all apply unchanged, and the result is the target's result verbatim. You only need it if your client refuses to call a name it never saw in `tools/list`. |

The loop is `olo_capability` → `olo_tool_search` → `olo_tool_describe` → call, and it
costs a few KB instead of loading every schema up front.

```jsonc
// "how do I raycast?" without paying for the catalogue
{"method":"tools/call","params":{"name":"olo_tool_search","arguments":{"query":"raycast"}}}
// -> { "tools": [ { "name": "olo_physics_raycast", "toolset": "physics",
//                   "summary": "Cast a ray through the physics world...", "listed": false } ], ... }
{"method":"tools/call","params":{"name":"olo_tool_describe","arguments":{"names":["olo_physics_raycast"]}}}
// -> the full entry, inputSchema included. Then just call olo_physics_raycast directly.
```

### Multi-angle visual verification (the CLAUDE.md water pattern)

The camera tools exist so an agent can verify a rendering change from the angles where
it is most likely to break, without touching the user's viewport. The intended loop:

1. `olo_render_list_targets` → discover what the frame graph produced this frame.
2. `olo_screenshot { camera: { position, target } }` (or `orbit`) per angle — e.g. for
   water: from the side, straddling the waterline, fully submerged, top-down. Each call
   saves the user's camera, renders the pose for `settleFrames` frames, captures, and
   restores.
3. `olo_render_capture_target { name: "SceneDepth" }` (or `GBufferNormal`,
   `ShadowMapCSM`, `AOBuffer`, `BloomColor`, …) when the *final* frame looks wrong and
   you need to see which intermediate buffer broke.
4. `olo_viewport_set_size { width, height }` first when a deterministic resolution
   matters (golden comparisons); `{ reset: true }` when done.
5. `olo_render_compare_golden { goldenPath, camera }` to turn the eyeball check into a
   **numeric** pass/fail against a saved baseline (see below).

### Golden-image comparison (`olo_render_compare_golden`)

This is the numeric half of CLAUDE.md's "rendering changes MUST be visually verified"
rule — instead of eyeballing a screenshot, an agent gets a deterministic
`similarity` + `pass` verdict against a baseline PNG. It captures the viewport (from
an optional fixed `camera`/`orbit` pose, with the same save/restore as
`olo_screenshot`), then diffs the result against `goldenPath` using the **same
RMSE→SSIM metric as the `GoldenImageTests` suite**, so the MCP verdict agrees with the
`--olo-golden-rebase` test workflow.

- **`goldenPath`** is a PNG under `assets/tests/visual/` (a bare name like
  `water_side.png` lands there; absolute paths and `..` traversal are rejected — the
  server stays read-only w.r.t. your project, only ever writing test artifacts).
- **Missing golden, or `rebase`:true → it *writes* the capture as the new baseline**
  and reports `created` instead of failing — the same "first run bootstraps, then you
  compare" loop as the suite. Re-baseline deliberately with `rebase`:true after an
  intended visual change.
- **Verdict:** by default the suite cascade decides (RMSE ≤ 0.004 → pass, ≥ 0.02 →
  fail, in-between → SSIM ≥ 0.985). Pass an explicit **`threshold`** (a minimum SSIM
  similarity in `[0,1]`) to override it with a single gate you control.
- Use the **same capture size** when creating and comparing (pin one with
  `olo_viewport_set_size`); otherwise the dimensions mismatch and the tool says so.

```jsonc
// First run (no golden yet) — bootstraps the baseline:
// olo_render_compare_golden { "goldenPath": "water_side.png",
//                             "camera": { "position": [12,3,0], "target": [0,0,0] } }
{ "goldenPath": "assets/tests/visual/water_side.png", "created": true, "rebased": false,
  "bytes": 48213, "message": "Golden created at assets/tests/visual/water_side.png …" }

// Later run after a shader change — compares against it:
// olo_render_compare_golden { "goldenPath": "water_side.png",
//                             "camera": { "position": [12,3,0], "target": [0,0,0] } }
{
  "goldenPath": "assets/tests/visual/water_side.png", "created": false,
  "pass": false, "dimensionsMatch": true,
  "actual": { "width": 1024, "height": 576 }, "golden": { "width": 1024, "height": 576 },
  "similarity": 0.913, "ssim": 0.913, "rmse": 0.071, "mse": 0.005,
  "threshold": 0.985, "thresholdMode": "suite-cascade",
  "mismatchPixels": 142880, "totalPixels": 589824, "maxChannelDelta": 203,
  "worstPixel": { "x": 511, "y": 300 },
  "message": "RMSE 0.071 >= 0.02 (hard fail); SSIM 0.913. Worst pixel (511,300) …"
}
```

The response also includes the captured frame as an image block, so the agent can SEE
what it just verdicted on alongside the numbers.

### The shader inner loop (`olo_shader_reload`)

`olo_shader_reload { name }` recompiles one shader from disk by name without restarting
the editor, so an agent can run the tight rendering inner loop: **edit the `.glsl` →
reload → read the compile/link log → screenshot → repeat.** It re-reads the file and
recompiles+links synchronously (force-finishing any async link) in both the Renderer3D
and Renderer2D shader libraries — the same path the editor's own *Shader ▸ Recompile*
action uses — and returns the post-reload `status`
(`ready`/`failed`/`compiling`/`pending`), the GL program `rendererId`, which `libraries` held the
name, and the `log` (compile/link errors when available). The status reports the result
of the edit even when the previous program remains ready. The shader debugger supplies
the log and gives the most detail in debug builds.

```jsonc
// 1) olo_shader_list                          -> find the shader name
// 2) … edit OloEditor/assets/shaders/PBR_MultiLight.glsl on disk …
// 3) olo_shader_reload { "name": "PBR_MultiLight" }
{ "name": "PBR_MultiLight", "found": true, "libraries": ["Renderer3D"],
  "status": "ready", "ok": true, "rendererId": 195, "log": "" }
// 4) olo_screenshot { … }                     -> confirm the pixels changed as intended
```

A clean recompile returns `status: "ready"` with an empty `log`. On failure, check
`note` and the editor log if `log` lacks the compiler diagnostics.

**Which shaders are reloadable.** `olo_shader_list` reports a `reloadable` flag per shader.
Every file-backed shader reloads by name, whether a shader library or a render pass owns it,
compute included (`GTAO`, `SSAO`, `SSR`, `VirtualCluster*`, …): pass-owned names resolve
through the engine's `ShaderRegistry`. Only source-string shaders (boot, fallback,
shader-graph) have no file to reload from; asking for one returns an error that lists the
reloadable names. To inspect a shader's *existing* errors without recompiling, use
`olo_shader_errors` / `olo_shader_get` instead.

**OpenGL graphics reloads (#2132).** A rejected edit returns `status: "failed"` and
`ok: false`. If the previous program is still ready, the tool says so in `note`.
The shader keeps its program, bindings and revision across a compile or link failure.
An incomplete or unknown `#type` directive also rejects the file without a debug break.
See the [shader reload tests and GPU results](../testing/evidence/opengl-shader-reload-2132.md).

**On Vulkan, `ready` means a pipeline was rebuilt (#607).** A module rebuild is not yet a visible
change there: the reload invalidates every pipeline built from the old modules and the next draw
(or dispatch, for a compute shader) that uses the shader rebuilds it. So the tool renders three frames and reads the pipeline cache:

| reply | meaning |
|---|---|
| `ready`, `pipelines: {invalidated: N, rebuilt: M > 0}` | the edit reached a PSO; the next frame shows it |
| `ready`, `invalidated: 0` | no pipeline existed yet, so nothing stale can be drawn |
| `pending` + `note` | invalidated but not rebuilt: no draw used the shader in the window. Usually it belongs to the other render path (reload `Skybox_GBuffer` on Forward). Switch path and reload again |
| `failed` + `note` | the compile failed (the previous program stays live; the compiler error is in the editor log), or pipeline creation failed |

Every copy is reloaded: the library copies and any pass-owned copy registered under the name,
de-duplicated by address. Vulkan shaders register for reload by name like the GL ones, so
pass-owned shaders (`PostProcess_ToneMap`, `GroomStrand`, …) are reloadable there too. A copy's
verdict is `Reload()`'s return value, never `IsReady()`: Vulkan keeps the previous program and
its Ready status after a failed compile, and reading the status made a broken edit answer
`ready`. Live, Release editor, `ForwardPlusTest.olo`: sky set to magenta on Forward (`Skybox`) and
Deferred (`Skybox_GBuffer`) recoloured ~382k px on both backends and restored to 0 px;
`PostProcess_ToneMap` on Vulkan recoloured the whole viewport; a broken edit answered `failed` on
both backends for a graphics shader and for `GTAO` (compute).
`VulkanShaderPipeline.ReloadedShaderEditReachesThePixelsThroughThePipelineCache` pins the pixel;
with the `InvalidateShader` call removed it fails (the cached old pipeline draws red).

### Resource probes (`olo_texture_probe` / `olo_gpu_buffer_read` / `olo_frame_graph_declaration_stats`)

Three reads of state the frame tools cannot reach (issue #607). All three work on both backends.

**`olo_texture_probe {handle|path, mip, x, y, w, h, origin}`** reads an asset `Texture2D` through
`RenderCommand::ReadTextureSubImage`, so a region costs its own bytes. What a value is, is stated,
not left to guess:

- 8-bit texels carry `raw` (the stored byte), `encoded` (raw/255) and, for an sRGB texture,
  `linear` (the decode a sampler applies; alpha is never decoded). Neither backend's readback
  decodes sRGB: `colormap-car.png` (sRGB) read `[242,120,240]` on GL and Vulkan, the same bytes
  as the PNG on disk.
- Float formats carry `value`; single-channel integer formats carry an integer.
- Block-compressed (BCn) textures are refused by name. A loose `.png` is never BCn; a cooked
  `.olotex` is.
- `origin:"image"` (the default for a file-backed texture) addresses the source file top-left.
  The loaders flip rows on upload, so `origin:"storage"` row 0 is the image's bottom row. Both
  were checked texel-for-texel against `Otter.png` on both backends.
- `path` is project-relative (`Assets/Textures/Otter.png`) or asset-directory-relative
  (`Textures/Otter.png`). The asset is loaded if it is not resident; a placeholder is never probed.

**`olo_gpu_buffer_read {binding|name|id, offsetBytes, lengthBytes, format}`** reads a live
storage buffer synchronously (fenced copy on Vulkan, `glGetNamedBufferSubData` after a
buffer-update barrier on GL). Buffers are found through `StorageBufferRegistry`, which every
`StorageBuffer::Create` fills, so a pass needs no opt-in. Several live buffers can share a
binding (four `SSBO_GPU_PARTICLES` in `DriftMenu.olo`, two `SSBO_FPLUS_POINT_LIGHTS` in
`ForwardPlusTest.olo`); the call then fails and lists `candidates` with `id`, size and usage, and
`id` picks one. A pooled (`TransientPool`) buffer is created with a nominal binding
(15), so binding and name selection skip it and report `pooled: true`; `id` still reaches it. A
failed readback is an error, never a buffer of zeros. Example: `{"id": 52, "format": "vec4", "lengthBytes": 48}` on `ForwardPlusTest.olo`
returns the first `GPUPointLight`, `[6.93, 2, -4, 12]`, `[1, 0.5, 0.3, 5]`, `[-1, 1, 0, 0]`
(position + range, colour + intensity, no shadow + attenuation), identically on both backends.
A `DynamicDraw` buffer reads its persistent storage: the last CPU upload, not a mid-frame
snapshot a draw may have used.

**`olo_frame_graph_declaration_stats {reset}`** is the #1333 declaration cache. Without the
`OLO_RG_VERIFY_DECLARATION_CACHE` lever the stale-cache counters are not collected, and the reply
says so. A recipe for "does this setting invalidate the cache it should, and only that?":
`olo_cvar_set OLO_RG_VERIFY_DECLARATION_CACHE on`, read with `reset:true`, change the setting,
read again. Switching Forward → Deferred live gave one compile with
`lastCompileCause: "TopologyGeneration,Path,GBufferWidth,…,PassStates[ScenePass,DeferredLightingPass,…]"`,
355 verified hits and no stale detection.

### The scripting inner loop (`olo_reload_script`)

The scripting counterpart of `olo_shader_reload`: reload the **C# script assembly**
without restarting the editor, so an agent can run the tight scripting loop — **edit a
C# script → rebuild the game assembly → `olo_reload_script` → observe the new behaviour
→ repeat.** It drives the exact `ScriptEngine::ReloadAssembly()` path the editor's
*Script ▸ Reload assembly* (Ctrl+R) menu uses: it unloads the app domain and re-loads
the core + app assemblies, rediscovers the entity-script classes, and re-registers the
component bindings.

```jsonc
// 1) … edit your C# script + rebuild the game assembly (the .dll the editor loads) …
// 2) olo_reload_script {}
{ "language": "csharp", "available": true, "ok": true,
  "scriptClassCount": 7, "message": "Reloaded the C# app assembly (7 script class(es) registered)." }
```

- **It is a consented WRITE tool** (issue #306): like the other writes it is
  refused while **Agent writes** is *Disabled* in the editor's MCP panel (the default),
  prompts for per-action consent in *Prompt* mode, and applies directly in *Allow all*
  — see [Write consent](#write-consent--disabled--prompt--allow-all-issue-306).
  Reloading runs the user's freshly-built assembly code, so it deliberately crosses the
  read-only line — hence the gate.
- **Whole-assembly, no arguments.** C# reload has no per-script granularity (the editor
  reloads the entire app assembly), so the tool takes no parameters — exactly mirroring
  the parameterless Ctrl+R.
- **Honest about availability.** When C# scripting is **disabled in the build** (no Mono
  on this platform) or **not yet initialized** (no core assembly loaded), the call still
  *succeeds* but reports `available: false` with an explanatory `message`, rather than
  pretending a reload happened. `scriptClassCount` is the number of entity-script classes
  registered after the reload — a non-zero value confirms the app assembly loaded.
- **Honest about failure.** `ok` reports whether the reload actually **succeeded**: if the
  freshly-built app assembly fails to load (e.g. a C# compile error, or a missing/locked
  `.dll`), the tool returns `available: true, ok: false` with a `message` pointing you at
  the engine log — the entity-class registry then keeps its stale pre-reload contents, so
  don't trust `scriptClassCount` on a failed reload. Rebuild the game assembly and retry.
- **Lua is not reloaded here.** This tool targets the C# (Mono) app assembly; Lua scripts
  re-execute per entity on play and have no single global reload entry point.

### Structured test execution (`olo_tests_list` / `olo_tests_run`)

Issue #1130. The other half of the inner loop: change something, run the thing
that proves it, read a structured result. Before these, the only way to run the
suite from a session was to shell out to `OloEngine-Tests.exe` and parse
`[  FAILED  ]` banners — which is why `.claude/skills/run-oloengine/` exists.

`olo_tests_run` runs the binary as a **child process** from the handler thread.
It never touches the editor's renderer and never marshals onto the game thread,
so the CPU-only suites do not inherit any GPU skip condition. The results come
from gtest's own JSON report (`--gtest_output=json:`), so each case carries its
status, its wall time, its source file and line, and the assertion text
verbatim up to `maxMessageChars` (default 2000, and a cut is marked in the
message itself):

```jsonc
{ "suite": "RenderGraphTest", "name": "HazardSweepFindsWriteAfterRead",
  "fullName": "RenderGraphTest.HazardSweepFindsWriteAfterRead",
  "status": "failed", "seconds": 0.31,
  "file": "OloEngine/tests/Rendering/RenderGraphTest.cpp", "line": 212,
  "layer": "L5",
  "messages": ["...
Expected equality of these values:
  hazards.size()
..."] }
```

The `layer` field is the repo's own `OLO_TEST_LAYER` classification, read from
the in-file marker first and `OloEngine/tests/scripts/test_catalogue.json`'s
`file_layer_map` second — the same two mechanisms, and the same precedence, that
`generate_test_catalogue.py` enforces at pre-commit. `layer` is also a
*selector*: `{ "suite": "VulkanPassSuite", "layer": "L8" }` runs that suite's
golden-image cases only.

**A run is never silently partial.** This is the point of the commands, and the
thing to check first if you are reviewing them:

- A selection matching **zero** cases is an error. A typo'd filter must not read
  as "this area is clean".
- A child that crashed, timed out or was cancelled is an error carrying the exit
  code, how many cases had started, and the tail of its console log — never a
  result with a small number in it.
- Every run does a `--gtest_list_tests` pass first and **reconciles the two sets
  by name**. If the report does not account for every selected case, the run
  failed and the error names the missing cases. A count-only check would pass a
  run that lost one case and gained another, and would tell you nothing when it
  did fail.
- A failure belonging to **no case** — a fatal assertion in `SetUpTestSuite`,
  `TearDownTestSuite` or a global environment — is an error too. A teardown
  failure is the dangerous one: every case has already passed by then, so the
  payload would otherwise read `failed: 0, complete: true` and a caller checking
  exactly those two fields would call it green.

Two traps worth knowing if you touch this code. gtest's list-mode JSON reports
the whole *registered* count in its top-level `tests` field, ignoring the filter
entirely — 7616 for a two-case selection — so that field can never be read as
"how many I selected". And a case that both skips and fails is reported by gtest
as `SKIPPED`; taking that at face value turns a red into a benign skip, which on
this repo's constantly-skipping GPU suites is the failure most likely to be
missed. A recorded failure outranks the skip.

Which binary ran is part of the answer (`binary.path`, `binary.modifiedUtc`,
`binary.sizeBytes`): a green summary looks identical whether it came from the
binary you just built or from last week's. By default the newest artefact across
`build-cached/`, `build/` and `build-clang/` wins; `binary` (or
`OLO_TESTS_BINARY`) names one explicitly and is never silently replaced.

Long runs report progress through the standard mechanism and honour
cancellation — see [Progress notifications & cancellation](#progress-notifications--cancellation).

### Structured build invocation (`olo_build_list` / `olo_build_run`)

Issue #1163. The half of the loop before the tests: **produce** the thing, then
run it. Until these existed, an agent that wanted `OloEngine-Tests` built before
running it had to leave the control plane entirely.

This slice was deferred out of #1130 on purpose, because the design question was
unresolved and building it wrong is worse than not having it. Every build in this
repo goes through `.claude/skills/run-oloengine/build-lock.ps1`, which bounds
concurrent builds across every worktree, derives its job count from free memory,
and kills its build if the launching session dies. The full derivation of the
concurrency contract is in
[automation-build-invocation.md](../agent-rules/automation-build-invocation.md);
the four answers, in one line each:

1. **Acquire, never bypass** — with a bounded, caller-set wait
   (`lockWaitSeconds`, default 300; `0` fails fast). The wait is a real FIFO
   ticket, so it never jumps another worktree, and when the budget expires the
   error **names the holder**.
2. **The editor process is the lock identity** — the child is spawned directly
   from the editor, so `build-lock.ps1`'s parent watch pins `OloEditor.exe` and
   reaps the build when the editor dies.
3. **Cancellation kills the tree, not the shim** — the child lives in a Win32 job
   object with `KILL_ON_JOB_CLOSE`, so cancelling stops pwsh, cmake, ninja and
   every compiler together, and the lock releases *after* the build stopped
   rather than before.
4. **The editor may not build itself** — `OloEditor` and `OloEngine-ScriptCore`
   are refused, and the refusal is an **allow-list** so `all` / `ALL_BUILD` /
   `install` and any future target cannot leak through.

**A zero exit code is not evidence that anything was built.** This is the rule
the whole result shape exists for, and there are three separate ways to get one:

- `build-lock.ps1` **stands down with exit 0** when an identical build for this
  worktree was queued later (its `Test-Superseded` path). Nothing ran.
- An incremental build with nothing to do also exits 0 and touches no artefact.
  That is legitimate — and indistinguishable from the above without looking.
- A build that never started leaves last week's binary exactly where you look.

So the verdict comes from the **artefact**, stat'd on both sides of the build and
compared against the instant it started, and the cases stay separate:

| `outcome` | means |
|---|---|
| `rebuilt` | the artefact was replaced by this call |
| `up-to-date` | the build ran, had nothing to do; the artefact is from an **earlier** build — check `artifact.modifiedUtc` before trusting it to contain your change |
| `failed` | non-zero exit, or the lock's parent watch killed an orphan |
| `missing-artifact` | exit 0 and **nothing at the artefact path**. Never a pass |
| `not-built` | the lock stood down, or never acquired within the wait budget |
| `skipped` | an earlier target in the same call failed, so this one was never attempted |

Diagnostics come back as records, not text:

```jsonc
{ "severity": "error", "file": "OloEngine/src/OloEngine/Renderer/Foo.cpp",
  "line": 212, "column": 9, "code": "C2065",
  "message": "'hazards': undeclared identifier" }
```

MSVC `cl` emits no column, so `column` is omitted rather than faked. A record
that came from several translation units (a header warning included forty times)
is collapsed with an `occurrences` count — forty copies is one defect. Errors are
emitted before warnings so `maxDiagnostics` can never hide the reason a build
failed, and any excess is counted in `diagnosticsOmitted`.

The `lock` block carries what the script actually did, including its verbatim
transcript: whether the lock was contended, who held it, and the job count it
chose (it rewrites your `--parallel`, in either direction, from measured free
memory at acquire time).

**Read `queuedSeconds` before concluding a build is slow.** `wallSeconds` covers
the queue wait too, and on a busy box that is most of it — a measured run here
built a 15 KB DLL in 22 s after 1451 s queued behind three other worktrees. The
two numbers lead to opposite actions, so they are reported separately (and
omitted, rather than zeroed, when the acquire was not observed).

Targets are built **one at a time, in order**, each with its own lock ticket, and
the list stops at the first failure. `--target A --target B` would build both
under one `cmake`, and per-target wall time would then be a guess.

Two things to know before using it:

- **Building `OloEngine` runs `GenerateBindings`**, which can rewrite the tracked
  generated sources under `OloEngine/src/Generated/`. The working tree moves.
- **`bin/` is under the source tree**, not the build tree, so `build-cached/` and
  `build/` write the same `bin/Debug/OloRuntime/OloRuntime.exe`. The artefact
  path cannot say which tree produced it; the timestamp can say when.

`olo_build_run` pairs with `BuildGamePanel`, it does not duplicate it: the panel
**packages** a game by copying a prebuilt `OloRuntime` and can only warn when
that binary is stale. This command is what produces it — literally the answer to
the panel's own *"Build OloRuntime in <config> configuration first"* error.
Packaging stays out of scope here.

Long builds report progress through the standard mechanism (queueing for the lock
across the first 5%, then ninja's own edge counter) and honour cancellation — see
[Progress notifications & cancellation](#progress-notifications--cancellation).

### Whole-project validation (`olo_project_validate`)

Issue #1130. One call that runs every per-domain validator and returns one
report: asset-registry problems, shader compile/link errors, recent script
errors, and the live render graph's hazard sweep.

It **composes by invoking** `olo_assets_problems`, `olo_shader_errors`,
`olo_script_get_last_errors` and `olo_render_validate` — their actual handlers,
not a reimplementation — so it reports exactly what the editor panels show and
cannot drift from them.

The report carries two flags, deliberately not one:

- `complete` — every requested section actually ran.
- `ok` — every requested section ran **and** found nothing.

A validator that cannot run here (no project open, no render graph in a headless
or 2D session) comes back as `unavailable` with its `reason`, is counted in
`sectionsUnavailable`, and makes `ok` false. Dropping the section and totalling
zero problems would hand back a green verdict for a check that never happened.

### Scriptable scene control (`olo_scene_open` / `olo_scene_play` / `olo_scene_stop`)

The **scriptable repro setup** (issue #316): switch which scene is loaded and
toggle the runtime, so an agent can set up and drive a repro over MCP instead of the
old manual dance — editing `Sandbox.oloproj`'s `StartScene` + relaunching the editor
per target scene, and `OLO_EDITOR_AUTOPLAY=1` + a relaunch to reach Play.

- **`olo_scene_open { path }`** opens / switches the active scene. `path` is a
  `.olo` file; a relative path resolves against the project's asset
  directory (e.g. `"Scenes/Sandbox.olo"`), an absolute path also works, and `..`
  traversal is rejected. It loads the scene **directly** — the same install path as
  the editor's *File ▸ Open Scene*, but **without the auto-save recovery modal** (a
  remote agent can't click it; see below) and without a file dialog. If Play mode is
  running it is stopped first. The response reports whether the scene loaded (`ok`),
  the resolved `path`, and the new `sceneName` + `entityCount`.
  Opening is not the end of loading: the scene's first frames build what it draws,
  bound coats a few a frame and each undrawn until built. The tool waits that out by
  polling (up to 5 min; an unanswered poll is a long frame, not a failure) and reports
  the wait under `load` (`loaded`, `framesRendered`, `groomsAwaitingBuild`,
  `unansweredPolls`, `windowMinimized`, `installation`, `superseded`, `seconds`). A minimized editor renders none of
  those frames, so the wait ends after 2 s with `windowMinimized: true`. Pass `wait:false` to return as soon as the scene is
  installed (#1591). Whenever `load.loaded` is false, poll `olo_scene_load_status { installation }` with
  `load.installation` until `loaded` before capturing. The number names this open: if the user or another
  agent opens a scene in between, the answer is `superseded: true`, not that scene's `loaded`.
- **`olo_scene_play {}` / `olo_scene_stop {}`** enter / leave Play mode — the same
  `OnScenePlay` / `OnSceneStop` the editor's Play / Stop toolbar buttons drive. This
  is what lets an agent verify anything that **only runs in Play**: physics,
  cloth/soft-body, scripts, animation (an edit-mode `olo_screenshot` shows none of
  it). Entering Play copies the authored scene and starts the runtime; **stopping
  restores the authored scene**, so the toggle is transient and fully reversible.
  Both are **idempotent** — a redundant call is a no-op reported as `changed:false`.
  Entering Play can fail if the scene has no primary `CameraComponent`; then
  `ok:false` and the editor stays in Edit (see the `message`).

All three are **consented WRITE tools** (issue #306): refused while **Agent
writes** is *Disabled* in the MCP panel (the default), prompted per-action in
*Prompt* mode, applied directly in *Allow all*. They cross the read-only line
because `olo_scene_open` discards the current in-memory scene and `olo_scene_play`
executes the user's game scripts — but neither writes a project file (the scene
`.olo` on disk is never modified).

```jsonc
// 1) olo_scene_open { "path": "Scenes/Sandbox.olo" }
{ "available": true, "ok": true, "path": ".../Assets/Scenes/Sandbox.olo",
  "sceneName": "Sandbox", "entityCount": 42, "message": "Opened scene 'Sandbox' (42 entities)." }
// 2) olo_scene_play {}
{ "available": true, "ok": true, "playing": true, "changed": true,
  "sceneName": "Sandbox", "message": "Entered Play mode." }
// 3) olo_scene_summary {}          -> confirm "isPlaying": true
// 4) olo_screenshot { … }          -> see the simulating frame (cloth settling, physics, …)
// 5) olo_scene_stop {}
{ "available": true, "ok": true, "playing": false, "changed": true,
  "sceneName": "Sandbox", "message": "Stopped Play mode; restored the authored scene." }
```

The scene-control actions run on the editor's main thread (marshaled at a frame
boundary, like the other scene tools); a headless test host that owns no editor
scene reports a clean *"not available"*.

#### The auto-save recovery modal — headless dismissal (`OLO_EDITOR_AUTOSAVE_RECOVERY`)

When the editor opens a scene whose `.olo.auto` auto-save is newer than the saved
scene, it raises a **"Recover Auto-Save?"** modal. That modal is un-dismissible
remotely — synthetic Win32 clicks don't reach ImGui — so a headless / agent launch
with a stray `.auto` file would wedge at a popup it can never answer, blocking
`olo_scene_open` (and everything else) from ever reaching a usable state.

Set **`OLO_EDITOR_AUTOSAVE_RECOVERY`** before launching the editor to pre-answer it:

- `autosave` (aliases `recover` / `auto`) — load the newer `.auto` (the recovered work).
- `original` (aliases `keep` / `saved`) — load the saved scene, leaving the `.auto`.
- `discard` (aliases `delete`) — delete the `.auto`, then load the saved scene.

Unset / empty / unrecognized keeps the interactive modal, so this never changes a
human's editor. The `run-oloengine` skill's `attach` action sets it (typically
`original`) so an agent session always boots straight to a usable editor.
`olo_scene_open` itself never raises the modal — it loads the requested file
directly, since an agent explicitly asked for that scene.

(`olo_input_inject`, below, *can* now click that modal's buttons — it reaches ImGui
where Win32 injection cannot. But the env var stays the right answer for the
recovery modal specifically: it removes the wedge at launch, before any tool call is
possible, and needs no write consent.)

### The editor command registry (`olo_editor_actions`)

Call `olo_editor_actions` before reading `EditorLayer.cpp` to learn what the editor can
do over automation. It is the declared list of the editor's menu, toolbar and shortcut
actions (`kEditorActions` in `OloEditor/src/MCP/McpEditorActions.h`), and each row names
the registry command that performs the action or says in `note` why none does. A row
with a command also reports, read from the live registry at call time, that command's
`available` (can it run on this host now), `projectWrite` (does it need write consent)
and `undo` (its declared `AutomationUndo`, the same tokens `olo_transaction_apply`
uses). A row whose command is not registered on this host is still listed, with
`available:false` and the note extended, so a renamed or missing command shows up as a
gap instead of vanishing. `automatedOnly:true` drops the rows that have no command.

Issue #1131 added commands for the four actions that had none; each runs the same code
path as the button, shortcut or menu item, and needs a live editor (a headless host
lists them as unavailable):

| action | command | note |
|---|---|---|
| Toolbar > Pause / Resume | `olo_editor_pause { paused }` | idempotent; an error in Edit mode |
| Toolbar > Step | `olo_editor_step { frames? }` | only while paused; 1..60 frames, default 1 |
| Viewport gizmo (Q/W/E/R) | `olo_editor_gizmo_set { mode }` | `none` / `translate` / `rotate` / `scale` |
| Build > Build Shader Pack | `olo_editor_build_shader_pack` | a **(consented write)**; overwrites `assets/ShaderPack.osp` |

The rows that stay un-automated (project switching, clipboard copy/paste, Exit, the
asset-pack build) carry the reason in their `note`. `McpAutomationEditorCommandsTest`
checks every declared command against the real registry, so the table cannot name a
command that does not exist.

### Driving the Properties inspector (`olo_editor_select_entity`)

There was previously **no way to drive editor selection programmatically**: an
agent could read every component of an entity via `olo_scene_get_entity`, but
could not make the editor's Properties panel actually *render* that entity's
component UI (`SceneHierarchyPanel::DrawComponent<T>`) for a screenshot check.
`olo_input_inject` can click a viewport entity, but not reliably a Scene
Hierarchy *panel row* — the OS cursor reasserts over the synthetic position
between injected frames, so panel-space clicks never land a selection.
`olo_editor_select_entity` closes that gap with a direct write.

```jsonc
// olo_editor_select_entity { "entity": "12652600558176869447" }
{ "available": true, "ok": true, "changed": true, "selected": true,
  "entity": "12652600558176869447", "name": "Cube",
  "message": "Selected 'Cube'." }

// The run-oloengine driver's full-window shot (driver.ps1 -Action shot) now shows
// the Properties panel drawing Cube's components. olo_screenshot is viewport-only.

// olo_editor_select_entity { "clear": true }
{ "available": true, "ok": true, "changed": true, "selected": false,
  "message": "Cleared the Scene Hierarchy selection." }
```

- Exactly one of **`entity`** (a UUID, from `olo_scene_list_entities` /
  `olo_scene_get_entity` — a string or a number) or **`clear`:true** — giving
  both, or neither, is a clean argument error.
- An **unknown `entity` UUID leaves the current selection untouched** and
  reports `ok:false` — it never silently clears the selection on a typo'd id.
- `selected`/`entity`/`name` always reflect the **actual current selection**,
  read back from the panel — including on an `ok:false` result, where they
  describe whatever was already selected before the failed call (or are
  omitted if nothing was). `changed` is `true` only when this call actually
  moved the selection, so a redundant re-selection (or clearing an
  already-empty selection) is distinguishable from a real transition — the
  tool is `idempotentHint:true`.
- **Not undoable.** Unlike `olo_entity_set_field`, this does not route through
  the editor's `CommandHistory` — selection is editor UI state, not project
  data, so there is nothing to undo.
- A **consented write**, gated behind **Agent writes** for consistency with
  the other editor-state writes (`olo_scene_open`, `olo_scene_play`/`stop`),
  even though it never mutates the scene itself.

### Interactive UI verification (`olo_input_inject`)

**(consented write — gated behind Agent writes.)** The read-only tools can prove the
editor *renders*; they cannot prove a **click handler fires**. Verifying interactive UI
wiring — "does clicking that bone in the Animation panel actually select it in the
hierarchy?" — used to need a human at the keyboard (issue #607). `olo_input_inject`
closes that: it drives the editor's own input stream so an agent can click, drag, and
type, then observe the state change.

It is **not** an OS-level injector. `SendInput` / `SetCursorPos` would be worse than
useless here: the editor is normally *not* the foreground window when an agent drives it
(a background process cannot steal foreground on Windows), so OS input would land in
whatever window *is* focused — i.e. it would type into the user's real foreground app.
Instead the events are fed to the **ImGui GLFW backend callbacks** — the exact functions
GLFW calls for real input. Each one feeds `ImGuiIO` *and* chains to the engine's own
GLFW callback, which raises the corresponding engine `Event` through the layer stack. So
a single injected click reaches **both** ImGui widgets **and** the viewport entity-picking
path, exactly as a real click does. (The engine's poll-based `Input::IsKeyPressed` /
`IsMouseButtonPressed` / `GetMousePosition` read *hardware* state, which no synthetic
event can move; `OloEngine::SyntheticInput` is the overlay that makes them agree, so an
injected Ctrl+click really is a Ctrl+click.)

**In Play, injected frames are paced to the simulation (#1753).** Scripts run on the fixed
simulation step, not once per rendered frame. A plan's press, hold and release are frames,
so at 500 fps a two-frame hold lasted 4 ms and fell between two 60 Hz script ticks: a
script polling `Input.IsKeyDown` or a button's `State` never saw it. While a scene plays
unpaused, the editor applies each plan frame only after the simulation has stepped since the
previous one. Each wait is capped at 100 ms of wall time, so a clock that does not step cannot
hang the plan. The call waits for the plan to drain before it reads back. Edit mode and paused
Play keep one plan frame per rendered frame.

**Why the injected position can be overruled — and how you know (issue #854)**

An injected cursor position is a *request* to the ImGui GLFW backend, not a guarantee.
`ImGui_ImplGlfw_UpdateMouseData()`, which runs inside `ImGui_ImplGlfw_NewFrame()`, has a
fallback: whenever the window is **focused** and the **physical mouse is not over it**
— the normal state for an agent-driven session — it polls `glfwGetCursorPos` and queues
the *hardware* position. The editor drains the injection plan *before* `NewFrame`, so
the synthetic position was queued first and the hardware one last, and ImGui applies its
queue in order. The hardware position therefore won, on every frame, and every injected
click landed wherever the physical mouse happened to be sitting.

That single fact produced both halves of #854. A `drag` between two node pins did
nothing, and — because the condition is a property of where the physical mouse is, not
of the drag — **every later injection in the session was equally inert**, which read as
the drag having latched something. All of them reported `ok: true`.

Two things now prevent it:

- The editor **holds the backend's cursor-enter latch for the duration of a plan**, so
  the fallback does not fire and the injected position is the last word. It hands the
  latch back a few quiet frames after the plan ends, so an injected plan leaves the
  backend as it found it. (This is not a fiction: a point outside the window is already
  a hard error, so the synthetic cursor really is inside it.)
- The editor **measures where the cursor actually landed** and the tool refuses to
  report `ok` when it disagrees with what was asked. `after.cursorLanding`
  (`askedX/askedY`, `landedX/landedY`, `landed`) carries the measurement on every
  `click` / `move` / `drag`. This is the part that matters long-term: the first bullet
  is a fix that could be undone by a backend upgrade or a second platform viewport, and
  the difference between a tool that breaks and a tool that *lies* is this check.

So `ok: false` with a "did not go where the injection asked" message means the events
were delivered somewhere other than where you aimed — retry, and do not trust the
`after` block as the result of your request. A human moving the physical mouse during
the call trips it too, which is correct: the injection really was overridden.

**Actions**

| `action` | arguments |
|---|---|
| `click` | `x`, `y`, `button?` (left/right/middle), `space?`, `modifiers?`, `doubleClick?` |
| `move` | `x`, `y`, `space?` |
| `drag` | `fromX`, `fromY`, `toX`, `toY`, `button?`, `space?`, `steps?` (1–64) |
| `mouseDelta` | `dx`, `dy` (relative displacement in `space?` units), `frames?` (1–64, spread over that many frames), `resetOffset?` (zero the accumulated offset first — valid on its own, without `dx`/`dy`). See [Relative mouse movement](#relative-mouse-movement-mousedelta) |
| `key` | `key`, `modifiers?`, `keyAction?` (`tap` default / `press` / `release`) |
| `text` | `text` (printable ASCII, ≤ 256 chars — typed into the focused ImGui widget) |

`key` accepts a single printable character (`"s"`, `"5"`) or a named key: `escape`,
`enter`, `tab`, `backspace`, `delete`, `insert`, `up`/`down`/`left`/`right`, `home`,
`end`, `pageup`, `pagedown`, `space`, `f1`–`f12`, `ctrl`, `shift`, `alt`. Chords go
through `modifiers` (`{ "action":"key", "key":"s", "modifiers":["ctrl"] }` = Ctrl+S),
never through the key name. `keyAction: "press"` deliberately leaves the key **held**
until a matching `"release"` call.

**Coordinate spaces — read this before you click**

An off-by-one coordinate space makes this tool a liar, so `space` is explicit:

| `space` | meaning |
|---|---|
| `viewport` (default) | pixels of the `olo_screenshot` image **at native resolution**, origin top-left, +Y down. Note `olo_screenshot` downscales to `maxWidth` (default 1024) — if it did, its pixels are **not** these. |
| `viewportNorm` | fractional `[0, 1]` across the viewport, origin top-left. **Downscale-proof — prefer this after a screenshot** (`x = px / imageWidth`, `y = py / imageHeight`). |
| `window` | OS window client pixels, origin top-left. The space the ImGui panels live in — use it to click menus, buttons, and hierarchy rows **outside** the 3D viewport. |

A point outside the viewport (in a viewport space) or outside the window is a hard
error, never a silently clamped click. The response echoes the resolved point in both
window and native-viewport pixels plus the viewport's `pixelWidth`/`pixelHeight`, so a
mis-aimed click is visible rather than mysterious.

**Timing — why the call is synchronous**

A click is not an instant. ImGui only registers one if the button is **down across at
least one full frame** (a same-frame press+release never fires `IsItemClicked`), and the
editor's viewport entity picking is **two frames behind the cursor** (async PBO readback:
it issues the read at the ImGui mouse position one frame and reads it back the next). So
the tool expands each action into a frame-quantized plan — move → settle → press → hold →
release → settle — and the editor applies exactly **one frame of it per tick**, on the
game thread (`ImGuiIO` and the event queue are not thread-safe; nothing is injected from
the HTTP worker). The call then **blocks until those frames have been rendered**, so you
can immediately follow it with `olo_screenshot` / `olo_scene_summary` and see the result
rather than a frame from before the click.

The response's `after` block already reports the consequence — no second round-trip:

```jsonc
{
  "ok": true,
  "framesInjected": 13,
  "resolved": { "windowX": 940, "windowY": 460, "viewportPixelX": 640, "viewportPixelY": 360, "insideViewport": true },
  "viewport": { "pixelWidth": 1280, "pixelHeight": 720, "dpiScale": 1.0 },
  "after": {
    "pending": false,
    "viewportHovered": true,
    "hoveredWindow": "Viewport",
    "hoveredId": 0,
    "activeId": 0,
    "selectedEntity": { "id": "12652600558176869447", "name": "Cube" },
    "hoveredEntity":  { "id": "12652600558176869447", "name": "Cube" }
  }
}
```

**The verification loop**

```jsonc
// 1) olo_screenshot {}                    -> look at the frame, pick a pixel on the thing
// 2) olo_input_inject { "action": "click", "space": "viewportNorm", "x": 0.5, "y": 0.55 }
//    -> "after".selectedEntity is the entity you aimed at? the click handler fired.
// 3) olo_screenshot {}                    -> the selection outline is now drawn around it
```

For an ImGui widget (a menu, a panel button, a hierarchy row), use `space: "panel"` or
`space: "window"`.

- **`space: "panel"`** with `panel: "<window title>"` (`"Content Browser"`, `"Scene Hierarchy"`,
  or an `olo_editor_panel_list` name such as `"renderer_settings"`) takes coordinates from that
  ImGui window's top-left corner, title bar or tab included, wherever the dock layout put it.
  The reply's `panel` block gives its window-space rect. A panel that cannot be addressed says
  why: not open (`olo_editor_panel_set`), docked behind another tab (click its tab first), or
  no such window (the reply lists the visible ones). A panel **floating in its own OS window**
  works too: graph editors open that way by default (`imgui.ini` places them at desktop
  (60, 60)), and the plan tells ImGui which viewport is hovered, because the GLFW backend only
  reports the viewport the physical mouse is over. `panel.ownWindow` says when that happened.
- **`space: "window"`** covers the whole editor dockspace: window-client pixels, which on
  Windows are **physical** pixels (GLFW makes the process per-monitor DPI aware). On a 150%
  display a full-HD editor is 1920x1080 here and 3840x2054 maximised. Every cursor-placing reply
  reports the extent as `window` `{width, height, framebufferWidth, framebufferHeight,
  framebufferScale}`, and an out-of-range point is refused with the same numbers. It always
  hits the main window, even where a floating panel's OS window overlaps it on the desktop
  (desktop z-order interleaves other applications, so it is not a stable target); use
  `space: "panel"` for a floating panel. (Until #607
  the bound came from `Window::GetWidth()`, which kept the 1280x720 creation request after
  `GLFW_SCALE_TO_MONITOR` had made the window 1920x1080, so the right-hand dock and the Content
  Browser were unreachable.) Read the pixel off a full-window screenshot from the
  `run-oloengine` driver (`driver.ps1 -Action shot`); its PNG includes the title bar, so probe
  with a `move` and read `after.hoveredWindow` before clicking.

**`wheel`** scrolls by `wheelY` (and/or `wheelX`) notches with the cursor at `x`/`y`, in any
space. + is wheel up: zoom in on an `EditorUI::GraphCanvas`, scroll a list up. The cursor moves
first and the wheel follows once ImGui has registered the hover, because ImGui sends the wheel
to the window under the cursor; `modifiers: ["ctrl"]` holds across the wheel frame.

```jsonc
// olo_asset_open { "path": "SoundGraphs/HelloDing.olosoundgraph" }
// olo_input_inject { "action": "wheel", "space": "panel", "panel": "Sound Graph Editor",
//                    "x": 700, "y": 400, "wheelY": 1 }
{ "ok": true, "wheel": { "x": 0, "y": 1 },
  "panel": { "name": "Sound Graph Editor - HelloDing.olosoundgraph", "ownWindow": true, ... },
  "after": { "hoveredWindow": "Sound Graph Editor###SoundGraphEditor/##SGRCanvas_3E55840C", ... } }
```

### Popups and menus

Injected clicks open and activate ImGui popups and menus like real ones (verified 2026-10-24,
#607): main-menu-bar menus, a panel's own menu bar, right-click context menus, nested
`BeginMenu` submenus and graph-canvas popups. When a menu item seems not to fire, check these
before suspecting the injector:

- **A popup that focuses a text field.** The Shader Graph node menu calls
  `SetKeyboardFocusHere()` on its search box. While that InputText is active, ImGui hovers no
  other item, so hovering a submenu (`move`) does not open it. Click the submenu entry instead,
  or type into the field (`text`) and click the filtered item. A real mouse behaves the same.
- **The handler's own precondition.** A Shader Graph node-menu item does nothing until a graph
  is open (`File > New`), so the click fired and nothing visible changed.
- **Click-through.** A panel that reads `ImGui::IsMouseClicked` without checking its own hover
  state also reacts to a click on a popup drawn over it. Shader Graph did, and selecting the node
  under the menu re-laid the menu out before the release landed (fixed in #607's PR).

Read `after.activeId`: a non-zero id that stays set across calls is an active widget holding the
mouse, which explains a menu that ignores hover.

### Opening assets (`olo_asset_open`)

**(consented write.)** Opens a file the way a Content Browser double-click does, through the
same `EditorLayer::OpenAssetInEditor` function, so the two routes cannot drift. Scenes load like
`olo_scene_open` (no auto-save recovery modal). The reply is the target panel's readback, not
an acknowledgement: most panels deserialize a couple of frames after the request and only log a
parse failure, so the tool waits (up to 30 frames) until the panel reports the requested file as
loaded, and says what it shows instead when it does not.

```jsonc
// olo_asset_open { "path": "Progression/warrior_skills.oloskilltree" }
{ "ok": true, "panel": "skill_tree_editor", "panelOpen": true, "fileType": "SkillTree",
  "handle": "4544736348022301307", "framesWaited": 2,
  "loadedPath": "...\\Assets\\Progression\\warrior_skills.oloskilltree", ... }
// olo_asset_open { "path": "Materials/Brass.olomaterial" }
// -> error: "No editor panel opens this kind of file; the Content Browser's double-click
//    does nothing for it either. (file type: Unknown)"
```

**`after.hoveredWindow` / `hoveredId` / `activeId` — did the click reach a widget at all?
(issue #921)**

`cursorLanding` above only proves the injected cursor *position* took. It says nothing
about whether ImGui's hit-test then routed that position to a widget — which is exactly
the gap issue #921 reported: a click on a docked-panel widget can report `ok: true`,
`cursorLanding.landed: true`, and still do nothing, because the click reached a DIFFERENT
window than the one the widget lives in. These three fields are read straight off ImGui's
own hit-test result (`g.HoveredWindow` / `g.HoveredId` / `g.ActiveId`), latched on the last
frame the injected plan actually ran (not read after the fact, when the cursor may already
be gone) — so a reply now distinguishes three shapes:

- `hoveredWindow: null` — ImGui found **no window at all** under the cursor. The click
  never reached ImGui in any meaningful sense.
- `hoveredWindow` set, `hoveredId: 0` — ImGui found a window, but **no specific item** in
  it. The click landed in that window's real estate but missed every widget — usually a
  coordinate slightly off the intended control; nudge it and re-check `hoveredId`.
- `hoveredWindow` and `hoveredId` both set — the click reached a real widget. `activeId`
  matching `hoveredId` means that widget is now holding the mouse (e.g. mid-drag on a
  slider); for a plain click it is normal for `activeId` to already be back to 0 by the
  time this is read, since `ButtonBehavior` clears it on release.

```jsonc
// A docked panel where the click silently misses every widget:
// olo_input_inject { "action": "click", "x": 246, "y": 90, "space": "window" }
{ "ok": true, "after": { "hoveredWindow": "Terrain Editor", "hoveredId": 0, "activeId": 0 } }
// -> reached the panel's own window, but not any control inside it. Nudge the
//    coordinate and re-check hoveredId.
```

**Caveats**

- One plan at a time: a second call while a sequence is still draining is refused
  (interleaving a press into someone else's drag means nothing). Retry once it drains —
  the calls are synchronous, so this only bites concurrent agents.
- `keyAction: "press"` leaves the key held on purpose. Send the matching `"release"`, or
  the next thing you do runs with that key down.
- The synthetic cursor override is dropped when a plan finishes, handing the mouse back
  to the human. Synthetic key/button state never masks a real physical press.
- A minimized editor never drains the queue at all — the call is now **refused up
  front** with an explanation instead of timing out and leaving the queue occupied. See
  [Editor liveness](#editor-liveness--is-it-actually-running-frames).

### Relative mouse movement (`mouseDelta`)

`click` / `move` / `drag` inject an **absolute** cursor position, held only while the
call is in flight. That is exactly right for ImGui widgets, menus and gizmo drags — and
provably useless for anything that integrates `mouse - lastMousePos` **across** frames,
which is how every mouse-look rig works. Such a consumer sees the override arrive as a
one-frame spike and, the frame the plan drains, that spike's exact **mirror**; the two
cancel. Measured while driving the #645 player rig: four equal horizontal moves each
produced `dYaw = 0.000`, with pitch pinned at exactly `MaxPitchDeg`.

Holding the override longer cannot fix that. The mirror comes from **reverting** the
override, not from its brevity, so the integral over the plan is still exactly zero
however many frames it is latched for. `mouseDelta` models a displacement the way a real
mouse does instead: `SyntheticInput` accumulates a persistent cursor **offset** that
deliberately outlives the call, so the consumer registers the movement once and never
sees it taken back.

```jsonc
// Four 40 px look-right steps, each spread over 4 frames. Every one produces a real
// dYaw — and they accumulate, instead of cancelling as absolute moves would.
// olo_input_inject { "action": "mouseDelta", "dx": 40, "dy": 0, "frames": 4 }   x4
//
// Put the virtual cursor back on the hardware one when you are done:
// olo_input_inject { "action": "mouseDelta", "resetOffset": true }
```

| argument | meaning |
|---|---|
| `dx` / `dy` | the displacement, in `space` units (`window` is 1:1 with what `Input::GetMousePosition` reports, which is what a rig's look sensitivity is calibrated in; `viewport` divides by the DPI scale; `viewportNorm` is a fraction of the viewport) |
| `frames` | spread the displacement over N consecutive frames (default 1). A consumer may **reject** an implausibly large single-frame jump as a discontinuity — `PlayerRigSystem` drops any look sample worth over 180° — so deliver a big movement the way a real mouse does |
| `resetOffset` | zero the accumulated offset first (valid on its own, without `dx`/`dy`). Note this is itself a jump, and a delta consumer sees it as one |

Two things to know:

- **It does not move the ImGui cursor.** `mouseDelta` targets the engine's poll-based
  `Input::` API — game/rig code — and deliberately feeds nothing to ImGui, so relative
  injection is strictly additive and changes no widget or gizmo behaviour. Keep using
  `move` / `drag` for anything ImGui-facing.
- **The offset persists.** That is the entire point, but it means a session can leave it
  non-zero. Every injection reply reports it as `after.mouseOffset`, and
  `resetOffset: true` clears it (as does editor teardown). An absolute `click` / `move`
  still resolves to exactly the pixel it names — the override wins outright while set.

### Editor liveness — "is it actually running frames?"

A minimized editor is a **silent wrong-answer generator**. While the window is
iconified, `Application::Run` skips its whole `if (!m_Minimized)` block, so
`EditorLayer::OnUpdate` never runs: the frame counter stops, the synthetic-input queue
is never drained, and every capture keeps returning the last frame drawn before the
minimize. But `MarshalRead` still works — game-thread tasks are pumped *before* that
guard — so every read tool answers normally, HTTP 200, no error. Two screenshots either
side of a 10 m walk came back byte-identical, which reads as "the camera didn't move":
the exact opposite of the truth. Diagnosing it the first time took an out-of-band
`IsIconic()` P/Invoke and a CPU-time delta.

These now make that visible in-band:

- **`olo_perf_snapshot` carries a `liveness` block** — `ticking`, `frameIndex`,
  `msSinceLastFrame`, `iconified`, `focused`, `visible`, `captureUnready`, plus a
  `stallReason` when something is wrong. It is a **one-call** answer on purpose: a frame
  index alone cannot separate "stalled" from "slow" without a second sample, whereas a
  wall-clock gap since the last completed frame can. (`null` means the host cannot
  report it — *unknown*, not stalled.)
- **`olo_screenshot` flags a stale frame** — `stale: true` plus `frameIndex` in the meta,
  and a leading `STALE FRAME:` text block ahead of the image, because a flag buried in
  `structuredContent` would be read after the image had already been believed. Two
  captures reporting the same `frameIndex` came from the same frame, whatever you
  changed in between.
- **Every capture/probe `meta` block carries `stale` + `liveness`** — the shared
  capture stamp on `olo_render_capture_target`, `olo_render_probe_pixel`,
  `olo_render_target_stats` and friends already reported `frameIndex`; it now says
  *why* the frame stopped advancing rather than leaving that a separate question.
- **`olo_input_inject` refuses up front** rather than queueing a plan that can never
  drain. That matters more than the wasted wait: the old behaviour left the queue
  occupied, so every *later* call reported `"an injected input sequence is still in
  flight"` with no hint of the real cause.
- **`olo_benchmark_capture` and the scene-load wait give up after 2 s of a minimized
  window** instead of using up their deadline. The capture's is 120 s per frame, so a
  minimized window cost it many minutes and read as a hung renderer (#1871). The short
  waits (5 to 8 s) keep their whole budget, so a window restored within it still renders
  the frame. A capture whose frame wait times out for another reason logs the frame
  index, the time since the last frame and the window state. The log says when the loop parks and resumes: `Application: window minimised,
  no frames are rendered until it is restored`.

Note `focused` is reported but never gates anything — injection feeds the editor's own
GLFW/ImGui stream, not the OS input queue, so an unfocused editor is perfectly drivable.
Only `iconified` (and a stalled frame clock) actually stop things working.

The `run-oloengine` skill's `driver.ps1 -Action attach` now un-minimizes the editor it
launches (before *and* after the MCP startup wait), so an attached session starts against
a ticking editor rather than landing in this state.

### Looking at the two DAGs (`olo_scheduler_graph` / `olo_render_graph_topology_export`)

The engine has two directed acyclic graphs whose **derived** structure is the thing you
actually have to reason about: the per-tick gameplay system schedule
(`Scene::GetGameplayScheduler`) and the render graph topology. Both export as structured
JSON, Mermaid, or Graphviz DOT (`format`).

`olo_scheduler_graph` exists because the schedule is *derived*, not written down. Systems
declare the named channels they read/write plus optional `after`/`before` ordering, and
the execution order falls out of a topological sort — so no source file shows the graph,
and until this tool it could only be interrogated one yes/no question at a time via
`SystemScheduler::DependsOn` (i.e. one test per hypothesis). The export reports:

- `executionOrder` — the order actually run (registration order is the tie-break);
- `edges` — the **full derived** edge set, including the read/write hazard edges
  (RAW/WAW/WAR) that are the majority and that no source file shows;
- `channels` — every named channel with its readers and writers. A channel with writers
  and no readers (or vice versa) is almost always a misspelling in one declaration, and
  a typo'd channel silently drops its edges;
- `mayOverlapWith`, per `Parallelizable` system — the other marked systems it is **not**
  transitively ordered against, i.e. exactly what its thread-safety audit must cover.

That last field is the reason the tool exists. Per `CLAUDE.md`, a **missing edge is
invisible in the sequential order** — the registration-order tie-break supplies it
anyway — and only becomes a data race once systems run concurrently. An export that
showed edges but not parallelism would omit the interesting half.

```jsonc
// Did the edge I just declared actually land, and what am I now racing?
// olo_scheduler_graph {}                      -> check edges + mayOverlapWith
// olo_scheduler_graph { "format": "mermaid" } -> paste into a Markdown viewer
// olo_scheduler_graph { "format": "dot" }     -> pipe through Graphviz
```

An invalid schedule (duplicate name, dangling `after`/`before`, cycle) is reported with
the scheduler's own error message — that case is exactly when you reach for this tool.

### Render override A/B (`olo_render_toggle_pass` / `olo_render_set_debug_view`)

These are the **ephemeral render-override** tools — the rendering counterpart of the
shader inner loop. They let an agent A/B a rendering feature and inspect intermediate
visualizations without restarting the editor or touching the user's project.

**Crucially, the change is ephemeral.** Both tools mutate only the renderer's
*session-global* settings (`Renderer3D::GetPostProcessSettings()` /
`GetFogSettings()`), **not the loaded scene's own copy** — so a flip is visible on the
next rendered frame, is never written to disk, and a scene reload restores it. That
keeps the server read-only with respect to your project, the same boundary the
camera/viewport tools respect.

`olo_render_toggle_pass { name, enabled? }` flips one post-process / fog feature. The
core A/B loop:

```jsonc
// 1) olo_render_toggle_pass { "name": "bloom", "enabled": false }
{ "pass": "bloom", "enabled": false, "previous": true, "changed": true }
// 2) olo_screenshot { … }                       -> the "off" reference
// 3) olo_render_toggle_pass { "name": "bloom", "enabled": true }
{ "pass": "bloom", "enabled": true, "previous": false, "changed": true }
// 4) olo_screenshot { … }                       -> compare against the "off" frame
```

`name` is one of **bloom, ssao, gtao, ssr, ssgi, fxaa, taa, vignette,
chromaticaberration (alias ca), depthoffield (alias dof), motionblur, colorgrading,
autoexposure, fog, fogscattering, fogvolumetric, godrays** (case- and
separator-insensitive). Omit `enabled` to flip the current value (the quick A/B form);
pass it to set the state explicitly. Calling the tool **with no `name`** returns the
full list with each pass's live `enabled` state plus the `activeAOTechnique`.

Some toggles carry preconditions, surfaced as a `note` so an A/B that shows no change
isn't a mystery:

- **ssao / gtao** share one AO slot (`ActiveAOTechnique`); enabling either also selects
  that technique so it actually renders.
- **ssr / ssgi** render only in the **Deferred** rendering path; enabling one in
  Forward / Forward+ returns a `note` saying so.
- **fogscattering / fogvolumetric / godrays** need the master **fog** pass enabled
  first; the `note` reminds you.

`olo_render_set_debug_view { mode }` switches the viewport to a single raw intermediate
buffer for AO / reflection / GI debugging. `mode` is one of **none, ssao, gtao, ssr,
ssgi, overdraw** (exactly one is shown at a time; `none` clears them all). It reports the `*DebugView` flag states and **`passEnabled`** — whether the pass
that produces the chosen buffer is actually running this frame — with an actionable
`note` when it is not:

```jsonc
// olo_render_set_debug_view { "mode": "ssao" }   (with SSAO not yet enabled)
{ "mode": "ssao", "ssaoDebugView": true, "gtaoDebugView": false,
  "ssrDebugView": false, "ssgiDebugView": false, "passEnabled": false,
  "note": "SSAO is not active; enable it with olo_render_toggle_pass { name: 'ssao' }." }
```

So the usual debug-view flow is two steps: `olo_render_toggle_pass { name: "ssao",
enabled: true }` then `olo_render_set_debug_view { mode: "ssao" }`. Calling the tool
with no `mode` lists the modes + the current state.

**`overdraw`** is the odd one out: unlike the AO/reflection/GI views it has no backing
effect to enable first (`passEnabled` is always `true`) and works on **every** rendering
path. It re-draws the frame's opaque geometry into a private single-channel accumulation
target with **depth testing off and additive blending**, so every fragment that *would*
be shaded — including the occluded ones an ordinary depth-tested pass overwrites — adds 1
to that pixel's counter. The per-pixel count is then heat-mapped (**black** = nothing
drew → **blue → green → yellow → red** as the layer count rises, saturating around 10
layers) and replaces the viewport, so "how many layers deep is this frame" is measurable
directly instead of inferred from A/B toggling passes. It answers questions like *is this
scene fill-bound?* and *is the depth prepass earning its keep?* at a glance. Geometry with
no depth-only shader variant (skybox / terrain / voxel / custom-shader meshes) is skipped,
so the heatmap is an honest count of the batchable opaque mesh geometry rather than a
guess for everything.

**The `vg*` modes** (`vgclusterid` / `vglod` / `vgoverdraw`, issue #607) are the
virtualized-geometry (Nanite-style cluster LOD DAG) visualizations. They are the odd ones
out in a different way: they do **not** replace the viewport, they render into the
`VirtualGeometryDebug` render-graph target — so the flow is two calls, and the response
says so via `captureTarget`:

```jsonc
// olo_render_set_debug_view { "mode": "vglod" }
{ "mode": "vglod", "virtualGeometryDebugMode": "lod", "passEnabled": true,
  "captureTarget": "VirtualGeometryDebug",
  "note": "Capture it with olo_render_capture_target { name: 'VirtualGeometryDebug' }." }
// then: olo_render_capture_target { "name": "VirtualGeometryDebug" }
```

They are the **same knob** as `olo_virtual_geometry_set { debugMode }` — one write path,
so the two tools always report the same current state (setting a mode through either is
visible in the other's `current`, and selecting any non-`vg*` mode — including `none` —
turns the virtual-geometry visualization off, because exactly one debug view is active at
a time). Virtual geometry renders on the **Deferred** path only; the `note` says so when
it isn't. The mode change gates a render-graph *declaration*, so the tool settles a few
frames before returning — an immediately-following capture resolves the target instead of
answering "Unknown render-graph resource".

### Array render targets — capturing one CSM cascade (`layer`)

Shadow maps are **2D array** textures: the CSM is a 4-layer cascade array, and
`ShadowCSMRaw` / `ShadowAtlasRaw` are the comparison-OFF raw-depth views the PCSS blocker
search actually reads (issue #607 — until now they were pass-owned raw GL ids, invisible
to both `olo_render_list_targets` and `olo_render_capture_target`). To inspect one
cascade:

```jsonc
// olo_render_list_targets  ->  the array targets report their layer count
{ "name": "ShadowMapCSM", "kind": "Texture2DArray", "format": "Depth32Float",
  "width": 2048, "height": 2048, "layers": 4 }

// olo_render_capture_target { "name": "ShadowCSMRaw", "layer": 2 }
```

`layer` selects the array layer or cube face. It is
**validated**, not clamped: asking for cascade 7 of a 4-cascade array is an error, because
silently returning cascade 0 is the confidently-wrong answer this whole tool family exists
to remove. Two related rules the capture path now honours:

- A **per-cascade layer view** (`ShadowMapCSMCascade3`) resolves to its *parent* array
  texture — that is what a sampler binding wants — so a readback that ignored the view's
  own layer would hand back cascade 0's pixels with no error at all. Such a resource now
  defaults to **its own** layer, and reports it in the capture meta.
- Depth targets are min-max **normalised** by default (`normalize` overrides), so a
  cascade is legible rather than a flat white field.

### Mid-frame state & exact texels (`afterPass`, texel space, stats, validate)

Four instruments added after the GTAO black-sky hunt (issue #607), where each missing one
cost hours:

**`afterPass:"<PassName>"`** (on `olo_render_capture_target`, `olo_render_probe_pixel`,
`olo_render_target_stats`, and `olo_render_validate`'s `compare`) snapshots a resource
**as of that pass's execution**, not end-of-frame. The motivating case: ParticlePass
re-exports `SceneDepth` *after* GTAOPass, so an end-of-frame read of `SceneDepth` can
never show what GTAO actually sampled mid-frame. Mechanics: the tool arms a one-shot
post-pass hook, renders a frame, and the hook clones the resolved texture bitwise
(`glCopyImageSubData`, every mip and layer) the moment the named pass finishes — so
transient-pool aliasing can't swap the contents before the readback. Pass names come from
`olo_render_graph_topology_export`'s `executionOrder`; a culled or unknown pass is an
error, never an empty image.

**`space:"texel"`** (on `olo_render_probe_pixel`, with `mip`) addresses an **exact texel**
of the target's own mip grid, top-left origin — required for padded resources like the
HZB pow2 pyramid, where the default proportional viewport mapping reads the wrong texel.
Every probe reply now carries `mappedCoord` — requested coords, the texel actually read,
the GL row, and the mip dims — so the mapping is never guesswork in either space.

**`olo_render_target_stats {name, rect?, mip?, layer?, afterPass?}`** answers the 1-ULP
questions a PNG cannot: exact min/max/mean over finite values, NaN/Inf counts, and a
**bit-exact unique-value histogram** (distinct bit patterns + the most frequent values
with counts). "Is this HZB region exactly 1.0f?" is one call:

```jsonc
// olo_render_target_stats { "name": "HZB", "mip": 0, "rect": { "x": 0, "y": 0, "w": 256, "h": 256 } }
{ "channels": [ { "channel": "r", "finiteCount": 65536, "min": 1.0, "max": 1.0, "mean": 1.0,
                  "uniqueValues": 1, "topValues": [ { "value": 1.0, "bits": 1065353216, "count": 65536 } ] } ] }
```

**`olo_render_validate`** is the on-demand frame-validation sweep: compiled resource
hazards, barrier/build diagnostics, resolve failures, resources that are *consumed but
resolve to no physical backing*, and versioned-name groups (`SceneColor@ParticlePass`)
with their resolved backing. The optional `compare` block is the bitwise instrument:

```jsonc
// olo_render_validate { "compare": { "a": "SceneDepth", "b": "HZB", "afterPass": "GTAOPass" } }
// -> "compare": { "bitwiseEqual": false, "differingTexels": 3,
//                 "firstDiffs": [ { "x": 511, "y": 12, "a": 1.0, "b": 0.99999994, ... } ] }
```

With `compare.afterPass`, BOTH sides are cloned by the *same* hook firing, so the verdict
describes one consistent frame. Note the format caveat: a D24 depth source quantizes on
float readback, so only same-conversion pairs (D32F/R32F) compare bit-exactly.

`consumedButUnbacked` is decided from the resource's **identity plus a storage query**, not
from a native handle (issue #890). It used to read a GL-shaped `u32`, which is 0 for every
Vulkan framebuffer attachment by design — so on Vulkan the tool returned `ok: false` naming
13 resources that `olo_render_capture_target` read real HDR pixels out of in the same
session. Two of those 13 (`GTAOEdge`, `GTAODenoisePong`) were genuine and are still
reported; if a name appears here, confirm it with `olo_render_target_stats`, which answers
*"has no storage at mip 0"* for a resource that truly has none.

The **DDGI probe atlases** (`DDGIIrradianceAtlas0/1`, `DDGIVisibilityAtlas0/1`,
`DDGIProbeData`) and the **froxel-fog volumes** (`FroxelFogScatter0/1`,
`FroxelFogIntegrated`, 3D — pick a z-slice with `layer`) are registered render-graph
resources now (Setup-time imports, the FluidIntermediates pattern), so all of the above —
plus plain `olo_render_capture_target` — works on them. The atlases ping-pong: which ping
is "current" flips every blended frame, so both are listed under stable names; either
shows a black/leaking probe.

### Native-resolution region capture (`region`)

`olo_render_capture_target` and `olo_screenshot` rescale the **whole** target so its
width is at most `maxWidth` (hard-clamped to 4096). That is fine for looking, and useless
for **measuring**: a pixel-scale artifact only exists on 1:1 pixels. Root-causing the GTAO
"goosebumps" weave (issue #607) meant taking the spatial autocorrelation of the AO buffer
to identify the noise's period — but a 4291×2320 target could only come back resampled,
which moved the diagnostic 64 px Hilbert-LUT tile period to **61.1 px** and inflated
short-lag correlation, so the first measurement could not tell the regression from the
fix. The workaround was shrinking the editor window until the target fit.

Pass `region: { x, y, w, h }` — top-left origin, in texels of the mip being captured (the
same space `olo_render_target_stats`' `rect` and `olo_render_probe_pixel`'s
`space:"texel"` use) — to read back only that rectangle. The `maxWidth` downscale then
applies to the **region**, so a region narrower than `maxWidth` comes back untouched:

```jsonc
// olo_render_capture_target { "name": "AOBuffer", "region": { "x": 1900, "y": 1100, "w": 512, "h": 512 } }
{ "meta": { "width": 512, "height": 512,          // the PNG
            "sourceWidth": 4291, "sourceHeight": 2320,   // the full mip, unchanged
            "region": { "x": 1900, "y": 1100, "w": 512, "h": 512, "nativeResolution": true } } }
```

Read `meta.region.nativeResolution` rather than inferring 1:1 from `maxWidth` arithmetic —
it is derived from the encoded size, so it is the only honest signal. Two rules that make
a region trustworthy:

- A **degenerate rect** (`w` or `h` ≤ 0) is rejected, never folded into "the whole image":
  a caller that computed an empty rect must hear about it instead of silently receiving a
  full-target capture it will then mis-measure.
- An **out-of-bounds rect** is an error, never a silent clamp — a quietly shrunk rect
  reports the wrong spatial period without ever saying so, which is precisely the failure
  this argument exists to prevent.

For float/HDR sources note that min-max normalisation becomes **region-local**, which is
what a zoomed inspection wants (a 64×64 crop of a flat-looking HDR target gets its own
contrast). `olo_render_target_stats` already had `rect` and dodges its 4,194,304-texel
ceiling the same way.

### Writing a capture to disk (`olo_screenshot { path }`)

The PNG comes back inline as base64, or — with `delivery:"resource_link"` — as an
ephemeral `olo://capture` resource. A session driving this server over **raw HTTP** has
neither convenience: the `olo_*` tools are not registered as MCP tools for it (a
non-interactive session never gets the reconnect that would surface them), so it must
base64-decode every capture itself before it can look at one.

Pass `path` and the capture is **also** written to a file, and the reply carries the
resolved absolute location:

```jsonc
// olo_screenshot { "path": "ssr/before.png" }
{ "sceneState": "edit-or-simulate", "camera": "editor camera",
  "path": "C:/repos/OloEngine/OloEditor/assets/mcp-captures/ssr/before.png",
  "relativePath": "assets/mcp-captures/ssr/before.png",
  "bytesWritten": 184392 }
```

The image still arrives in the content blocks exactly as it would without `path` — the
two are independent, and `path` works with `delivery:"resource_link"` as well.

**`path` is a name, not a path, and the rejections are the design.** An unconstrained
path argument would hand an otherwise read-only, unauthenticated localhost server an
arbitrary-write primitive. So the value is resolved under one fixed, git-ignored
directory — `OloEditor/assets/mcp-captures/` — and everything that could escape it is
**refused, never sanitised**:

| input | result |
|---|---|
| `"shot.png"`, `"ssr/before.png"` | written under `assets/mcp-captures/` |
| `"shot"` | `.png` is appended — the bytes are always a PNG |
| `"assets/mcp-captures/shot.png"` | the same file; echoing back a returned path is not doubled |
| `"/etc/x.png"`, `"C:/x.png"`, `"C:x.png"` | **rejected** (absolute or drive-relative) |
| `"../x.png"`, `"a/../../x.png"` | **rejected** (parent-directory traversal) |
| `"a..b.png"` | accepted — `..` is checked as a path *component*, not a substring |

A silently rewritten path would be worse than a rejected one: the caller would then
believe it wrote somewhere it did not. A write that fails is a tool **error**, never a
reply that reports a healthy frame beside a file that is not there.

### Tracing a ray you know the answer to (`olo_rt_trace_ray`)

`olo_rt_scene_stats` reports the acceleration structures' **counters**: BLAS population, TLAS
instance count, what the builder refused. Those answer *was the TLAS built*. They cannot answer
*is the TLAS correct* — an instance transform that transposed, a geometry that went in at the
wrong slot and a stale BLAS all produce perfectly healthy counters. Tracing a ray whose answer
you already know is the only question that tells them apart.

```jsonc
// olo_rt_trace_ray { "rays": [
//   { "origin": [0, 5, 0], "direction": [0, -1, 0], "tMin": 0.001, "tMax": 100 },
//   { "origin": [500, 5, 0], "direction": [0, -1, 0] }      // expected: nothing out there
// ] }
{
  "status": "answered", "batchId": 3, "rayCount": 2, "hitCount": 1, "missCount": 1,
  "latencyFrames": 2, "slotsInFlight": 0,
  "flags": { "cullBackFaces": false, "terminateOnFirstHit": false, "instanceMask": 255 },
  "rays": [
    { "index": 0, "hit": true,
      "ray": { "origin": [0,5,0], "direction": [0,-1,0], "tMin": 0.001, "tMax": 100 },
      "distance": 4.5, "position": [0, 0.5, 0], "barycentrics": [0.5, 0.25, 0.25],
      "instanceOrigin": [0, 0, 0],
      "instanceSlot": 12, "primitiveIndex": 840, "materialSlot": 3, "geometrySlot": 7,
      "uv": [0.31, 0.62], "worldNormal": [0, 1, 0], "windingSign": 1 },
    { "index": 1, "hit": false,
      "ray": { "origin": [500,5,0], "direction": [0,-1,0], "tMin": 0, "tMax": 1000 } }
  ]
}
```

**A miss is an answer, not an omission.** Every ray gets an entry with its ray echoed beside it,
so a miss can never be confused with a ray that was not traced — and the miss case is what makes
the tool trustworthy at all. A missed entry carries **no** hit fields: a miss reporting
`distance: 0, instanceSlot: 0` would read as a hit on instance 0 at the ray origin.

**`status` keeps the three empty answers apart**, because they need opposite fixes:

| `status` | meaning |
|---|---|
| `unavailable` | nothing was traced: this device/backend cannot, the scene has nothing traceable, the TLAS could not be built, or it is withheld because part of the scene is missing from it. The scene can be full of geometry in the last two cases, so read `reason`: it says which |
| `pending` | queued, but the answer has not come back in the settle window (the editor did not render — check `olo_perf_snapshot`'s liveness block) |
| `answered` | the trace ran; `hitCount: 0` here means everything genuinely missed |

**Vulkan only.** `GL_EXT_ray_query` has no OpenGL representation, so on a GL context this returns
`unavailable` with that as the reason rather than a page of zeros. Relaunch the editor with `--rhi=vulkan` (`driver.ps1 -Action attach -Rhi vulkan`; confirm `[RHI] Backend: Vulkan (source: --rhi flag)` in `OloEngine.log`, because a plain `attach` session is an OpenGL one).

**Why it settles a few frames.** The dispatch has to be recorded *inside* a frame, after
`RayTracingScenePass` has built the structures and emitted its build→read barrier; an MCP handler
runs between frames. So the batch is queued, a later frame traces it, and the hits are read back
through a fence — the same submit → settle → re-poll shape `olo_terrain_pick` uses, and for the
same reason. The `batchId` in the reply is always the batch you submitted: the readback ring is
three slots deep, and an answer that belonged to an earlier trace would otherwise be
indistinguishable from yours.

**It works on every rendering path.** Without a ray-traced effect the engine keeps no acceleration
structures (#2167). A queued batch makes the probe a consumer, so the frame that traces it extracts
the whole scene and builds them first. That one frame is slower. The next one drops them again.

Three things worth knowing before you read a result:

- **The echoed direction is normalized**, so `position == origin + direction * distance` holds
  against the numbers in the reply. Check that arithmetic — it is free, and it catches a
  misread far faster than eyeballing a coordinate.
- **`instanceOrigin` says what was hit**: the world-space translation of the instance on the traced
  frame. Compare it with entity world positions. A crowd guest or a virtual mesh has no lasting slot
  to look up (see the next point).
- **The slots belong to the traced frame.** `instanceSlot` is the GPU Scene instance slot (the ray
  query's `instanceCustomIndex`). By the time you read it the record can be gone or the slot reused:
  ray-only records go with the last consumer, and an animated guest changes slot with its pose.
  Within one answer the slots tell you whether two rays hit the same instance, geometry or material.

`tMin` defaults to 0 and `tMax` to 1000. Use a small `tMin` (0.001) when the origin sits on a
surface. `0 <= tMin <= tMax`, a finite origin/direction and a non-zero direction are **spec
requirements** of `rayQueryInitializeEXT`, not conventions — violating one is undefined behaviour
on the device, so such a ray is refused with a reason rather than traced.

#### Camera rays: trace what is under a pixel, then replay it as a world ray

`rays` is one of **three mutually exclusive ray sources**. The other two cast **one** ray
through the editor camera, with the same shapes and arithmetic `olo_terrain_pick` takes:
`viewportPixel: { coordinate: [x, y], width, height }` or `viewportNormalized: [x, y]`. Both
are **top-left origin, +Y down** (the space of an `olo_screenshot` image), and a pixel is
divided by the `width`/`height` *you* measured it in, so a pixel read off a downscaled
screenshot and its native twin address the same point. The render resolution never enters,
so a non-native `upscale` does not move the ray. The ray runs from the near plane to the far
plane (`tMin` 0, `tMax` the span between them).

**The rule: never compare two camera traces and blame the renderer.** A camera ray depends
on the camera pose at the moment of the call, so a hit that changed between two calls may be
the camera, not the TLAS. That is why the sources never mix in one request, and why every
reply says which one it used:

```jsonc
// olo_rt_trace_ray { "viewportNormalized": [0.5, 0.5] }
{ "status": "answered", "raySource": "viewportNormalized",
  "viewport": { "source": "viewportNormalized", "coordinate": [0.5, 0.5], "normalized": [0.5, 0.5] },
  "replay": { "rays": [ { "origin": [..], "direction": [..], "tMin": 0, "tMax": 999.9 } ],
              "cullBackFaces": false, "terminateOnFirstHit": false, "instanceMask": 255 },
  "rays": [ { "index": 0, "hit": true, "instanceSlot": 12, ... } ], ... }
```

`replay` is the resolved world ray as a ready-to-send argument object. To A/B a change, trace
the pixel once, then send `replay` back on both arms: the camera is then out of the loop and
the answer is deterministic. `replay` is present on `unavailable` replies too, whenever the
ray resolved, so an OpenGL session still tells you which ray it would have traced.

Viewport rays are **refused in Play mode**, because the viewport then shows the scene's
runtime camera and the ray would go through the editor camera instead. The unprojection has
no backend branch: the CPU camera matrices are GL-shaped on both backends (the Vulkan y flip
is applied only to uploaded matrices, see `RHIProjectionSeam.h`), so the top row is NDC +1
everywhere. `olo_terrain_pick`'s viewport sources use the same code. Before #607 they were
vertically mirrored on **both** backends (the shared unprojection expected a bottom-up y and was
handed a top-left one), and the editor's own brush ray was mirrored on Vulkan, so treat older
viewport-sourced terrain-pick evidence as suspect.

### Transient plan & pool introspection (`olo_render_transient_plan`)

`olo_render_graph_topology_export` shows per-pass **resolved ids** for one frame. Nothing
showed the layer *underneath* it — where the resource-aliasing decisions are actually
made. Root-causing the one-frame black-square artifact needed exactly that and had to be
obtained by rebuilding the engine with hand-rolled instrumentation (issue #607).

`olo_render_transient_plan` dumps it:

- **Per plan entry** — alias group + slot, `willAllocate` and the planner's `skipReason`
  when it doesn't, the `firstPass` → `lastPass` lifetime (with execution-order indices),
  `estimatedBytes`, `reachable`, the **resolved `identity`** (plus `nativeTexture` for
  capture correlation), `versionAliasOf` (what a `WriteNewVersion` rename is an alias
  *of*), and the `poisonColor` the resource would leak as.
- **Per pool** — bucket descriptors with free counts, estimated/acquired bytes, and this
  frame's **`acquireOrder`** (deliberately unsorted — it is the order the alias-slot
  assigner consumed the pool, and a LIFO pool's reuse pattern is only readable in that
  order; two entries sharing an `identity` shared one GPU object).

`topologyGeneration` changes whenever the graph was torn down and the plan rebuilt — the
frames on which an aliasing bug surfaces (see
[render-graph-transient-aliasing.md](../agent-rules/render-graph-transient-aliasing.md)).
Filter with `resource` (substring), and drop the pool half with `includePool:false`.

The canonical question it answers in one lookup: *does this versioned name resolve to its
base's physical, or to an orphan?* A version whose `identity` differs from its base's **is**
the orphan-allocation bug.

**Compare `identity`, never `nativeTexture`** (issue #890). Every resource reports its
backing in two currencies: `identity` is the RHI handle (`"#index:generation"`) and is the
only one that answers "same GPU object?" on both backends; `nativeTexture` is the
backend-native handle as hex, there purely so you can find the object in a RenderDoc / RGP
capture. Under Vulkan a framebuffer attachment has **no** native handle by design, so
`nativeTexture` is legitimately absent for a fully-backed resource — reading its absence as
"unbacked", or its shared `0` as "these two alias", is exactly the mistake that made
`olo_render_validate` report 13 phantom resources before #890.

### Runtime transient debug instruments (`olo_render_debug_set`)

The two permanent instruments from that same hunt used to be latched env vars
(`OLO_RG_POISON_TRANSIENTS` / `OLO_RG_DISABLE_ALIASING`), so flipping either meant an
editor restart — the wrong ergonomics for a probe whose whole value is being usable
against a **running** editor. `olo_render_debug_set` flips them live (the env vars still
seed the initial value, so every existing launch recipe keeps working). It is a
**consented WRITE tool**, same gate as `olo_renderer_settings_set`.

- **`poisonTransients`** — clear every pool-acquired transient to a **per-resource hue** at
  materialize time. Any texel that reaches a consumer without being written *this frame* is
  unmistakable, and its colour names the resource it leaked from. This is what turned a ~3 %
  stochastic camera-move artifact into a **deterministic every-frame signal** — the
  difference between 200-frame statistical sweeps and a single screenshot. It doubles as
  the fix-verification probe. The reply carries the whole `poisonColorMap` **up front**;
  the engine otherwise logs it one line per resource as each is first materialized, which
  is useless when you want to read a poisoned screenshot immediately.
- **`disableAliasing`** — give every transient its own physical backing. If an artifact
  disappears under this switch, the planner's lifetime analysis let two live resources
  share one GPU object. Flipping it **evicts the transient pool**, so the A/B isn't
  comparing a mixed state of objects acquired under the old policy.

Omitting a flag leaves it unchanged, and calling again with the reply's `previous` puts both back. Both
take effect at the next `MaterializeTransientResources`, so the call settles two frames
before returning — otherwise the screenshot taken straight afterwards shows the pre-poison
frame and "proves" the instrument does nothing.

```jsonc
// 1) olo_render_debug_set { "poisonTransients": true }
{ "poisonTransients": true, "disableAliasing": false,
  "previous": { "poisonTransients": false, "disableAliasing": false },
  "poisonColorMap": [ { "resource": "SceneColor", "color": "magenta" },
                      { "resource": "SceneColor@GPUDrivenOcclusionPass", "color": "azure" }, … ] }
// 2) olo_screenshot { "forceFrame": true }   -> an azure wash names the leaking resource
// 3) olo_render_debug_set { "poisonTransients": false }
```

Since issue #821 these two are no longer special. Every lever is settable by name with
`olo_cvar_set { "name": "OLO_RG_POISON_TRANSIENTS", "value": "on" }`, from the editor's
**Window → Console** panel, or with `--set OLO_RG_POISON_TRANSIENTS=on` on the command line
of `OloEditor` / `OloRuntime` / `OloServer`. The transient-pool eviction that used to live
inside `olo_render_debug_set` is now a change callback on the aliasing lever, so every one
of those routes evicts correctly. `olo_render_debug_set` stays because it does two things a
generic setter cannot: it returns the `poisonColorMap` up front, and it settles two frames
for you. For anything else, reach for `olo_cvar_set`.

### Probing the froxel fog volume (`olo_froxel_fog_probe`)

Every volumetric-fog check we have compares **final-frame pixels**, which cannot tell
*"the scatter pass injected nothing here"* from *"fog was injected, but the composite
tapped the wrong froxel"*. `olo_froxel_fog_probe` samples the froxel volume itself
(issue #607; relates to #435) and returns **both** stages at one cell:

- `scatter` — `FroxelFogScatter.comp`'s output: per-froxel in-scattered radiance +
  extinction (what media injection and lighting produced).
- `integrated` — `FroxelFogIntegrate.comp`'s output: in-scatter accumulated from the
  camera to that slice + the transmittance — exactly what the fog composite trilinearly
  taps.

Raw right + integrated wrong isolates the integration; both right + the frame still wrong
isolates the composite tap.

```jsonc
// olo_froxel_fog_probe { "worldPos": [4, 2, -12] }
{ "volume": { "dims": [160, 90, 64], "near": 0.1, "far": 120.0,
              "depthDistribution": "exponential: viewDepth = near * exp2(log2(far/near) * (z + 0.5) / dimZ)" },
  "froxel": { "coords": [96, 51, 47], "viewDepth": 12.9, "inFrustum": true, "inDepthRange": true,
              "centerWorld": [4.01, 2.02, -11.98],
              "cellBounds": { "min": [...], "max": [...], "nearViewDepth": 12.5, "farViewDepth": 13.3 } },
  "scatter":    { "available": true, "inScatter": [0.41, 0.44, 0.52], "extinction": 0.031 },
  "integrated": { "available": true, "inScatter": [0.12, 0.13, 0.16], "transmittance": 0.78 } }
```

Address the cell either directly (`froxel: [x, y, z]`) or by world position
(`worldPos: [x, y, z]`), which is projected through the **same** mapping the shaders use —
including the **exponential** z-slice distribution and the view-ray secant scaling. A
world position outside the frustum, or beyond the fog volume's depth range (the volume
ends at `FogSettings::End`, clamped to [20, 500] — *not* at the camera far plane), is
reported as such rather than silently answered from the nearest cell. With fog or
volumetric fog disabled the froxel compute chain never runs, and the tool says so with the
toggle to flip instead of failing opaquely.

### Multi-valued renderer settings (`olo_renderer_settings_set`)

The **enum-valued** counterpart of `olo_render_toggle_pass`: where the toggle flips
an on/off pass, this selects one of several named values a boolean can't express, so
an agent can verify a rendering feature **live at each setting** over MCP. It exists
because the read-only server couldn't drive #480's FSR1 "Spatial Upscale" dropdown —
so multi-setting / multi-angle rendering verification of a new feature wasn't
possible from a session.

It is a **consented WRITE tool** (issue #306): like the other writes it is
refused while **Agent writes** is *Disabled* in the MCP panel (the default), prompts
per-action in *Prompt* mode, and applies directly in *Allow all*. A
settings change crosses the read-only line — but it is **session-scoped and
restorable, never a project mutation**: the tool mutates only the renderer's
session-global `PostProcessSettings` / `RendererSettings` (the same structs
`olo_render_toggle_pass` edits), so the change is visible next frame, is never
written to disk, and a **scene reload restores it**.

The settings:

- **`upscale`** — FSR1 spatial-upscale mode: `off` | `quality` | `balanced` |
  `performance` | `ultraperformance` (the #480 motivating case).
- **`technique`** — which algorithm reconstructs display resolution at that render
  scale: `spatial` (FSR1) | `temporal` (FSR2, #684). FSR2 runs **on OpenGL with a
  single-sample scene band only**; on Vulkan or under MSAA the frame falls back to
  FSR1 *at the same render scale*, so the image looks plausible either way. The
  written `value` is therefore only the request. The reply's **`upscaler`** block
  is the result, read from the pipeline's per-frame latch after the settle:
  `requested` {upscale, technique}, `resolved` (`native` | `spatial` | `temporal`),
  and on a fallback `fallback` (`msaaResolved` | `backendNotOpenGL` |
  `upscalerUnavailable` | `sceneNotSized`) plus `reason`. A latch that still
  answers the previous request (upscale, technique, path or Deferred MSAA changed
  since the last prepared frame) reports `resolved: null, pending: true` rather
  than the old answer. `upscale`, `msaa` and `renderpath` writes carry the same
  block (MSAA refuses FSR2 without touching the technique, and on Deferred only),
  and so does the no-argument listing.
- **`tonemap`** — tone-map operator: `none` | `reinhard` | `aces` | `uncharted2`.
- **`renderpath`** — rendering path: `forward` | `forwardplus` | `deferred`.
  Switching **rebuilds the render-graph topology**, and `deferred` is required for
  SSR / SSGI.
- **`msaa`** — deferred G-buffer sample count: `1` | `2` | `4` | `8` (clamped
  to the driver cap). Changing it rebuilds the render graph.
- **`persamplelighting`** — `off` | `on`; evaluates deferred lighting per MSAA
  sample. Changing it rebuilds the render graph.
- **`depthprepass`** — the depth-prepass perf lever (#316): `off` | `on` | `auto`.
  `on`/`off` force the **live** Renderer3D toggle for this session; `auto` restores
  the settings-derived value (the response then carries `"requested": "auto"` plus
  the resolved `off`/`on` it landed on). Forward+/Deferred derive it **on** because
  their tile culling reads the prepass depth — forcing `off` there is a legitimate
  perf experiment but degrades tiled lighting until restored. Note a later settings
  apply (e.g. a `renderpath` switch) re-derives it.
- **`softshadows`** — directional-shadow filtering (#316): `pcf` | `pcss`. PCSS
  (contact-hardening penumbra) is **the** dominant ScenePass cost in shadowed scenes
  — the second live perf session measured it at ~93 % of a 46.6 ms ScenePass at
  1080p Sponza. This lever turns that A/B into one call instead of a shader-source
  edit + `olo_shader_reload`.
- **`depthawareculling`** — `off` | `on`; switches clustered lighting between
  fixed-grid and 2.5D depth-aware culling without changing raster state.
- **`virtualshadowmaps`** — `off` | `on`; switches directional shadows between
  cascaded shadow maps and sparse Virtual Shadow Maps.
- **`vsmdebug`** — `off` | `cliplevel` | `pageaddress` | `residency` |
  `shadowtest` | `storeddepth` | `receiverdepth` | `shadowfactor`; selects the live VSM diagnostic view.
- **`ddgicascades`** — `off` | `on`; toggles camera-centred realtime-GI probe cascades.
- **`hzbocclusion`** — `off` | `on`; toggles GPU Hi-Z occlusion culling.

**Restore is restore-PRIOR-VALUE, not CommandHistory.** Unlike the entity field
writes (`olo_set_collision_layer` / `olo_entity_set_field`), which push an undoable
`ComponentChangeCommand` onto the editor's undo stack, these are **global renderer
settings, not scene/ECS data** — an undo-stack entry would be wrong. So the response
reports `previousValue` and you revert by calling
again with that token. The A/B loop:

```jsonc
// 1) olo_renderer_settings_set { "setting": "upscale", "value": "performance" }
{ "setting": "upscale", "previousValue": "off", "value": "performance",
  "changed": true }
// 2) olo_screenshot { … }                          -> the upscaled frame
// 3) olo_renderer_settings_set { "setting": "upscale", "value": "off" }
{ "setting": "upscale", "previousValue": "performance", "value": "off", … }
// 4) olo_screenshot { … }                          -> the native-res reference
```

Calling the tool with **no arguments** lists every setting with its live
`currentValue` and the full allowed-value catalogue (still behind the write gate,
since the whole tool is a write tool).

### Post-process / AO / fog parameters (`olo_postprocess_settings_get` / `_set`)

`olo_renderer_settings_set` owns discrete renderer choices and topology gates. Everything else in the
Post Processing panel was unreachable from an agent session (issue #607). The motivating
case: while root-causing the GTAO grazing-angle collapse the A/B that mattered — *same
scene, same pose, GTAO vs SSAO* — could not be driven at all. Both workarounds were bad —
hand-edit the scene `.olo` and relaunch (slow, mutates project data, and still cannot
reach `ActiveAOTechnique`, which is **not scene-serialised**), or give up and reason
analytically. The read side was equally missing: the parameter values in play had to be
read off a screenshot of the panel.

These two tools cover the live `PostProcessSettings` **and** `FogSettings` structs — AO
technique and every GTAO/SSAO parameter, all the `*DebugView` flags, bloom, DOF, TAA,
CAS/RCAS, SSR, SSGI, contact shadows, exposure / auto-exposure, and the whole fog block
including scattering, volumetrics, noise and light shafts.

**Read and write are separate tools on purpose.** `_set` is gated behind **Agent writes**
like every other write; `_get` is not, so an agent without that consent can still read the
parameters in play.

Field tokens are the **C++ field names** (`ActiveAOTechnique`, `GTAORadius`, `SSAOBias`,
`FogDensity`), matched case- and separator-insensitively — so anything in
`PostProcessSettings.h` is guessable, and a renamed field is a compile error rather than a
silently dead token. `_get` takes an optional `group` (`ao`, `bloom`, `ssr`, `ssgi`,
`contactshadow`, `fog`, `clouds`, `exposure`, `dof`, `antialiasing`, `motionblur`, `vignette`,
`sharpen`, `colorgrading`, `chromaticaberration`, `debug`) or a single `field`; a near-miss
token comes back with suggestions rather than a bare "unknown".

```jsonc
// The A/B that started this. 1) note what it is now
// olo_postprocess_settings_get { "field": "ActiveAOTechnique" }
{ "field": "ActiveAOTechnique", "type": "enum", "value": "gtao", "rebuildsRenderGraph": true, … }
// 2) switch, 3) screenshot, 4) restore with previousValue
// olo_postprocess_settings_set { "field": "ActiveAOTechnique", "value": "ssao" }
{ "field": "ActiveAOTechnique", "previousValue": "gtao", "value": "ssao",
  "changed": true, "clamped": false }
```

Notes:

- **Numeric writes CLAMP** to the field's declared range and say so (`"clamped": true`
  plus the `range`). The bounds mirror the engine's own `SanitizeSSR` / `SanitizeSSGI` /
  `SanitizeContactShadow` caps where those exist, so an MCP write can never push the
  settings somewhere a scene load would reject — the "a bounded write beats an unvalidated
  one" rule the generated MCP field registry follows. A non-finite float, a wrong JSON
  type, or an unknown enum token is an **error** that leaves the settings untouched.
- `ActiveAOTechnique` carries `rebuildsRenderGraph: true` — writing it re-runs
  `Renderer3D::ApplyRendererSettings()`, since it swaps which AO pass is registered in the
  graph (issue #533). Without that the write would render as a silent no-op.
- **Tone-map operator, FSR1 upscale preset, rendering path, depth prepass and soft shadows
  are deliberately absent here** — `olo_renderer_settings_set` owns them. One write path
  per field; two would be exactly the kind of divergence that goes unnoticed.
- Restore is **restore-prior-value**, not CommandHistory, for the same reason as its
  sibling: session-global renderer settings are not scene/ECS data.

### Sun / time-of-day (`olo_scene_set_time_of_day` / `olo_scene_set_sun_angle`)

The **lighting** counterpart of the render-override A/B loop: move the sun from the
editor so an agent can iterate lighting for any rendering / water / GI / god-ray
work, without restarting the editor.

**Since issue #633 these are real component writes, not an ephemeral override.**
Both tools edit the scene's serialized **`TimeOfDayComponent`** — the astronomical
clock `TimeOfDaySystem` drives the directional light and the day/night
`AtmosphereSky` bake from. A change is visible on the next frame (the light and the
sky are computed from the same air; the ambient light blends between keyframe bakes, see
[time-of-day-sky.md](time-of-day-sky.md)), participates
in the editor undo stack like any component write, and is gated behind **Agent
writes** consent. There is nothing to "restore": the component is the authored
state. If the scene has no `TimeOfDayComponent`, both tools return an error asking
for one to be added (Add Component > Time Of Day) — they never auto-create entities.

`olo_scene_set_time_of_day { hours, dayOfYear?, latitudeDegrees?, timeScale?,
paused?, enabled? }` sets the clock directly — `0` = midnight, `12` = noon; sunrise
and sunset fall where the ephemeris puts them for the component's day-of-year and
latitude. The lighting inner loop:

```jsonc
// 1) olo_scene_set_time_of_day { "hours": 8 }     -> morning
// 2) olo_screenshot { … }                          -> the morning reference
// 3) olo_scene_set_time_of_day { "hours": 17 }     -> low evening sun
// 4) olo_screenshot { … }                          -> compare
// 5) Ctrl-Z twice (or set the original hours back) -> restore
```

`olo_scene_set_sun_angle { yaw, pitch }` aims the sun by angles: `yaw` is the azimuth
in degrees (from +Z toward +X: `0` = +Z, `90` = +X/east) and `pitch` the elevation in
`[-90, 90]`. It **solves for the clock time** that best places the sun there (given
the component's day-of-year and latitude) and writes that time; when the requested
elevation is unreachable on that day, it clamps to the closest achievable one and
says so in `note` (with `clamped: true`).

Both validate every numeric input with `std::isfinite` and report the resulting
component state plus the derived sun elevation / is-night flags.

Weather has the same pair of controls: `olo_scene_set_weather { state,
transitionSeconds?, immediate? }` retargets the scene's `WeatherStateComponent`
(states: Clear, Overcast, Rain, Storm, Snow, FogBank) and `olo_scene_get_atmosphere`
(read-only) reports the time-of-day, weather, and cloudscape state in one call.

### Physics introspection (the `olo_physics_*` family)

The `olo_physics_*` tools expose Jolt 3D only. List/contact replies explicitly flag authored 2D components and name the Box2D alternatives. `olo_physics2d_*` reads Box2D: lists support Edit and Play/Simulate, raycasts require a live world. Every 2D rotation is in radians, and authored restitutionThreshold is reported separately because the Box2D world controls the live threshold. All 2D tools support GUI and headless attach with an active scene.

These expose Jolt's read-only query surface so an agent can debug collision/physics
problems without guessing. They follow the same "expose, don't embed" rule — no tool
moves a body, edits a layer, or steps the simulation.

`olo_physics_layer_matrix` reads static registry data and works in **Edit mode**; the
others read the live simulation, so they need **Play mode** (`olo_physics_list_colliders`
still lists authored bodies in Edit mode, just without the live fields). Every live read
is marshaled onto the editor's main thread at a frame boundary, like the `olo_scene_*`
tools.

The headline tool is **`olo_physics_why_no_collision`** — the "player falls through the
floor" debugger. Given two entity UUIDs it walks a fixed cascade (physics running → both
entities exist → each has a rigidbody + collider + live body → not both Static → layers
allowed to collide → neither is a trigger → bounds overlap) and reports the **root cause**,
not a downstream symptom. A worked example:

```jsonc
// olo_physics_why_no_collision { "a": "12758…", "b": "98321…" }
{
  "a": "12758…", "b": "98321…",
  "reasonCode": "both_static",
  "summary": "Both bodies are Static. Two static bodies never collide — at least one must be Dynamic …",
  "canCollide": false,
  "checks": [
    "[ok] A and B are distinct entities",
    "[ok] the 3D physics simulation is running",
    "[ok] both entities exist in the active scene",
    "[ok] A has a Rigidbody3DComponent",
    "[ok] A has a collider component",
    "[ok] A has a live physics body",
    "[ok] B has a Rigidbody3DComponent",
    "[ok] B has a collider component",
    "[ok] B has a live physics body",
    "[fail] both bodies are Static"
  ],
  "facts": {
    "a": { "entityExists": true, "hasRigidbody": true, "hasCollider": true, "hasLiveBody": true,
           "bodyType": "Static", "isTrigger": false, "layerId": 0, "layerName": "NON_MOVING" },
    "b": { "…": "…", "bodyType": "Static" },
    "layersCollide": false, "boundsOverlap": true
  }
}
```

Typical flow: `olo_physics_list_colliders` to find the two entities and their layers →
`olo_physics_why_no_collision` for the verdict → `olo_physics_layer_matrix` if it blames
the layer filter → `olo_physics_contacts` to confirm a contact actually fires once fixed.

### Rendering introspection (`olo_render_why_not_visible`)

The rendering counterpart of `olo_physics_why_no_collision` — the "why can't I see my
mesh?" debugger that promotes the `why-cant-i-see-my-object` prompt's manual multi-tool
flow into one call. Given one entity UUID it walks a fixed root-cause cascade (scene
loaded → entity exists → has a renderable component → geometry asset present → visibility
flag on → transform scale non-degenerate → material's shader compiled → in front of the
editor camera → inside the view frustum) and reports the **root cause**, not a downstream
symptom. It is read-only and works in **Edit mode** (it reads the live scene and the
editor camera, marshaled onto the main thread at a frame boundary).

**Honesty boundary:** the per-frame occlusion (HZB) cull result and the selected LOD
level are private renderer state with no editor-side query, so the tool does **not** claim
a verdict about them. When every observable check passes it returns `should_be_visible`
and points you at `olo_screenshot` / `olo_render_capture_target` (and `olo_camera_frame_entity`
to rule out the camera) for the causes it cannot observe. Camera-relative checks
(behind-camera / frustum) are only evaluated when the entity has resolvable world-space
bounds (3D meshes/models); 2D renderables and instanced batches skip them honestly. A
worked example:

```jsonc
// olo_render_why_not_visible { "entity": "44120…" }
{
  "entity": "44120…",
  "reasonCode": "degenerate_scale",
  "summary": "The entity's transform scale has a zero (or near-zero) component, which collapses its geometry to nothing …",
  "renderableConfigOk": false,
  "visible": false,
  "checks": [
    "[ok] an active scene is loaded",
    "[ok] the entity exists in the active scene",
    "[ok] the entity has a renderable component (MeshComponent)",
    "[ok] MeshComponent has geometry to draw",
    "[fail] the entity's transform scale has a zero (or near-zero) component"
  ],
  "facts": {
    "entityExists": true, "hasRenderable": true, "renderableKind": "MeshComponent",
    "geometryRequired": true, "geometryPresent": true, "scaleDegenerate": true,
    "hasMaterialShader": false, "boundsKnown": true, "behindCamera": false, "inFrustum": true
  },
  "sceneLoaded": true, "cameraKnown": true, "anyShaderHasErrors": false, "shaderErrorCount": 0
}
```

**Decals** get their own facts. A deferred decal needs its own map only in Normal mode:
without one it draws a flat normal and changes nothing, reported as `decal_texture_missing`.
An Albedo, RMA or Emissive decal with no map samples white, so its colour is what it
writes. A map counts only once it is loaded. The fragment result comes from a per-decal
query that the first call arms and a later call reads. It stops by itself after 600 frames
without a call, and keeps the last sample for the next call, which re-arms it. That kept sample is reported as from an earlier frame and draws no conclusion: with every other check passing, the verdict is `decal_sample_stale`, so ask again. A scene
change drops it.

Typical flow: `olo_scene_list_entities` to find the entity → `olo_render_why_not_visible`
for the verdict → `olo_camera_frame_entity` + `olo_screenshot` when it returns
`behind_camera` / `outside_frustum` / `should_be_visible`, or `olo_shader_get` when it
blames a shader.

### The event timeline (`olo_events_tail`)

`olo_events_tail` is the "what just happened?" tool. The engine keeps a small
mutex-guarded ring buffer (`Debug/DiagnosticsEventLog.h`) that real seams push
structured records into: **scene load** (editor `OpenScene`), **play / stop**
(`Scene::OnRuntimeStart` / `OnRuntimeStop`), runtime **entity spawn / destroy**
(`Scene::CreateEntityWithUUID` / `DestroyEntity`), **asset reload** (the filewatch
`AssetReloadedEvent`), and **script error** (folded in from the same buffer behind
`olo_script_get_last_errors`, so the timeline is unified). Each record carries a
monotonic `id`, a `category`, a UTC `time`, a `message`, and — when applicable — the
`entity` UUID and a `context` string (scene name / asset path / script name).

The headline feature is **incremental polling**. Every response includes a `lastId`
cursor; pass it back as the next call's `sinceId` to get *only what happened since* —
the agent-loop win over re-dumping the whole buffer:

```jsonc
// 1) baseline — note lastId
// olo_events_tail { "count": 1 }            -> { "lastId": 312, "events": [ … ] }
// 2) … do something in the editor: hit Play, spawn an entity, Stop …
// 3) olo_events_tail { "sinceId": 312 }
{
  "count": 3, "lastId": 315,
  "events": [
    { "id": 313, "category": "play",           "time": "14:02:11.418", "message": "Entered Play mode", "context": "MyScene" },
    { "id": 314, "category": "entity_spawn",   "time": "14:02:13.902", "message": "Spawned entity 'Bullet'", "entity": "57…" },
    { "id": 315, "category": "stop",           "time": "14:02:15.110", "message": "Left Play mode", "context": "MyScene" }
  ]
}
```

Bulk churn is deliberately collapsed: a whole-scene copy on Play and entity
deserialization on load would otherwise flood the ring with hundreds of
`entity_spawn` records, so those paths are suppressed and represented by the single
`play` / `scene_load` event instead. Filter with `categories` (e.g.
`["script_error", "asset_reload"]`) to narrow further. The ring holds the most recent
512 events; older ones are evicted. An agent that checks in regularly never misses
anything between checks, and one that does not is told: `dropped` counts the records
above `sinceId` that were evicted before the call could return them (0 unless the
cursor fell behind the window). Treat a non-zero `dropped` as a hole in your history,
not as "nothing happened".

The five categories added by the automation event bus (issue #1131) carry a structured
`data` object; the seven older ones do not:

| category | `data` | published from |
|---|---|---|
| `scene_save` | `scene`, `path` (project-relative), `changed` | every save path: the menu, Ctrl+S, `olo_scene_save`, `olo_scene_save_as` |
| `scene_dirty` | `scene`, `dirty` | the scene undo history, on both edges: the first unsaved edit, and clean again after a save, undo or rollback |
| `asset_import` | `asset` (project-relative), `type`, `handle`, `source` (`filewatch` or `automation`) | the content-directory watcher and `olo_asset_import`. Before #1131 the watcher's auto-import was recorded under `asset_reload` with the absolute path in `context`; a consumer filtering `asset_reload` for imports must filter `asset_import` now |
| `compile_finished` | `kind` (`build`, `script`, `shader`), `target`, `ok`, `errors`, `warnings`, `seconds` | `olo_build_run`, a script assembly reload, a shader library reload |
| `command_completed` | `command`, `ok`, `durationMs`, `projectWrite`, `toolset` | every mutating automation command, from the registry itself, whichever frontend ran it |

`data` carries the identity of what happened and never the content a read would return:
no arguments, no results, no serialized scene, no absolute path. That is what lets a
subscription be a plain read (see the event bus section below).

> **Companion (issue #306, server-push half — done):** `olo_events_tail` is the
> *poll-based* read of the ring buffer; the same buffer is now also **pushed live** over a
> persistent SSE stream on `GET /mcp` (previously `405`). See **Live event push** below.
> `resources/subscribe` landed with the `logging` offramp (#777) — see **Subscribing to
> the event resource**.

### Live event push (server-initiated SSE stream)

`GET /mcp` opens a persistent **`text/event-stream`** (Server-Sent Events) — the
server-*initiated* counterpart of `olo_events_tail`. Instead of polling, an agent
holds the stream open and is **pushed** each new diagnostics event shortly after it is
recorded (within ~250 ms — see the keep-alive note below), so a session watching a
playtest sees script errors, scene loads, asset hot-reloads, and play/stop transitions
arrive on their own. It is the same ring buffer
(`Debug/DiagnosticsEventLog.h`) behind `olo_events_tail`, so the push and the poll
surface byte-identical event records.

- **Same gate as everything else.** The stream is behind the identical
  `127.0.0.1`-bind + `Origin` check + **bearer token** (+ `Mcp-Session-Id` validation
  when presented) as `POST /mcp`. It stays read-only: it only *reads* the event log.
- **Each event is an MCP `notifications/message`** — the spec's logging notification —
  carrying the structured event (the same `id` / `category` / `time` / `message` /
  `entity` / `context` fields `olo_events_tail` returns) under `params.data`, with a
  severity `level` (a script error is `error`, entity spawn/destroy are `debug`, the
  rest `info`) and `logger: "olo.events"`. Each SSE frame's `id:` line is the event's
  monotonic id. The server advertises the `logging` capability in `initialize`.
- **No backlog flood.** A fresh subscriber starts at the *current* head of the ring, so
  it receives only events recorded *after* it connects — not a 512-event dump. A
  reconnecting client that sends the standard SSE **`Last-Event-ID`** header resumes
  from that id while the requested history is still retained in the ring (it maps
  straight onto the ring's `sinceId` cursor). If more than 512 events arrive while the
  client is away, the oldest may already have been evicted, so a long gap can still drop
  the events in between.
- **Keep-alive.** When idle the stream emits an SSE comment (`: keep-alive`) every ~15 s,
  which also detects a vanished client. New events carry a worst-case latency of ~250 ms
  (the stream's internal poll cadence). The MCP panel shows how many push streams are
  connected.
- **A gap is announced, not hidden.** When the stream's cursor has fallen behind the ring (a
  stalled client, or a `Last-Event-ID` older than the window) the next cycle first pushes a
  `notifications/message` at level `warning` whose `data` is `{ "gap": <n>, "resumedAt": <id> }`,
  then the records that are still there. Before issue #1131 the missing records were simply
  absent.
- **Same redaction as every other carrier.** With the session's path redaction on, the pushed
  records are scrubbed exactly as `olo_events_tail` and `resources/read` scrub theirs. The
  stream used to skip this step, so the same `asset_reload` record arrived redacted through
  the poll and unredacted through the push.

```jsonc
// Wire format (one frame per event), pushed over GET /mcp:
// id: 313
// data: {"jsonrpc":"2.0","method":"notifications/message","params":{
//          "level":"info","logger":"olo.events",
//          "data":{"id":313,"category":"play","time":"14:02:11.418",
//                  "message":"Entered Play mode","context":"MyScene"}}}
```

### Subscribing to the event resource (the `logging` offramp — #777)

The `notifications/message` push above rides the MCP **`logging`** capability, which spec
`2026-07-28` **deprecated** (SEP-2577, ≥12-month offramp). So there is now a second,
non-`logging` carrier for exactly the same events, and **both run side by side** for the
whole offramp — nothing about the stream above changed:

1. `resources/subscribe` with `{"uri": "olo://events/recent"}`.
2. When new diagnostics events are recorded, the GET stream carries
   `notifications/resources/updated` with that `uri`. It means **"this resource changed,
   re-read it"**, not "one event happened": the stream samples the change token once per
   ~250 ms cycle, so a burst of events coalesces into a single notification. Measured on a live
   editor: entering Play on one sandbox scene recorded 5 events within a single cycle and produced
   exactly **one** `resources/updated`. The count is scene-specific — the `play` event plus whatever
   entities that scene's systems spawn on start (here, 4 dialogue-UI entities); it is **not** the
   suppressed whole-scene-copy path described above, which never reaches the ring at all.
3. `resources/read` the URI (or call `olo_events_tail` with `sinceId`) to fetch what
   changed. The resource returns `{"events": [...], "lastId": <n>}` — the `events`
   entries are byte-identical to `olo_events_tail`'s, and `lastId` is the cursor to pass
   as the next `sinceId`. Because updates coalesce, always read from your last cursor
   rather than assuming one notification means one new event.
4. `resources/unsubscribe` to stop. It is idempotent — unsubscribing something you never
   subscribed to succeeds.

**Only resources that can honestly report a change are subscribable.** A resource opts in
by supplying a `ResourceDef::ChangeToken` (a cheap, monotonic "has this changed?" read);
`olo://events/recent` is currently the only one. `resources/subscribe` on any other URI is
rejected with `-32602` **naming the subscribable URIs** rather than accepting a
subscription that could never fire. `capabilities.resources.subscribe` is `true`.

Two honest limitations, both consequences of the GET stream having no session identity:

- The subscription set is **server-global**, so if two clients hold streams open, both see
  the updates once either subscribes. Harmless (a client that did not subscribe ignores
  the notification), and it disappears in the `2026-07-28` transport, where
  `subscriptions/listen` makes the stream itself the subscription.
- Subscriptions are cleared on server stop.

**Why a resource and not a custom notification:** under `2026-07-28` the GET stream is
removed, `notifications/message` becomes scoped to the request that triggered it, and the
`subscriptions/listen` filter is a **closed set** of four notification types — so a bespoke
notification has nowhere to live there. `notifications/resources/updated` is on that list.
Migrating therefore moves only the plumbing (`resources/subscribe` →
`subscriptions/listen`); the resource, the notification and the payload are unchanged. Full
reasoning: [`docs/agent-rules/mcp-protocol-eras.md`](../agent-rules/mcp-protocol-eras.md).

Attach with a streaming-capable client (the same `claude mcp add` line works — Claude
Code opens the GET stream automatically alongside the POST channel). The threading is
the same lock-safe path as `olo_events_tail`: the stream runs on an httplib worker
thread and only touches the mutex-guarded event log, so it never marshals to or blocks
the editor's main thread.

### The automation event bus (`olo_events_wait`)

Subscribe with a cursor: take `lastId` from `olo_events_tail`, do the thing, then call
`olo_events_wait` with that id as `sinceId` and it returns the moment a matching event lands,
or after `waitMs` with `timedOut: true` and the cursor to try again. That replaces a poll loop
with one blocking call, over the same `tools/call` channel every client and `oloctl` already
speak. Issue #1131.

```jsonc
// olo_events_tail { "count": 1 }                                   -> { "lastId": 312, ... }
// olo_scene_play {}
// olo_events_wait { "sinceId": 312, "categories": ["play"], "waitMs": 10000 }
{
  "count": 1, "lastId": 318, "dropped": 0, "timedOut": false, "cancelled": false,
  "events": [ { "id": 313, "category": "play", "time": "14:02:11.418", "message": "Entered Play mode", "context": "MyScene" } ]
}
// olo_events_wait { "sinceId": 318, "categories": ["command_completed"] }
{ "count": 1, ..., "events": [ { "id": 319, "category": "command_completed", "message": "Command olo_scene_play completed",
                                 "context": "olo_scene_play", "data": { "command": "olo_scene_play", "ok": true, "durationMs": 412.7, "projectWrite": true, "toolset": "scene" } } ] }
```

Four rules, each of which answers one of the issue's design constraints:

1. **Omit `sinceId` to wait for what happens next.** The default cursor is the ring's head at
   the moment of the call, so a bare `olo_events_wait` returns nothing that already happened.
   To catch an event that may land between your action and your wait, take the cursor
   *before* the action, as above.
2. **A subscription is a read, at read authority.** `olo_events_wait` needs the bearer token
   and nothing else; it is not consent-gated and `oloctl`, which refuses every write, can run
   it. That is sound only because of what an event may carry: identities, never content (see
   the `data` table under the event timeline). Nothing behind a read gate is ever on the bus.
3. **There is no per-subscriber queue.** Every consumer holds a cursor into the one 512-record
   ring; a subscriber that stops reading costs the editor nothing, and when it resumes past the
   window it is told how many records it lost (`dropped`). The push stream's only buffer is the
   socket's, and a client that stops reading fails its write and is disconnected.
4. **Only a mutating command publishes `command_completed`.** A command annotated read-only
   (`olo_events_wait` itself, every `olo_*_get`, the tails) never does: reads would evict the
   events worth waiting for, and a wait that published its own completion would wake every
   other waiter forever.

`waitMs` is capped at 60 s per call and the wait runs on the handler thread only, so however
long it blocks it never stalls a frame; cancel the call (`notifications/cancelled`) to return
early with `cancelled: true`, and a server that is stopping cancels every wait within 250 ms.
Each blocked wait holds one of the server's HTTP worker threads (the same pool the push stream
and every other call use), so keep concurrent waits to a few per session rather than one per
category. From a shell, `oloctl events follow --until play` loops this
command and prints one JSON object per event ([oloctl guide](oloctl.md#following-events)).
The `run-oloengine` smoke test exercises the round trip (a `command_completed` for
`olo_viewport_set_size` arriving through a wait that started before the call).

Design notes and the two bugs this fixed in the carriers that already existed:
[`docs/agent-rules/automation-event-bus.md`](../agent-rules/automation-event-bus.md).

### Progress notifications & cancellation

Long-running tools (anything that settles/ticks frames — `olo_screenshot` and
`olo_render_compare_golden` with a `camera`/`orbit` pose, `olo_perf_capture_frame`,
`olo_render_frame_breakdown`) support the MCP **progress** and **cancellation**
utilities:

- **Progress.** Send a `progressToken` in the call's `_meta`
  (`params._meta.progressToken`, string or integer) and the server emits
  `notifications/progress` (`progressToken`, a monotonically increasing
  `progress`, `total` when known, and a human-readable `message`) while the
  tool runs. Over Streamable HTTP the POST response is then upgraded to a
  **`text/event-stream`**: the progress notifications arrive as SSE frames on
  the POST connection itself (spec-conformant: request-related messages go on
  the request's own stream, never the standalone `GET /mcp` stream), followed
  by the final JSON-RPC response frame, after which the stream closes. A call
  without a `progressToken` (or without `text/event-stream` in `Accept`) keeps
  the plain single-JSON response — nothing changes for clients that never ask.
- **Cancellation.** Send a `notifications/cancelled` notification (`params.requestId`
  = the in-flight call's JSON-RPC id, matched by exact value — `"5"` does not
  cancel `5`) on any connection; the server sets a cooperative flag the running
  tool polls between frames/steps. The tool stops promptly, any half-produced
  result is discarded per spec (the SSE stream ends **without** a response
  frame; a plain-JSON call returns JSON-RPC error `-32800` "Request cancelled",
  which the client ignores). Cancelling an unknown / already-finished request
  is a no-op, per spec. Tool authors: poll `server.IsCurrentCallCancelled()`
  in any loop that runs longer than a few hundred ms, and call
  `server.EmitProgress(progress, total, message)` as work advances — both are
  no-ops when the caller didn't opt in, so there is no cost to instrumenting.

```jsonc
// POST /mcp  (Accept: application/json, text/event-stream)
// { "jsonrpc":"2.0", "id":9, "method":"tools/call",
//   "params": { "name":"olo_render_compare_golden",
//               "arguments": { "goldenPath":"water_side.png" },
//               "_meta": { "progressToken":"golden-1" } } }
//
// <- Content-Type: text/event-stream
// data: {"jsonrpc":"2.0","method":"notifications/progress","params":{"progressToken":"golden-1","progress":1,"total":3,"message":"settling frames before capture (1/3)"}}
// data: {"jsonrpc":"2.0","method":"notifications/progress","params":{"progressToken":"golden-1","progress":3,"total":3,"message":"settling frames before capture (3/3)"}}
// data: {"jsonrpc":"2.0","id":9,"result":{ ... }}                  // final frame, then the stream closes
//
// To cancel mid-flight (any connection):
// { "jsonrpc":"2.0", "method":"notifications/cancelled",
//   "params": { "requestId": 9, "reason": "user changed their mind" } }
```

### Script-defined tools (Lua)

You can add **project-specific diagnostics tools** to the server without
recompiling the engine (issues #357 / #607; design in
[`docs/adr/0005-mcp-script-tools-lua-sandbox.md`](../adr/0005-mcp-script-tools-lua-sandbox.md)).
Drop `*.lua` files into **`<project assets>/McpTools/`**; each is executed when
the scripts are scanned (at editor start, and on every live reload) and registers
tools via the injected global:

```lua
-- Assets/McpTools/health_digest.lua
RegisterMcpTool{
    name        = "script_health_digest",          -- reserved script_* namespace
    title       = "Project health digest",
    description = "One-call digest: scene summary + shader errors + asset problems.",
    schema      = { type = "object", properties = {}, additionalProperties = false },
    handler     = function(args)
        local scene  = olo.call_tool("olo_scene_summary", {})
        local errors = olo.call_tool("olo_shader_errors", {})
        return {
            scene        = scene,
            shadersBroken = errors ~= nil and errors.count or 0,
        }
    end,
}
```

The rules (enforced, not advisory):

- **Names** must match `script_[a-z0-9_]+` — a reserved namespace so a script
  can never shadow a built-in `olo_*` tool. Default toolset: `script`, so
  `tools/search { "toolset": "script" }` lists exactly the user-authored tools.
- **The sandbox is capability-stripped.** Handlers run in a dedicated Lua
  state with `base`/`math`/`string`/`table` only; there is no `io`, `os`,
  `debug`, `package`, `require`, `dofile`, `loadfile`, or `load`, and `print`
  goes to the engine log. The only engine access is
  `olo.call_tool(name, args)` and `olo.log(message)`.
- **Read-only by default; write tier by declaration.** Without `writes = true`
  a script tool is `readOnlyHint:true` and `olo.call_tool` refuses **every**
  project-mutating tool — including another script tool that declares
  `writes = true` (it is itself a write tool), so there is no path from a
  read-only tool to a mutation. See "Write-tier script tools" below.
- **Schema-enforced like native tools.** The optional `schema` table becomes
  the tool's `inputSchema`; malformed arguments are rejected before your
  handler runs, exactly as for built-in tools.
- **Failure is contained.** A Lua error becomes a clean `isError:true` result
  with the message; a runaway handler is stopped by a per-call watchdog
  (default 10 s) and honours MCP cancellation; a handler that allocates without
  bound is stopped by a per-state **memory quota** (default 64 MiB of headroom
  — an allocation bomb fails its own call with a memory error instead of taking
  the editor down); a result that can't map to JSON (functions, userdata, mixed
  keys) is reported as an error.
- **Icons are optional** (MCP SEP-973): pass
  `icons = { { src = "data:image/svg+xml;base64,…", mimeType = "image/svg+xml",
  sizes = { "any" } } }` and the client may show it next to your tool. `src` is
  required; an `https://` URL works too. Omit the key entirely if you have none.
- **Registration failures never take the server down** (bad name, duplicate, no
  handler, malformed schema/icons, a non-boolean `writes`): they are logged, the
  tool is skipped, and the panel surfaces the count.

#### Reloading edited scripts — no restart (issue #607)

Edit a `.lua` file and pick it up **live**, with the server still running:

- call **`olo_script_tools_reload`** (an agent can iterate on its own tools), or
- click **"Reload script tools"** in the MCP panel.

Either rescans `<project assets>/McpTools/*.lua` and republishes the whole set —
additions, edits and **deletions** all take effect. Calls already in flight keep
running against the tools they started with. The server then emits a
`notifications/tools/list_changed` on every live `GET /mcp` stream (and
advertises `capabilities.tools.listChanged: true`), so **call `tools/list` again
after a reload**.

#### Cacheable list results — `ttlMs` + `cacheScope` (issue #777)

`tools/list`, `prompts/list`, `resources/list` and `resources/read` each attach
the [2026-07-28 caching](https://modelcontextprotocol.io/specification/2026-07-28/server/utilities/caching)
freshness hints at the **top level of the result object**, beside `tools` /
`prompts` / `resources` / `contents`:

- **`ttlMs`** — integer milliseconds (always `>= 0`) the client MAY treat the
  result as fresh; semantics mirror HTTP `Cache-Control: max-age` (`0` = re-fetch
  every time).
- **`cacheScope`** — `"public"` (no user-specific data; any cache/proxy MAY share
  it) or `"private"` (per-authorization-context; MUST NOT be shared).

The values are chosen per endpoint (the constants + their full rationale live in
`McpServer.cpp`; `McpDispatchTest` pins each one exactly):

| Endpoint | `ttlMs` | `cacheScope` | Why |
| --- | --- | --- | --- |
| `tools/list` | `300000` (5 min) | `public` | Static for a run except `olo_script_tools_reload`, which pushes `notifications/tools/list_changed` as the authoritative invalidation — the TTL only bridges the gap. Matches the spec's own worked example. |
| `resources/list` | `60000` (1 min) | `public` | Base catalogue is static, but capture tools publish/evict ephemeral resources while serving (also pushed via `list_changed`); shorter than `tools/list` because that churn is more frequent. |
| `prompts/list` | `3600000` (1 h) | `public` | Prompts are compiled in and immutable within a run, and `capabilities.prompts.listChanged` is `false` — with no push invalidation the TTL is the only freshness signal, and a long one is honest precisely because the list cannot change. |
| `resources/read` | `0` | `private` | Reflects **live** editor state and may be path-redacted, so it is never honestly cacheable and MUST NOT be shared across authorization contexts. |

Two gotchas worth carrying forward:

- **Additive and version-neutral.** We do **not** advertise the `2026-07-28`
  protocol (that needs the whole stateless core — `server/discover`, `_meta`
  identity, `resultType`), and the spec technically only *requires* these hints on
  results tagged `resultType: "complete"`. Emitting them unconditionally is
  spec-compatible and safe: older clients ignore the two unknown fields, so every
  existing result shape is unchanged. Backward compatibility here means *adding*
  fields, never reshaping.
- **Success envelope only.** The hints live on the `result`, so an *error*
  response (unknown URI, etc.) carries none — an error is not a cacheable
  "complete" result.

#### Write-tier script tools (`writes = true`)

A script tool that declares `writes = true` becomes a project-write tool:

```lua
RegisterMcpTool{
    name    = "script_perf_lite_mode",
    title   = "Renderer: lite mode",
    writes  = true,                     -- <- the whole opt-in
    schema  = { type = "object", properties = {}, additionalProperties = false },
    handler = function(args)
        -- Only reachable because this tool declared writes = true.
        local r = olo.call_tool("olo_renderer_settings_set",
                                { setting = "upscale", value = "performance" })
        return { applied = r }
    end,
}
```

(The full example ships at
`OloEditor/SandboxProject/Assets/McpTools/perf_lite_mode.lua`.)

What that changes — and nothing else:

- it lists with **`readOnlyHint:false`**;
- it goes through the **same write-consent gate as a native write tool**:
  refused outright while "Agent writes" is **Disabled** (the default), a modal
  in **Prompt**, straight through in **Allow all** (see
  [Write consent](#write-consent--disabled--prompt--allow-all-issue-306));
- **only then** may its handler call project-mutating tools through
  `olo.call_tool` — and each such inner call re-checks the *current* consent
  mode, so flipping writes back to Disabled stops the rest of the macro.

The rule to keep in mind: **write authority is the executing tool's own declared
tier — never inherited from a caller, never borrowed by a callee.** A write-tier
tool that calls a read-only script tool does not lend it the capability; a
read-only tool that calls a write-tier one is refused. You consent to the
**macro** (by name and arguments, in the modal), not to each write inside it —
so keep a write-tier tool's description honest about what it changes.

### Resources

- `olo://scene/current` — the whole active scene serialized to YAML.
- `olo://logs/recent` — the recent engine log lines.
- `olo://events/recent` — the most recent 200 diagnostics events as JSON
  (`{"events": [...], "lastId": <n>}`, entries identical to `olo_events_tail`'s). The one
  **subscribable** resource: see [Subscribing to the event resource](#subscribing-to-the-event-resource-the-logging-offramp--777).
- `olo://capture/<seq>/<kind>.png` — **ephemeral capture resources** (issue #673):
  when a capture tool is called with `delivery: "resource_link"` (`olo_screenshot`,
  `olo_render_capture_target`, `olo_render_compare_golden`), the PNG is published here
  instead of being inlined as base64, and the tool result carries a `resource_link`
  content block referencing it. `resources/read` returns the bytes as base64 `blob`
  contents. The registry is bounded (16 captures / 128 MB, oldest evicted first — an
  in-flight read keeps serving the bytes it started with) and cleared on server stop;
  `capabilities.resources.listChanged` is `true`, and every publish/eviction emits
  `notifications/resources/list_changed` on the live SSE stream, so re-list after it.
  Inline base64 stays the default — opt into links for high-res captures.

### Audience-tagged content blocks (#673)

MCP 2025-06-18 lets each **content block** carry
`annotations: { audience: ["user"|"assistant"], priority: <0..1> }`. A client that honours
them shows each side only what it asked for; one that ignores them shows every block.

For a table-shaped diagnostic that split is real, so those tools return their payload
**twice** in one result:

| block | `audience` | `priority` | content |
|---|---|---|---|
| `content[0]` | `["assistant"]` | 1.0 | the payload as **compact** JSON — same data as `structuredContent` |
| `content[1]` | `["user"]` | 0.3 | a **Markdown report**: scalars as a `field`/`value` table, each array of objects as its own table |

`structuredContent` is unchanged, so the `outputSchema` contract is identical — only the
`content` array differs. `content[0]` is still the machine-readable JSON mirror, so a client
that only reads the first block sees exactly what it used to. The mirror is emitted compact
precisely because an annotation-blind client renders both: the pair then costs about what
the single pretty-printed block did.

The report is a **glanceable summary, not the archive** — tables cap at 24 rows, cells at 64
characters, inline lists at 12 items, each stating what it elided. The full payload is always
in the assistant block and in `structuredContent`. Path redaction, when enabled, scrubs both
blocks identically.

**Current adopters (15):** `olo_gpu_resources`, `olo_memory_report`, `olo_perf_snapshot`,
`olo_perf_pass_timings`, `olo_perf_cpu_scopes`, `olo_render_frame_breakdown`,
`olo_render_graph_topology_export`, `olo_render_why_not_visible`, `olo_render_target_stats`,
`olo_cluster_grid_stats`, `olo_shadow_atlas_layout`, `olo_physics_why_no_collision`,
`olo_tests_run`, `olo_project_validate`, `olo_build_run`.

That list is ratcheted in both directions by
`McpAudienceBlocksTest.BuiltinAdoptionMatchesTheDeliberateList`, which compares the real
registry against an explicit set — so it is the test, not this paragraph, that fails when a
tool opts in without being considered. Keep the two in step.

#### Adding a tool — which side of the line are you on?

Set `tool.DualAudienceContent = true` at registration, next to `Title` / `OutputSchema` /
`Annotations`; the handler stays a plain `ToolResult::Structured(...)` and the dispatcher does
the re-shaping, headed by `Title`. That is the whole change.

Opt in **only** when a human watching the session would genuinely read the payload
differently from how the model parses it: the result is multi-field or tabular **and** it's
something you'd stare at while debugging. For a one-scalar result, a status echo, or a
payload that is already a sentence, the second rendering is pure noise — leave it false.
Blanket adoption across the surface would be bloat, not spec parity.

The re-shaping is guarded, so opting in never loses content: it fires only on a successful
single-block typed result. A handler that returns free text (the `format:"mermaid"` path of
`olo_render_graph_topology_export`), errors, or appends its own extra block (a
`resource_link`) is passed through untouched.

`McpAudienceBlocksTest.cpp` ratchets the adopter set **in both directions** — a new tool that
opts in without being considered fails it, and an adopter that silently loses the flag fails
it too. Update the expected list there deliberately, not to make the test pass.

> Not to be confused with **tool-level** `ToolDef::Annotations` (`readOnlyHint`,
> `openWorldHint`, …). Those annotate the tool *declaration* in `tools/list`; these annotate
> content blocks inside a tool *result*. Different spec field, different object.

### Outbound MCP servers (stdio) — composing external tools in (issue #673)

The editor can also *consume* MCP tools: the MCP panel's **"Outbound MCP servers (stdio)"**
section spawns a local MCP server process (e.g. `npx -y @modelcontextprotocol/server-filesystem
E:\data`), speaks newline-delimited JSON-RPC over its stdin/stdout, and folds its tools into
this server's surface under the reserved **`ext.<alias>.*`** namespace (toolset `ext.<alias>`),
so your agent sees them in the same `tools/list` as the native ones.

Trust posture (ADR 0005 applies — foreign definitions are runtime network data):

- Every bridged tool is **forced to `ProjectWrite`** with `readOnlyHint:false` +
  `openWorldHint:true`, regardless of what the external server claims: its behaviour lives
  in another process, so read-only can never be a guarantee. Every call faces the full
  write-consent gate, and the consent modal says explicitly that the call goes to an
  **external server and is NOT undoable with Ctrl-Z**.
- Script tools can never reach a bridged tool through `olo.call_tool` — not even a
  write-tier script under Allow-all. The macro-consent bargain covers local, undoable
  editor mutations only.
- Malformed/namespace-violating tool definitions are dropped with a logged warning, never
  asserted on. If the child process dies, its tools unpublish immediately
  (`notifications/tools/list_changed`) and the panel shows the connection as DISCONNECTED.
- v1 is deliberately stdio-only and does not live-re-merge on the child's
  `tools/list_changed` (disconnect + reconnect picks up the new list).

### Prompts (canned workflows)

- `diagnose-performance` — why is the scene slow, and what to fix.
- `explain-last-script-error` — explain the most recent script exception and fix it.
- `why-cant-i-see-my-object` — figure out why an entity isn't visible.

## Threading note

Diagnostics that are already mutex-guarded (logs, memory tracker) are read directly. Reads of
the EnTT registry / scene / renderer profiler are **marshaled onto the editor's main thread at
a frame boundary** (the registry is not thread-safe), so every scene/perf read returns a
consistent frame snapshot. If the editor is unresponsive, such a tool times out (~5 s) rather
than blocking it.

### Representation residency

| Tool | Result |
|---|---|
| `olo_representation_streaming_stats` | Read shared groom/vegetation detail admission, pinned fallback, retiring GPU backing, CPU staging, cancellation, preparation, measured read calls and upload cost. Family counters describe effective residency. `optionalDetailWithheld` is true while the renderer's memory budget withholds all optional detail (issue #1343; `olo_memory_report`'s `admission` says why). Use `olo_memory_report` for physical allocation provenance and heap observations. |
| `olo_representation_streaming_settings_set` | **(consented write)** Set the active scene's optional GPU, upload per frame and CPU staging budgets with `residentMegabytes`, `uploadMegabytesPerFrame` and `stagingMegabytes`. Values are finite MiB in 0..1048576; zero is unlimited, and all three zeroes restore eager loading. The drawable fallback is pinned separately. Changes do not save the scene. |
| `olo_foliage_rebuild` | **(consented write)** Mark the terrain entity `entity` (UUID) for foliage regeneration. The scene update consumes the request when terrain data is available, through the same path as an inspector edit. Gated behind **Agent writes**. Replies `ok`, or `ok: false` with an `error` when there is no active scene, when the entity lacks either a `TerrainComponent` or a `FoliageComponent`, or when its foliage is disabled or has no layers; an `entity` that is not a UUID is a tool error. Rebuilding an existing canopy on an unchanged terrain is prepared off the frame and published when ready; a first generation, a changed height field, or a host with no task workers regenerates in the next scene update. Read `olo_representation_streaming_stats` for completion and the CPU stage costs. Does not change authored layers or save the scene. |
