// McpGameCommandsTest: the payloads of the MCP game-command tools (issue #1849),
// olo_game_submit_command, olo_game_command_outcome and olo_game_trace, shaped by
// the header-only MCP/McpGameCommands.h the real handlers use. What this pins is
// that a refusal carries its reason and an id of 0, that an outcome names its
// status in words, and that the schemas require what the handlers read.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "MCP/McpGameCommands.h"

#include <gtest/gtest.h>

#include <string>

namespace
{
    using namespace OloEngine;
    using namespace OloEngine::MCP;

    TEST(McpGameCommandsTest, AReceiptCarriesItsIdOrItsReason)
    {
        const auto accepted = GameCommandTools::ReceiptToJson({ 42, true, {} });
        EXPECT_TRUE(accepted.at("accepted").get<bool>());
        EXPECT_EQ(accepted.at("id").get<u64>(), 42u);
        EXPECT_FALSE(accepted.contains("reason"));

        const auto refused = GameCommandTools::ReceiptToJson({ 0, false, "the speed is 0 (paused) to 5, and 9 is not" });
        EXPECT_FALSE(refused.at("accepted").get<bool>());
        EXPECT_EQ(refused.at("id").get<u64>(), 0u);
        EXPECT_EQ(refused.at("reason").get<std::string>(), "the speed is 0 (paused) to 5, and 9 is not");
    }

    TEST(McpGameCommandsTest, AnOutcomeNamesItsStatusAndOnlyARefusalHasAReason)
    {
        EXPECT_EQ(GameCommandTools::OutcomeToJson({ GameCommandStatus::Unknown, {} }).at("status"), "unknown");
        EXPECT_EQ(GameCommandTools::OutcomeToJson({ GameCommandStatus::Queued, {} }).at("status"), "queued");
        const auto applied = GameCommandTools::OutcomeToJson({ GameCommandStatus::Applied, {} });
        EXPECT_EQ(applied.at("status"), "applied");
        EXPECT_FALSE(applied.contains("reason"));
        const auto refused = GameCommandTools::OutcomeToJson({ GameCommandStatus::Refused, "no such building" });
        EXPECT_EQ(refused.at("status"), "refused");
        EXPECT_EQ(refused.at("reason"), "no such building");
    }

    TEST(McpGameCommandsTest, TheSchemasRequireWhatTheHandlersRead)
    {
        const auto submit = GameCommandTools::SubmitInputSchema();
        EXPECT_EQ(submit.at("required"), nlohmann::json::array({ "command", "payload" }));
        EXPECT_EQ(GameCommandTools::OutcomeInputSchema().at("required"), nlohmann::json::array({ "id" }));
        const auto trace = GameCommandTools::TraceInputSchema();
        EXPECT_EQ(trace.at("required"), nlohmann::json::array({ "action" }));
        EXPECT_EQ(trace.at("properties").at("action").at("enum"), nlohmann::json::array({ "start", "save", "cancel", "status" }));
    }
} // namespace
