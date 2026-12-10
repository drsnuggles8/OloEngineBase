#include "OloEnginePCH.h"

#include "OloEngine/Project/GameModule/GameTrace.h"

#include "OloEngine/Core/BuildInfo.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace OloEngine
{
    namespace
    {
        using Json = nlohmann::json;

        constexpr std::string_view kBase64Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

        std::string EncodeBase64(std::span<const u8> bytes)
        {
            std::string out;
            out.reserve((bytes.size() + 2) / 3 * 4);
            for (sizet i = 0; i < bytes.size(); i += 3)
            {
                const u32 a = bytes[i];
                const u32 b = i + 1 < bytes.size() ? bytes[i + 1] : 0u;
                const u32 c = i + 2 < bytes.size() ? bytes[i + 2] : 0u;
                const u32 triple = (a << 16u) | (b << 8u) | c;
                out += kBase64Alphabet[(triple >> 18u) & 63u];
                out += kBase64Alphabet[(triple >> 12u) & 63u];
                out += i + 1 < bytes.size() ? kBase64Alphabet[(triple >> 6u) & 63u] : '=';
                out += i + 2 < bytes.size() ? kBase64Alphabet[triple & 63u] : '=';
            }
            return out;
        }

        std::vector<u8> DecodeBase64(std::string_view text)
        {
            if (text.size() % 4 != 0)
                throw std::invalid_argument("save_base64 is not base64: its length is not a multiple of 4");
            std::array<i32, 256> values{};
            values.fill(-1);
            for (sizet i = 0; i < kBase64Alphabet.size(); ++i)
                values[static_cast<u8>(kBase64Alphabet[i])] = static_cast<i32>(i);
            std::vector<u8> out;
            out.reserve(text.size() / 4 * 3);
            for (sizet i = 0; i < text.size(); i += 4)
            {
                u32 triple = 0;
                u32 padding = 0;
                for (sizet j = 0; j < 4; ++j)
                {
                    const char ch = text[i + j];
                    if (ch == '=' && i + 4 == text.size() && j >= 2)
                    {
                        ++padding;
                        triple <<= 6u;
                        continue;
                    }
                    const i32 value = values[static_cast<u8>(ch)];
                    if (value < 0 || padding > 0)
                        throw std::invalid_argument("save_base64 is not base64");
                    triple = (triple << 6u) | static_cast<u32>(value);
                }
                out.push_back(static_cast<u8>(triple >> 16u));
                if (padding < 2)
                    out.push_back(static_cast<u8>(triple >> 8u));
                if (padding < 1)
                    out.push_back(static_cast<u8>(triple));
            }
            return out;
        }

        std::string EncodeHex(std::span<const u8> bytes)
        {
            static constexpr std::string_view kDigits = "0123456789abcdef";
            std::string out;
            out.reserve(bytes.size() * 2);
            for (const u8 byte : bytes)
            {
                out += kDigits[byte >> 4u];
                out += kDigits[byte & 15u];
            }
            return out;
        }

        TArray<u8> DecodeHex(std::string_view text, std::string_view what)
        {
            if (text.size() % 2 != 0)
                throw std::invalid_argument(std::string(what) + " must be an even number of hex digits");
            TArray<u8> out;
            out.Reserve(static_cast<i32>(text.size() / 2));
            for (sizet i = 0; i < text.size(); i += 2)
            {
                u8 byte = 0;
                const auto parsed = std::from_chars(text.data() + i, text.data() + i + 2, byte, 16);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + i + 2)
                    throw std::invalid_argument(std::string(what) + " must be hex digits");
                out.Add(byte);
            }
            return out;
        }

        // u64 values travel as decimal strings: a JSON reader in another language
        // may hold numbers as doubles, and a seed or an instant past 2^53 would
        // change silently.
        Json U64(u64 value)
        {
            return std::to_string(value);
        }

        u64 ReadU64(const Json& object, const char* key)
        {
            const auto it = object.find(key);
            if (it == object.end() || !it->is_string())
                throw std::invalid_argument(std::string(key) + " must be an unsigned decimal string");
            const auto& text = it->get_ref<const std::string&>();
            u64 value = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
                throw std::invalid_argument(std::string(key) + " must be an unsigned decimal string");
            return value;
        }

        const std::string& ReadString(const Json& object, const char* key)
        {
            const auto it = object.find(key);
            if (it == object.end() || !it->is_string())
                throw std::invalid_argument(std::string(key) + " must be a string");
            return it->get_ref<const std::string&>();
        }

        u32 ReadPhase(const Json& object)
        {
            const auto it = object.find("phase");
            // A whole number, however the JSON holds it: nlohmann keeps a value built
            // in code as a signed integer.
            const bool whole = it != object.end() && (it->is_number_unsigned() || (it->is_number_integer() && it->get<i64>() >= 0));
            if (!whole || it->get<u64>() > std::numeric_limits<u32>::max())
                throw std::invalid_argument("phase must be an unsigned 32-bit number");
            return it->get<u32>();
        }

        bool ReadBool(const Json& object, const char* key)
        {
            const auto it = object.find(key);
            if (it == object.end() || !it->is_boolean())
                throw std::invalid_argument(std::string(key) + " must be true or false");
            return it->get<bool>();
        }

        const Json& ReadMember(const Json& object, const char* key, Json::value_t type)
        {
            const auto it = object.find(key);
            if (it == object.end() || it->type() != type)
                throw std::invalid_argument(std::string(key) + " is missing or has the wrong type");
            return *it;
        }

        Json PartsToJson(const std::vector<GameStateDigestPart>& parts)
        {
            Json out = Json::array();
            for (const auto& part : parts)
                out.push_back({ { "name", part.Name }, { "value", U64(part.Value) } });
            return out;
        }

        std::vector<GameStateDigestPart> PartsFromJson(const Json& parts)
        {
            if (!parts.is_array())
                throw std::invalid_argument("parts must be an array");
            std::vector<GameStateDigestPart> out;
            out.reserve(parts.size());
            for (const auto& part : parts)
                out.push_back({ ReadString(part, "name"), ReadU64(part, "value") });
            return out;
        }

        const GameModuleRegistry& RequireModule(const char* what)
        {
            const auto* module = GameModuleHost::GetActive();
            if (!module || !module->GetStateDigest() || !module->GetReplayHooks())
                throw std::runtime_error(std::string(what) + " needs an active game module with a state digest and replay hooks");
            return *module;
        }

        u32 PhaseOf(const GameReplayHooks* hooks, const Scene& scene)
        {
            return hooks && hooks->Phase ? hooks->Phase(scene) : 0u;
        }

        // Where a world is: its instant, then its phase within the instant.
        struct Position
        {
            u64 Instant = 0;
            u32 Phase = 0;
            [[nodiscard]] auto operator<=>(const Position&) const = default;
        };

        std::string CurrentContentFingerprint(const Scene& scene)
        {
            std::string reason;
            const auto content = GameModuleHost::GetSceneContentFingerprint(scene, &reason);
            return content ? content->ToString() : std::string();
        }
    } // namespace

    std::string EncodeGameCommandPayloadHex(std::span<const std::byte> payload)
    {
        return EncodeHex({ reinterpret_cast<const u8*>(payload.data()), payload.size() });
    }

    std::optional<std::vector<std::byte>> DecodeGameCommandPayloadHex(std::string_view hex, std::string* error)
    {
        try
        {
            const auto bytes = DecodeHex(hex, "the payload");
            std::vector<std::byte> out;
            out.reserve(static_cast<sizet>(bytes.Num()));
            for (const u8 byte : bytes)
                out.push_back(static_cast<std::byte>(byte));
            return out;
        }
        catch (const std::exception& e)
        {
            if (error)
                *error = e.what();
            return std::nullopt;
        }
    }

    std::string GetGameTraceBuildConfiguration()
    {
#if defined(OLO_DIST)
        return "Dist";
#elif defined(OLO_RELEASE)
        return "Release";
#elif defined(OLO_DEBUG)
        return "Debug";
#else
        return "Unknown";
#endif
    }

    void ValidateGameTraceInitial(const Json& initial)
    {
        if (!initial.is_object())
            throw std::invalid_argument("initial must be an object");
        const auto& kind = ReadString(initial, "kind");
        if (kind == "save")
            (void)ReadString(initial, "save_base64");
        else if (kind == "fixture")
        {
            (void)ReadMember(initial, "fixture", Json::value_t::object);
            (void)ReadMember(initial, "configuration", Json::value_t::object);
            (void)ReadU64(initial, "seed");
            if (const auto scene = initial.find("scene_yaml"); scene != initial.end() && !scene->is_string())
                throw std::invalid_argument("initial.scene_yaml must be the recorded scene's YAML text");
        }
        else
            throw std::invalid_argument("initial.kind must be 'save' or 'fixture'");
    }

    Json GameTraceToJson(const GameTrace& trace)
    {
        Json commands = Json::array();
        for (const auto& command : trace.Commands)
        {
            Json entry = {
                { "sequence", U64(command.Sequence) },
                { "instant", U64(command.Instant) },
                { "phase", command.Phase },
                { "point", U64(command.Point) },
                { "stepped", command.Stepped },
                { "command", command.Name },
                { "payload", EncodeHex({ command.Payload.GetData(), static_cast<sizet>(command.Payload.Num()) }) },
                { "applied", command.Applied },
            };
            if (!command.Applied)
                entry["reason"] = command.Reason;
            commands.push_back(std::move(entry));
        }
        Json checkpoints = Json::array();
        for (const auto& checkpoint : trace.Checkpoints)
        {
            checkpoints.push_back({ { "instant", U64(checkpoint.Instant) },
                                    { "phase", checkpoint.Phase },
                                    { "after_sequence", U64(checkpoint.AfterSequence) },
                                    { "digest", checkpoint.Digest },
                                    { "parts", PartsToJson(checkpoint.Parts) } });
        }
        return {
            { "format", "olo-game-trace" },
            { "format_version", GameTrace::kFormatVersion },
            { "module", trace.Module },
            { "build", { { "id", trace.BuildId }, { "configuration", trace.BuildConfiguration } } },
            { "equality", "guaranteed for the same build, configuration and content; replay by another build is best effort" },
            { "content_fingerprint", trace.ContentFingerprint.empty() ? Json(nullptr) : Json(trace.ContentFingerprint) },
            { "initial", trace.Initial },
            { "seeds", trace.Seeds },
            { "pacing", trace.Pacing },
            { "external_inputs", trace.ExternalInputs },
            { "commands", std::move(commands) },
            { "checkpoints", std::move(checkpoints) },
        };
    }

    GameTrace GameTraceFromJson(const Json& document)
    {
        if (!document.is_object() || document.value("format", std::string()) != "olo-game-trace")
            throw std::invalid_argument("not a game trace: its format is not 'olo-game-trace'");
        const auto& version = document.find("format_version");
        if (version == document.end() || !version->is_number_unsigned() || version->get<u64>() != GameTrace::kFormatVersion)
            throw std::invalid_argument(std::format("trace format_version {} is not supported; this build reads version {} only",
                                                    version == document.end() ? std::string("(missing)") : version->dump(), GameTrace::kFormatVersion));
        GameTrace trace;
        trace.Module = ReadString(document, "module");
        const auto& build = ReadMember(document, "build", Json::value_t::object);
        trace.BuildId = ReadString(build, "id");
        trace.BuildConfiguration = ReadString(build, "configuration");
        const auto content = document.find("content_fingerprint");
        if (content == document.end() || !(content->is_string() || content->is_null()))
            throw std::invalid_argument("content_fingerprint must be a string or null");
        if (content->is_string())
            trace.ContentFingerprint = content->get<std::string>();
        trace.Initial = ReadMember(document, "initial", Json::value_t::object);
        ValidateGameTraceInitial(trace.Initial);
        trace.Seeds = ReadMember(document, "seeds", Json::value_t::object);
        trace.Pacing = ReadMember(document, "pacing", Json::value_t::object);
        trace.ExternalInputs = ReadMember(document, "external_inputs", Json::value_t::array);
        if (!trace.ExternalInputs.empty())
            throw std::invalid_argument("this build records no external nondeterministic input and cannot replay any");

        u64 previousSequence = 0;
        Position previous;
        u64 previousPoint = 0;
        for (const auto& entry : ReadMember(document, "commands", Json::value_t::array))
        {
            GameTraceCommand command;
            command.Sequence = ReadU64(entry, "sequence");
            command.Instant = ReadU64(entry, "instant");
            command.Phase = ReadPhase(entry);
            command.Point = ReadU64(entry, "point");
            command.Stepped = ReadBool(entry, "stepped");
            command.Name = ReadString(entry, "command");
            command.Payload = DecodeHex(ReadString(entry, "payload"), "payload");
            command.Applied = ReadBool(entry, "applied");
            if (!command.Applied)
                command.Reason = ReadString(entry, "reason");
            const Position at{ command.Instant, command.Phase };
            if (command.Sequence != previousSequence + 1 || at < previous || command.Point < previousPoint)
                throw std::invalid_argument(std::format("command {} is out of order: sequences count up from 1, and positions and points never decrease",
                                                        command.Sequence));
            previousSequence = command.Sequence;
            previous = at;
            previousPoint = command.Point;
            trace.Commands.push_back(std::move(command));
        }
        // Commands of one point share its instant and its Stepped flag.
        for (sizet i = 1; i < trace.Commands.size(); ++i)
        {
            const auto& a = trace.Commands[i - 1];
            const auto& b = trace.Commands[i];
            if (a.Point == b.Point && (a.Instant != b.Instant || a.Phase != b.Phase || a.Stepped != b.Stepped))
                throw std::invalid_argument(std::format("commands {} and {} share a command point but not its instant", a.Sequence, b.Sequence));
        }

        const auto& checkpoints = ReadMember(document, "checkpoints", Json::value_t::array);
        if (checkpoints.empty())
            throw std::invalid_argument("a trace needs at least its start checkpoint");
        for (const auto& entry : checkpoints)
        {
            GameTraceCheckpoint checkpoint;
            checkpoint.Instant = ReadU64(entry, "instant");
            checkpoint.Phase = ReadPhase(entry);
            checkpoint.AfterSequence = ReadU64(entry, "after_sequence");
            checkpoint.Digest = ReadString(entry, "digest");
            checkpoint.Parts = PartsFromJson(ReadMember(entry, "parts", Json::value_t::array));
            if (checkpoint.AfterSequence > previousSequence)
                throw std::invalid_argument("a checkpoint follows a command the trace does not have");
            if (!trace.Checkpoints.empty())
            {
                const auto& last = trace.Checkpoints.back();
                if (checkpoint.AfterSequence < last.AfterSequence ||
                    (checkpoint.AfterSequence == last.AfterSequence &&
                     Position{ checkpoint.Instant, checkpoint.Phase } <= Position{ last.Instant, last.Phase }))
                    throw std::invalid_argument("checkpoints are out of order");
            }
            trace.Checkpoints.push_back(std::move(checkpoint));
        }
        if (trace.Checkpoints.front().AfterSequence != 0)
            throw std::invalid_argument("the first checkpoint must be the start, before any command");
        // A replay checks what its commands did only at a checkpoint that follows
        // them: the last one must follow the last command.
        if (!trace.Commands.empty() && trace.Checkpoints.back().AfterSequence != trace.Commands.back().Sequence)
            throw std::invalid_argument("the last checkpoint does not follow the last command, so nothing would check what the commands did");
        return trace;
    }

    std::string GameTraceToBlob(const GameTrace& trace)
    {
        return GameTraceToJson(trace).dump();
    }

    std::optional<GameTrace> GameTraceFromBlob(std::string_view blob, std::string* error)
    {
        try
        {
            return GameTraceFromJson(Json::parse(blob));
        }
        catch (const std::exception& e)
        {
            if (error)
                *error = e.what();
            return std::nullopt;
        }
    }

    bool SaveGameTrace(const std::filesystem::path& path, const GameTrace& trace, std::string* error)
    {
        return FileSystem::WriteFileAtomically(path, GameTraceToJson(trace).dump(1) + '\n', {}, error);
    }

    std::optional<GameTrace> LoadGameTrace(const std::filesystem::path& path, std::string* error)
    {
        std::ifstream stream(path, std::ios::binary);
        if (!stream)
        {
            if (error)
                *error = "cannot open " + path.string();
            return std::nullopt;
        }
        std::stringstream text;
        text << stream.rdbuf();
        auto trace = GameTraceFromBlob(text.str(), error);
        if (!trace && error)
            *error = path.string() + ": " + *error;
        return trace;
    }

    // ── Recorder ────────────────────────────────────────────────────────────

    std::shared_ptr<GameTraceRecorder> GameTraceRecorder::Start(Scene& scene, const Options& options, std::string* error)
    {
        try
        {
            const auto& module = RequireModule("recording a trace");
            const auto& hooks = *module.GetReplayHooks();
            auto& state = scene.GetGameState();
            if (state.Recorder)
                throw std::runtime_error("this scene is already being recorded");
            if (!scene.IsRunning())
                throw std::runtime_error("a trace records a running world; start Play first");

            auto recorder = std::make_shared<GameTraceRecorder>();
            GameTrace& trace = recorder->m_Trace;
            trace.Module = std::string(GameModuleHost::GetActiveName());
            trace.BuildId = BuildInfo::GetBuildId();
            trace.BuildConfiguration = GetGameTraceBuildConfiguration();
            trace.ContentFingerprint = CurrentContentFingerprint(scene);
            if (!options.Initial.is_null())
            {
                // Refused here, not when the finished trace fails to load.
                ValidateGameTraceInitial(options.Initial);
                trace.Initial = options.Initial;
            }
            else
            {
                const auto save = SaveGameSerializer::CaptureSceneState(scene);
                if (save.empty())
                    throw std::runtime_error("the world could not be captured as a save-game for the trace's initial state");
                trace.Initial = { { "kind", "save" }, { "save_base64", EncodeBase64(save) } };
            }
            trace.Seeds = hooks.DescribeSeeds ? hooks.DescribeSeeds(scene) : Json::object();
            trace.Pacing = hooks.DescribePacing ? hooks.DescribePacing(scene) : Json::object();

            recorder->m_Interval = options.CheckpointInterval ? options.CheckpointInterval : hooks.CheckpointInterval;
            const u64 instant = hooks.Instant(scene);
            recorder->m_LastStepInstant = instant;
            recorder->m_LastStepPhase = PhaseOf(&hooks, scene);
            recorder->m_NextDue = recorder->m_Interval ? (instant / recorder->m_Interval + 1) * recorder->m_Interval : std::numeric_limits<u64>::max();
            recorder->m_WorldEpoch = state.Commands.GetWorldEpoch();
            recorder->TakeCheckpoint(scene, instant);

            std::weak_ptr<GameTraceRecorder> weak = recorder;
            recorder->m_ObserverHandle = state.Commands.AddObserver([weak](const Scene& observed, const GameCommandRecord& record)
                                                                    {
                                                                        if (const auto self = weak.lock())
                                                                            self->OnCommand(observed, record); });
            state.AfterStep = [weak](Scene& stepped)
            {
                if (const auto self = weak.lock())
                    self->OnStep(stepped);
            };
            state.Recorder = recorder;
            OLO_CORE_INFO("[GameTrace] Recording '{}' from simulated instant {} (initial state: {}).", trace.Module, instant,
                          trace.Initial.value("kind", std::string("?")));
            return recorder;
        }
        catch (const std::exception& e)
        {
            if (error)
                *error = e.what();
            return nullptr;
        }
    }

    std::shared_ptr<GameTraceRecorder> GameTraceRecorder::Find(Scene& scene)
    {
        const auto* state = scene.FindGameState();
        return state ? state->Recorder : nullptr;
    }

    void GameTraceRecorder::OnCommand(const Scene& scene, const GameCommandRecord& record)
    {
        const auto* module = GameModuleHost::GetActive();
        const auto* hooks = module ? module->GetReplayHooks() : nullptr;
        GameTraceCommand command;
        command.Sequence = m_Trace.Commands.size() + 1;
        command.Instant = hooks ? hooks->Instant(scene) : 0;
        command.Phase = PhaseOf(hooks, scene);
        command.Point = record.Point;
        command.Stepped = record.Stepped;
        command.Name = std::string(record.Name);
        command.Payload.Reserve(static_cast<i32>(record.Payload.size()));
        for (const std::byte byte : record.Payload)
            command.Payload.Add(std::to_integer<u8>(byte));
        command.Applied = record.Status == GameCommandStatus::Applied;
        if (!command.Applied)
            command.Reason = std::string(record.Reason);
        m_Trace.Commands.push_back(std::move(command));
    }

    void GameTraceRecorder::OnStep(Scene& scene)
    {
        const auto* module = GameModuleHost::GetActive();
        const auto* hooks = module ? module->GetReplayHooks() : nullptr;
        if (!hooks)
            return;
        const u64 instant = hooks->Instant(scene);
        const u32 phase = PhaseOf(hooks, scene);
        if (instant == m_LastStepInstant && phase == m_LastStepPhase)
            return;
        m_LastStepInstant = instant;
        m_LastStepPhase = phase;
        if (instant < m_NextDue)
            return;
        TakeCheckpoint(scene, instant);
        m_NextDue = (instant / m_Interval + 1) * m_Interval;
    }

    GameTraceCheckpoint GameTraceRecorder::MakeCheckpoint(const Scene& scene, u64 instant, u64 afterSequence)
    {
        GameTraceCheckpoint checkpoint;
        checkpoint.Instant = instant;
        checkpoint.AfterSequence = afterSequence;
        const auto* module = GameModuleHost::GetActive();
        if (!module || !module->GetStateDigest())
            return checkpoint;
        checkpoint.Phase = PhaseOf(module->GetReplayHooks(), scene);
        checkpoint.Digest = module->GetStateDigest()(scene).ToString();
        if (const auto* hooks = module->GetReplayHooks(); hooks && hooks->DigestParts)
            checkpoint.Parts = hooks->DigestParts(scene);
        return checkpoint;
    }

    void GameTraceRecorder::TakeCheckpoint(const Scene& scene, u64 instant)
    {
        m_Trace.Checkpoints.push_back(MakeCheckpoint(scene, instant, m_Trace.Commands.size()));
    }

    void GameTraceRecorder::Detach(Scene& scene)
    {
        if (!scene.FindGameState())
            return;
        auto& state = scene.GetGameState();
        if (state.Recorder.get() != this)
            return;
        state.Commands.RemoveObserver(m_ObserverHandle);
        state.AfterStep = {};
        // Last: it may hold the only reference to this recorder.
        const auto keepAlive = std::move(state.Recorder);
    }

    std::optional<GameTrace> GameTraceRecorder::Finish(Scene& scene, std::string* error)
    {
        auto trace = Preview(scene, error);
        if (trace)
            Detach(scene);
        return trace;
    }

    std::optional<GameTrace> GameTraceRecorder::Preview(Scene& scene, std::string* error) const
    {
        const auto self = Find(scene);
        if (self.get() != this)
        {
            if (error)
                *error = "this recorder is no longer attached to the scene: its world stopped, or a save-game was restored";
            return std::nullopt;
        }
        if (scene.GetGameState().Commands.GetWorldEpoch() != m_WorldEpoch)
        {
            if (error)
                *error = "the world was replaced (a save-game was restored) while recording; start a new trace from the restored world";
            return std::nullopt;
        }
        const auto* module = GameModuleHost::GetActive();
        const auto* hooks = module ? module->GetReplayHooks() : nullptr;
        if (!hooks)
        {
            if (error)
                *error = "the game module that was recorded is no longer active";
            return std::nullopt;
        }
        const u64 instant = hooks->Instant(scene);
        GameTrace trace = m_Trace;
        // The end, unless the last checkpoint already is the state now: the same
        // position after the same command, and the same digest.
        auto end = MakeCheckpoint(scene, instant, trace.Commands.size());
        const auto& last = trace.Checkpoints.back();
        if (last.Instant != end.Instant || last.Phase != end.Phase || last.AfterSequence != end.AfterSequence)
            trace.Checkpoints.push_back(std::move(end));
        else if (last.Digest != end.Digest)
        {
            // The state changed at one position with no command between: nothing
            // a replay could stop on tells the two apart.
            if (error)
                *error = "the state changed without the clock or a command moving it, so the end cannot be told from the last checkpoint";
            return std::nullopt;
        }
        OLO_CORE_INFO("[GameTrace] Recorded {} commands and {} checkpoints up to simulated instant {}.", trace.Commands.size(),
                      trace.Checkpoints.size(), instant);
        return trace;
    }

    void GameTraceRecorder::Cancel(Scene& scene)
    {
        Detach(scene);
    }

    // ── Replay ──────────────────────────────────────────────────────────────

    Ref<Scene> CreateGameTraceScene(const GameTrace& trace, std::string* error)
    {
        try
        {
            (void)RequireModule("replaying a trace");
            if (trace.Module != GameModuleHost::GetActiveName())
                throw std::runtime_error(std::format("the trace was recorded with the game module '{}', and '{}' is active", trace.Module,
                                                     GameModuleHost::GetActiveName()));
            const auto& kind = trace.Initial.at("kind").get_ref<const std::string&>();
            if (kind == "fixture")
            {
                const auto recorded = trace.Initial.find("scene_yaml");
                const std::string* sceneYaml = recorded != trace.Initial.end() ? &recorded->get_ref<const std::string&>() : nullptr;
                auto scene = PrepareGameFixtureScene(trace.Initial.at("fixture"), trace.Initial.at("configuration"), ReadU64(trace.Initial, "seed"), sceneYaml);
                scene->OnRuntimeStart();
                return scene;
            }
            const auto save = DecodeBase64(trace.Initial.at("save_base64").get_ref<const std::string&>());
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            scene->OnRuntimeStart();
            if (!SaveGameSerializer::RestoreSceneState(*scene, save))
            {
                scene->OnRuntimeStop();
                throw std::runtime_error("the trace's initial save-game did not restore (see the log for why)");
            }
            return scene;
        }
        catch (const std::exception& e)
        {
            if (error)
                *error = e.what();
            return nullptr;
        }
    }

    GameReplayReport ReplayGameTrace(Scene& scene, const GameTrace& trace, const GameReplayOptions& options)
    {
        GameReplayReport report;
        const auto* module = GameModuleHost::GetActive();
        const auto* hooks = module ? module->GetReplayHooks() : nullptr;
        report.SameBuild = trace.BuildId == BuildInfo::GetBuildId() && trace.BuildConfiguration == GetGameTraceBuildConfiguration();
        report.SameContent = trace.ContentFingerprint == CurrentContentFingerprint(scene);
        auto fail = [&report](GameReplayMismatch mismatch)
        {
            report.Matched = false;
            report.Mismatch = std::move(mismatch);
            return report;
        };
        if (!hooks || !module->GetStateDigest())
            return fail({ .Kind = "unsupported", .Message = "no active game module with a state digest and replay hooks" });
        if (trace.Module != GameModuleHost::GetActiveName())
            return fail({ .Kind = "unsupported", .Message = "the trace was recorded with the game module '" + trace.Module + "'" });
        // A recorder on the same scene would record the replay's own commands as
        // if they were the world's.
        if (GameTraceRecorder::Find(scene))
            return fail({ .Kind = "unsupported", .Message = "the scene is being recorded; finish or cancel the recording before replaying on it" });
        if (options.Pace == GameReplayPace::Level && (options.Level == 0 || options.Level > hooks->MaxPaceLevel))
            return fail({ .Kind = "unsupported",
                          .Message = std::format("pacing level {} is not one of the module's levels 1 to {}", options.Level, hooks->MaxPaceLevel) });
        report.Pacing = hooks->DescribePacing ? hooks->DescribePacing(scene) : Json::object();

        auto& queue = scene.GetGameState().Commands;
        const auto& commands = trace.Commands;
        const auto& checkpoints = trace.Checkpoints;
        auto position = [&]
        { return Position{ hooks->Instant(scene), PhaseOf(hooks, scene) }; };
        auto describe = [](Position at)
        { return std::format("{} (phase {})", at.Instant, at.Phase); };

        // Replay ids are not the recording's: map them back to trace sequences.
        std::unordered_map<u64, u64> sequenceById;
        // The first command divergence; it outranks a checkpoint that differs
        // because of it.
        std::optional<GameReplayMismatch> verdictMismatch;
        auto noteVerdict = [&](GameReplayMismatch mismatch)
        {
            if (!verdictMismatch || *mismatch.CommandSequence < *verdictMismatch->CommandSequence)
                verdictMismatch = std::move(mismatch);
        };
        const u64 observer = queue.AddObserver([&](const Scene&, const GameCommandRecord& record)
                                               {
                                                   const auto it = sequenceById.find(record.Id);
                                                   if (it == sequenceById.end())
                                                       return;
                                                   const auto& expected = commands[it->second - 1];
                                                   const bool applied = record.Status == GameCommandStatus::Applied;
                                                   if (applied == expected.Applied)
                                                       return;
                                                   noteVerdict({ .Kind = "command_verdict",
                                                                 .Instant = expected.Instant,
                                                                 .AfterSequence = expected.Sequence - 1,
                                                                 .CommandSequence = expected.Sequence,
                                                                 .Expected = expected.Applied ? "applied" : "refused: " + expected.Reason,
                                                                 .Actual = applied ? "applied" : "refused: " + std::string(record.Reason),
                                                                 .Message = std::format("command {} '{}' at instant {} was {} in the recording and {} in the replay",
                                                                                        expected.Sequence, expected.Name, expected.Instant,
                                                                                        expected.Applied ? "applied" : "refused", applied ? "applied" : "refused") }); });
        // The trace holds every command that reached the command point, whatever
        // submitted it: anything a script would submit again now is refused.
        queue.SetReplayOnly(true);
        const u64 epoch = queue.GetWorldEpoch();
        // However the replay ends (a mismatch, or a callback that throws), the
        // scene is handed back: no observer, no replay-only mode, no queued
        // replay command left to land later, the module's own pacing.
        struct Restore
        {
            std::function<void()> Run;
            ~Restore()
            {
                Run();
            }
        } restore{ [&]
                   {
                       queue.RemoveObserver(observer);
                       queue.RefusePending("the replay ended before its command point applied it");
                       queue.SetReplayOnly(false);
                       hooks->SetDrive(scene, {});
                   } };

        sizet nextCommand = 0;
        sizet nextCheckpoint = 0;
        u64 appliedThrough = 0;

        auto drive = [&](u64 limit)
        {
            GameReplayDrive request;
            request.Limit = limit;
            request.Pace = options.Pace;
            request.Level = options.Level;
            hooks->SetDrive(scene, request);
        };
        auto step = [&]
        {
            if (options.BeforeStep)
                options.BeforeStep(scene);
            if (options.Step)
                options.Step(scene);
            else
                scene.OnUpdateRuntime(Timestep{ options.StepSeconds });
            ++report.EngineSteps;
        };
        auto checkpointAt = [&](sizet index)
        { return Position{ checkpoints[index].Instant, checkpoints[index].Phase }; };
        auto commandAt = [&](sizet index)
        { return Position{ commands[index].Instant, commands[index].Phase }; };
        // Compares every checkpoint that is due now. False on a mismatch.
        auto compareDue = [&]() -> bool
        {
            while (nextCheckpoint < checkpoints.size())
            {
                const auto& checkpoint = checkpoints[nextCheckpoint];
                if (checkpoint.AfterSequence > appliedThrough)
                    return true;
                const Position now = position();
                const Position due = checkpointAt(nextCheckpoint);
                if (now < due)
                    return true;
                if (now > due)
                {
                    report.Mismatch = GameReplayMismatch{ .Kind = "overshot",
                                                          .Checkpoint = nextCheckpoint,
                                                          .Instant = checkpoint.Instant,
                                                          .AfterSequence = checkpoint.AfterSequence,
                                                          .Expected = describe(due),
                                                          .Actual = describe(now),
                                                          .Message = std::format("the replay passed checkpoint {} at {} without stopping on it, at {}",
                                                                                 nextCheckpoint, describe(due), describe(now)) };
                    return false;
                }
                if (options.BeforeCheckpoint)
                    options.BeforeCheckpoint(scene, checkpoint);
                const auto actual = module->GetStateDigest()(scene).ToString();
                if (actual != checkpoint.Digest)
                {
                    GameReplayMismatch mismatch{ .Kind = "digest",
                                                 .Checkpoint = nextCheckpoint,
                                                 .Instant = checkpoint.Instant,
                                                 .AfterSequence = checkpoint.AfterSequence,
                                                 .Expected = checkpoint.Digest,
                                                 .Actual = actual };
                    if (hooks->DigestParts)
                    {
                        const auto parts = hooks->DigestParts(scene);
                        for (const auto& recorded : checkpoint.Parts)
                        {
                            const auto found = std::ranges::find(parts, recorded.Name, &GameStateDigestPart::Name);
                            if (found == parts.end() || found->Value != recorded.Value)
                                mismatch.DifferingParts.push_back(recorded.Name);
                        }
                        for (const auto& part : parts)
                        {
                            if (std::ranges::find(checkpoint.Parts, part.Name, &GameStateDigestPart::Name) == checkpoint.Parts.end())
                                mismatch.DifferingParts.push_back(part.Name);
                        }
                    }
                    std::string named;
                    for (const auto& part : mismatch.DifferingParts)
                        named += (named.empty() ? "" : ", ") + part;
                    mismatch.Message = std::format("checkpoint {} at instant {} (after command {}) diverged: {}", nextCheckpoint, checkpoint.Instant,
                                                   checkpoint.AfterSequence, named.empty() ? std::string("no part names it") : "differs in " + named);
                    report.Mismatch = std::move(mismatch);
                    return false;
                }
                ++report.CheckpointsCompared;
                ++nextCheckpoint;
            }
            return true;
        };

        u32 idleSteps = 0;
        Position last = position();
        while (true)
        {
            // A trace never holds a world replacement (the recorder refuses to
            // finish one); a hand-made trace that restores a save-game ends here,
            // because the replay's observer and drive did not survive it.
            if (queue.GetWorldEpoch() != epoch)
            {
                report.Mismatch = GameReplayMismatch{ .Kind = "world_replaced",
                                                      .Instant = hooks->Instant(scene),
                                                      .AfterSequence = appliedThrough,
                                                      .Message = std::format("the world was replaced (a save-game restored) after command {}; a trace cannot replay that",
                                                                             appliedThrough) };
                break;
            }
            if (verdictMismatch || !compareDue())
                break;
            if (nextCheckpoint == checkpoints.size() && nextCommand == commands.size())
                break;
            if (report.EngineSteps >= options.MaxSteps)
            {
                report.Mismatch = GameReplayMismatch{ .Kind = "stalled", .Instant = hooks->Instant(scene), .AfterSequence = appliedThrough, .Message = std::format("the replay used its {} engine steps", options.MaxSteps) };
                break;
            }
            const Position now = position();

            // A checkpoint that follows only applied commands comes first.
            if (nextCheckpoint < checkpoints.size() && checkpoints[nextCheckpoint].AfterSequence <= appliedThrough)
            {
                drive(checkpoints[nextCheckpoint].Instant);
                step();
            }
            else if (nextCommand < commands.size() && commandAt(nextCommand) > now)
            {
                // Its instant, or the same instant at a later phase: the step's
                // processing of the instant brings the phase forward.
                drive(commands[nextCommand].Instant);
                step();
            }
            else if (nextCommand < commands.size() && commandAt(nextCommand) == now)
            {
                // One recorded command point: submit its batch, then apply it the
                // way the recording did.
                const u64 point = commands[nextCommand].Point;
                const bool stepped = commands[nextCommand].Stepped;
                while (nextCommand < commands.size() && commands[nextCommand].Point == point)
                {
                    const auto& command = commands[nextCommand];
                    const auto bytes = std::as_bytes(std::span(command.Payload.GetData(), static_cast<sizet>(command.Payload.Num())));
                    const auto receipt = queue.SubmitReplayed(scene, command.Name, bytes);
                    ++report.CommandsInjected;
                    if (receipt.Accepted)
                        sequenceById.emplace(receipt.Id, command.Sequence);
                    else if (command.Applied)
                    {
                        // Refused at submit: the same verdict the command point would
                        // give, reached earlier. Only a recorded "applied" diverges.
                        noteVerdict({ .Kind = "command_verdict",
                                      .Instant = command.Instant,
                                      .AfterSequence = command.Sequence - 1,
                                      .CommandSequence = command.Sequence,
                                      .Expected = "applied",
                                      .Actual = "refused at submit: " + receipt.Reason,
                                      .Message = std::format("command {} '{}' at instant {} was applied in the recording and refused in the replay: {}",
                                                             command.Sequence, command.Name, command.Instant, receipt.Reason) });
                    }
                    appliedThrough = command.Sequence;
                    ++nextCommand;
                }
                // A divergent point is not applied: the restore refuses what it queued.
                if (verdictMismatch)
                    break;
                if (stepped)
                {
                    // The step's systems run after its command point and may move
                    // the clock: cap it at whatever comes next.
                    u64 limit = now.Instant;
                    if (nextCheckpoint < checkpoints.size() && checkpoints[nextCheckpoint].AfterSequence <= appliedThrough)
                        limit = checkpoints[nextCheckpoint].Instant;
                    else if (nextCommand < commands.size())
                        limit = commands[nextCommand].Instant;
                    drive(limit);
                    step();
                }
                else
                    scene.ApplyGameCommands(/*stepped=*/false);
                idleSteps = 0;
                last = position();
                continue;
            }
            else
            {
                const auto& command = commands[nextCommand];
                report.Mismatch = GameReplayMismatch{ .Kind = "overshot",
                                                      .Instant = command.Instant,
                                                      .AfterSequence = appliedThrough,
                                                      .CommandSequence = command.Sequence,
                                                      .Expected = describe(commandAt(nextCommand)),
                                                      .Actual = describe(now),
                                                      .Message = std::format("the replay reached {} before command {} at {} could be applied", describe(now),
                                                                             command.Sequence, describe(commandAt(nextCommand))) };
                break;
            }

            const Position after = position();
            idleSteps = after == last ? idleSteps + 1 : 0;
            last = after;
            if (idleSteps >= options.StallSteps)
            {
                report.Mismatch = GameReplayMismatch{ .Kind = "stalled",
                                                      .Instant = after.Instant,
                                                      .AfterSequence = appliedThrough,
                                                      .Message = std::format("the clock stayed at {} for {} engine steps", describe(after), idleSteps) };
                break;
            }
        }
        // A command that diverged is the first divergence, before any checkpoint
        // that differs because of it.
        if (verdictMismatch)
            report.Mismatch = std::move(verdictMismatch);
        report.Matched = !report.Mismatch;
        return report;
    }

    Json GameReplayReportToJson(const GameReplayReport& report)
    {
        Json out = {
            { "matched", report.Matched },
            { "checkpoints_compared", report.CheckpointsCompared },
            { "commands_injected", report.CommandsInjected },
            { "engine_steps", report.EngineSteps },
            { "same_build", report.SameBuild },
            { "same_content", report.SameContent },
            { "equality", report.SameBuild && report.SameContent ? "guaranteed: same build, configuration and content"
                                                                 : "best effort: the trace was recorded by another build or with other content" },
            { "pacing", report.Pacing },
            { "mismatch", nullptr },
        };
        if (report.Mismatch)
        {
            const auto& m = *report.Mismatch;
            out["mismatch"] = {
                { "kind", m.Kind },
                { "checkpoint", m.Checkpoint ? Json(*m.Checkpoint) : Json(nullptr) },
                { "instant", U64(m.Instant) },
                { "after_sequence", U64(m.AfterSequence) },
                { "command_sequence", m.CommandSequence ? U64(*m.CommandSequence) : Json(nullptr) },
                { "expected", m.Expected },
                { "actual", m.Actual },
                { "differing_parts", m.DifferingParts },
                { "message", m.Message },
            };
        }
        return out;
    }
} // namespace OloEngine
