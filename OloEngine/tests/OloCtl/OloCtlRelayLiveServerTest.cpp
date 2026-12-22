// OLO_TEST_LAYER: integration
//
// `oloctl relay` against the editor's real MCP server over a real socket (issue
// #2160): the acceptance criterion is that one agent session keeps working when the
// server goes away and comes back with another port and another token. The scripted
// tests (OloCtlRelayTest.cpp) cover the decisions; this covers what they assume about
// the server: its discovery file, its 401, its refused connection, its streams and
// its write consent.

#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "MCP/McpServer.h"
#include "OloCtl/HttpEditorTransport.h"
#include "OloCtl/RelaySession.h"
#include "TestTempDir.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using Json = nlohmann::json;
namespace fs = std::filesystem;

namespace
{
    using OloEngine::MCP::EditorMcpContext;
    using OloEngine::MCP::IAutomationHost;
    using OloEngine::MCP::McpServer;
    using OloEngine::MCP::ToolDef;
    using OloEngine::MCP::ToolResult;

    void SetEnvironment(const char* name, const std::string& value)
    {
#ifdef _WIN32
        _putenv_s(name, value.c_str());
#else
        setenv(name, value.c_str(), 1);
#endif
    }

    // One McpServer that writes its discovery file into the test's own directory.
    // The server reads the path from the environment on Start AND on Stop.
    class LiveEditor
    {
      public:
        LiveEditor(fs::path file, u32 firstPort)
            : m_File(std::move(file)), m_NextPort(firstPort), m_Server(EditorMcpContext{})
        {
            ToolDef count;
            count.Name = "fake_count";
            count.Description = "Counts its calls and reports progress.";
            count.InputSchema = Json{ { "type", "object" } };
            count.Handler = [this](IAutomationHost& host, const Json&) -> ToolResult
            {
                host.EmitProgress(1.0, 2.0, "half way");
                return ToolResult::Text("call " + std::to_string(++m_Calls));
            };
            m_Server.RegisterTool(std::move(count));

            ToolDef write;
            write.Name = "fake_write";
            write.Description = "A project write.";
            write.InputSchema = Json{ { "type", "object" } };
            write.ProjectWrite = true;
            write.Handler = [this](IAutomationHost&, const Json&) -> ToolResult
            {
                ++m_Writes;
                return ToolResult::Text("written");
            };
            m_Server.RegisterTool(std::move(write));
        }
        ~LiveEditor()
        {
            Stop();
        }

        [[nodiscard]] bool Start()
        {
            const ScopedFile file(m_File);
            // Strides past Windows' reserved port blocks (see McpProgressCancelTest).
            for (int i = 0; i < 32; ++i)
            {
                m_Port = static_cast<u16>(21000 + m_NextPort % 30000);
                m_NextPort += 769;
                if (m_Server.Start(m_Port))
                    return true;
            }
            return false;
        }
        void Stop()
        {
            const ScopedFile file(m_File);
            m_Server.Stop();
        }
        [[nodiscard]] u16 Port() const
        {
            return m_Port;
        }
        [[nodiscard]] const std::string& Token() const
        {
            return m_Server.GetToken();
        }
        [[nodiscard]] int Writes() const
        {
            return m_Writes;
        }

      private:
        class ScopedFile
        {
          public:
            explicit ScopedFile(const fs::path& file)
            {
                if (const char* previous = std::getenv(kName); previous != nullptr)
                    m_Previous = previous;
                SetEnvironment(kName, file.string());
            }
            ~ScopedFile()
            {
                SetEnvironment(kName, m_Previous);
            }
            ScopedFile(const ScopedFile&) = delete;
            ScopedFile& operator=(const ScopedFile&) = delete;

          private:
            static constexpr const char* kName = "OLO_MCP_DISCOVERY_FILE";
            std::string m_Previous;
        };

        fs::path m_File;
        u32 m_NextPort;
        u16 m_Port = 0;
        std::atomic<int> m_Calls{ 0 };
        std::atomic<int> m_Writes{ 0 };
        McpServer m_Server; // last: its workers call the handlers above
    };

