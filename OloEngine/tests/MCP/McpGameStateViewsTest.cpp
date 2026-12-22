// McpGameStateViewsTest: the read-only MCP tool olo_game_state_views (issue
// #2160), driven through the real registration against a real scene, test module
// and view store. Only the main-thread marshal is replaced (it runs inline).
//
// What it pins: a page carries the published values exactly, paging and column
// selection cover the view, every "there is nothing to read" case is an error
// that says why, and reading changes no simulation digest.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "Automation/AutomationHost.h"
#include "Automation/AutomationRegistry.h"
#include "GameModule/GameModuleTestModule.h"
#include "MCP/McpGameStateViews.h"
#include "MCP/McpServer.h"
#include "MCP/McpToolsCommon.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <limits>
#include <string>
#include <utility>

namespace
{
    using namespace OloEngine;
    using namespace OloEngine::Tests;
    using Json = nlohmann::json;

    constexpr const char* kTool = "olo_game_state_views";
    constexpr std::string_view kTypesView = "TestGame.Types";

    // The test module plus a view of every column type and a digest over its counters.
    void RegisterViewsTestModule(GameModuleRegistry& registry)
    {
        RegisterTestGameModule(registry);
        registry.AddStateView({ std::string(kTypesView),
                                { { "F", GameViewColumnType::F32 },
                                  { "I", GameViewColumnType::I32 },
                                  { "U", GameViewColumnType::U32 },
                                  { "Big", GameViewColumnType::U64 },
                                  { "Money", GameViewColumnType::I64 },
                                  { "V2", GameViewColumnType::Vec2 },
                                  { "V3", GameViewColumnType::Vec3 },
                                  { "V4", GameViewColumnType::Vec4 } } });
        registry.SetStateDigest([](const Scene& scene)
                                {
                                    f64 total = 0.0;
                                    auto view = scene.GetAllEntitiesWith<GameModuleTestCounter>();
                                    for (const auto entity : view)
                                        total += static_cast<f64>(view.get<GameModuleTestCounter>(entity).Total);
                                    return GameStateDigest{ "test-state", 1, static_cast<u64>(total * 1000.0), 0 }; });
    }

    class InlineHost final : public Automation::IAutomationHost
    {
      public:
        explicit InlineHost(MCP::EditorMcpContext context)
            : m_Context(std::move(context))
        {
        }
        [[nodiscard]] const MCP::EditorMcpContext& Context() const override
        {
            return m_Context;
        }
        [[nodiscard]] bool IsCurrentCallCancelled() const override
        {
            return false;
        }
        [[nodiscard]] bool PublishArtifact(Automation::AutomationArtifact /*artifact*/) override
        {
            return false;
        }

      protected:
        Json MarshalReadOnMainThread(const std::function<Json()>& readJob, std::chrono::milliseconds /*timeout*/) override
        {
            return readJob();
        }
        void EmitProgressUpdate(f64 /*progress*/, f64 /*total*/, const std::string& /*message*/) const override
        {
        }

      private:
        MCP::EditorMcpContext m_Context;
    };

