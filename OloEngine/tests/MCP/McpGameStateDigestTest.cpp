// McpGameStateDigestTest: the payload of the read-only MCP tool
// olo_game_state_digest (issue #1841), shaped by the header-only
// MCP/McpGameStateDigest.h the real handler uses. The digest itself is the game
// module's; what this pins is that the editor reports it in the one printed form
// OloServer's `digest` command and the module's tests use, and that a missing
// digest says why instead of reporting a value.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "MCP/McpGameStateDigest.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>

namespace
{
    using namespace OloEngine;
    using namespace OloEngine::MCP;

    TEST(McpGameStateDigestTest, AnAvailableDigestCarriesItsPrintedFormSchemeVersionAndTick)
    {
        GameStateDigestTool::Facts facts;
        facts.HasActiveScene = true;
        facts.IsPlaying = true;
        facts.SimulationTick = 120;
        facts.Instant = (1ull << 53u) + 1u;
        facts.ModuleName = "Kestrel";
        facts.Digest = GameStateDigest{ "kestrel-state", 1, 0x00ABCDEF01234567ull, 0 };

        const auto j = GameStateDigestTool::ToJson(facts);
        EXPECT_TRUE(j.at("available").get<bool>());
        EXPECT_EQ(j.at("digest").get<std::string>(), "kestrel-state-v1:00abcdef01234567");
        EXPECT_EQ(j.at("value").get<std::string>(), "00abcdef01234567");
        EXPECT_EQ(j.at("scheme").get<std::string>(), "kestrel-state");
        EXPECT_EQ(j.at("version").get<u32>(), 1u);
        EXPECT_EQ(j.at("simulationTick").get<u64>(), 120u);
        EXPECT_EQ(j.at("instant").get<std::string>(), "9007199254740993") << "a double would round it";
        EXPECT_EQ(j.at("module").get<std::string>(), "Kestrel");
        EXPECT_EQ(j.at("nanCount").get<u64>(), 0u);
        EXPECT_FALSE(j.contains("reason"));
    }

    TEST(McpGameStateDigestTest, AMissingDigestReportsTheReasonAndNoValue)
    {
        GameStateDigestTool::Facts facts;
        facts.HasActiveScene = true;
        facts.Reason = "No game module is active: the open project names none, or this binary was built without it.";

        const auto j = GameStateDigestTool::ToJson(facts);
        EXPECT_FALSE(j.at("available").get<bool>());
        EXPECT_EQ(j.at("reason").get<std::string>(), facts.Reason);
        EXPECT_FALSE(j.contains("digest"));
        EXPECT_FALSE(j.contains("value"));
        EXPECT_FALSE(j.contains("module"));
        EXPECT_FALSE(j.contains("instant")) << "no module, so no game clock";
    }

    TEST(McpGameStateDigestTest, TheOutputSchemaRequiresOnlyTheAlwaysPresentFields)
    {
        const auto schema = GameStateDigestTool::OutputSchema();
        ASSERT_TRUE(schema.contains("required"));
        const auto& required = schema.at("required");
        EXPECT_EQ(required.size(), 3u);
        for (const char* field : { "hasActiveScene", "isPlaying", "available" })
            EXPECT_NE(std::find(required.begin(), required.end(), field), required.end()) << field;
        for (const char* field : { "digest", "scheme", "version", "value", "nanCount", "simulationTick", "instant", "module", "reason" })
            EXPECT_TRUE(schema.at("properties").contains(field)) << field;

        // Every field ToJson can emit is declared.
        GameStateDigestTool::Facts full;
        full.HasActiveScene = true;
        full.Instant = 7;
        full.ModuleName = "Kestrel";
        full.Digest = GameStateDigest{ "kestrel-state", 1, 1, 0 };
        // A named object: items() only points at it, and before C++23's range-for
        // lifetime extension (GCC 14, a supported toolchain) a temporary would be
        // destroyed before the loop reads it.
        const auto emitted = GameStateDigestTool::ToJson(full);
        for (const auto& [key, value] : emitted.items())
            EXPECT_TRUE(schema.at("properties").contains(key)) << key;
    }
} // namespace
