#pragma once

#include <span>

// Read-only MCP (Model Context Protocol) diagnostics server hosted inside OloEditor.
//
// Strategy is "expose, don't embed" (issue #285): OloEditor is a long-running
// process, so it hosts a localhost-only, read-only MCP endpoint over Streamable
// HTTP. A game developer points their own agent (Claude Code / Desktop) at the
// running editor and gets grounded help debugging *their* game from the
// diagnostics the engine already collects.
//
// Security posture (non-negotiable — we expose the user's project):
//   * Binds 127.0.0.1 only, never a routable interface.
//   * Off by default; started explicitly from the editor's MCP panel.
//   * Every request must carry "Authorization: Bearer <token>"; the editor
//     displays the token for the user to paste into their agent config.
//   * The Origin header is validated (DNS-rebinding defence).
//   * Read-only with respect to the user's PROJECT: no tool writes scenes,
//     assets, or files. Tier-0 inspection tools (issue #316) may adjust
//     editor-only viewport state — the editor camera pose and the viewport
//     capture size — which is never persisted.
//
// Threading: cpp-httplib handles each request on its own worker thread. The
// already-FMutex-guarded diagnostics (Profiler / MemoryTracker / ShaderDebugger /
// Log) may be read directly from a handler thread ("lock-safe"). The EnTT
// registry is NOT thread-safe, so any Scene / entity read must be marshaled onto
// the main (game) thread at a frame boundary via MarshalRead() ("main-marshaled").

#include "Automation/AutomationCommand.h"
#include "Automation/AutomationRegistry.h"
#include "Automation/AutomationResult.h"
#include "Automation/AutomationSceneDocument.h"

#include "MCP/McpCaptureRegion.h"
#include "MCP/McpExposure.h"
#include "MCP/McpLightmapBake.h"
#include "MCP/McpTerrainPick.h"
#include "MCP/McpViewportRay.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Forward-declare cpp-httplib's types so this header (included by EditorLayer)
// never pulls in <winsock2.h>. The full types are only needed in McpServer.cpp.
namespace httplib
{
    class Server;
    struct Request;
    struct Response;
} // namespace httplib

namespace OloEngine
{
    // The editor's undo/redo stack (OloEditor/src/UndoRedo/EditorCommand.h). Only
    // forward-declared here: EditorMcpContext exposes a pointer to it so consented
    // write tools (issue #306) can route their mutation through a single
    // undoable command, without this header pulling in the editor command classes.
    class CommandHistory;
} // namespace OloEngine

namespace OloEngine::MCP
{
    using Json = nlohmann::json;

    // Default localhost port the MCP server binds to. Configurable in the panel.
    inline constexpr u16 DefaultPort = 7345;

    // JSON-RPC error code for a request abandoned via `notifications/cancelled`
    // (issue #357). MCP does not reserve a code; -32800 is the
    // LSP-established convention for "request cancelled" in the
    // implementation-defined range. Per spec the server SHOULD NOT respond to a
    // cancelled request at all — the SSE transport suppresses the response
    // frame; this code is what the plain-JSON path (which must return SOME
    // body) carries, and clients ignore any response to a cancelled request.
    inline constexpr int kRequestCancelledCode = -32800;

