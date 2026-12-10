#pragma once

// Command traces and deterministic replay (issue #1849).
//
// A TRACE records what cannot be regenerated, so that replaying it from its
// initial state reaches the same state digest at the same simulated instants:
//
//   - the initial conditions: a save-game captured when recording began, or a
//     fixture the runner can rebuild exactly (fixture, configuration, seed);
//   - every externally supplied authoritative command (player, scenario, test
//     driver, console, MCP), with the simulated instant and the command point it
//     landed on, its payload bytes and the verdict it got;
//   - the content fingerprint (#1843), the build and configuration, the seeds and
//     RNG state, and the module's pacing configuration;
//   - external nondeterministic input. None exists today; the list is in the
//     format so that the first one has a place to go.
//
// Deterministic internal events (a guest's decision, an accrual, a lift arrival,
// a weather change) are NOT in a trace: replay regenerates them. Diagnostic
// logging is separate and optional.
//
// CHECKPOINTS are keyed by simulated instant, never by engine step (D-4): each
// holds the digest at an instant after a given command, and its named parts. A
// replay caps the module's clock at each checkpoint instant and command instant
// (GameReplayDrive) and paces it however it likes in between: the state at an
// instant may not depend on that, which is what the foundation invariance suite
// proves.
//
// EQUALITY is guaranteed for the same build, configuration and content. A trace
// replayed by another build is best effort, and the report says so.
//
// ATTACHING a trace to feedback (#1852): a trace is one JSON document. Attach the
// file (SaveGameTrace) or its text (GameTraceToBlob); GameTraceFromBlob and
// LoadGameTrace read either back.
//
// While a replay drives a world it is the world's only source of commands: a
// script that submits from OnCreate or OnUpdate is refused, because the trace
// already holds what it submitted when the world was recorded.
//
// The engine owns this container and the driver; what a command means and where
// a module's checkpoints come from stay in the module (ADR 0027).

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Project/GameModule/GameWorld.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine
{
    class Scene;
    struct GameCommandRecord;

    struct GameTraceCommand
    {
        // 1, 2, 3 ... in the order the recording applied them.
        u64 Sequence = 0;
        // The module's simulated instant at the command point, and its phase within
        // that instant (GameReplayHooks::Phase).
        u64 Instant = 0;
        u32 Phase = 0;
        // Commands with the same Point were applied as one batch.
        u64 Point = 0;
        // Whether a simulation step ran after that command point (false: a
        // paused frame applied it and no system ran).
        bool Stepped = true;
        std::string Name;
        TArray<u8> Payload;
        // The recording's verdict. A replay that reaches another one diverged.
        bool Applied = true;
        std::string Reason;
    };

    struct GameTraceCheckpoint
    {
        u64 Instant = 0;
        u32 Phase = 0;
        // Taken after the command with this sequence was applied (0: before any).
        u64 AfterSequence = 0;
        // GameStateDigest::ToString().
        std::string Digest;
        std::vector<GameStateDigestPart> Parts;
    };

    struct GameTrace
    {
        // Bumped on any change to the document's shape or meaning. A reader
        // refuses every other version.
        static constexpr u32 kFormatVersion = 1;

        std::string Module;
        std::string BuildId;
        std::string BuildConfiguration;
        // Empty when the module declares no content.
        std::string ContentFingerprint;
        // {"kind":"save","save_base64":...} or
        // {"kind":"fixture","fixture":{...},"configuration":{...},"seed":"42"},
        // with "scene_yaml" when the fixture names a scene: the scene as recorded,
        // which a replay loads instead of today's file (GameFixtureTraceInitial).
        nlohmann::json Initial;
        nlohmann::json Seeds = nlohmann::json::object();
        nlohmann::json Pacing = nlohmann::json::object();
        nlohmann::json ExternalInputs = nlohmann::json::array();
        // std::vector: the elements hold std::string
        // (docs/agent-rules/engine-owned-containers.md).
        std::vector<GameTraceCommand> Commands;
        // In the order they were taken; the first is the start.
        std::vector<GameTraceCheckpoint> Checkpoints;
    };

    // Throws std::invalid_argument naming what is wrong with a trace's initial
    // state description.
    void ValidateGameTraceInitial(const nlohmann::json& initial);

    // The build that is running, as a trace records it.
    [[nodiscard]] std::string GetGameTraceBuildConfiguration();

    [[nodiscard]] nlohmann::json GameTraceToJson(const GameTrace& trace);
    // Throws std::invalid_argument naming what is wrong (another format version
    // included).
    [[nodiscard]] GameTrace GameTraceFromJson(const nlohmann::json& document);

    // The text form, for attaching to feedback or a report.
    [[nodiscard]] std::string GameTraceToBlob(const GameTrace& trace);
    [[nodiscard]] std::optional<GameTrace> GameTraceFromBlob(std::string_view blob, std::string* error = nullptr);
    [[nodiscard]] bool SaveGameTrace(const std::filesystem::path& path, const GameTrace& trace, std::string* error = nullptr);
    [[nodiscard]] std::optional<GameTrace> LoadGameTrace(const std::filesystem::path& path, std::string* error = nullptr);

    // Records a trace of one running scene. Start it after the scene's runtime
    // started; it watches the scene's command point and the end of every step
    // until Finish or Cancel.
    class GameTraceRecorder
    {
      public:
        struct Options
        {
            // A reproducible description of the initial state (the fixture runner
            // passes its fixture). Empty: capture a save-game.
            nlohmann::json Initial;
            // Instants between periodic checkpoints. 0: the module's default.
            u64 CheckpointInterval = 0;
        };

        // Null, with the reason, when the scene has no active module with a digest
        // and replay hooks, when its game state is already recorded, or when the
        // save-game capture fails.
        [[nodiscard]] static std::shared_ptr<GameTraceRecorder> Start(Scene& scene, const Options& options, std::string* error = nullptr);
        // The recorder attached to a scene, or null.
        [[nodiscard]] static std::shared_ptr<GameTraceRecorder> Find(Scene& scene);

        // Takes the end checkpoint and detaches. Empty, with the reason, when the
        // world was replaced (a save-game restored) while recording.
        [[nodiscard]] std::optional<GameTrace> Finish(Scene& scene, std::string* error = nullptr);
        // The trace as Finish would return it, with the recorder still attached:
        // write it first, then Cancel, so a failed write loses nothing.
        [[nodiscard]] std::optional<GameTrace> Preview(Scene& scene, std::string* error = nullptr) const;
        void Cancel(Scene& scene);

        [[nodiscard]] const GameTrace& Peek() const
        {
            return m_Trace;
        }

        GameTraceRecorder(const GameTraceRecorder&) = delete;
        GameTraceRecorder& operator=(const GameTraceRecorder&) = delete;
        GameTraceRecorder() = default;

      private:
        void OnCommand(const Scene& scene, const GameCommandRecord& record);
        void OnStep(Scene& scene);
        void TakeCheckpoint(const Scene& scene, u64 instant);
        [[nodiscard]] static GameTraceCheckpoint MakeCheckpoint(const Scene& scene, u64 instant, u64 afterSequence);
        void Detach(Scene& scene);

        GameTrace m_Trace;
        u64 m_Interval = 0;
        u64 m_NextDue = 0;
        u64 m_LastStepInstant = 0;
        u32 m_LastStepPhase = 0;
        u64 m_WorldEpoch = 0;
        u64 m_ObserverHandle = 0;
    };

    struct GameReplayOptions
    {
        // How the clock runs between the instants the driver needs. Its Limit is
        // the driver's to set.
        GameReplayPace Pace = GameReplayPace::AsFastAsPossible;
        u32 Level = 0;
        // The engine step the driver feeds (Scene::OnUpdateRuntime).
        f32 StepSeconds = 1.0f / 60.0f;
        // How one engine step is driven, when not OnUpdateRuntime(StepSeconds):
        // the editor's fixed-step accumulator, for the interactive-versus-headless
        // check. It must run exactly one simulation step.
        std::function<void(Scene&)> Step;
        // Steps in a row that move neither the clock nor a command before the
        // replay is declared stalled.
        u32 StallSteps = 100'000;
        u64 MaxSteps = 50'000'000;
        // Called before each engine step, and before each checkpoint is compared:
        // where a test varies what must not matter (a camera), or injects a
        // divergence for the negative control.
        std::function<void(Scene&)> BeforeStep;
        std::function<void(Scene&, const GameTraceCheckpoint&)> BeforeCheckpoint;
    };

    struct GameReplayMismatch
    {
        // "digest", "command_verdict", "overshot", "stalled", "world_replaced"
        // (the world was replaced during the replay), or "unsupported" (no module
        // with replay hooks, another module, a scene being recorded, or a pacing
        // level the module does not have).
        std::string Kind;
        // Of the first diverging checkpoint, when Kind is "digest" or "overshot".
        std::optional<sizet> Checkpoint;
        u64 Instant = 0;
        u64 AfterSequence = 0;
        // Of the diverging command, when Kind is "command_verdict".
        std::optional<u64> CommandSequence;
        std::string Expected;
        std::string Actual;
        // The digest parts (sections, RNG domains) that differ.
        std::vector<std::string> DifferingParts;
        std::string Message;
    };

    struct GameReplayReport
    {
        bool Matched = false;
        sizet CheckpointsCompared = 0;
        sizet CommandsInjected = 0;
        u64 EngineSteps = 0;
        std::optional<GameReplayMismatch> Mismatch;
        // Same build, configuration and content as the recording: equality is
        // guaranteed. Otherwise the replay is best effort, and labelled so.
        bool SameBuild = false;
        bool SameContent = false;
        nlohmann::json Pacing = nlohmann::json::object();
    };

    // Builds the trace's initial state in a fresh scene, with rendering off, and
    // starts its runtime. Null, with the reason, when the active module cannot
    // (another module, a save that does not restore, a fixture it refuses).
    [[nodiscard]] Ref<Scene> CreateGameTraceScene(const GameTrace& trace, std::string* error = nullptr);

    // Replays `trace` on `scene`, which holds its initial state with the runtime
    // started (CreateGameTraceScene). Stops at the first mismatch.
    [[nodiscard]] GameReplayReport ReplayGameTrace(Scene& scene, const GameTrace& trace, const GameReplayOptions& options = {});

    [[nodiscard]] nlohmann::json GameReplayReportToJson(const GameReplayReport& report);

    // Command payloads as text, the form traces, fixtures, the server console and
    // MCP use: lowercase or uppercase hex, two digits per byte, no separators.
    [[nodiscard]] std::string EncodeGameCommandPayloadHex(std::span<const std::byte> payload);
    [[nodiscard]] std::optional<std::vector<std::byte>> DecodeGameCommandPayloadHex(std::string_view hex, std::string* error = nullptr);
} // namespace OloEngine
