// OLO_TEST_LAYER: unit
//
// The decisions behind `oloctl relay` (issue #2160, docs/adr/0028), against real
// discovery files and a scripted editor endpoint: which editor a session uses, what
// a caller is told when there is none, and that no call ever runs twice.
//
// The endpoint is scripted because the failures that matter here (a connection that
// breaks mid-call, a refused token) cannot be produced on demand by a real server.
// OloCtlRelayLiveServerTest.cpp runs the same session against a real McpServer.

#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloCtl/CliRunner.h"
#include "OloCtl/RelaySession.h"
#include "OloCtl/RelayStdio.h"
#include "OloCtl/SseDecoder.h"
#include "TestTempDir.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using Json = nlohmann::json;
namespace fs = std::filesystem;

namespace
{
    using OloCtl::EditorReply;
    using OloCtl::EditorRequest;
    using OloCtl::RelayOptions;
    using OloCtl::RelaySession;

    std::string UrlOf(int port)
    {
        return "http://127.0.0.1:" + std::to_string(port) + "/mcp";
    }

    // The editors "running" on this machine, by URL.
    class ScriptedEditors final : public OloCtl::IEditorTransport
    {
      public:
        struct Editor
        {
            std::string Token;
            Json Tools = Json::array({ Json{ { "name", "olo_scene_summary" } } });
            int Calls = 0;                          // tools/call requests it dispatched
            int LoseCalls = 0;                      // dispatch, then break the connection
            int UnknownSession = 0;                 // answer 404 before dispatch
            std::vector<std::string> Subscriptions; // resources/subscribe requests
        };

        void Run(int port, const std::string& token)
        {
            std::scoped_lock lock(m_Mutex);
            m_Editors[UrlOf(port)] = Editor{ .Token = token };
        }
        void Kill(int port)
        {
            std::scoped_lock lock(m_Mutex);
            m_Editors.erase(UrlOf(port));
        }
        // Copies out / edits in, because a push-stream thread reads concurrently.
        [[nodiscard]] Editor At(int port) const
        {
            std::scoped_lock lock(m_Mutex);
            return m_Editors.at(UrlOf(port));
        }
        template<typename F>
        void Change(int port, F&& change)
        {
            std::scoped_lock lock(m_Mutex);
            change(m_Editors.at(UrlOf(port)));
        }
        [[nodiscard]] std::vector<std::string> UrlsAsked() const
        {
            std::scoped_lock lock(m_Mutex);
            return m_UrlsAsked;
        }

        EditorReply Post(const EditorRequest& request, const NotificationSink& /*onNotification*/) override
        {
            std::scoped_lock lock(m_Mutex);
            m_UrlsAsked.push_back(request.Url);
            const auto it = m_Editors.find(request.Url);
            if (it == m_Editors.end() || m_Aborted)
                return {}; // NotConnected
            Editor& editor = it->second;
            EditorReply reply;
            reply.Result = EditorReply::Outcome::Answered;
            if (request.Token != editor.Token)
            {
                reply.Status = 401;
                return reply;
            }
            const Json message = Json::parse(request.Body);
            const std::string method = message.at("method");
            reply.Status = 200;
            if (method == "tools/call" && editor.UnknownSession > 0)
            {
                --editor.UnknownSession;
                reply.Status = 404;
                return reply;
            }
            Json result = Json::object();
            if (method == "initialize")
            {
                reply.SessionId = "session-of-" + editor.Token;
                result["protocolVersion"] = message.at("params").at("protocolVersion");
            }
            else if (method == "tools/list")
                result["tools"] = editor.Tools;
            else if (method == "resources/subscribe")
                editor.Subscriptions.push_back(message.at("params").at("uri"));
            else if (method == "tools/call")
            {
                ++editor.Calls;
                if (editor.LoseCalls > 0)
                {
                    --editor.LoseCalls;
                    return { .Result = EditorReply::Outcome::Lost };
                }
                EXPECT_EQ(request.SessionId, "session-of-" + editor.Token);
                result = Json{ { "content", Json::array({ Json{ { "type", "text" }, { "text", "from " + request.Url } } }) },
                               { "isError", false } };
            }
            if (!message.contains("id"))
            {
                reply.Status = 202;
                return reply;
            }
            reply.Body = Json{ { "jsonrpc", "2.0" }, { "id", message.at("id") }, { "result", result } }.dump();
            return reply;
        }