    // Standard base64 (RFC 4648, with padding). Shared by the capture tools'
    // inline `image` content blocks (McpTools*.cpp) and resources/read's binary
    // `blob` contents variant (issue #673) — which is why it lives here
    // rather than in the editor-internal McpToolsCommon.h.
    inline std::string Base64Encode(std::span<const u8> data)
    {
        static constexpr char kTable[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve(((data.size() + 2) / 3) * 4);
        std::size_t i = 0;
        for (; i + 3 <= data.size(); i += 3)
        {
            const u32 n = (static_cast<u32>(data[i]) << 16) | (static_cast<u32>(data[i + 1]) << 8) | data[i + 2];
            out.push_back(kTable[(n >> 18) & 0x3F]);
            out.push_back(kTable[(n >> 12) & 0x3F]);
            out.push_back(kTable[(n >> 6) & 0x3F]);
            out.push_back(kTable[n & 0x3F]);
        }
        if (const std::size_t rem = data.size() - i; rem > 0)
        {
            u32 n = static_cast<u32>(data[i]) << 16;
            if (rem == 2)
                n |= static_cast<u32>(data[i + 1]) << 8;
            out.push_back(kTable[(n >> 18) & 0x3F]);
            out.push_back(kTable[(n >> 12) & 0x3F]);
            out.push_back(rem == 2 ? kTable[(n >> 6) & 0x3F] : '=');
            out.push_back('=');
        }
        return out;
    }

    // How a project-mutating (ToolDef::ProjectWrite) tool call is authorized at
    // dispatch (issue #306). Supersedes the old binary "Allow writes" gate,
    // which maps onto the two extremes (Disabled / AllowSession); the middle mode
    // adds the per-action consent DIALOG. OFF by default and never persisted, so
    // every editor launch starts read-only and the human opts in for the session.
    enum class WriteConsentMode : u8
    {
        Disabled = 0,     // writes refused outright (default) — the read-only posture.
        Prompt = 1,       // each write pops a consent dialog the human approves/denies.
        AllowSession = 2, // writes auto-approved for the rest of the session (no prompt).
    };

    // The resolution of one consent prompt. Pending until the human (or a mode
    // change / server shutdown) resolves it. Approve/Deny/ApproveAll are the three
    // buttons the panel offers; Timeout is set internally when no answer arrives.
    enum class ConsentDecision : u8
    {
        Pending = 0,
        Approve = 1,
        Deny = 2,
        ApproveAll = 3, // approve THIS one and flip the session to AllowSession.
        Timeout = 4,
        Cancel = 5, // a notifications/cancelled reached the call while it was parked on the modal.
    };

    // ---- the command types, now owned by the automation layer (#1123) -------
    //
    // `ToolResult`, `ToolDef` and `ToolHandler` used to be declared here, next to
    // the JSON-RPC dispatch loop that was their only caller. They moved to
    // OloEditor/src/Automation/, where a command exists on its own and the MCP
    // server is one adapter over the registry that holds them.
    //
    // These are aliases, not new spellings: `ToolDef` is the same declaration with
    // the same field names, and the ONLY signature change is that a handler now
    // takes `IAutomationHost&` instead of `McpServer&`. That is the extraction.
    using ToolResult = Automation::AutomationResult;
    using ToolDef = Automation::AutomationCommand;
    using ToolHandler = Automation::AutomationHandler;
    using Automation::AutomationRegistry;
    using Automation::IAutomationHost;

    class McpServer;

    // ---- outbound MCP client (issue #673; see McpClient.h) --------------

    class IMcpClientTransport;

    // Creates the byte transport for one outbound connection: spawn `command`,
    // deliver each incoming NDJSON line via `onLine`, signal `onClosed` exactly
    // once when the stream ends. Returns nullptr with `outError` set on failure.
    // The production factory is MakeStdioTransportFactory() (McpClient.h);
    // tests substitute in-memory fakes.
    using McpClientTransportFactory = std::function<std::unique_ptr<IMcpClientTransport>(
        const std::string& command, std::function<void(std::string line)> onLine,
        std::function<void()> onClosed, std::string& outError)>;

    // Configuration for one outbound stdio connection.
    struct McpClientConfig
    {
        std::string Alias;   // must satisfy McpServer::IsValidClientAlias
        std::string Command; // full child-process command line
        std::chrono::milliseconds HandshakeTimeout{ 10000 };
        // Per bridged tools/call wait. Deliberately finite: a hung child must
        // never pin an httplib worker forever (the MarshalRead-timeout lesson).
        std::chrono::milliseconds CallTimeout{ 30000 };
        // How long the era probe (`server/discover`) waits before concluding the
        // child is a LEGACY handshake-era server (issue #777). Deliberately much
        // shorter than HandshakeTimeout and clamped to it: the spec's stdio
        // backward-compatibility rule says a probe that "times out" identifies a
        // legacy server, and a well-behaved legacy child answers instantly with
        // -32601 — so this budget is only ever spent on a child that silently
        // swallows unknown methods, and every legacy connect would otherwise pay
        // the full handshake timeout before falling back.
        std::chrono::milliseconds DiscoverProbeTimeout{ 3000 };
    };

    // Which protocol era a bridged child speaks (issue #777). "Modern" is the
    // 2026-07-28 stateless core — no handshake, per-request `_meta`; "Legacy" is
    // 2025-11-25 and earlier — `initialize` + `notifications/initialized`.
    enum class McpProtocolEra : u8
    {
        Legacy = 0,
        Modern,
    };

    // Panel-facing snapshot of one connection.
    struct McpClientStatus
    {
        std::string Alias;
        std::string Command;
        bool Connected = false;
        sizet ToolCount = 0;
        // The era + revision this connection actually negotiated (issue #777), so
        // an operator can see at a glance why a child behaves the way it does.
        McpProtocolEra Era = McpProtocolEra::Legacy;
        std::string ProtocolVersion;
    };

    class McpClientConnection;

    enum class CameraPoseTransition : u8
    {
        Cut,
        Continuous
    };

    // Snapshot of the editor camera's full pose, returned by GetCameraPose and
    // accepted by RestoreCameraPose. Angles are radians (EditorCamera's units);
    // FOV is vertical degrees. Distance 0 means a collapsed orbit (free pose).
    struct McpCameraPose
    {
        glm::vec3 Position{ 0.0f };
        glm::vec3 FocalPoint{ 0.0f };
        glm::vec3 Forward{ 0.0f, 0.0f, -1.0f };
        f32 Distance = 0.0f;
        f32 YawRadians = 0.0f;
        f32 PitchRadians = 0.0f;
        f32 FovDegrees = 45.0f;
        f32 NearClip = 0.1f;
        f32 FarClip = 1000.0f;
        u32 ViewportWidth = 0;
        u32 ViewportHeight = 0;
    };

    // What the last rendered viewport frame drew. The camera and the scene can change
    // between that frame and its readback, so neither says what the pixels show.
    struct McpRenderedView
    {
        bool EditorCamera = false; // false: a runtime camera drew it (Play), Pose is unset
        McpCameraPose Pose;
        bool HasScene = false;
        WeakRef<Scene> SceneDrawn;
        u64 Frames = 0;          // rendered in a row that drew this same view on one temporal history
        u64 Rendered = 0;        // rendered so far, whatever they drew
        bool HistoryCut = false; // set by the host when a camera cut or a resize ends that history after this frame
    };

    // One capture tool's hold on the user's view: what to put back when it lets go.
    struct McpViewBorrow
    {
        std::optional<McpCameraPose> Camera;
        std::optional<glm::uvec2> Viewport; // the size override, 0x0: none
    };

    // The holds in force, oldest first (McpEditorViewSnapshot.h). Weak, so one whose
    // tool never got to let go does not count. Main thread only.
    struct McpViewBorrows
    {
        std::vector<std::weak_ptr<McpViewBorrow>> Active;
    };

    // Outcome of a consented script reload (issue #306), returned by
    // EditorMcpContext::ReloadScriptAssembly. `Available` is false when C# scripting
    // is not compiled into this build or the engine has no core assembly loaded — the
    // tool then reports that honestly instead of pretending it reloaded. `Ok` is true
    // only when the reload actually ran; `ScriptClassCount` is how many entity-script
    // classes are registered afterwards (a non-zero signal the app assembly loaded).
    struct McpScriptReloadResult
    {
        bool Available = false;
        bool Ok = false;
        std::string Language = "csharp";
        u32 ScriptClassCount = 0;
        std::string Message;
    };

    // Outcome of a consented scene switch (issue #316), returned by
    // EditorMcpContext::OpenSceneFromMcp. `Available` is false in a host that owns
    // no editor (the headless attach / dispatch tests) — the tool then reports that
    // honestly. `Ok` is true only when the scene actually loaded; on failure
    // `Message` explains why (bad extension, not found, deserialize failed). `Path`
    // is the resolved scene path, `SceneName` / `EntityCount` describe the scene now
    // active. The load bypasses the editor's auto-save recovery modal (an agent
    // can't click it) and loads the requested file directly.
    // What a scene-load wait reads (#1591); see EditorMcpContext::GetSceneLoadState.
    struct McpSceneLoadState
    {
        u64 FramesSinceOpen = 0;
        u32 GroomsAwaitingBuild = 0;
        // Counts the scenes the editor installed, so a wait can tell the scene it
        // opened from one that replaced it.
        u64 Installation = 0;
    };

    // The error a main-thread read throws when the main thread did not take it
    // in time. A scene-load wait catches it by TYPE and counts it as a long
    // frame, not a failure; the Python drivers (scripts/perf/editor_mcp.py)
    // match the text, so the text is a contract too.
    inline constexpr std::string_view kMainThreadTimeoutMessage =
        "Timed out waiting for the editor main thread (is the editor responsive?)";
    class McpMainThreadTimeout : public std::runtime_error
    {
      public:
        McpMainThreadTimeout()
            : std::runtime_error(std::string(kMainThreadTimeoutMessage))
        {
        }
    };

    struct McpSceneOpenResult
    {
        bool Available = false;
        bool Ok = false;
        std::string Path;
        std::string SceneName;
        u32 EntityCount = 0;
        // The rendering path the opened scene selected (issue #1601): opening a
        // scene publishes its authored path, replacing whatever was active.
        // Empty when the load failed.
        std::string RenderingPath;
        std::string Message;
    };

    // Outcome of a consented play-mode toggle (issue #316), returned by
    // EditorMcpContext::SetScenePlayState. `Available` is false in a host with no
    // editor. `Ok` is true when the editor is in the requested mode afterwards;
    // `Changed` is true only when this call actually transitioned (entering Play can
    // fail — e.g. no primary camera — leaving the editor in Edit with Ok:false).
    // `Playing` / `Simulating` identify the resulting runtime mode; `Mode` is the
    // corresponding stable token ("edit", "play", or "simulate"). `SceneName`
    // is the active scene.
    struct McpScenePlayResult
    {
        bool Available = false;
        bool Ok = false;
        bool Playing = false;
        bool Simulating = false;
        bool Changed = false;
        std::string Mode = "edit";
        std::string SceneName;
        std::string Message;
    };

    // ---- Editor command registry (issue #1131) -----------------------------
    // Outcomes of the toolbar/menu actions that had no automation hook before
    // #1131: pause/resume and single-step of a running Play/Simulate session,
    // the gizmo mode, and the Build > Build Shader Pack menu item. Same shape
    // discipline as McpScenePlayResult: `Available` false in a host with no
    // editor, `Ok` for whether the action applied, `Changed` for whether the
    // call altered anything, `Message` always filled in.
    struct McpEditorPauseResult
    {
        bool Available = false;
        bool Ok = false;
        bool Changed = false;
        bool Paused = false;
        std::string Mode = "edit"; // "edit" | "play" | "simulate"
        std::string SceneName;
        std::string Message;
    };

    struct McpEditorStepResult
    {
        bool Available = false;
        bool Ok = false;
        bool Paused = false;
        int FramesRequested = 0;
        std::string Mode = "edit";
        std::string SceneName;
        std::string Message;
    };

    struct McpEditorGizmoResult
    {
        bool Available = false;
        bool Ok = false;
        bool Changed = false;
        std::string Mode; // "none" | "translate" | "rotate" | "scale" (see McpEditorActions.h)
        std::string Message;
    };

    struct McpEditorShaderPackResult
    {
        bool Available = false;
        bool Ok = false;
        std::string OutputPath; // as the editor spells it (relative to its working directory)
        std::string Message;
    };

    // Outcome of a consented editor-selection write (issue #607), returned by
    // EditorMcpContext::SelectEntityInEditor. `Available` is false in a host with
    // no editor (headless attach / dispatch tests). `Ok` is true when the
    // requested transition applied (a bad uuid leaves the CURRENT selection
    // untouched and reports Ok:false rather than blanking it). `Selected` /
    // `EntityId` / `EntityName` describe the resulting selection state
    // afterwards (Selected:false, EntityId:0 after a clear or a failed lookup) —
    // always read back from the live panel selection, never tracked separately,
    // so a success and a failure path can't disagree about what's selected.
    // `Changed` is true only when this call actually moved the selection (an
    // already-selected entity, or an already-empty selection being cleared
    // again, reports Changed:false) — the tool is idempotentHint:true, and this
    // is how a caller tells "already there" apart from "just moved".
    struct McpSelectEntityResult
    {
        bool Available = false;
        bool Ok = false;
        bool Changed = false;
        bool Selected = false;
        u64 EntityId = 0;
        std::string EntityName;
        std::string Message;
    };

    // ---- Synthetic input injection (olo_input_inject, issue #607) --------------
    // The editor is normally NOT the foreground window when an agent drives it, so
    // OS-level injection (SendInput / SetCursorPos) is both useless and dangerous —
    // it would land in whatever window IS focused. Instead the editor feeds these
    // events into its OWN input stream (the ImGui GLFW backend callbacks, which fan
    // out to both ImGuiIO and the engine's chained Event dispatch). The tool layer
    // builds a frame-quantized plan; the editor drains one frame of it per tick.

    // One primitive synthetic event.
    struct McpInputEvent
    {
        enum class Kind
        {
            MousePos,         // move the cursor to (X, Y) — ABSOLUTE, plan-scoped
            MouseDelta,       // displace the synthetic cursor by (X, Y) — RELATIVE, persistent
            MouseOffsetReset, // zero the accumulated relative displacement
            MouseButton,      // press/release mouse button `Code`
            Key,              // press/release GLFW key `Code`
            Char,             // type unicode codepoint `Code`
            MouseWheel        // scroll by (X, Y) wheel notches, GLFW convention (+Y = up / away)
        };

        Kind Type = Kind::MousePos;
        // MousePos: OS window CLIENT coordinates, logical pixels, origin top-left —
        // exactly what GLFW's cursor-pos callback receives.
        // MouseDelta: a DISPLACEMENT in the same units, accumulated into
        // SyntheticInput's persistent cursor offset (issue #607; see the
        // "mouseDelta" section of McpInputInject.h for why relative injection
        // cannot be expressed as a sequence of absolute positions).
        // MouseWheel: the scroll offsets GLFW's scroll callback carries.
        f32 X = 0.0f;
        f32 Y = 0.0f;
        // MouseButton: GLFW mouse-button index. Key: GLFW key code (== OloEngine
        // KeyCode). Char: unicode codepoint.
        i32 Code = 0;
        // MouseButton / Key only: true = press, false = release.
        bool Down = false;
        // MousePos only: the ImGui viewport (ImGuiID) the point lies in when it is a
        // panel floating in its own OS window; 0 = the main window. X/Y stay relative
        // to the MAIN window's client origin either way.
        u32 Viewport = 0;
    };

    // A frame-quantized injection plan. `Frames[i]` is applied at the start of the
    // i-th editor frame after the plan is accepted — one frame per element, never
    // several in one tick. This is load-bearing, not conservatism: ImGui only sees
    // a click if the button is DOWN for at least one full frame (a same-frame
    // press+release never fires IsItemClicked), and the editor's viewport picking is
    // two frames behind the cursor (async PBO readback), so a click must trail the
    // move by several frames to hit the entity the agent aimed at.
    struct McpInputPlan
    {
        std::vector<std::vector<McpInputEvent>> Frames;
    };

    // Outcome of accepting a plan (returned by EditorMcpContext::InjectInput).
    // `Available` is false in a host with no editor window — the tool then reports
    // that honestly instead of pretending it injected.
    struct McpInputInjectResult
    {
        bool Available = false;
        bool Ok = false;
        u64 BaseFrame = 0;  // editor frame index when the plan was accepted
        u32 FrameCount = 0; // frames the plan spans (drains over BaseFrame+1 .. +FrameCount)
        std::string Message;
    };

    // Viewport / window geometry the tool layer needs to turn viewport-relative
    // coordinates into the window-client coordinates the injected events carry.
    // All lengths are LOGICAL pixels except where noted.
    struct McpInputViewportInfo
    {
        bool Available = false;
        // Viewport panel content-area origin, in ImGui screen coordinates.
        f32 PanelX = 0.0f;
        f32 PanelY = 0.0f;
        // The OS window's client-area origin, in the SAME ImGui screen coordinates.
        // With multi-viewport enabled ImGui screen coords are desktop coords, so this
        // is the window position; without it, (0, 0).
        f32 WindowX = 0.0f;
        f32 WindowY = 0.0f;
        // The viewport's logical render size (EditorLayer::m_ViewportSize) and the DPI
        // factor between it and the captured framebuffer. The framebuffer olo_screenshot
        // reads back is LogicalWidth*DpiScale x LogicalHeight*DpiScale physical pixels.
        f32 LogicalWidth = 0.0f;
        f32 LogicalHeight = 0.0f;
        f32 DpiScale = 1.0f;
        // The extent `space:"window"` coordinates are valid in: the ImGui MAIN
        // VIEWPORT, i.e. the dockspace every docked panel is laid out in, in the same
        // window-client units the injected events carry. On Windows those are
        // physical pixels (GLFW makes the process per-monitor DPI aware), so on a
        // 150% display a 1280x720 window request is a 1920x1080 extent (issue #607).
        u32 WindowWidth = 0;
        u32 WindowHeight = 0;
        // Diagnostics reported alongside the extent so a coordinate mismatch can be
        // read rather than guessed: the OS framebuffer size and ImGui's
        // DisplayFramebufferScale (1.0 on Windows, 2.0 on a Retina-style platform).
        u32 FramebufferWidth = 0;
        u32 FramebufferHeight = 0;
        f32 FramebufferScaleX = 1.0f;
        f32 FramebufferScaleY = 1.0f;
    };

    // One top-level ImGui window, as the `space:"panel"` coordinate space sees it
    // (olo_input_inject, issue #607). Rect in ImGui screen coordinates (the same
    // space McpInputViewportInfo::PanelX/WindowX use).
    struct McpInputPanelWindow
    {
        // The full ImGui window name, including any "##id" / "###id" suffix.
        std::string Name;
        f32 X = 0.0f;
        f32 Y = 0.0f;
        f32 Width = 0.0f;
        f32 Height = 0.0f;
        bool Active = false;         // submitted (Begin) on the last frame
        bool Hidden = false;         // e.g. a docked tab behind another tab
        bool OnMainViewport = false; // false when dragged out into its own OS window
        u32 ViewportId = 0;          // the ImGui viewport it is drawn in (ImGuiID)
    };

    // Post-injection observation: what the editor looks like once the plan drained.
    // Lets olo_input_inject report the state change a click caused (the whole point
    // of the tool) without a second round-trip.
    struct McpInputStateSnapshot
    {
        bool Available = false;
        bool Pending = false;     // plan frames still queued (the caller gave up waiting)
        u64 SelectedEntityId = 0; // 0 = nothing selected
        std::string SelectedEntityName;
        u64 HoveredEntityId = 0;
        std::string HoveredEntityName;
        bool ViewportHovered = false;
        // Cursor position ImGui currently believes in, in window-client logical pixels.
        f32 MouseX = 0.0f;
        f32 MouseY = 0.0f;
        // The accumulated RELATIVE displacement the "mouseDelta" action has applied to
        // SyntheticInput's persistent cursor offset (issue #607), in the same units.
        // Unlike the absolute override this survives the plan draining, so it is
        // reported back on every call: it is the one piece of injection state an agent
        // can leave behind, and a drifting value is how you notice you did.
        f32 MouseOffsetX = 0.0f;
        f32 MouseOffsetY = 0.0f;
        // Where the LAST injected cursor position actually landed in ImGui (issue
        // #854), in window-client logical pixels, alongside the position that was
        // asked for. Sampled by the editor on the frame after the event was fed to
        // the backend — i.e. once ImGui's NewFrame has applied its event queue —
        // rather than read out of `MouseX` after the plan, because by then the
        // backend may legitimately have moved the cursor back to the hardware one.
        //
        // This exists because "the injected position was silently discarded" used to
        // be indistinguishable from "the click landed and the UI ignored it": the
        // GLFW backend re-injects the HARDWARE position after ours whenever the
        // window is focused and the physical mouse is not over it, which is the
        // normal state for an agent-driven session. The tool compares these two and
        // refuses to report ok when they disagree.
        bool CursorLandingValid = false;
        f32 CursorAskedX = 0.0f;
        f32 CursorAskedY = 0.0f;
        f32 CursorLandedX = 0.0f;
        f32 CursorLandedY = 0.0f;

        // What ImGui itself thinks is under the cursor / holding input RIGHT NOW
        // (issue #921). `landed` above only proves the cursor POSITION took; it says
        // nothing about whether ImGui's hit-test then routed that position to a
        // widget. Without this, "the click landed and the widget ignored it" and
        // "ImGui never resolved a hover at that point at all" were indistinguishable
        // from the tool's reply alone — exactly the silent-failure shape this issue
        // is about. Read directly off ImGui's internal state (g.HoveredWindow /
        // g.HoveredId / g.ActiveId), which is why this needs no plumbing of its own:
        // it is always live, not something only a mouse action populates.
        std::string HoveredWindowName; // empty = ImGui has no hovered window this frame
        u32 HoveredId = 0;             // ImGui item id under the cursor, 0 = none
        u32 ActiveId = 0;              // ImGui item id currently holding the mouse, 0 = none
    };

    // Editor liveness + window state (issue #607) — the answer to "is the editor
    // actually running frames?", which nothing in the MCP surface used to expose.
    //
    // The motivating bug: while the window is ICONIFIED, Application::Run skips its
    // whole `if (!m_Minimized)` block, so EditorLayer::OnUpdate never runs. The frame
    // counter stops, DrainMcpInputQueue never drains an injected plan (every
    // olo_input_inject then reports "still in flight (N frame(s) left)" forever), and
    // every capture keeps returning the last frame drawn before the minimize — with
    // HTTP 200 and no clue. MarshalRead itself keeps working, because game-thread
    // tasks are pumped BEFORE that guard; that is precisely why every read tool
    // answers normally and the failure reads as a renderer or camera bug. Diagnosing
    // it the first time took an out-of-band IsIconic() P/Invoke and a CPU-time delta.
    //
    // MsSinceLastFrame is what makes this a ONE-CALL question: a frame index alone
    // needs two samples to tell "stalled" from "slow", whereas a wall-clock gap since
    // the last completed frame answers it outright.
    struct McpEditorLiveness
    {
        bool Available = false;
        u64 FrameIndex = 0;         // monotonic; only advances while OnUpdate runs
        f64 MsSinceLastFrame = 0.0; // wall clock since the last completed editor frame
        bool Iconified = false;     // window minimized => the update/render loop is parked
        bool Focused = false;       // OS keyboard focus (injection does NOT require it)
        bool Visible = true;
        bool CaptureUnready = false; // throttle-skipped, or mid viewport-resize transient
    };

    // olo_asset_open (issue #607): open a file in its editor panel through the SAME
    // dispatch the Content Browser's double-click uses (EditorLayer::OpenAssetInEditor).
    struct McpAssetOpenRequest
    {
        u64 Handle = 0;   // non-zero: resolve through the asset registry
        std::string Path; // otherwise: relative to the asset directory, or absolute
        // The target panel (or the scene) has unsaved changes. The Content Browser
        // asks with a native modal an agent cannot answer; false refuses, true discards.
        bool DiscardUnsaved = false;
    };

    struct McpAssetOpenResult
    {
        bool Available = false;
        bool Ok = false; // the dispatch ran; whether the file LOADED is McpAssetEditorState
        std::string ResolvedPath;
        u64 Handle = 0;
        std::string FileType; // the Content Browser's ContentFileType, as text
        std::string Panel;    // olo_editor_panel_list name, or "scene"
        std::string Message;
        u64 BaseFrame = 0;
    };

    // The target panel's own readback, taken after its deferred load had frames to run.
    struct McpAssetEditorState
    {
        bool PanelOpen = false;
        std::string LoadedPath; // what the panel reports as loaded ("" = nothing)
        bool Matches = false;   // LoadedPath is the requested file (filesystem-equivalent)
    };

    struct McpEditorPanelState
    {
        std::string Name;
        std::string Title;
        bool Open = false;
    };

    struct McpEditorPanelSetResult
    {
        bool Available = false;
        bool Ok = false;
        bool Changed = false;
        McpEditorPanelState Panel;
        std::string Message;
    };

    struct McpEditorDebugDrawState
    {
        bool All = true;
        bool Grid = true;
        bool PhysicsColliders = false;
        bool LightGizmos = true;
        bool WorldAxis = true;
        bool CameraFrustums = true;
        bool BoundingBoxes = false;
        bool SelectionOutline = true;
        bool ComponentGizmos = true;

        bool operator==(const McpEditorDebugDrawState&) const = default;
    };

    struct McpEditorDebugDrawSetResult
    {
        bool Available = false;
        bool Ok = false;
        bool Changed = false;
        std::string Category;
        bool Enabled = false;
        McpEditorDebugDrawState State;
        std::string Message;
    };

    // Editor state the main-marshaled tools read. EditorLayer fills these in; the
    // std::function bodies are ONLY safe to call on the main (game) thread, i.e.
    // from inside a MarshalRead() job.
    struct EditorMcpContext
    {
        std::function<Ref<Scene>()> GetActiveScene;
        std::function<bool()> IsPlaying;
        // Capture the editor viewport framebuffer as PNG bytes, downscaled so the
        // long edge is at most maxWidth (<=0 = native). `region` reads back only a
        // sub-rect (top-left origin) so it can come back at 1:1 — a default-
        // constructed region means the whole viewport. ONLY safe on the main
        // thread (does GL readback), so call it from inside a MarshalRead job.
        // Returns empty bytes on failure (including an out-of-bounds region).
        std::function<std::vector<u8>(int maxWidth, McpCaptureRegion region)> CaptureViewportPng;

        // ---- Tier-0 camera / viewport control (issue #316) -----------------
        // All main-thread-only, like the readers above. These mutate editor-only
        // inspection state (never the project): the EditorCamera pose and the
        // viewport's capture-size override.

        std::function<McpCameraPose()> GetCameraPose;
        // Pose the camera at an explicit eye position looking along yaw/pitch
        // (radians); fovDegrees <= 0 keeps the current FOV. Collapses the orbit
        // (EditorCamera::SetPose) so the pose renders exactly as requested.
        std::function<void(const glm::vec3& eye, f32 yawRadians, f32 pitchRadians, f32 fovDegrees, CameraPoseTransition transition)> SetCameraPose;
        // Orbit-frame the camera around `target` (EditorCamera::Focus).
        std::function<void(const glm::vec3& target, f32 yawRadians, f32 pitchRadians, f32 distance)> OrbitCamera;
        // Restore a previously captured pose (focal point / distance / angles /
        // FOV) — the save/restore half of multi-angle screenshot capture.
        std::function<void(const McpCameraPose& pose)> RestoreCameraPose;
        // Orbit-frame the camera on the entity with this UUID so it fills the
        // view. Returns false when the entity doesn't exist in the active scene.
        std::function<bool(u64 entityUuid)> FrameEntity;
        // Override the viewport's logical size (deterministic capture
        // resolution); width/height 0 clears the override and returns the
        // viewport to the ImGui panel size.
        std::function<void(u32 width, u32 height)> SetViewportSizeOverride;
        // The override in force, 0x0 when there is none, so a tool that borrows
        // the viewport can put back what it found.
        std::function<glm::uvec2()> GetViewportSizeOverride;
        // See McpViewBorrows.
        std::shared_ptr<McpViewBorrows> ViewBorrows = std::make_shared<McpViewBorrows>();
        // Expires with this context. The functions here capture the editor, so a
        // main-thread job that can outlive the server (a cleanup queued by a
        // cancelled call) checks it before it calls a copy of one.
        std::shared_ptr<const bool> Alive = std::make_shared<const bool>(true);
        // Monotonic editor frame counter + whether the framebuffer is currently
        // NOT capture-ready: the last frame skipped scene rendering (frame-budget
        // throttle), or a viewport resize happened within the last few frames
        // (resized render-graph framebuffers render black for a couple of frames).
        // Together these let a tool wait until a camera change has actually been
        // rendered before capturing.
        std::function<u64()> GetFrameIndex;
        std::function<bool()> IsCaptureUnready;

        // See McpRenderedView. A tool that must know whose view it reads back
        // refuses without it.
        std::function<McpRenderedView()> GetRenderedView;

        // Everything the two hooks above report, PLUS the window state and the
        // wall-clock gap since the last completed frame (issue #607) — see
        // McpEditorLiveness for why an iconified editor is a silent-wrong-answer
        // generator and why one call has to be able to say so. Null in a headless
        // host; tools then fall back to GetFrameIndex/IsCaptureUnready and simply
        // report nothing about liveness rather than guessing.
        std::function<McpEditorLiveness()> GetEditorLiveness;

        // The active scene's load (#1591): frames rendered since the editor
        // installed it, and the bound coats the groom pass has not built yet.
        // An opened scene builds its coats over its first frames, a few a
        // frame, and draws none of them until built, so a tool that captures
        // after an open waits for both. Main-thread only. Null in a headless
        // host, which has no scene load to wait for.
        std::function<McpSceneLoadState()> GetSceneLoadState;

        // Editor-only UI/viewport state. Both setters are session mutations and
        // are therefore exposed through ProjectWrite tools; the callbacks are
        // main-thread-only like the camera and selection hooks above.
        std::function<std::vector<McpEditorPanelState>()> GetEditorPanels;
        std::function<McpEditorPanelSetResult(const std::string& panel, bool open)> SetEditorPanel;
        std::function<McpEditorDebugDrawState()> GetEditorDebugDrawState;
        std::function<McpEditorDebugDrawSetResult(const std::string& category, bool enabled)> SetEditorDebugDraw;
        // Submit/poll the editor's asynchronous TerrainGPUPicker. `submit` is
        // true once, then false while the MCP worker waits for matching RayId.
        std::function<TerrainPick::Snapshot(const TerrainPick::Request& request, bool submit)> TerrainPick;
        // Resolve a TOP-LEFT normalized viewport coordinate to a world ray through
        // the camera that drew the viewport (olo_rt_trace_ray / olo_terrain_pick,
        // #607). Main-thread only. An empty Ray carries the reason in Error —
        // e.g. Play mode, where the viewport shows the runtime camera.
        std::function<ViewportRay::CameraRayResolution(const glm::vec2& normalizedTopLeft)> ResolveViewportRay;
        std::function<LightmapBake::Snapshot(const LightmapBake::Request& request, bool start)> LightmapBake;

        // ---- Consented, undoable project writes (issue #306) ------------
        // The editor's undo/redo stack, so a write tool can apply its mutation as a
        // single undoable command (a Ctrl-Z). Main-thread-only, like the readers
        // above — call it from inside a MarshalRead job, alongside GetActiveScene.
        // Null in a build that does not back the server with an editor (the dispatch
        // tests), and gated at dispatch by the "Allow writes" session toggle.
        std::function<CommandHistory*()> GetCommandHistory;

        // Nonmodal authored-document lifecycle. Call only inside a marshaled
        // main-thread job; writes also require the Edit-only command history.
        Automation::SceneDocumentAccess SceneDocument;
        // Main-thread acquisition pins the project until the worker releases the
        // lease. The editor calls cancelAndWait on detach before GPU teardown.
        std::function<std::shared_ptr<void>(std::function<void()> cancelAndWait)> AcquireAssetPackBuildLease;
        // Clear editor-held handles before structural undo/redo destroys entities.
        std::function<void()> InvalidateEntityReferences;

        // Reload the C# script assembly — the editor's Script ▸ Reload assembly
        // (Ctrl+R) path, ScriptEngine::ReloadAssembly(), so an agent can iterate on
        // C# scripts over MCP without restarting the editor. Like GetCommandHistory
        // this is a consented project-write tool: gated at dispatch by "Allow writes"
        // (reloading runs the user's freshly-built assembly code). Main-thread-only
        // (touches the Mono domain), so call it from inside a MarshalRead job. Null in
        // a headless host that owns no script engine — the tool then reports "not
        // available".
        std::function<McpScriptReloadResult()> ReloadScriptAssembly;

        // Open / switch the active scene — the consented-write scene switch
        // (issue #316). Loads the scene at `path` (resolved against the
        // project asset directory when relative) directly, the same install path
        // as the editor's Open Scene menu but WITHOUT the auto-save recovery modal
        // (a remote agent can't click it) and without the file dialog. Stops Play
        // mode first if running. Main-thread-only (touches the EnTT registry /
        // renderer settings), so the server calls it from a MarshalRead job. Like
        // GetCommandHistory this is a consented project-write tool. Null in a
        // headless host that owns no editor scene — the tool then reports "not
        // available".
        std::function<McpSceneOpenResult(const std::string& path)> OpenSceneFromMcp;

        // Toggle Play mode — the consented-write, fully-reversible play/stop switch
        // (issue #316). `play` true enters Play (OnScenePlay: copies the
        // scene + starts the runtime), false stops it (OnSceneStop: restores the
        // authored scene). Idempotent — a redundant call is a no-op reported as
        // Changed:false. Main-thread-only (mutates scene state / runs runtime
        // start-stop), so the server calls it from a MarshalRead job. A consented
        // project-write tool (entering Play executes the user's game scripts). Null
        // in a headless host with no editor.
        std::function<McpScenePlayResult(bool play)> SetScenePlayState;

        // Enter Simulate mode — the physics/runtime-with-editor-camera sibling of
        // Play. Idempotent when already simulating; when called from Play the
        // editor follows its normal toolbar path (stop Play, then simulate).
        // Main-thread-only and consent-gated by olo_scene_simulate.
        std::function<McpScenePlayResult()> SetSceneSimulateState;

        // ---- Editor command registry (issue #1131) --------------------------
        // The toolbar and menu actions that were reachable only by a mouse before
        // #1131. Each is the SAME code path the button or menu item runs, so the
        // registry command and the click cannot drift. All main-thread-only
        // (scene state, editor members), so a handler calls them from a
        // MarshalRead job. Null in a headless host; the command then reports "not
        // available" through IsAvailable.
        //
        // Pause / resume the running Play or Simulate session (the toolbar pause
        // button). Idempotent; Ok:false with a message in Edit mode, where there
        // is nothing to pause.
        std::function<McpEditorPauseResult(bool paused)> SetScenePauseState;
        // Advance a PAUSED session by `frames` frames (the toolbar step button).
        // Ok:false when not paused or in Edit mode. `frames` is 1..60.
        std::function<McpEditorStepResult(int frames)> StepScene;
        // Set the viewport gizmo mode (the Q/W/E/R shortcuts): "none",
        // "translate", "rotate" or "scale". Session UI state, not project data.
        std::function<McpEditorGizmoResult(const std::string& mode)> SetGizmoMode;
        // Build > Build Shader Pack: write assets/ShaderPack.osp from the live
        // shader libraries. Synchronous; Ok mirrors the menu item's log outcome.
        std::function<McpEditorShaderPackResult()> BuildShaderPack;

        // Select / clear the Scene Hierarchy panel's selection — the "make the
        // Properties inspector draw entity X" write (issue #607). `clear` true
        // deselects (entityUuid ignored); otherwise `entityUuid` is resolved in
        // the active scene and becomes the SceneHierarchyPanel selection. An
        // unresolvable uuid leaves the CURRENT selection untouched and reports
        // Ok:false (never silently blanks it). Deliberately NOT routed through
        // CommandHistory/undo — selection isn't project data, so there is
        // nothing to undo (mirrors the renderer-settings restore-prior-value
        // framing rather than a ComponentChangeCommand). Main-thread-only
        // (EnTT registry + ImGui panel state), so the server calls it from a
        // MarshalRead job. Like GetCommandHistory this is a consented
        // project-write tool, gated at dispatch by "Allow writes". Null in a
        // headless host that owns no SceneHierarchyPanel — the tool then
        // reports "not available".
        std::function<McpSelectEntityResult(u64 entityUuid, bool clear)> SelectEntityInEditor;

        // ---- Synthetic input injection (olo_input_inject, issue #607) ----------
        // Report the viewport / window geometry the tool needs to resolve
        // viewport-relative coordinates, accept a frame-quantized input plan (queued;
        // drained one frame per editor tick), and read back what the editor looks like
        // afterwards. All three are main-thread-only (ImGui / GLFW / EnTT), so the
        // server calls them from a MarshalRead job. Injection is a consented PROJECT
        // WRITE — a synthetic click can move a gizmo and a synthetic key can delete an
        // entity — so olo_input_inject is ProjectWrite and gated by "Allow writes".
        // Null in a headless host with no editor window; the tool then reports that
        // input injection is unavailable rather than crashing.
        std::function<McpInputViewportInfo()> GetInputViewportInfo;
        std::function<McpInputInjectResult(const McpInputPlan& plan)> InjectInput;
        std::function<McpInputStateSnapshot()> GetInputState;
        // Every top-level ImGui window with its rect, for `space:"panel"`. Main thread.
        std::function<std::vector<McpInputPanelWindow>()> GetInputPanelWindows;

        // ---- olo_asset_open (issue #607) -----------------------------------------
        // Dispatch through the Content Browser's double-click route, then read the
        // target panel back once its deferred load has had frames to run. Both
        // main-thread only.
        std::function<McpAssetOpenResult(const McpAssetOpenRequest& request)> OpenAsset;
        std::function<McpAssetEditorState(const McpAssetOpenResult& opened)> GetAssetEditorState;
    };

    // An MCP resource: a passive, addressable blob (vs. an active tool). The reader
    // returns the resource's text; it may marshal/throw exactly like a tool handler.
    using ResourceReader = std::function<std::string(McpServer& server)>;
    // Binary sibling of ResourceReader (issue #673, resource links): returns
    // raw bytes that resources/read emits as the spec's base64 `blob` contents
    // variant. Same threading/throw contract as ResourceReader.
    using ResourceBlobReader = std::function<std::vector<u8>(McpServer& server)>;

    struct ResourceDef
    {
        std::string Uri;
        std::string Name;
        std::string Description;
        std::string MimeType;
        ResourceReader Reader;
        // When set, this is a BINARY resource: resources/read invokes BlobReader
        // and returns `{ blob: <base64> }` contents instead of `{ text: ... }`
        // (Reader is then ignored). Used by the capture tools' resource_link
        // delivery mode, where the bytes are stashed at publish time and the
        // reader is a trivial capture-by-value closure.
        ResourceBlobReader BlobReader;
        // Advertised as `size` in resources/list when non-zero (spec 2025-06-18),
        // and charged against the ephemeral byte budget (RegisterEphemeralResource).
        u64 SizeBytes = 0;
        // True for a resource published at RUNTIME by a tool call (a capture handed
        // out via a resource_link content block) rather than registered once at
        // startup. Ephemeral resources are bounded — count + total bytes, evicted
        // oldest-first — and cleared on server Stop(); startup resources are never
        // evicted.
        bool Ephemeral = false;
        // Optional monotonic "has the content changed?" token (issue #777). When
        // set, this resource is SUBSCRIBABLE: resources/subscribe accepts its URI
        // and the SSE stream emits `notifications/resources/updated` whenever the
        // token advances. When null the resource is not subscribable and
        // resources/subscribe rejects it by name — the honesty rule: a server that
        // accepted a subscription it can never fire would be worse than one that
        // says no.
        //
        // Called from the SSE stream's worker thread on every poll cycle, so it
        // MUST be cheap and thread-safe (the diagnostics ring's LastId() is a
        // mutex-guarded integer read). It must never touch the game thread.
        std::function<u64()> ChangeToken;
    };

    // An MCP prompt: a canned workflow shipped for non-expert users. prompts/get
    // expands it into a single user message (Text) that walks the agent through the
    // right tool sequence. Our prompts take no arguments.
    struct PromptDef
    {
        std::string Name;
        std::string Title;
        std::string Description;
        std::string Text;
    };

    // The MCP ADAPTER over an AutomationRegistry (issue #1123). It owns a
    // registry, implements IAutomationHost so the commands in it can run, and adds
    // everything that is genuinely about the transport: JSON-RPC framing, sessions,
    // the bearer/origin gate, exposure profiles, resources, prompts, the SSE push
    // stream, and the write-consent modal.
    class McpServer final : public Automation::IAutomationHost
    {
      public:
        explicit McpServer(EditorMcpContext context);
        ~McpServer() override;

        McpServer(const McpServer&) = delete;
        McpServer& operator=(const McpServer&) = delete;
        McpServer(McpServer&&) = delete;
        McpServer& operator=(McpServer&&) = delete;

        // Bind 127.0.0.1:port and start serving on a background thread. Generates a
        // fresh auth token each call. Returns false if already running or the port
        // could not be bound (e.g. already in use); on failure the server stays off.
        bool Start(u16 port);
        void Stop();

        [[nodiscard]] bool IsRunning() const
        {
            return m_Running.load(std::memory_order_acquire);
        }
        [[nodiscard]] u16 GetPort() const
        {
            return m_Port;
        }
        [[nodiscard]] const std::string& GetToken() const
        {
            return m_Token;
        }
        // Number of live server-push SSE streams currently connected on GET /mcp
        // (issue #306). Surfaced in the panel so the user can see an agent is
        // watching; lock-free, safe to read from any thread.
        [[nodiscard]] int ActiveStreamCount() const
        {
            return m_ActiveStreams.load(std::memory_order_relaxed);
        }

        // Optional redaction: when on, absolute filesystem paths are scrubbed from
        // text output before it leaves the process (off by default).
        void SetRedactPaths(bool enabled)
        {
            m_RedactPaths.store(enabled, std::memory_order_relaxed);
        }
        [[nodiscard]] bool RedactPaths() const
        {
            return m_RedactPaths.load(std::memory_order_relaxed);
        }

        // Session-level write consent (issue #306). OFF by default (Disabled)
        // and NOT persisted, so every editor launch starts read-only and the user
        // opts in for the session via the MCP panel. Distinct from the enabled +
        // bearer-token gate: even an authenticated agent cannot mutate the project
        // until the human raises this. Read-only / ephemeral-editor-state tools
        // (camera / viewport / render overrides) are never ProjectWrite, so they are
        // unaffected by any mode.
        //
        // In Prompt mode a ProjectWrite dispatch calls RequestConsent, which BLOCKS
        // the handler (worker) thread until the human resolves the modal the panel
        // renders on the main thread — see ResolveConsent / PendingConsents. Setting
        // the mode drains any in-flight prompts: AllowSession approves them, Disabled
        // denies them. Defined in the .cpp (touches the consent queue).
        void SetWriteConsentMode(WriteConsentMode mode);
        [[nodiscard]] WriteConsentMode GetWriteConsentMode() const
        {
            return m_ConsentMode.load();
        }

        // A consent prompt awaiting a human decision, as a snapshot for the panel to
        // render. The panel polls PendingConsents() each frame; when non-empty it
        // shows the modal and calls ResolveConsent() on a button press. Main-thread
        // (UI) side of the RequestConsent handshake.
        struct PendingConsent
        {
            u64 Id = 0;
            std::string ToolName;  // e.g. "olo_entity_set_field"
            std::string ToolTitle; // display title (falls back to ToolName)
            std::string Summary;   // human-readable arguments (one "key = value" per line)
            // True when the tool is bridged from an outbound MCP client
            // (ToolDef::ClientAlias non-empty). The panel modal must NOT promise
            // Ctrl-Z for these — the effects happen in another process, outside
            // the editor's undo stack.
            bool External = false;
        };

        // Snapshot of every prompt currently awaiting a decision, oldest first.
        // Cheap + lock-guarded; safe to call every frame from the main thread.
        [[nodiscard]] std::vector<PendingConsent> PendingConsents() const;

        // Resolve one pending prompt by id (main thread, from the panel). Approve /
        // Deny apply to that prompt only; ApproveAll additionally flips the session
        // to AllowSession and approves every currently-pending prompt. Wakes the
        // blocked handler thread(s). A no-op if the id is already gone.
        void ResolveConsent(u64 id, ConsentDecision decision);

        // How long RequestConsent waits for a human before giving up (Timeout ->
        // dispatch returns a clean error). Default 120s; exposed for tests.
        void SetConsentTimeout(std::chrono::milliseconds timeout)
        {
            m_ConsentTimeoutMs.store(timeout.count());
        }
        [[nodiscard]] const EditorMcpContext& Context() const override
        {
            return m_Context;
        }

        // ---- the registry this server adapts (issue #1123) ---------------------
        //
        // The commands, and the copy-on-write snapshot contract they are published
        // under, live in AutomationRegistry now; see its header for that contract in
        // full. The accessors below are unchanged spellings over it, kept because
        // "the tools this server serves" is what the transport, the panel and the
        // gateway all ask for.
        //
        // Never hand out a reference into a snapshot's vector: a concurrent swap
        // would leave it dangling the moment the temporary shared_ptr dies. Take a
        // ToolSnapshot and keep it in scope instead.
        using ToolList = AutomationRegistry::CommandList;
        using ToolSnapshot = AutomationRegistry::CommandSnapshot;

        // The registry itself, for a caller that wants the commands rather than the
        // transport over them.
        [[nodiscard]] AutomationRegistry& Registry()
        {
            return m_Registry;
        }
        [[nodiscard]] const AutomationRegistry& Registry() const
        {
            return m_Registry;
        }

        [[nodiscard]] ToolSnapshot ToolsSnapshot() const
        {
            return m_Registry.Snapshot();
        }
        [[nodiscard]] sizet ToolCount() const
        {
            return m_Registry.Count();
        }
        // Monotonic counter bumped on every tool-list swap (ReplaceScriptTools).
        // The GET /mcp SSE stream polls it and emits a
        // `notifications/tools/list_changed` when it moves, so a connected agent
        // re-lists after a live script rescan.
        [[nodiscard]] u64 ToolsGeneration() const
        {
            return m_ToolsGeneration.load(std::memory_order_acquire);
        }

        // ---- the resource registry: same copy-on-write contract as the tools ----
        //
        // Startup resources (RegisterResource) were once a fixed-for-a-run plain
        // vector; the resource-link work (issue #673) made the registry
        // MUTABLE while serving — capture tools publish ephemeral resources from
        // httplib worker threads — so it now mirrors the m_Tools snapshot exactly:
        // writers serialize on m_ResourcesWriteMutex and publish a fresh immutable
        // vector; readers take a snapshot and hold it for as long as they use any
        // ResourceDef* into it (a whole resources/read, including the Reader call).
        using ResourceList = std::vector<ResourceDef>;
        using ResourceSnapshot = std::shared_ptr<const ResourceList>;

        [[nodiscard]] ResourceSnapshot ResourcesSnapshot() const
        {
            return m_Resources.load(std::memory_order_acquire);
        }
        // Monotonic counter bumped on every resource-list swap; the GET /mcp SSE
        // stream polls it and emits `notifications/resources/list_changed` when it
        // moves — the exact ToolsGeneration() pattern.
        [[nodiscard]] u64 ResourcesGeneration() const
        {
            return m_ResourcesGeneration.load(std::memory_order_acquire);
        }

        [[nodiscard]] const std::vector<PromptDef>& Prompts() const
        {
            return m_Prompts;
        }

        // Discovery file written while the server runs: a small JSON blob with the
        // host/port/token/url so an agent (or a test harness) can attach without the
        // user copy-pasting. Removed on Stop. Resolution order:
        //   1. The OLO_MCP_DISCOVERY_FILE env var, verbatim, when set & non-empty —
        //      the launching tool (e.g. the run-oloengine skill) picks the exact path
        //      it reads back, so parallel worktrees never collide regardless of port.
        //   2. Otherwise `oloengine-mcp-<port>.json` in the OS temp dir — every
        //      port, the default included — so two editors on distinct ports don't
        //      clobber each other's host/token.
        // Returns an empty string only if the temp dir can't be resolved and no
        // override is set.
        [[nodiscard]] static std::string DiscoveryFilePath(u16 port = DefaultPort);

        void RegisterTool(ToolDef tool);
        void RegisterResource(ResourceDef resource);
        void RegisterPrompt(PromptDef prompt);

        // ---- exposure profiles (issue #1124) -----------------------------------
        //
        // Which tools `tools/list` advertises. This filters the LISTING ONLY: every
        // registered tool stays dispatchable by name under every profile, so
        // narrowing the default cannot break a client that already knows a tool's
        // name — and `tools/search` (the discovery method, #385) deliberately keeps
        // searching the FULL registry, or the narrowed default would be a dead end.
        //
        // Published as an immutable snapshot behind an atomic, the same shape as the
        // tool registry: set once during editor init (env / preference) but read from
        // every httplib worker thread that serves a tools/list.
        void SetExposurePolicy(ExposurePolicy policy);
        [[nodiscard]] ExposurePolicy GetExposurePolicy() const
        {
            return *m_ExposurePolicy.load(std::memory_order_acquire);
        }

        // What one tools/list costs right now, under the active profile and under
        // `full` (issue #1124 asked for the number to be TRACKED rather than
        // rediscovered in eighteen months). Serializes the catalogue twice with the
        // same builder tools/list uses, so ListedBytes is the exact payload size.
        // Not cheap — it dumps the whole catalogue; call it on demand
        // (olo_capability, the startup log line, the regression test), never per
        // request.
        [[nodiscard]] ToolRegistryMetrics ComputeRegistryMetrics() const;
        // Same, over the registry AND policy the caller already holds. Both have to be
        // passed, not just the snapshot: a report that reads the policy a second time
        // can mix two of them, e.g. announcing `profile: "full"` with full-surface byte
        // counts while the toolset table it derived from its own earlier read still
        // describes `core`. olo_capability builds exactly that pairing, so it pins both
        // and hands them here. (Pinning only the snapshot fixes the registry axis and
        // leaves the policy axis open — which is the shape this bug actually had.)
        [[nodiscard]] ToolRegistryMetrics ComputeRegistryMetrics(const ToolSnapshot& snapshot,
                                                                 const ExposurePolicy& policy) const;

        // The facts one ToolDef contributes to the exposure decision. The single
        // definition of "user-provided" (a project Lua tool or a bridged external
        // one): both tools/list and the gateway's per-hit `listed` flag go through
        // here, so they cannot drift into disagreeing about what is listed.
        [[nodiscard]] static ToolExposureFacts ExposureFactsOf(const ToolDef& tool);

        // Serialize one registered tool into its MCP tools/list entry. Public so the
        // gateway tools (olo_tool_describe / olo_tool_search) hand back entries that
        // are byte-identical to what tools/list would have emitted — a tool must be
        // callable straight from a describe hit.
        [[nodiscard]] static Json BuildToolEntry(const ToolDef& tool);

        // Publish a RUNTIME resource (issue #673, resource links) — the
        // capture a tool just handed out as a resource_link block. Marks it
        // Ephemeral, replaces any existing resource with the same URI, then
        // evicts the OLDEST ephemeral resources until both bounds hold (count
        // and total SizeBytes; startup resources are never evicted and don't
        // count). Bumps ResourcesGeneration() and broadcasts
        // `notifications/resources/list_changed`. Safe from any thread; an
        // in-flight resources/read keeps serving the snapshot (and bytes) it
        // started with, so eviction never frees data under a reader.
        void RegisterEphemeralResource(ResourceDef resource);
        // Drop every ephemeral resource (no-op when there are none). Called by
        // Stop() so a later Start() begins with a clean capture registry.
        void ClearEphemeralResources();
        // Ephemeral bounds (defaults kDefaultEphemeralMaxCount/MaxBytes below).
        // Exposed for tests and future panel configuration.
        void SetEphemeralResourceLimits(sizet maxCount, u64 maxBytes);

        static constexpr sizet kDefaultEphemeralMaxCount = 16;
        static constexpr u64 kDefaultEphemeralMaxBytes = 128ull * 1024 * 1024;

        // Swap every ScriptOwned tool for `scriptTools` in one atomic publish
        // (issue #357 / ADR 0005 + the #607 live-reload item): the new vector is
        // (every non-ScriptOwned tool, in order) + (scriptTools). Safe while the
        // server is RUNNING — readers hold a snapshot, so an in-flight call keeps
        // executing against the tools (and the Lua state) it started with. Bumps
        // ToolsGeneration() and broadcasts `notifications/tools/list_changed` to
        // every registered notification listener and every live SSE stream.
        void ReplaceScriptTools(std::vector<ToolDef> scriptTools);

        // Drop every ScriptOwned tool. Thin wrapper over ReplaceScriptTools({}).
        void UnregisterScriptTools();

        // Swap every tool bridged from the outbound client connection `alias` for
        // `clientTools` in one atomic publish (issue #673) — the foreign
        // sibling of ReplaceScriptTools, with a per-alias filter so multiple
        // connections coexist. Pass {} on disconnect / child death.
        //
        // Foreign tool definitions are RUNTIME NETWORK DATA (ADR 0005 forbids
        // trusting them), so unlike RegisterTool this validates-and-rejects
        // instead of asserting, and it FORCES the authority posture on every
        // accepted tool regardless of what the child claimed:
        //   * Name must be exactly ClientToolPrefix(alias) + <suffix> and pass
        //     IsValidToolName — the reserved `ext.<alias>.` namespace means a
        //     foreign server can never spoof an olo_* / script_* name (in the
        //     consent modal or anywhere else), and two aliases can never collide.
        //   * ProjectWrite = true — a foreign call always faces the full write
        //     consent gate. Its behaviour lives in another process; read-only
        //     can never be a guarantee, so it is never assumed.
        //   * Annotations = { readOnlyHint:false, openWorldHint:true } (and no
        //     destructiveHint, leaving the spec's conservative default of true).
        //   * ScriptOwned = false, ClientAlias = alias, Toolset = "ext." + alias.
        // Invalid tools are dropped with a logged warning; the valid remainder
        // still publishes. Returns the number of tools accepted. An invalid
        // `alias` rejects the whole batch (returns 0, registry untouched).
        sizet ReplaceClientTools(const std::string& alias, std::vector<ToolDef> clientTools);

        // Alias rules: 1..32 chars of [a-z0-9-], starting with a letter or digit.
        [[nodiscard]] static bool IsValidClientAlias(std::string_view alias);
        // The reserved tool-name namespace for one connection: "ext.<alias>.".
        [[nodiscard]] static std::string ClientToolPrefix(const std::string& alias);

        // ---- outbound stdio client connections (issue #673) ------------
        // Defined in McpClient.cpp (the client module), not McpServer.cpp — the
        // dispatch core stays transport-agnostic. The server OWNS the
        // connections so Stop() can fail their pending calls BEFORE joining the
        // httplib worker pool (a handler blocked on a child response would
        // otherwise deadlock the join — the consent-abort lesson).

        // Spawn `config.Command`, handshake, and merge its tools as
        // `ext.<alias>.*` via ReplaceClientTools. BLOCKS the calling thread up
        // to the handshake timeout. Returns an empty string on success, else a
        // human-readable error (nothing merged). Fails on a duplicate alias.
        [[nodiscard]] std::string ConnectStdioClient(const McpClientConfig& config);
        // Test seam: identical merge/ownership path with a caller-supplied
        // transport factory instead of the real process spawn.
        [[nodiscard]] std::string ConnectClientWithTransport(const McpClientConfig& config,
                                                             const McpClientTransportFactory& factory);
        // Shut the connection down (fails in-flight bridged calls promptly) and
        // unpublish its tools. Returns false when no such alias is connected.
        bool DisconnectClient(const std::string& alias);
        [[nodiscard]] std::vector<McpClientStatus> ClientStatuses() const;

        // Resource URIs a client has subscribed to via resources/subscribe (issue
        // #777), sorted, copied out under the lock. The observable that makes the
        // subscribe/unsubscribe contract testable through the dispatch seam.
        [[nodiscard]] std::vector<std::string> SubscribedUris() const;

        // The same subscriptions with each URI's ChangeToken value AS OF THE
        // SUBSCRIBE — the baseline a stream compares against. Read once per SSE
        // poll cycle; the map is tiny (one entry in practice).
        //
        // The baseline is captured in HandleResourcesSubscribe, NOT on the stream's
        // first poll, and that is the whole point: a change landing between the
        // subscribe and the next poll — or before the stream is even opened —
        // would otherwise be seeded over and silently swallowed, which is exactly
        // the "subscription that never fires" the ChangeToken gate exists to
        // prevent.
        [[nodiscard]] std::unordered_map<std::string, u64> SubscriptionBaselines() const;

        // Optional `icons` for the server itself (SEP-973): emitted under
        // `initialize`'s `serverInfo.icons` only when non-empty. Set before Start()
        // (guarded, but it is startup configuration, not a runtime knob).
        void SetServerIcons(Json icons);

        // Validate an MCP `icons` value (SEP-973 shape): a non-empty array whose
        // every element is an object with a non-empty string `src`, an optional
        // string `mimeType`, and an optional `sizes` array of strings. A null /
        // absent value is valid (it means "no icons") — check `icons.is_null()`
        // separately when you need "present". Pure; exposed for tests and for the
        // Lua registration path.
        [[nodiscard]] static bool IsValidIcons(const Json& icons);

        // ---- Progress + cancellation (issue #357) -----------------------
        //
        // Both utilities are wired through a per-call, per-thread scope that
        // HandleToolsCall installs around each handler invocation, so the 50+
        // existing ToolHandler signatures stay unchanged: a handler that cares
        // simply calls these on its `server` argument; one that doesn't pays
        // nothing.

        // ---- IAutomationHost: cancellation and artifact publication ------------
        //
        // The public entry points a handler calls for marshalling and progress
        // (MarshalRead / EmitProgress) are the non-virtual wrappers on
        // IAutomationHost, so their default arguments are declared in exactly one
        // place; what this class supplies is the private implementation of each,
        // down with the members. These two have no defaults to share.

        // True when the CURRENTLY EXECUTING tool call has been cancelled via a
        // `notifications/cancelled` (matched by exact request-id value). Long-
        // running handlers poll this between frames/steps and abort cleanly; the
        // dispatch layer then discards their result per spec. False outside any
        // call scope.
        [[nodiscard]] bool IsCurrentCallCancelled() const override;

        // Publish `artifact` as an EPHEMERAL olo://... resource the client fetches
        // with resources/read, charged against the ephemeral byte budget. Always
        // succeeds here — this server always has a resource registry — so the false
        // branch of the contract only ever fires on a host that has none.
        [[nodiscard]] bool PublishArtifact(Automation::AutomationArtifact artifact) override;

        // ---- Dispatch / framing seam (httplib-free; transport-agnostic) --------
        //
        // The HTTP transport (HandlePost) is a thin shell around these: it adds the
        // origin / auth / session-validation checks, then defers all JSON-RPC
        // parsing and routing here. They are public so the protocol can be unit
        // tested without binding a socket or constructing httplib types (issue
        // #306); they are also the reuse point for any future MCP transport.

        // Route one parsed JSON-RPC message and return the response object, or a
        // null Json for a notification (a message with no "id" — no response is
        // sent). Tools / resources / prompts must already be registered.
        [[nodiscard]] Json HandleMessage(const Json& message);

        // Outcome of running a raw request body through the JSON-RPC framing layer.
        struct FramedResponse
        {
            // Response payload to send back. A null Json means "send no body" (a
            // notification, or an all-notification batch); see Status.
            Json Body;
            // Suggested HTTP status: 200 when Body carries a payload, 202 when
            // there is nothing to return.
            int Status = 200;
            // Non-empty only after a successful single `initialize`: the freshly
            // minted (and registered) session id the transport should echo back in
            // the Mcp-Session-Id header. This is the one stateful side effect of
            // the framing path.
            std::string SessionId;
        };

        // Pure framing: parse `body`, route a single message or a batch through
        // HandleMessage, and collect the response(s). Mirrors the JSON-RPC 2.0
        // batch rules (notifications drop out; an empty batch is itself an invalid
        // request). No httplib — HandlePost wraps this with the transport concerns.
        [[nodiscard]] FramedResponse ProcessRequestBody(const std::string& body);

        // Where a dispatched tool call's `notifications/progress` are delivered,
        // called synchronously on the dispatching thread as the tool emits them.
        using NotificationSink = std::function<void(const Json& notification)>;

        // Subscribe to SERVER-INITIATED notifications (today: only
        // `notifications/tools/list_changed`, fired by ReplaceScriptTools). The
        // sink is invoked on whichever thread performed the swap, so it must be
        // cheap and must not re-enter the server. Returns a token for removal.
        //
        // The HTTP transport does NOT use this (a live SSE stream is written from
        // its own worker thread and cannot be poked from another one safely); it
        // polls ToolsGeneration() instead. The listener list exists for embedders
        // and for the headless dispatch tests, which have no socket.
        u64 AddNotificationListener(NotificationSink sink);
        void RemoveNotificationListener(u64 token);

        // ProcessRequestBody with a notification side-channel (issue #357 item
        // B): progress notifications emitted by the dispatched call(s) via
        // EmitProgress flow into `sink` as they occur. The HTTP layer passes a
        // sink that writes SSE frames onto the (upgraded) POST response; tests
        // pass a collector. A null sink behaves exactly like the plain overload
        // (progress is dropped — the server "MAY" simply not send it).
        [[nodiscard]] FramedResponse ProcessRequestBody(const std::string& body, const NotificationSink& sink);

        // Validate an "Authorization: Bearer <token>" header value against
        // `expectedToken` with a length-independent, content-constant-time compare.
        // An empty `expectedToken` (server not running) rejects everything. Pure.
        [[nodiscard]] static bool CheckBearerAuth(std::string_view authorizationHeader,
                                                  std::string_view expectedToken);

        // DNS-rebinding defence: true if `origin` denotes a loopback host, or is
        // absent / "null" (non-browser agents send no Origin). Pure.
        [[nodiscard]] static bool IsOriginAllowed(std::string_view origin);

        // Validate a tool name against the MCP registration contract: length 1..128
        // and every character in [A-Za-z0-9_.-]. A malformed name is a programmer
        // error (tools are registered at startup), which RegisterTool surfaces
        // loudly via OLO_CORE_VERIFY. Exposed as a pure helper so it can be unit
        // tested without tripping that assert. Pure.
        [[nodiscard]] static bool IsValidToolName(std::string_view name);

        // Validate a tools/call `arguments` object against a tool's declared
        // `inputSchema` BEFORE the handler runs, so a malformed call fails with a
        // clean kInvalidParams naming the offending field instead of reaching the
        // handler's ad-hoc checks (or worse, silently not being checked at all).
        // Supports exactly the JSON-Schema vocabulary the schema-builder DSL
        // (McpSchemaBuilder.h) can emit: object / integer / number / boolean /
        // string / array (incl. a multi-type `type` array), `properties`, `items`,
        // `required`, `enum`, `minimum` / `maximum` / `exclusiveMinimum`,
        // `minItems` / `maxItems`, and `additionalProperties:false`. It is NOT a
        // general JSON-Schema implementation.
        //
        // Returns a human-readable error (e.g. "missing required property
        // 'entity'", "'count' must be <= 200", "unexpected property 'foo'") or
        // std::nullopt when `args` satisfies `schema`. A non-object / empty schema
        // is treated as permissive (returns nullopt — nothing to enforce). Pure.
        [[nodiscard]] static std::optional<std::string> ValidateArguments(const Json& schema, const Json& args);

      private:
        // Top-level HTTP handler (cpp-httplib worker thread): auth + origin check,
        // JSON-RPC parse, dispatch. Defined in McpServer.cpp.
        void HandlePost(const httplib::Request& req, httplib::Response& res);

        // GET /mcp handler: opens a persistent text/event-stream (SSE) and pushes
        // newly-recorded diagnostics events to the agent as MCP JSON-RPC
        // notifications (issue #306). Same origin + bearer + session gates as
        // HandlePost; then it streams on the worker thread until the client
        // disconnects or the server stops. Defined in McpServer.cpp.
        void HandleGetStream(const httplib::Request& req, httplib::Response& res);

        // Streamable-HTTP upgrade for a progress-opted call (issue #357):
        // HandlePost routes here (after the auth/origin/session gates) when the
        // body is a single tools/call carrying params._meta.progressToken and the
        // client accepts text/event-stream. The response becomes an SSE stream:
        // each notifications/progress the tool emits is written as a frame as it
        // occurs, then the final JSON-RPC response frame — unless the call was
        // cancelled, in which case the response is suppressed per spec and the
        // stream just closes. Defined in McpServer.cpp.
        void HandleStreamingPost(const std::string& body, httplib::Response& res);

        // Dispatch one JSON-RPC message. Returns the response object, or a null Json
        // for notifications (no response is sent).
        [[nodiscard]] Json DispatchRpc(const Json& request);

        [[nodiscard]] Json HandleInitialize(const Json& id, const Json& params);
        [[nodiscard]] Json HandleToolsList(const Json& id) const;
        // Custom (non-standard) discovery method `tools/search`: filter the tool
        // surface by a free-text `query` (whitespace-separated terms, all must match
        // name/title/description/toolset, case-insensitive) and/or a `toolset`
        // category, and return the matching tools plus a catalogue of every toolset
        // with its tool count. Additive: `tools/list` is unchanged, so a standard MCP
        // client that never calls this keeps working.
        [[nodiscard]] Json HandleToolsSearch(const Json& id, const Json& params) const;
        [[nodiscard]] Json HandleToolsCall(const Json& id, const Json& params);
        // Turn an `olo_tool_execute` tools/call params object into the plain
        // tools/call envelope for its target (issue #1124), preserving `_meta` so a
        // progressToken and cancellation survive the indirection. Returns the
        // user-facing error message on a malformed payload, std::nullopt on success.
        // Static + pure so the rewrite is decided before any registry lookup, and so
        // it cannot accidentally consult server state the real call has not gated yet.
        [[nodiscard]] static std::optional<std::string> RewriteGatewayExecuteParams(const Json& params,
                                                                                    Json& rewritten);
        [[nodiscard]] Json HandleResourcesList(const Json& id) const;
        [[nodiscard]] Json HandleResourcesRead(const Json& id, const Json& params);
        [[nodiscard]] Json HandlePromptsList(const Json& id) const;
        [[nodiscard]] Json HandlePromptsGet(const Json& id, const Json& params) const;

        // Prompt-mode consent handshake (issue #306). Called from
        // HandleToolsCall on a worker thread for a ProjectWrite tool when the mode is
        // Prompt: enqueue a prompt, block until the panel resolves it (or the timeout
        // / a mode change / shutdown intervenes), and return the decision. MUST run on
        // a handler thread — it blocks on the main thread rendering the modal, so
        // calling it from the game thread would deadlock.
        //
        // `cancelFlag` is the in-flight call's cooperative cancel flag (issue #610): the
        // wait predicate consults it so a `notifications/cancelled` arriving while the
        // call is parked on the modal returns promptly with ConsentDecision::Cancel
        // instead of running to the human's decision or the consent timeout. The
        // cancellation path sets the atomic and wakes m_ConsentCv (see DispatchRpc);
        // the store and this predicate's read are serialized through m_ConsentMutex so
        // there is no lost wakeup. Never null in the dispatch path; may be null in a
        // test that exercises the handshake directly.
        [[nodiscard]] ConsentDecision RequestConsent(const ToolDef& tool, const Json& arguments,
                                                     const std::shared_ptr<std::atomic<bool>>& cancelFlag);

        // Locate a tool inside a snapshot the CALLER holds alive for as long as it
        // uses the returned pointer (see the ToolsSnapshot contract above).
        [[nodiscard]] static const ToolDef* FindTool(const ToolList& tools, const std::string& name);
        // Locate a resource inside a snapshot the CALLER holds alive for as long
        // as it uses the returned pointer (same contract as FindTool).
        [[nodiscard]] static const ResourceDef* FindResource(const ResourceList& resources, const std::string& uri);
        [[nodiscard]] const PromptDef* FindPrompt(const std::string& name) const;

        // resources/subscribe + resources/unsubscribe (issue #777). Subscribe
        // rejects a URI that is unknown OR not subscribable (no ChangeToken),
        // naming the subscribable ones so the error is actionable; unsubscribe is
        // idempotent and always succeeds, per the spec's empty-result contract.
        [[nodiscard]] Json HandleResourcesSubscribe(const Json& id, const Json& params);
        [[nodiscard]] Json HandleResourcesUnsubscribe(const Json& id, const Json& params);
        [[nodiscard]] bool CheckAuth(const httplib::Request& req) const;

        // Bump ToolsGeneration() and fan the tools/list_changed notification out to
        // the registered listeners. Called by ReplaceScriptTools.
        void NotifyToolsListChanged();
        // Resource sibling of NotifyToolsListChanged: bump ResourcesGeneration()
        // FIRST, then fan `notifications/resources/list_changed` to the listeners
        // (the SSE streams pick it up by polling the generation).
        void NotifyResourcesListChanged();

        // IAutomationHost. Marshal a read onto the main (game) thread at the next
        // frame boundary, blocking the calling (handler) thread on the result. The
        // job runs before the scene is stepped that frame, so it observes a
        // consistent snapshot.
        //
        // Contract / snapshot freshness: the job is serviced by the game thread's
        // per-frame task drain (Application::Run), which ticks every frame in both
        // Edit and Play modes. If the game thread does not service the job within
        // `timeout` (editor stalled / shutting down), this throws std::runtime_error
        // and the caller surfaces it as a tool error.
        //
        // MUST NOT be called from the game thread (it would deadlock). Tools only
        // run on handler threads, so this holds.
        [[nodiscard]] Json MarshalReadOnMainThread(const std::function<Json()>& readJob,
                                                   std::chrono::milliseconds timeout) override;
        [[nodiscard]] Json MarshalRenderWorkOnMainThread(const std::function<Json()>& work,
                                                         std::chrono::milliseconds timeout) override;
        [[nodiscard]] Json MarshalMainThreadJob(const std::function<Json()>& work, std::chrono::milliseconds timeout,
                                                bool requiresRecording);

        // IAutomationHost. Emit a `notifications/progress` for the CURRENTLY
        // EXECUTING tool call. A no-op unless the call carried
        // `params._meta.progressToken` AND the transport provided a notification
        // sink (the SSE-upgraded POST path, or a ProcessRequestBody caller that
        // passed one). `progress` must increase monotonically per call; `total` < 0
        // omits the field; an empty `message` omits it. Called from the handler
        // (worker) thread — a MarshalRead job runs on the game thread, where the
        // call scope is not visible.
        void EmitProgressUpdate(f64 progress, f64 total, const std::string& message) const override;

        EditorMcpContext m_Context;
        // The commands this server serves. Registration, the copy-on-write publish
        // and the script/client replace paths all live in there now; the server keeps
        // only the transport-side generation counter below, which ALSO moves when the
        // exposure profile changes (the catalogue a client sees can change without
        // the registry changing).
        AutomationRegistry m_Registry;
        std::atomic<u64> m_ToolsGeneration{ 0 };

        // Which tools tools/list advertises (issue #1124). Immutable once published,
        // swapped wholesale by SetExposurePolicy — so a worker thread mid-tools/list
        // reads one consistent policy rather than a half-updated toolset vector.
        std::atomic<std::shared_ptr<const ExposurePolicy>> m_ExposurePolicy{
            std::make_shared<const ExposurePolicy>()
        };
        // Copy-on-write, atomically published (see ResourcesSnapshot). Writers
        // serialize on m_ResourcesWriteMutex; readers are lock-free.
        std::atomic<ResourceSnapshot> m_Resources{ std::make_shared<const ResourceList>() };
        std::mutex m_ResourcesWriteMutex;
        std::atomic<u64> m_ResourcesGeneration{ 0 };
        // Ephemeral-resource bounds (SetEphemeralResourceLimits). Guarded by
        // m_ResourcesWriteMutex — only the writers consult them.
        sizet m_EphemeralMaxCount = kDefaultEphemeralMaxCount;
        u64 m_EphemeralMaxBytes = kDefaultEphemeralMaxBytes;

        // Outbound client connections (ConnectStdioClient; McpClient.cpp).
        // Dead connections stay listed (Connected=false) until DisconnectClient
        // so the panel can show what fell over. Shutdown/join happens in
        // ShutdownClients(), called from Stop() and the destructor.
        void ShutdownClients();
        mutable std::mutex m_ClientsMutex;
        std::vector<std::shared_ptr<McpClientConnection>> m_Clients;
        std::vector<PromptDef> m_Prompts;

        // Server-initiated notification listeners (AddNotificationListener).
        mutable std::mutex m_ListenerMutex;
        std::vector<std::pair<u64, NotificationSink>> m_Listeners;
        u64 m_NextListenerToken = 1;

        // serverInfo.icons (SEP-973); empty => omitted from initialize.
        mutable std::mutex m_ServerIconsMutex;
        Json m_ServerIcons;

        // Resource subscriptions (issue #777 — the `logging` offramp carrier).
        // URI -> the resource's ChangeToken value at the moment it was subscribed
        // (the baseline; see SubscriptionBaselines). The map is
        // SERVER-GLOBAL, not per-session: this is a single-client localhost
        // diagnostics server, the GET stream carries no session identity, and
        // over-delivering `notifications/resources/updated` to a second stream that
        // did not subscribe is the safe direction to err in (a client that never
        // subscribed ignores the notification). Making it per-session would need
        // session identity on the SSE stream, which the 2026-07-28 transport
        // supplies for free via `subscriptions/listen` — so this deliberately waits
        // for that rework rather than growing a bespoke registry now.
        mutable std::mutex m_SubscriptionMutex;
        std::unordered_map<std::string, u64> m_ResourceSubscriptions;

        Scope<httplib::Server> m_Http;
        std::thread m_ListenThread;
        std::atomic<bool> m_Running{ false };
        // Set at the top of Stop() and cleared by Start(): distinct from
        // !m_Running, which is also the state before Start() and must not read as
        // "cancelled" to a handler exercised through the dispatch seam in a test.
        std::atomic<bool> m_Stopping{ false };
        u16 m_Port = DefaultPort;
        std::string m_Token;

        std::atomic<bool> m_RedactPaths{ false };

        // Session write consent mode (issue #306); see SetWriteConsentMode.
        // Default Disabled (read-only), never persisted — every launch starts safe.
        std::atomic<WriteConsentMode> m_ConsentMode{ WriteConsentMode::Disabled };

        // Prompt-mode consent handshake state. RequestConsent (worker thread) pushes
        // an entry and waits on m_ConsentCv; the panel (main thread) mutates the
        // entry's Decision via ResolveConsent and notifies. m_ConsentAborting is
        // raised by Stop()/the destructor to release any blocked worker as a Deny —
        // distinct from m_Running so the dispatch tests (which never Start the server)
        // can still exercise the handshake.
        mutable std::mutex m_ConsentMutex;
        std::condition_variable m_ConsentCv;
        struct ConsentEntry
        {
            u64 Id = 0;
            std::string ToolName;
            std::string ToolTitle;
            std::string Summary;
            bool External = false; // bridged from an outbound client (see PendingConsent)
            ConsentDecision Decision = ConsentDecision::Pending;
        };
        std::vector<ConsentEntry> m_ConsentQueue;      // guarded by m_ConsentMutex
        u64 m_NextConsentId = 1;                       // guarded by m_ConsentMutex
        bool m_ConsentAborting = false;                // guarded by m_ConsentMutex
        std::atomic<i64> m_ConsentTimeoutMs{ 120000 }; // human-response deadline

        // Count of live GET /mcp SSE push streams (issue #306). Bumped while a
        // stream's content provider runs; surfaced via ActiveStreamCount().
        std::atomic<int> m_ActiveStreams{ 0 };

        mutable std::mutex m_SessionMutex;
        std::unordered_set<std::string> m_Sessions;

        // In-flight tools/call registry for `notifications/cancelled` (issue #357
        // item B): canonical request-id (Json::dump — exact-value matching, so
        // "5" and 5 stay distinct) -> the cooperative cancel flag the running
        // call's scope polls. Entries live exactly as long as their dispatch.
        mutable std::mutex m_InFlightMutex;
        std::unordered_map<std::string, std::shared_ptr<std::atomic<bool>>> m_InFlightCalls;
    };
} // namespace OloEngine::MCP
