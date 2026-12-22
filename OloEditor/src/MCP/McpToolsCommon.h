#pragma once

// Internal shared surface of the split McpTools*.cpp translation units
// (issue #357): the cross-domain helpers that used to live in McpTools.cpp's
// anonymous namespace (UUID/vec3 parsing, base64, the camera-request machinery
// shared by the camera / golden-compare / scene-control tools, the tool
// annotation builders) plus the per-domain registration entry points that
// RegisterBuiltinTools (MCP/McpTools.cpp) composes. Editor-internal; not part
// of the public MCP surface (that is McpTools.h).

#include "MCP/McpEditorLiveness.h"
#include "MCP/McpSceneControl.h"
#include "MCP/McpServer.h"
#include "OloEngine/Core/UUID.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace OloEngine::MCP
{
    // Parse a UUID argument that may arrive as a string (preferred — u64 exceeds
    // JSON's safe integer range) or a number. Returns false on a bad value.
    inline bool ParseUuid(const Json& value, u64& out)
    {
        if (value.is_string())
        {
            // Full-consumption parse: reject trailing garbage ("123junk") and a
            // leading sign. std::stoull alone accepts both — it stops at the first
            // non-digit (silently truncating "123junk" to 123) and wraps a "-5"
            // into a huge u64 — so a malformed id would resolve to a real entity.
            const std::string& text = value.get<std::string>();
            if (text.empty() || (text[0] != '0' && !(text[0] >= '1' && text[0] <= '9')))
                return false; // leading '+'/'-'/whitespace or empty
            try
            {
                std::size_t consumed = 0;
                const u64 parsed = std::stoull(text, &consumed);
                if (consumed != text.size())
                    return false; // trailing non-digit characters
                out = parsed;
                return true;
            }
            catch (...)
            {
                return false;
            }
        }
        if (value.is_number_unsigned())
        {
            out = value.get<u64>();
            return true;
        }
        if (value.is_number_integer())
        {
            // A negative JSON number is never a valid UUID; casting it to u64 would
            // silently produce a huge id. Reject instead.
            const long long signedValue = value.get<long long>();
            if (signedValue < 0)
                return false;
            out = static_cast<u64>(signedValue);
            return true;
        }
        return false;
    }

    inline std::string UuidToString(UUID id)
    {
        return std::to_string(static_cast<u64>(id));
    }

    inline f64 Round2(f64 v)
    {
        return std::round(v * 100.0) / 100.0;
    }

    // (Base64Encode moved to McpServer.h — resources/read's binary `blob`
    // contents variant needs it in the dispatch core, issue #673. Call
    // sites here are unchanged: this header includes McpServer.h.)

    // Monotonic per-process sequence for olo://capture/... resource URIs
    // (issue #673, resource-link delivery). Uniqueness is what matters —
    // RegisterEphemeralResource REPLACES a duplicate URI — ordering is cosmetic.
    inline u64 NextCaptureSequence()
    {
        static std::atomic<u64> s_Next{ 1 };
        return s_Next.fetch_add(1, std::memory_order_relaxed);
    }

    // Publish a captured PNG as an ephemeral olo://capture/<n>/<stem>.png resource
    // and return the resource_link content block that hands it back (issue #673
    // Tier 1 resource-link delivery). Shared by olo_screenshot (McpToolsCamera),
    // olo_render_capture_target and olo_render_compare_golden (McpToolsRender) —
    // the size/sequence/URI generation, ResourceDef + BlobReader construction,
    // ephemeral registration, and link-block assembly were byte-for-byte identical
    // across all three. `stem` names both the URI leaf and the resource name
    // (uri = olo://capture/<n>/<stem>.png, name = <stem>-<n>.png). The chosen URI
    // is stamped into `meta` under "resourceUri" BEFORE returning, so a caller that
    // mirrors meta into a text block reports the same URI. Takes `bytes` by value
    // and moves into the reader closure — pass an owned buffer with std::move.
    // Returns a NULL Json when the host has no artifact store to publish into
    // (issue #1123). Only the MCP server has one today, so this is unreachable in
    // the editor — but a caller that asked for link delivery must be told it did
    // not happen rather than handed a link to nothing, so the three call sites
    // check and report instead of quietly inlining.
    inline Json PublishCaptureResourceLink(IAutomationHost& host, std::vector<u8> bytes, const std::string& stem,
                                           const std::string& resourceDescription,
                                           const std::string& linkDescription, Json& meta)
    {
        const u64 sizeBytes = static_cast<u64>(bytes.size());
        const u64 sequence = NextCaptureSequence();

        Automation::AutomationArtifact capture;
        capture.Uri = "olo://capture/" + std::to_string(sequence) + "/" + stem + ".png";
        capture.Name = stem + "-" + std::to_string(sequence) + ".png";
        capture.Description = resourceDescription;
        capture.MimeType = "image/png";
        capture.Bytes = std::move(bytes);

        const std::string uri = capture.Uri;
        const std::string name = capture.Name;
        if (!host.PublishArtifact(std::move(capture)))
            return Json();

        meta["resourceUri"] = uri;
        return ToolResult::ResourceLinkBlock(uri, name, linkDescription, "image/png", sizeBytes);
    }

    // ---- Camera tool helpers (Tier 0, #316) --------------------------------

    // Parse a [x, y, z] JSON array of finite numbers.
    inline bool ParseVec3(const Json& value, glm::vec3& out)
    {
        if (!value.is_array() || value.size() != 3)
            return false;
        for (int i = 0; i < 3; ++i)
        {
            if (!value[static_cast<sizet>(i)].is_number())
                return false;
            const f32 v = value[static_cast<sizet>(i)].get<f32>();
            if (!std::isfinite(v))
                return false;
            out[i] = v;
        }
        return true;
    }

    // Invert EditorCamera's orientation convention. Its forward vector is
    // (cos(pitch)·sin(yaw), -sin(pitch), -cos(pitch)·cos(yaw)), so a look
    // direction maps back to yaw = atan2(x, -z), pitch = asin(-y).
    inline void DirectionToYawPitch(const glm::vec3& direction, f32& yawRadians, f32& pitchRadians)
    {
        const glm::vec3 d = glm::normalize(direction);
        yawRadians = std::atan2(d.x, -d.z);
        pitchRadians = std::asin(std::clamp(-d.y, -1.0f, 1.0f));
    }

    inline Json PoseToJson(const McpCameraPose& pose)
    {
        Json j;
        j["position"] = Json::array({ pose.Position.x, pose.Position.y, pose.Position.z });
        j["focalPoint"] = Json::array({ pose.FocalPoint.x, pose.FocalPoint.y, pose.FocalPoint.z });
        j["forward"] = Json::array({ pose.Forward.x, pose.Forward.y, pose.Forward.z });
        j["yawDegrees"] = glm::degrees(pose.YawRadians);
        j["pitchDegrees"] = glm::degrees(pose.PitchRadians);
        j["distance"] = pose.Distance;
        j["fovDegrees"] = pose.FovDegrees;
        j["nearClip"] = pose.NearClip;
        j["farClip"] = pose.FarClip;
        j["viewportWidth"] = pose.ViewportWidth;
        j["viewportHeight"] = pose.ViewportHeight;
        return j;
    }

    // A camera placement request shared by olo_camera_set_pose, olo_camera_orbit
    // and olo_screenshot's optional camera argument.
    struct CameraRequest
    {
        bool IsOrbit = false;
        glm::vec3 EyeOrTarget{ 0.0f }; // eye (pose) or orbit target
        f32 YawRadians = 0.0f;
        f32 PitchRadians = 0.0f;
        f32 Distance = 10.0f;   // orbit only
        f32 FovDegrees = -1.0f; // <= 0 keeps the current FOV
    };

    // Parse {position, target|yaw+pitch, fov} (pose form). Returns an error
    // message, or empty on success.
    inline std::string ParsePoseRequest(const Json& args, CameraRequest& out)
    {
        out.IsOrbit = false;
        if (!args.contains("position") || !ParseVec3(args["position"], out.EyeOrTarget))
            return "Missing or invalid 'position': expected [x, y, z] finite numbers.";

        const bool hasTarget = args.contains("target");
        const bool hasAngles = args.contains("yaw") || args.contains("pitch");
        if (hasTarget && hasAngles)
            return "Give either 'target' or 'yaw'/'pitch', not both.";
        if (hasTarget)
        {
            glm::vec3 target{ 0.0f };
            if (!ParseVec3(args["target"], target))
                return "Invalid 'target': expected [x, y, z] finite numbers.";
            const glm::vec3 direction = target - out.EyeOrTarget;
            if (glm::dot(direction, direction) < 1e-12f)
                return "'target' must differ from 'position'.";
            DirectionToYawPitch(direction, out.YawRadians, out.PitchRadians);
        }
        else if (hasAngles)
        {
            if ((args.contains("yaw") && !args["yaw"].is_number()) ||
                (args.contains("pitch") && !args["pitch"].is_number()))
                return "Invalid 'yaw'/'pitch': expected numbers (degrees).";
            const f32 yawDeg = args.value("yaw", 0.0f);
            const f32 pitchDeg = args.value("pitch", 0.0f);
            if (!std::isfinite(yawDeg) || !std::isfinite(pitchDeg))
                return "Invalid 'yaw'/'pitch': expected finite numbers (degrees).";
            out.YawRadians = glm::radians(yawDeg);
            out.PitchRadians = glm::radians(pitchDeg);
        }
        else
        {
            return "Missing look direction: give 'target' [x,y,z] or 'yaw'/'pitch' (degrees).";
        }

        if (args.contains("fov"))
        {
            if (!args["fov"].is_number())
                return "Invalid 'fov': expected a number (degrees).";
            const f32 fov = args.value("fov", 0.0f);
            if (!std::isfinite(fov) || fov < 1.0f || fov > 170.0f)
                return "Invalid 'fov': expected degrees in [1, 170].";
            out.FovDegrees = fov;
        }
        return {};
    }

    // Parse {target, yaw, pitch, distance} (orbit form).
    inline std::string ParseOrbitRequest(const Json& args, CameraRequest& out)
    {
        out.IsOrbit = true;
        if (!args.contains("target") || !ParseVec3(args["target"], out.EyeOrTarget))
            return "Missing or invalid 'target': expected [x, y, z] finite numbers.";
        if ((args.contains("yaw") && !args["yaw"].is_number()) ||
            (args.contains("pitch") && !args["pitch"].is_number()) ||
            (args.contains("distance") && !args["distance"].is_number()))
            return "Invalid 'yaw'/'pitch'/'distance': expected numbers.";
        const f32 yawDeg = args.value("yaw", 0.0f);
        const f32 pitchDeg = args.value("pitch", 30.0f);
        const f32 distance = args.value("distance", 10.0f);
        if (!std::isfinite(yawDeg) || !std::isfinite(pitchDeg) || !std::isfinite(distance) || distance <= 0.0f)
            return "Invalid 'yaw'/'pitch'/'distance': expected finite numbers, distance > 0.";
        out.YawRadians = glm::radians(yawDeg);
        out.PitchRadians = glm::radians(pitchDeg);
        out.Distance = distance;
        if (args.contains("fov"))
        {
            if (!args["fov"].is_number())
                return "Invalid 'fov': expected a number (degrees).";
            const f32 fov = args.value("fov", 0.0f);
            if (!std::isfinite(fov) || fov < 1.0f || fov > 170.0f)
                return "Invalid 'fov': expected degrees in [1, 170].";
            out.FovDegrees = fov;
        }
        return {};
    }

    inline bool CameraContextAvailable(const EditorMcpContext& ctx)
    {
        return ctx.GetCameraPose && ctx.SetCameraPose && ctx.OrbitCamera && ctx.RestoreCameraPose;
    }

    // Apply a CameraRequest. MUST run on the main thread (inside MarshalRead).
    inline void ApplyCameraRequest(const EditorMcpContext& ctx, const CameraRequest& request)
    {
        if (request.IsOrbit)
        {
            if (request.FovDegrees > 0.0f)
                ctx.SetCameraPose(glm::vec3(0.0f), 0.0f, 0.0f, request.FovDegrees, CameraPoseTransition::Cut); // FOV only; pose follows
            ctx.OrbitCamera(request.EyeOrTarget, request.YawRadians, request.PitchRadians, request.Distance);
        }
        else
        {
            ctx.SetCameraPose(request.EyeOrTarget, request.YawRadians, request.PitchRadians, request.FovDegrees, CameraPoseTransition::Cut);
        }
    }

    enum class FrameWait : u8
    {
        Rendered,
        TimedOut,
        Cancelled,
        Parked, // the window stayed minimized, so no frame can be rendered
    };

    // What a frame wait does while the window is minimized: no frame can arrive,
    // but the marshalled reads still answer.
    enum class OnMinimized : u8
    {
        KeepWaiting, // use the whole budget: a window restored within it still renders the frame
        Stop,        // end after EditorLiveness::kParkedGrace, for a budget of minutes (#1871)
    };

    // Wait until the editor has rendered `settleFrames` frames after
    // `baseFrame` and the framebuffer is capture-ready (not throttle-skipped
    // and not mid viewport-resize transient), so a camera change is actually
    // visible in the framebuffer before a capture. Returns false on timeout —
    // and also on MCP cancellation (#357): callers that must distinguish
    // check host.IsCurrentCallCancelled() and abort instead of capturing.
    // Emits notifications/progress as frames advance when the caller opted in
    // via a progressToken (a no-op otherwise).
    // `deadline` scales for callers waiting through a long declared frame
    // count (the benchmark warm-up waits 128+ frames, not a 2-3 frame
    // screenshot settle); the 5 s default is the original screenshot budget.
    // This one is the wait itself, for a caller that must say why it ended:
    // `lastSeen` receives the editor's state at the last answered poll.
    [[nodiscard]] inline FrameWait WaitForRenderedFrames(IAutomationHost& host, u64 baseFrame, int settleFrames,
                                                         std::chrono::milliseconds deadlineBudget, OnMinimized onMinimized,
                                                         McpEditorLiveness* lastSeen = nullptr)
    {
        if (!host.Context().GetFrameIndex || !host.Context().IsCaptureUnready)
            return FrameWait::Rendered; // older context: best effort, capture immediately
        const u64 targetFrame = baseFrame + static_cast<u64>(settleFrames);
        const auto deadline = std::chrono::steady_clock::now() + deadlineBudget;
        u64 lastReported = 0;
        EditorLiveness::ParkedWait parked;
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (host.IsCurrentCallCancelled())
                return FrameWait::Cancelled;
            // By value: a read that outlasts its timeout still runs later.
            auto liveness = std::make_shared<McpEditorLiveness>();
            const Json state = host.MarshalRead([&host, liveness]() -> Json
                                                {
                if (host.Context().GetEditorLiveness)
                    *liveness = host.Context().GetEditorLiveness();
                return Json{ { "frame", host.Context().GetFrameIndex() },
                             { "unready", host.Context().IsCaptureUnready() } }; });
            if (lastSeen)
                *lastSeen = *liveness;
            const u64 frame = state.value("frame", static_cast<u64>(0));
            if (const u64 rendered = frame > baseFrame ? frame - baseFrame : 0;
                rendered > lastReported && rendered <= static_cast<u64>(settleFrames))
            {
                lastReported = rendered;
                host.EmitProgress(static_cast<f64>(rendered), static_cast<f64>(settleFrames),
                                  "settling frames before capture (" + std::to_string(rendered) + "/" +
                                      std::to_string(settleFrames) + ")");
            }
            if (frame >= targetFrame && !state.value("unready", false))
                return FrameWait::Rendered;
            if (onMinimized == OnMinimized::Stop && parked.Observe(*liveness, std::chrono::steady_clock::now()))
                return FrameWait::Parked;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return FrameWait::TimedOut;
    }

    inline bool AwaitRenderedFrames(IAutomationHost& host, u64 baseFrame, int settleFrames,
                                    std::chrono::milliseconds deadlineBudget = std::chrono::seconds(5))
    {
        return WaitForRenderedFrames(host, baseFrame, settleFrames, deadlineBudget, OnMinimized::KeepWaiting) == FrameWait::Rendered;
    }

    // One poll of a scene load (#1591, McpSceneControl.h AwaitSceneLoad): the
    // frames since the scene was installed and the coats awaiting their first
    // build (EditorMcpContext::GetSceneLoadState), read on the main thread with
    // a SHORT timeout. A read the main thread did not take in time is an
    // unanswered poll -- a long frame of the load -- not an error; any other
    // failure (the server stopping, the call cancelled) propagates. Only for a
    // host with the hook.
    inline SceneControl::SceneLoadProbe ProbeSceneLoad(IAutomationHost& host,
                                                       std::chrono::milliseconds pollTimeout = std::chrono::seconds(2))
    {
        SceneControl::SceneLoadProbe probe;
        try
        {
            auto liveness = std::make_shared<McpEditorLiveness>();
            const Json state = host.MarshalRead(
                [&host, liveness]() -> Json
                {
                    if (host.Context().GetEditorLiveness)
                        *liveness = host.Context().GetEditorLiveness();
                    const McpSceneLoadState load = host.Context().GetSceneLoadState();
                    return Json{ { "framesSinceOpen", load.FramesSinceOpen },
                                 { "awaiting", load.GroomsAwaitingBuild },
                                 { "installation", load.Installation } };
                },
                pollTimeout);
            probe.Answered = true;
            probe.FramesSinceOpen = state.value("framesSinceOpen", static_cast<u64>(0));
            probe.GroomsAwaitingBuild = state.value("awaiting", 0u);
            probe.Installation = state.value("installation", static_cast<u64>(0));
            probe.Liveness = *liveness;
        }
        catch (const McpMainThreadTimeout&)
        {
            // A long frame: the poll stays unanswered. Anything else propagates.
        }
        return probe;
    }

    // Opens a scene on the main thread and names its installation, in the one job:
    // a later read could already see the scene that replaced it.
    inline Json OpenSceneAndNameIt(const EditorMcpContext& context, const std::string& path)
    {
        const McpSceneOpenResult opened = context.OpenSceneFromMcp(path);
        Json result = SceneControl::ToJson(opened);
        if (opened.Ok && context.GetSceneLoadState)
            result["installation"] = context.GetSceneLoadState().Installation;
        return result;
    }

    // Waits for the scene the caller just opened, `installation`, to finish
    // loading. Only for a host with EditorMcpContext::GetSceneLoadState.
    inline SceneControl::SceneLoadOutcome AwaitSceneLoaded(IAutomationHost& host, u64 installation, u32 settleFrames,
                                                           std::chrono::milliseconds budget)
    {
        return SceneControl::AwaitSceneLoad([&host]
                                            { return ProbeSceneLoad(host); },
                                            [&host]
                                            { return host.IsCurrentCallCancelled(); },
                                            []
                                            { return std::chrono::steady_clock::now(); },
                                            [](std::chrono::milliseconds interval)
                                            { std::this_thread::sleep_for(interval); },
                                            installation, settleFrames, budget);
    }

    // ---- MCP ToolAnnotations builders (spec 2025-06-18) ---------------------
    // Behavioural hints emitted under a tool's `annotations`. Every tool here
    // sets openWorldHint:false — they all act on the local editor session, not
    // an "open world" of external systems (the spec's web-search example).

    // A tool that does not modify its environment — the signal a client uses to
    // auto-approve a diagnostic read. The frame/target capture tools count as
    // read-only: they trigger a transient one-frame diagnostic readback that
    // changes no camera, setting, file, or scene state the caller can observe.
    inline Json ReadOnlyAnnotations()
    {
        return Json{ { "readOnlyHint", true }, { "openWorldHint", false } };
    }

    // A tool that mutates transient editor/session state (camera pose, viewport
    // size, ephemeral render overrides, a shader recompile) — additive only,
    // never overwriting data, so destructiveHint:false is emitted.
    //   idempotent — the same arguments leave the editor in the same state
    //                (the camera / viewport setters); omitted otherwise (a
    //                toggle that flips, a reload that re-reads from disk).
    //                Meaningful only while readOnlyHint is false, which holds.
    inline Json MutatingAnnotations(bool idempotent)
    {
        Json a{ { "readOnlyHint", false }, { "openWorldHint", false }, { "destructiveHint", false } };
        if (idempotent)
            a["idempotentHint"] = true;
        return a;
    }

    // A mutating tool that may also overwrite or destroy data (e.g. rebasing a
    // golden PNG): destructiveHint is omitted, keeping the spec default of true.
    inline Json DestructiveMutatingAnnotations()
    {
        return Json{ { "readOnlyHint", false }, { "openWorldHint", false } };
    }

    // ---- per-domain registration (one function per McpTools*.cpp TU) -------
    // RegisterBuiltinTools calls these in a fixed order; each appends its
    // domain's tools/resources in a stable within-domain order, so tools/list
    // is grouped by toolset.

    void RegisterDiagnosticsTools(AutomationRegistry& registry);
    void RegisterSceneTools(AutomationRegistry& registry);
    void RegisterPerfTools(AutomationRegistry& registry);
    void RegisterCpuScopeRingTools(AutomationRegistry& registry);
    void RegisterStreamingResidencyTools(AutomationRegistry& registry);
    void RegisterRenderTools(AutomationRegistry& registry);
    void RegisterShaderTools(AutomationRegistry& registry);
    void RegisterResourceTools(AutomationRegistry& registry);
    void RegisterAssetTools(AutomationRegistry& registry);
    void RegisterScriptingTools(AutomationRegistry& registry);
    void RegisterCameraTools(AutomationRegistry& registry);
    void RegisterPhysicsTools(AutomationRegistry& registry);
    void RegisterInputTools(AutomationRegistry& registry);
    void RegisterBenchmarkTools(AutomationRegistry& registry);
    void RegisterEditorTools(AutomationRegistry& registry);
    // ---- problem collectors composed by olo_project_validate (#1130) -------
    //
    // Each RUNS THE HANDLER of the standalone command named in its comment and
    // returns that command's own ToolResult verbatim. That is deliberate: a
    // composite that re-implemented the sweep would be a second opinion, and the
    // acceptance criterion for the validation slice is that it reports the SAME
    // problems the editor panels show. Composing by invocation makes drift
    // impossible rather than merely unlikely. An error result means the section
    // could not run here; its text is the reason.
    ToolResult CollectAssetProblems(IAutomationHost& host);       // olo_assets_problems
    ToolResult CollectShaderProblems(IAutomationHost& host);      // olo_shader_errors
    ToolResult CollectScriptProblems(IAutomationHost& host);      // olo_script_get_last_errors
    ToolResult CollectRenderGraphProblems(IAutomationHost& host); // olo_render_validate (default sweep)

    // Structured test execution (issue #1130): olo_tests_list / olo_tests_run.
    // These run OloEngine-Tests as a CHILD PROCESS from the handler thread and
    // never marshal onto the game thread, which is how the "no renderer for the
    // CPU-only suites" constraint is met structurally rather than by a guard.
    void RegisterTestingTools(AutomationRegistry& registry);
    // Whole-project validation (issue #1130): olo_project_validate, which
    // composes the per-domain problem commands above by INVOKING THEM, so the
    // composite report and each standalone command cannot drift.
    void RegisterValidationTools(AutomationRegistry& registry);
    // The capability-discovery gateway (issue #1124). Registered LAST so the four
    // gateway tools sort after the domains in tools/list — they are the entry point
    // for a session that cannot see the rest, not part of any domain.
    //
    // The ONE domain that still takes the server (issue #1123): these four report
    // on an MCP catalogue — its exposure profile and its tools/list byte sizes — so
    // they are the adapter's own commands, registered by it into the registry.
    // Everything above is transport-independent and registers into a bare one.
    void RegisterGatewayTools(McpServer& host);
} // namespace OloEngine::MCP