    class OloCtlRelayLiveServer : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            m_Directory = OloEngine::Tests::TempDir();
            OloCtl::RelayOptions options;
            options.SearchDirectory = m_Directory;
            std::error_code ec;
            options.WorkingDirectory = fs::current_path(ec); // where the server under test runs, too
            m_Session = std::make_unique<OloCtl::RelaySession>(options, m_Transport, [this](const Json& notification)
                                                               {
                                                                   std::scoped_lock lock(m_Mutex);
                                                                   m_Notifications.push_back(notification); });
            const Json hello = m_Session->Handle(Request("initialize", { { "protocolVersion", "2025-11-25" } }));
            ASSERT_TRUE(hello.contains("result")) << hello.dump();
        }
        void TearDown() override
        {
            m_Transport.Abort();
            m_Session.reset();
        }

        // A first port that two test processes running at once are unlikely to share.
        [[nodiscard]] u32 PortSeed(u32 salt) const
        {
            return static_cast<u32>(std::hash<std::string>{}(m_Directory.string()) % 30000u) + salt * 131u;
        }
        [[nodiscard]] fs::path File(const std::string& name) const
        {
            return m_Directory / ("oloengine-mcp-" + name + ".json");
        }

        static Json Request(const std::string& method, const Json& params)
        {
            return Json{ { "jsonrpc", "2.0" }, { "id", 1 }, { "method", method }, { "params", params } };
        }
        std::string Call(const std::string& tool, const Json& meta = Json())
        {
            Json params{ { "name", tool }, { "arguments", Json::object() } };
            if (!meta.is_null())
                params["_meta"] = meta;
            const Json response = m_Session->Handle(Request("tools/call", params));
            std::string text;
            if (response.contains("result"))
            {
                for (const Json& block : response["result"].at("content"))
                    text += block.at("text").get<std::string>() + "\n";
            }
            else
            {
                text = response.dump();
            }
            return text;
        }

        fs::path m_Directory;
        OloCtl::HttpEditorTransport m_Transport;
        std::mutex m_Mutex;
        std::vector<Json> m_Notifications;
        std::unique_ptr<OloCtl::RelaySession> m_Session;
    };

    TEST_F(OloCtlRelayLiveServer, OneSessionOutlivesTheServerItStartedWith)
    {
        LiveEditor editor(File("a"), PortSeed(0));
        EXPECT_NE(Call("fake_count").find("[olo-relay:no-editor]"), std::string::npos);

        ASSERT_TRUE(editor.Start());
        const u16 firstPort = editor.Port();
        const std::string firstToken = editor.Token();
        EXPECT_NE(Call("fake_count").find("call 1"), std::string::npos);

        // Stop() joins the server's worker pool, so it also proves that the relay's
        // open push stream does not hold an editor's shutdown up.
        const auto stopping = std::chrono::steady_clock::now();
        editor.Stop();
        EXPECT_LT(std::chrono::steady_clock::now() - stopping, std::chrono::seconds(10));
        const std::string away = Call("fake_count");
        EXPECT_NE(away.find("[olo-relay:editor-restarting]"), std::string::npos) << away;

        ASSERT_TRUE(editor.Start());
        ASSERT_NE(editor.Port(), firstPort);
        ASSERT_NE(editor.Token(), firstToken);
        const std::string back = Call("fake_count");
        EXPECT_NE(back.find("call 2"), std::string::npos) << back;
        EXPECT_NE(back.find("was restarted"), std::string::npos) << back;
    }

    TEST_F(OloCtlRelayLiveServer, ProgressReachesTheClientAndWritesStillNeedTheEditorsConsent)
    {
        LiveEditor editor(File("a"), PortSeed(1));
        ASSERT_TRUE(editor.Start());

        EXPECT_NE(Call("fake_count", { { "progressToken", "p1" } }).find("call 1"), std::string::npos);
        {
            std::scoped_lock lock(m_Mutex);
            bool progressed = false;
            for (const Json& notification : m_Notifications)
            {
                progressed = progressed || (notification.at("method") == "notifications/progress" &&
                                            notification.at("params").at("progressToken") == "p1");
            }
            EXPECT_TRUE(progressed) << Json(m_Notifications).dump();
        }

        const std::string refused = Call("fake_write");
        EXPECT_EQ(refused.find("written"), std::string::npos) << refused;
        EXPECT_EQ(editor.Writes(), 0) << "the relay ran a write the editor had not consented to";
    }

    TEST_F(OloCtlRelayLiveServer, AWrongTokenAndTwoEditorsEachGetTheirOwnAnswer)
    {
        LiveEditor first(File("a"), PortSeed(2));
        ASSERT_TRUE(first.Start());

        std::string error;
        const auto written = OloCtl::ReadDiscoveryFile(File("a"), error);
        ASSERT_TRUE(written.has_value()) << error;
        EXPECT_EQ(written->Port, first.Port());
        EXPECT_NE(written->ProcessId, 0);
        std::error_code ec;
        EXPECT_TRUE(fs::equivalent(written->WorkingDirectory, fs::current_path(ec), ec)) << written->WorkingDirectory.string();

        // The file now claims a token the server never issued.
        std::ifstream in(File("a"));
        Json claim = Json::parse(in);
        in.close();
        const Json honest = claim;
        claim["token"] = std::string(32, '0');
        std::ofstream(File("a")) << claim.dump();
        const std::string rejected = Call("fake_count");
        EXPECT_NE(rejected.find("[olo-relay:token-rejected]"), std::string::npos) << rejected;
        std::ofstream(File("a")) << honest.dump();

        LiveEditor second(File("b"), PortSeed(3));
        ASSERT_TRUE(second.Start());
        const std::string both = Call("fake_count");
        EXPECT_NE(both.find("[olo-relay:choose-editor]"), std::string::npos) << both;
        EXPECT_NE(both.find("port " + std::to_string(first.Port())), std::string::npos) << both;
        EXPECT_NE(both.find("port " + std::to_string(second.Port())), std::string::npos) << both;
    }
} // namespace