    class McpGameStateViews : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            m_Scene = Scene::Create();
            m_Scene->SetRenderingEnabled(false);
            MCP::RegisterSceneTools(m_Registry);
        }

        [[nodiscard]] MCP::EditorMcpContext MakeContext()
        {
            MCP::EditorMcpContext context;
            context.GetActiveScene = [this]
            { return m_Scene; };
            context.IsPlaying = [this]
            { return m_Playing; };
            return context;
        }

        Automation::AutomationResult Read(const Json& args = Json::object())
        {
            const auto invocation = m_Registry.Invoke(m_Host, kTool, args, Automation::AutomationWriteConsent::Withheld);
            EXPECT_TRUE(invocation.Ran()) << invocation.Message;
            return invocation.Result;
        }

        [[nodiscard]] std::string ErrorOf(const Json& args = Json::object())
        {
            const auto result = Read(args);
            EXPECT_TRUE(result.IsError) << "expected an error, got " << result.StructuredContent.dump();
            return result.Content.empty() ? std::string{} : result.Content[0].value("text", std::string{});
        }

        void PublishCounters(u32 rows)
        {
            auto writer = m_Scene->GetGameState().Views.BeginPublish(kTestGameView, rows);
            ASSERT_TRUE(writer.IsValid());
            const auto ids = writer.Column<u64>("EntityId");
            const auto totals = writer.Column<f32>("Total");
            for (u32 i = 0; i < rows; ++i)
            {
                ids[i] = 1000 + i;
                totals[i] = static_cast<f32>(i) * 0.1f;
            }
        }

        Ref<Scene> m_Scene;
        bool m_Playing = true;
        Automation::AutomationRegistry m_Registry;
        InlineHost m_Host{ MakeContext() };
    };

    TEST_F(McpGameStateViews, TheListNamesEveryDeclaredViewAndWhetherItWasPublished)
    {
        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterViewsTestModule };
        ASSERT_TRUE(module.IsInstalled());
        PublishCounters(3);

        const auto result = Read();
        ASSERT_FALSE(result.IsError) << result.Content.dump();
        const Json& out = result.StructuredContent;
        EXPECT_EQ(out.at("module"), std::string(kTestGameModule));
        ASSERT_EQ(out.at("views").size(), 2u);
        const Json& counters = out.at("views")[0];
        EXPECT_EQ(counters.at("name"), std::string(kTestGameView));
        EXPECT_EQ(counters.at("published"), true);
        EXPECT_EQ(counters.at("rowCount"), 3);
        EXPECT_EQ(counters.at("columns")[0], (Json{ { "name", "EntityId" }, { "type", "u64" } }));
        const Json& types = out.at("views")[1];
        EXPECT_EQ(types.at("published"), false);
        EXPECT_FALSE(types.contains("rowCount")) << "an unpublished view has no row count, not zero rows";
    }

    TEST_F(McpGameStateViews, EveryColumnTypeArrivesWithoutLosingItsValue)
    {
        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterViewsTestModule };
        ASSERT_TRUE(module.IsInstalled());
        {
            auto writer = m_Scene->GetGameState().Views.BeginPublish(kTypesView, 2);
            ASSERT_TRUE(writer.IsValid());
            writer.Column<f32>("F")[0] = 0.1f;
            writer.Column<f32>("F")[1] = std::numeric_limits<f32>::quiet_NaN();
            writer.Column<i32>("I")[0] = -7;
            writer.Column<u32>("U")[0] = 4294967295u;
            // Both are past 2^53, where a JSON number read as a double is wrong.
            writer.Column<u64>("Big")[0] = 18446744073709551615ull;
            writer.Column<i64>("Money")[0] = -9007199254740993ll;
            writer.Column<glm::vec2>("V2")[0] = { 1.5f, 2.5f };
            writer.Column<glm::vec3>("V3")[0] = { 1.0f, 2.0f, 3.0f };
            writer.Column<glm::vec4>("V4")[0] = { 1.0f, 2.0f, 3.0f, 4.0f };
            writer.Column<glm::vec4>("V4")[1] = { 5.0f, 6.0f, 7.0f, 8.0f };
        }

        const auto result = Read({ { "view", kTypesView } });
        ASSERT_FALSE(result.IsError) << result.Content.dump();
        const Json& rows = result.StructuredContent.at("rows");
        ASSERT_EQ(rows.size(), 2u);
        EXPECT_EQ(rows[0].at("F").dump(), "0.1") << "the float must print as the game prints it";
        EXPECT_EQ(rows[1].at("F"), "NaN");
        EXPECT_EQ(rows[0].at("I"), -7);
        EXPECT_EQ(rows[0].at("U"), 4294967295u);
        EXPECT_EQ(rows[0].at("Big"), "18446744073709551615");
        EXPECT_EQ(rows[0].at("Money"), "-9007199254740993");
        EXPECT_EQ(rows[0].at("V2").dump(), "[1.5,2.5]");
        EXPECT_EQ(rows[0].at("V3").dump(), "[1.0,2.0,3.0]");
        EXPECT_EQ(rows[1].at("V4").dump(), "[5.0,6.0,7.0,8.0]");
    }

    TEST_F(McpGameStateViews, PagesCoverEveryRowOnceAndColumnsAreReturnedAsAsked)
    {
        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterViewsTestModule };
        ASSERT_TRUE(module.IsInstalled());
        PublishCounters(5);

        u32 expected = 1000;
        Json args{ { "view", kTestGameView }, { "columns", Json::array({ "EntityId" }) }, { "pageSize", 2 }, { "page", 0 } };
        for (int page = 0; page < 3; ++page)
        {
            const auto result = Read(args);
            ASSERT_FALSE(result.IsError) << result.Content.dump();
            const Json& out = result.StructuredContent;
            EXPECT_EQ(out.at("rowCount"), 5);
            EXPECT_EQ(out.at("returned"), page < 2 ? 2 : 1);
            EXPECT_EQ(out.contains("nextPage"), page < 2);
            for (const Json& row : out.at("rows"))
            {
                EXPECT_EQ(row.size(), 1u) << row.dump();
                EXPECT_EQ(row.at("EntityId"), std::to_string(expected++));
            }
            args["page"] = page + 1;
        }
        EXPECT_EQ(expected, 1005u);
    }

    TEST_F(McpGameStateViews, NothingToReadIsAlwaysAnErrorThatSaysWhy)
    {
        // Positive control for the module check: with no module installed at all.
        EXPECT_NE(ErrorOf().find("No game module is active"), std::string::npos);
        EXPECT_NE(ErrorOf({ { "view", kTestGameView } }).find("No game module is active"), std::string::npos);

        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterViewsTestModule };
        ASSERT_TRUE(module.IsInstalled());

        const std::string unknown = ErrorOf({ { "view", "TestGame.Nope" } });
        EXPECT_NE(unknown.find("declares no state view 'TestGame.Nope'"), std::string::npos) << unknown;
        EXPECT_NE(unknown.find(kTestGameView), std::string::npos) << "the error must name what exists: " << unknown;

        m_Playing = false;
        EXPECT_NE(ErrorOf({ { "view", kTestGameView } }).find("enter Play first"), std::string::npos);
        m_Playing = true;
        EXPECT_NE(ErrorOf({ { "view", kTestGameView } }).find("has not been published"), std::string::npos);
        EXPECT_EQ(m_Scene->FindGameState(), nullptr) << "a read created the scene's game state";

        PublishCounters(1);
        const std::string column = ErrorOf({ { "view", kTestGameView }, { "columns", Json::array({ "Total", "Nope" }) } });
        EXPECT_NE(column.find("has no column 'Nope'"), std::string::npos) << column;
        EXPECT_NE(ErrorOf({ { "columns", Json::array({ "Total" }) } }).find("give 'view' too"), std::string::npos);

        // Published with no rows is an answer, not an error: the game said "none".
        PublishCounters(0);
        const auto empty = Read({ { "view", kTestGameView } });
        ASSERT_FALSE(empty.IsError) << empty.Content.dump();
        EXPECT_EQ(empty.StructuredContent.at("rowCount"), 0);

        // A restored save clears the store: the old numbers must not survive it.
        m_Scene->GetGameState().Views.Clear();
        EXPECT_NE(ErrorOf({ { "view", kTestGameView } }).find("has not been published"), std::string::npos);

        m_Scene = nullptr;
        EXPECT_NE(ErrorOf().find("No scene is loaded"), std::string::npos);
    }

    TEST_F(McpGameStateViews, ReadingViewsChangesNoSimulationDigest)
    {
        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterViewsTestModule };
        ASSERT_TRUE(module.IsInstalled());
        auto& counter = m_Scene->CreateEntity("Counter").AddComponent<GameModuleTestCounter>();
        counter.Total = 12.5f;
        PublishCounters(4);

        const auto before = GameModuleHost::ComputeActiveStateDigest(*m_Scene);
        const u64 tick = m_Scene->GetSimulationTick();
        const u64 version = m_Scene->GetGameState().Views.GetVersion(kTestGameView);
        ASSERT_TRUE(before.has_value());

        EXPECT_FALSE(Read().IsError);
        EXPECT_FALSE(Read({ { "view", kTestGameView } }).IsError);
        EXPECT_FALSE(Read({ { "view", kTestGameView }, { "page", 1 }, { "pageSize", 2 } }).IsError);
        EXPECT_FALSE(ErrorOf({ { "view", kTypesView } }).empty());

        const auto after = GameModuleHost::ComputeActiveStateDigest(*m_Scene);
        ASSERT_TRUE(after.has_value());
        EXPECT_EQ(after->ToString(), before->ToString());
        EXPECT_EQ(m_Scene->GetSimulationTick(), tick);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetVersion(kTestGameView), version);

        // Positive control: the digest does see simulation state.
        counter.Total += 1.0f;
        EXPECT_NE(GameModuleHost::ComputeActiveStateDigest(*m_Scene)->ToString(), before->ToString());
    }

    TEST_F(McpGameStateViews, TheToolIsReadOnlyAndEveryFieldItEmitsIsDeclared)
    {
        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterViewsTestModule };
        ASSERT_TRUE(module.IsInstalled());
        PublishCounters(3);

        const auto commands = m_Registry.Snapshot();
        const auto tool = std::ranges::find(*commands, std::string(kTool), &Automation::AutomationCommand::Name);
        ASSERT_NE(tool, commands->end());
        EXPECT_FALSE(tool->ProjectWrite);
        EXPECT_EQ(tool->Annotations.value("readOnlyHint", false), true);

        const Json properties = tool->OutputSchema.at("properties");
        const Json list = Read().StructuredContent;
        const Json page = Read({ { "view", kTestGameView }, { "pageSize", 1 } }).StructuredContent;
        for (const Json* emitted : { &list, &page })
        {
            for (const auto& [key, value] : emitted->items())
                EXPECT_TRUE(properties.contains(key)) << key;
        }
    }
} // namespace