        void Listen(const EditorRequest& request, const NotificationSink& /*onNotification*/,
                    const std::atomic<bool>& stop) override
        {
            const auto running = [this, &request]
            {
                std::scoped_lock lock(m_Mutex);
                const auto it = m_Editors.find(request.Url);
                return !m_Aborted && it != m_Editors.end() && it->second.Token == request.Token;
            };
            while (!stop.load() && running())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        void Abort() override
        {
            std::scoped_lock lock(m_Mutex);
            m_Aborted = true;
        }

      private:
        mutable std::mutex m_Mutex;
        std::map<std::string, Editor> m_Editors;
        std::vector<std::string> m_UrlsAsked;
        bool m_Aborted = false;
    };

    class OloCtlRelay : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            m_Root = OloEngine::Tests::TempDir();
            m_Discovery = m_Root / "temp";
            fs::create_directories(m_Discovery);
        }

        // An engine checkout, as CheckoutRoot recognises one.
        fs::path Checkout(const std::string& name)
        {
            const fs::path root = m_Root / name;
            fs::create_directories(root / "OloEditor");
            fs::create_directories(root / "OloEngine");
            return root;
        }

        void Advertise(int port, const std::string& token, const fs::path& checkout, int processId,
                       const std::string& url = {})
        {
            std::ofstream(m_Discovery / ("oloengine-mcp-" + std::to_string(port) + ".json"))
                << Json{ { "url", url.empty() ? UrlOf(port) : url },
                         { "token", token },
                         { "port", port },
                         { "processId", processId },
                         { "workingDirectory", (checkout / "OloEditor").generic_string() } }
                       .dump();
        }
        void StartEditor(int port, const std::string& token, const fs::path& checkout, int processId = 1)
        {
            m_Editors.Run(port, token);
            Advertise(port, token, checkout, processId);
        }
        void KillEditor(int port, bool leaveFile = true)
        {
            m_Editors.Kill(port);
            if (!leaveFile)
                fs::remove(m_Discovery / ("oloengine-mcp-" + std::to_string(port) + ".json"));
        }

        std::unique_ptr<RelaySession> Session(const fs::path& workingDirectory, int pinnedPort = 0)
        {
            RelayOptions options;
            options.SearchDirectory = m_Discovery;
            options.WorkingDirectory = workingDirectory;
            options.Port = pinnedPort;
            auto session = std::make_unique<RelaySession>(options, m_Editors, [this](const Json& notification)
                                                          {
                                                              std::scoped_lock lock(m_NotificationMutex);
                                                              m_Notifications.push_back(notification); });
            const Json hello = session->Handle(Request("initialize", { { "protocolVersion", "2025-06-18" } }));
            EXPECT_EQ(hello.at("result").at("protocolVersion"), "2025-06-18") << hello.dump();
            return session;
        }

        Json Request(const std::string& method, const Json& params = Json::object())
        {
            return Json{ { "jsonrpc", "2.0" }, { "id", ++m_NextId }, { "method", method }, { "params", params } };
        }

        // The text blocks of one tools/call, joined.
        std::string Call(RelaySession& session, const std::string& tool = "olo_scene_summary",
                         const Json& arguments = Json::object())
        {
            const Json response = session.Handle(Request("tools/call", { { "name", tool }, { "arguments", arguments } }));
            EXPECT_EQ(response.at("id"), m_NextId);
            std::string text;
            for (const Json& block : response.at("result").at("content"))
                text += block.at("text").get<std::string>() + "\n";
            // Whatever is said, the secret is not.
            EXPECT_EQ(text.find("secret"), std::string::npos) << text;
            return text;
        }

