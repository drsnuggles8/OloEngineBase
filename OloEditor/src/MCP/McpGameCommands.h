#pragma once

// Shared, editor-side schema and result shaping for the MCP game-command tools
// (issue #1849):
//
//   olo_game_submit_command   (consented write) submit a command to the playing
//                             scene, through the same queue C# and OloServer's
//                             console `submit` use;
//   olo_game_command_outcome  read a submitted command's outcome;
//   olo_game_trace            (consented write) record a command trace of the
//                             playing scene and save it for a headless replay.
//
// Header-only and editor-free, so the unit test pins the payloads without
// linking McpTools.cpp.

#include "MCP/McpSchemaBuilder.h"
#include "OloEngine/Project/GameModule/GameCommands.h"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>

namespace OloEngine::MCP::GameCommandTools
{
    using Json = nlohmann::json;

    [[nodiscard]] inline Json SubmitInputSchema()
    {
        return Schema::Object()
            .Prop("command", Schema::String().Desc("The command's registered name, e.g. 'Kestrel.SetSimulationSpeed'."))
            .Prop("payload", Schema::String().Desc("The command's payload struct as hex, two digits per byte, exactly the module's payload size ('' for an empty payload)."))
            .Required({ "command", "payload" })
            .NoAdditional();
    }

    [[nodiscard]] inline Json SubmitOutputSchema()
    {
        return Schema::Object()
            .Prop("accepted", Schema::Bool().Desc("Whether the module's validator accepted it; it applies at the next command point."))
            .Prop("id", Schema::Int().Min(0).Desc("The command id for olo_game_command_outcome; 0 when refused."))
            .Prop("reason", Schema::String().Desc("Why it was refused (only when accepted is false)."))
            .Required({ "accepted", "id" });
    }

    [[nodiscard]] inline Json ReceiptToJson(const GameCommandReceipt& receipt)
    {
        Json j{ { "accepted", receipt.Accepted }, { "id", receipt.Id } };
        if (!receipt.Accepted)
            j["reason"] = receipt.Reason;
        return j;
    }

    [[nodiscard]] inline Json OutcomeInputSchema()
    {
        return Schema::Object()
            .Prop("id", Schema::Int().Min(1).Desc("The id olo_game_submit_command returned."))
            .Required({ "id" })
            .NoAdditional();
    }

    [[nodiscard]] inline Json OutcomeOutputSchema()
    {
        return Schema::Object()
            .Prop("status", Schema::String().Enum({ "unknown", "queued", "applied", "refused" }).Desc("unknown: never issued here, or older than the outcome history."))
            .Prop("reason", Schema::String().Desc("Why it was refused (only when refused)."))
            .Required({ "status" });
    }

    [[nodiscard]] inline const char* StatusName(GameCommandStatus status)
    {
        switch (status)
        {
            case GameCommandStatus::Queued:
                return "queued";
            case GameCommandStatus::Applied:
                return "applied";
            case GameCommandStatus::Refused:
                return "refused";
            case GameCommandStatus::Unknown:
                break;
        }
        return "unknown";
    }

    [[nodiscard]] inline Json OutcomeToJson(const GameCommandOutcome& outcome)
    {
        Json j{ { "status", StatusName(outcome.Status) } };
        if (outcome.Status == GameCommandStatus::Refused)
            j["reason"] = outcome.Reason;
        return j;
    }

    [[nodiscard]] inline Json TraceInputSchema()
    {
        return Schema::Object()
            .Prop("action", Schema::String().Enum({ "start", "save", "cancel", "status" }).Desc("start: begin recording the playing world (its state now is the trace's initial save-game). save: take the end checkpoint, stop and write the trace to 'path'. cancel: stop without saving. status: what is being recorded."))
            .Prop("path", Schema::String().Desc("Where 'save' writes the trace JSON: a file name under assets/mcp-captures/ in the editor's working directory ('.json' is forced; absolute paths and '..' are refused)."))
            .Required({ "action" })
            .NoAdditional();
    }

    [[nodiscard]] inline Json TraceOutputSchema()
    {
        return Schema::Object()
            .Prop("recording", Schema::Bool().Desc("Whether a trace is being recorded after the call."))
            .Prop("commands", Schema::Int().Min(0).Desc("Commands recorded so far (or saved)."))
            .Prop("checkpoints", Schema::Int().Min(0).Desc("Checkpoints taken so far (or saved)."))
            .Prop("lastCheckpoint", Schema::String().Desc("The latest checkpoint's digest."))
            .Prop("path", Schema::String().Desc("The file 'save' wrote, relative to the editor's working directory."))
            .Required({ "recording", "commands", "checkpoints" });
    }
} // namespace OloEngine::MCP::GameCommandTools
