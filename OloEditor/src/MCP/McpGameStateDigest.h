#pragma once

// Shared, editor-side schema and result shaping for the read-only MCP tool
// `olo_game_state_digest` (issue #1841): the active game module's digest of its
// authoritative simulation state, for the open scene, as the editor sees it.
//
// The digest is the module's (GameModuleRegistry::SetStateDigest); OloServer
// prints the same value with its console command `digest`, and the module's own
// tests compute it in-process. Comparing the three is how "the editor and the
// headless server agree on the state" is checked.
//
// Header-only and editor-free (the schema DSL, the engine's GameStateDigest and
// Json), so the unit test pins the payload without linking McpTools.cpp.

#include "MCP/McpSchemaBuilder.h"
#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Project/GameModule/GameModule.h"

#include <nlohmann/json.hpp>

#include <format>
#include <optional>
#include <string>

namespace OloEngine::MCP::GameStateDigestTool
{
    using Json = nlohmann::json;

    // What the handler gathers on the main thread.
    struct Facts
    {
        bool HasActiveScene = false;
        bool IsPlaying = false;
        // The scene's simulation tick: a digest is a statement about one step.
        u64 SimulationTick = 0;
        // The game's own simulated instant (GameReplayHooks::Instant); empty when no
        // active module has a clock.
        std::optional<u64> Instant;
        std::string ModuleName; // empty when no module is active
        std::optional<GameStateDigest> Digest;
        // Why there is no digest, as a sentence (no scene, no module, no digest).
        std::string Reason;
        // The fingerprint of the content definitions in use (issue #1843), and why
        // there is none when it is empty.
        std::optional<ContentFingerprint> Content;
        std::string ContentReason;
    };

    [[nodiscard]] inline Json OutputSchema()
    {
        return Schema::Object()
            .Prop("hasActiveScene", Schema::Bool().Desc("Whether a scene is loaded."))
            .Prop("isPlaying", Schema::Bool().Desc("Whether the editor is in Play mode (the digest is of the playing copy then)."))
            .Prop("available", Schema::Bool().Desc("Whether a digest was computed. False when no scene is loaded, no game module is active, or the active module registers no digest; `reason` says which."))
            .Prop("reason", Schema::String().Desc("Why no digest is available (only when available is false)."))
            .Prop("module", Schema::String().Desc("The active game module's name (only when one is active)."))
            .Prop("simulationTick", Schema::Int().Min(0).Desc("The scene's simulation tick the digest describes (only when a scene is loaded)."))
            .Prop("instant", Schema::String().Desc("The game's simulated instant, in the module's own units, as a decimal string (only when the active module has a clock)."))
            .Prop("digest", Schema::String().Desc("The digest as '<scheme>-v<version>:<16 hex digits>', the form OloServer's `digest` command and the module's tests print (only when available)."))
            .Prop("scheme", Schema::String().Desc("The digest definition's name (only when available)."))
            .Prop("version", Schema::Int().Min(0).Desc("The digest definition's version; digests of different versions never compare equal (only when available)."))
            .Prop("value", Schema::String().Desc("The 64-bit digest value as 16 lowercase hex digits (only when available)."))
            .Prop("nanCount", Schema::Int().Min(0).Desc("NaNs the authoritative state held, each digested as the canonical NaN; should be 0 (only when available)."))
            .Prop("contentFingerprint", Schema::String().Desc("The fingerprint of the active module's content definitions as '<scheme>-v<version>:<16 hex digits>', the form OloServer's `digest` command prints (only when content is available)."))
            .Prop("contentDefinitionCount", Schema::Int().Min(0).Desc("Definitions the content fingerprint covers (only when content is available)."))
            .Prop("contentReason", Schema::String().Desc("Why there is no content fingerprint: no module, no content types, or refused content (only when it is absent)."))
            .Required({ "hasActiveScene", "isPlaying", "available" });
    }

    [[nodiscard]] inline Json ToJson(const Facts& facts)
    {
        Json j{
            { "hasActiveScene", facts.HasActiveScene },
            { "isPlaying", facts.IsPlaying },
            { "available", facts.Digest.has_value() },
        };
        if (!facts.ModuleName.empty())
            j["module"] = facts.ModuleName;
        if (facts.HasActiveScene)
            j["simulationTick"] = facts.SimulationTick;
        if (facts.Instant)
            j["instant"] = std::to_string(*facts.Instant); // past JSON's 2^53
        if (facts.Digest)
        {
            j["digest"] = facts.Digest->ToString();
            j["scheme"] = facts.Digest->Scheme;
            j["version"] = facts.Digest->Version;
            j["value"] = std::format("{:016x}", facts.Digest->Value);
            j["nanCount"] = facts.Digest->NaNCount;
        }
        else
        {
            j["reason"] = facts.Reason;
        }
        if (facts.Content)
        {
            j["contentFingerprint"] = facts.Content->ToString();
            j["contentDefinitionCount"] = facts.Content->DefinitionCount;
        }
        else
        {
            j["contentReason"] = facts.ContentReason;
        }
        return j;
    }
} // namespace OloEngine::MCP::GameStateDigestTool