        [[nodiscard]] sizet NotificationCount(const std::string& method)
        {
            std::scoped_lock lock(m_NotificationMutex);
            return static_cast<sizet>(std::ranges::count_if(m_Notifications, [&method](const Json& n)
                                                            { return n.at("method") == method; }));
        }

        static bool Has(const std::string& text, const std::string& part)
        {
            return text.find(part) != std::string::npos;
        }

        fs::path m_Root;
        fs::path m_Discovery;
        ScriptedEditors m_Editors;
        std::mutex m_NotificationMutex;
        std::vector<Json> m_Notifications;
        int m_NextId = 0;
    };

    TEST_F(OloCtlRelay, WithNoEditorACallSaysSoAndTheSessionStaysUsable)
    {
        const auto session = Session(Checkout("A"));
        EXPECT_TRUE(Has(Call(*session), "[olo-relay:no-editor]"));

        const Json tools = session->Handle(Request("tools/list")).at("result").at("tools");
        ASSERT_EQ(tools.size(), 2u) << "only the relay's own tools exist without an editor";
        EXPECT_EQ(tools[0].at("name"), "olo_relay_editors");
        EXPECT_EQ(tools[1].at("name"), "olo_relay_select_editor");

        // A non-tool request is a JSON-RPC error, with the same reason in `data`.
        const Json read = session->Handle(Request("resources/read", { { "uri", "olo://logs/recent" } }));
        EXPECT_EQ(read.at("error").at("data").at("relayStatus"), "no-editor") << read.dump();
        // Neither side speaks the era this method announces.
        EXPECT_EQ(session->Handle(Request("server/discover")).at("error").at("code"), -32601);
    }

    TEST_F(OloCtlRelay, ACallAfterARestartReachesTheNewEditorWithoutANewSession)
    {
        const fs::path checkout = Checkout("A");
        StartEditor(7001, "secret-1", checkout, 100);
        const auto session = Session(checkout);
        const std::string first = Call(*session);
        EXPECT_TRUE(Has(first, "from " + UrlOf(7001))) << first;
        EXPECT_TRUE(Has(first, "attached to the editor on port 7001 (checkout A, process 100)")) << first;
        EXPECT_FALSE(Has(Call(*session), "[olo-relay]")) << "the note belongs to the first answer only";

        KillEditor(7001);
        const std::string away = Call(*session);
        EXPECT_TRUE(Has(away, "[olo-relay:editor-restarting]")) << away;

        // A new port and a new token: what broke every direct registration.
        StartEditor(7002, "secret-2", checkout, 101);
        const std::string back = Call(*session);
        EXPECT_TRUE(Has(back, "from " + UrlOf(7002))) << back;
        EXPECT_TRUE(Has(back, "was restarted since")) << back;
        EXPECT_EQ(m_Editors.At(7002).Calls, 1);
    }

    TEST_F(OloCtlRelay, ARestartOnTheSamePortIsNoticedByTheTokenInTheFile)
    {
        const fs::path checkout = Checkout("A");
        StartEditor(7001, "secret-1", checkout, 100);
        const auto session = Session(checkout);
        Call(*session);
        StartEditor(7001, "secret-2", checkout, 100); // the same process: only its server restarted
        const std::string back = Call(*session);
        EXPECT_TRUE(Has(back, "from " + UrlOf(7001))) << back;
        EXPECT_TRUE(Has(back, "same editor process")) << back;
    }

    TEST_F(OloCtlRelay, TwoEditorsAreListedAndNothingRunsUntilTheCallerPicksOne)
    {
        const fs::path checkout = Checkout("A");
        StartEditor(7001, "secret-1", checkout, 100);
        StartEditor(7002, "secret-2", checkout, 200);
        const auto session = Session(checkout);

        const std::string which = Call(*session);
        EXPECT_TRUE(Has(which, "[olo-relay:choose-editor]")) << which;
        EXPECT_TRUE(Has(which, "port 7001") && Has(which, "port 7002")) << which;
        EXPECT_EQ(m_Editors.At(7001).Calls + m_Editors.At(7002).Calls, 0);

        EXPECT_TRUE(Has(Call(*session, "olo_relay_select_editor", { { "port", 7009 } }), "No editor is running on port 7009"));
        const Json picked = session->Handle(Request("tools/call", { { "name", "olo_relay_select_editor" }, { "arguments", { { "port", 7002 } } } }));
        const Json& state = picked.at("result").at("structuredContent");
        EXPECT_EQ(state.at("status"), "attached") << picked.dump();
        ASSERT_EQ(state.at("editors").size(), 2u);
        EXPECT_EQ(state.at("editors")[0].at("attached"), false);
        EXPECT_EQ(state.at("editors")[1].at("attached"), true);
        EXPECT_TRUE(Has(Call(*session), "from " + UrlOf(7002)));

        // The one left over was running all along, so it is not the chosen one's restart.
        KillEditor(7002);
        const std::string gone = Call(*session);
        EXPECT_TRUE(Has(gone, "[olo-relay:editor-restarting]") && Has(gone, "port 7001")) << gone;
        EXPECT_EQ(m_Editors.At(7001).Calls, 0);
    }

    TEST_F(OloCtlRelay, TheOwnCheckoutsEditorIsUsedAndAForeignOneNeverIs)
    {
        const fs::path own = Checkout("Own");
        const fs::path foreign = Checkout("Foreign");
        StartEditor(7001, "secret-1", foreign);
        const auto session = Session(own / "OloEditor");

        const std::string onlyForeign = Call(*session);
        EXPECT_TRUE(Has(onlyForeign, "[olo-relay:choose-editor]") && Has(onlyForeign, "checkout Foreign")) << onlyForeign;

        StartEditor(7002, "secret-2", own);
        EXPECT_TRUE(Has(Call(*session), "from " + UrlOf(7002)));

        // The foreign editor takes over the port this session was using.
        KillEditor(7002);
        KillEditor(7001);
        StartEditor(7002, "secret-3", foreign);
        EXPECT_TRUE(Has(Call(*session), "[olo-relay:editor-restarting]"));
        EXPECT_EQ(m_Editors.At(7002).Calls, 0);
    }

    TEST_F(OloCtlRelay, OutsideAnyCheckoutTheOnlyEditorIsUsedAndAPinnedPortIgnoresTheRest)
    {
        const fs::path elsewhere = m_Root / "my-game";
        fs::create_directories(elsewhere);
        StartEditor(7001, "secret-1", Checkout("A"));
        EXPECT_TRUE(Has(Call(*Session(elsewhere)), "from " + UrlOf(7001)));

        StartEditor(7002, "secret-2", Checkout("B"));
        EXPECT_TRUE(Has(Call(*Session(elsewhere)), "[olo-relay:choose-editor]"));
        EXPECT_TRUE(Has(Call(*Session(elsewhere, 7002)), "from " + UrlOf(7002)));
        EXPECT_TRUE(Has(Call(*Session(elsewhere, 7003)), "[olo-relay:no-editor]"));
    }

    TEST_F(OloCtlRelay, ARefusedTokenIsNamedAndALeftoverFileForTheSameAddressIsNot)
    {
        const fs::path checkout = Checkout("A");
        m_Editors.Run(7001, "secret-actual");
        Advertise(7001, "secret-stale", checkout, 100);
        const auto session = Session(checkout);
        EXPECT_TRUE(Has(Call(*session), "[olo-relay:token-rejected]"));
        EXPECT_EQ(m_Editors.At(7001).Calls, 0);

        // The right file turns up beside it: one editor, not two.
        std::ofstream(m_Discovery / "oloengine-mcp-custom.json")
            << Json{ { "url", UrlOf(7001) }, { "token", "secret-actual" }, { "port", 7001 }, { "workingDirectory", (checkout / "OloEditor").generic_string() } }.dump();
        EXPECT_TRUE(Has(Call(*session), "from " + UrlOf(7001)));
    }

    TEST_F(OloCtlRelay, ACallThatMayHaveRunIsNeverSentAgainAndOneThatCannotHaveIs)
    {
        const fs::path checkout = Checkout("A");
        StartEditor(7001, "secret-1", checkout);
        const auto session = Session(checkout);

        m_Editors.Change(7001, [](auto& editor)
                         { editor.LoseCalls = 1; });
        const std::string lost = Call(*session);
        EXPECT_TRUE(Has(lost, "[olo-relay:call-interrupted]") && Has(lost, "may or may not")) << lost;
        EXPECT_EQ(m_Editors.At(7001).Calls, 1) << "a call that may have run was run again";

        // 404 is answered before dispatch, so repeating it is safe and expected.
        m_Editors.Change(7001, [](auto& editor)
                         { editor.UnknownSession = 1; });
        EXPECT_TRUE(Has(Call(*session), "from " + UrlOf(7001)));
        EXPECT_EQ(m_Editors.At(7001).Calls, 2);
    }

    TEST_F(OloCtlRelay, AFileThatNamesAnotherMachineIsNeverAsked)
    {
        const fs::path checkout = Checkout("A");
        Advertise(7001, "secret-1", checkout, 100, "http://203.0.113.7:7001/mcp");
        EXPECT_TRUE(Has(Call(*Session(checkout)), "[olo-relay:no-editor]"));
        EXPECT_TRUE(m_Editors.UrlsAsked().empty()) << m_Editors.UrlsAsked().front();
    }

    TEST_F(OloCtlRelay, TheToolListAppearsWithTheEditorAndSurvivesItsRestart)
    {
        const fs::path checkout = Checkout("A");
        const auto session = Session(checkout);
        const std::string changed = "notifications/tools/list_changed";
        EXPECT_EQ(session->Handle(Request("tools/list")).at("result").at("tools").size(), 2u);
        session->Refresh();
        EXPECT_EQ(NotificationCount(changed), 0u);

        StartEditor(7001, "secret-1", checkout);
        session->Refresh();
        EXPECT_EQ(NotificationCount(changed), 1u);
        EXPECT_EQ(session->Handle(Request("tools/list")).at("result").at("tools").size(), 3u);

        KillEditor(7001, /*leaveFile*/ false);
        EXPECT_TRUE(Has(Call(*session), "[olo-relay:editor-restarting]"));
        EXPECT_EQ(session->Handle(Request("tools/list")).at("result").at("tools").size(), 3u)
            << "the editor's tools must not vanish while it restarts";

        StartEditor(7001, "secret-2", checkout, 2);
        session->Refresh();
        EXPECT_EQ(NotificationCount(changed), 1u) << "the same list came back, so nothing changed";

        KillEditor(7001);
        StartEditor(7001, "secret-3", checkout, 3);
        m_Editors.Change(7001, [](auto& editor)
                         { editor.Tools.push_back(Json{ { "name", "olo_new" } }); });
        session->Refresh();
        EXPECT_EQ(NotificationCount(changed), 2u);
    }

    TEST_F(OloCtlRelay, ASubscriptionIsMadeAgainInTheRestartedEditor)
    {
        const fs::path checkout = Checkout("A");
        StartEditor(7001, "secret-1", checkout);
        const auto session = Session(checkout);
        const Json subscribed = session->Handle(Request("resources/subscribe", { { "uri", "olo://events/recent" } }));
        ASSERT_TRUE(subscribed.contains("result")) << subscribed.dump();

        StartEditor(7001, "secret-2", checkout, 2);
        Call(*session);
        EXPECT_EQ(m_Editors.At(7001).Subscriptions, std::vector<std::string>{ "olo://events/recent" });
    }

    TEST_F(OloCtlRelay, TheStdioLoopAnswersEachLineAndWritesNothingElse)
    {
        const fs::path checkout = Checkout("A");
        StartEditor(7001, "secret-1", checkout);
        RelayOptions options;
        options.SearchDirectory = m_Discovery;
        options.WorkingDirectory = checkout;

        std::istringstream in(Json{ { "jsonrpc", "2.0" }, { "id", 1 }, { "method", "initialize" }, { "params", { { "protocolVersion", "2025-11-25" } } } }.dump() +
                              "\r\n"
                              R"({"jsonrpc":"2.0","method":"notifications/initialized"})"
                              "\n\n"
                              "{not json\n" +
                              Json{ { "jsonrpc", "2.0" }, { "id", "two" }, { "method", "tools/call" }, { "params", { { "name", "olo_scene_summary" } } } }.dump() + "\n" +
                              Json::array({ 1, 2 }).dump() + "\n");
        std::ostringstream out;
        EXPECT_EQ(OloCtl::RunRelay(options, m_Editors, in, out), OloCtl::ExitCode::Ok);

        std::map<std::string, Json> byId;
        std::istringstream lines(out.str());
        for (std::string line; std::getline(lines, line);)
        {
            const Json message = Json::parse(line, nullptr, false);
            ASSERT_TRUE(message.is_object()) << "not a protocol message: " << line;
            if (message.contains("method"))
                continue;
            byId[message.at("id").dump() + (message.contains("error") ? message["error"]["code"].dump() : "")] = message;
        }
        EXPECT_EQ(byId.size(), 4u) << out.str();
        EXPECT_TRUE(byId.contains("1"));
        EXPECT_TRUE(byId.contains("null-32700")) << "the unparsable line";
        EXPECT_TRUE(byId.contains("null-32600")) << "the batch";
        ASSERT_TRUE(byId.contains("\"two\""));
        EXPECT_EQ(byId["\"two\""].at("result").at("isError"), false);
    }

    TEST(OloCtlRelayCommandLine, AFixedTokenAndUnknownFlagsAreRefused)
    {
        const auto parse = [](const std::vector<std::string>& args, std::string& err)
        {
            RelayOptions options;
            std::ostringstream out;
            std::ostringstream errors;
            const std::optional<int> code = OloCtl::ParseRelayCommand(OloCtl::ParseCommandLine(args), options, out, errors);
            err = errors.str();
            return std::pair{ code, options };
        };
        std::string err;
        EXPECT_EQ(parse({ "relay", "--url", "http://127.0.0.1:1/mcp", "--token", "x" }, err).first, OloCtl::ExitCode::Usage);
        EXPECT_NE(err.find("no --url or --token"), std::string::npos) << err;
        EXPECT_EQ(parse({ "relay", "--chekout", "x" }, err).first, OloCtl::ExitCode::Usage);
        EXPECT_EQ(parse({ "relay", "--help" }, err).first, OloCtl::ExitCode::Ok);
        const auto [code, options] = parse({ "relay", "--port", "7001", "--checkout", "somewhere" }, err);
        EXPECT_FALSE(code.has_value()) << err;
        EXPECT_EQ(options.Port, 7001);
        EXPECT_EQ(options.WorkingDirectory, fs::path("somewhere"));
    }

    TEST(OloCtlSseDecoder, EventsArriveWholeHoweverTheBytesAreSplit)
    {
        const std::string stream = ": hello\n\nid: 7\ndata: {\"a\":1}\n\ndata: two\r\ndata: lines\r\n\r\ndata: unfinished\n";
        for (sizet chunk = 1; chunk <= stream.size(); ++chunk)
        {
            OloCtl::SseDecoder decoder;
            std::vector<std::string> events;
            for (sizet at = 0; at < stream.size(); at += chunk)
            {
                decoder.Feed(std::string_view(stream).substr(at, chunk), [&events](const std::string& data)
                             { events.push_back(data); });
            }
            ASSERT_EQ(events, (std::vector<std::string>{ "{\"a\":1}", "two\nlines" })) << "chunk size " << chunk;
        }
    }
} // namespace
