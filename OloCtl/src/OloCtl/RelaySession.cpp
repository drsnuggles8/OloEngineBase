#include "OloCtl/RelaySession.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <future>
#include <string_view>
#include <system_error>
#include <utility>

namespace OloCtl
{
    namespace
    {
        using Json = nlohmann::json;

        constexpr int kInvalidRequest = -32600;
        constexpr int kMethodNotFound = -32601;
        constexpr int kInvalidParams = -32602;
        constexpr int kInternalError = -32603;
        // Implementation-defined range: the relay could not reach an editor.
        constexpr int kRelayFailure = -32001;

        // The revisions McpServer::kSupportedProtocolVersions accepts, newest first.
        constexpr std::array<std::string_view, 4> kProtocolVersions = { "2025-11-25", "2025-06-18", "2025-03-26",
                                                                        "2024-11-05" };

        // The relay's own requests (ping, initialize, the lists) are answered by the
        // editor's HTTP thread without waiting for a frame, so these are short.
        constexpr std::chrono::milliseconds kProbeTimeout{ 2000 };
        constexpr std::chrono::milliseconds kControlTimeout{ 10000 };

        constexpr const char* kEditorsTool = "olo_relay_editors";
        constexpr const char* kSelectTool = "olo_relay_select_editor";

        // The list methods and the result member each returns.
        constexpr std::array<std::pair<const char*, const char*>, 3> kLists = { {
            { "tools/list", "tools" },
            { "resources/list", "resources" },
            { "prompts/list", "prompts" },
        } };

        const char* ListMember(const std::string& method)
        {
            for (const auto& [name, member] : kLists)
            {
                if (method == name)
                    return member;
            }
            return nullptr;
        }

        Json MakeResult(const Json& id, Json result)
        {
            return Json{ { "jsonrpc", "2.0" }, { "id", id }, { "result", std::move(result) } };
        }

        Json MakeError(const Json& id, int code, const std::string& message)
        {
            return Json{ { "jsonrpc", "2.0" }, { "id", id }, { "error", { { "code", code }, { "message", message } } } };
        }

        Json TextBlock(const std::string& text)
        {
            return Json{ { "type", "text" }, { "text", text } };
        }

        Json ToolError(const Json& id, const std::string& message)
        {
            return MakeResult(id, Json{ { "content", Json::array({ TextBlock(message) }) }, { "isError", true } });
        }

        std::string ToUtf8(const std::filesystem::path& path)
        {
            const std::u8string text = path.u8string();
            return std::string(text.begin(), text.end());
        }

        // A spelling two paths to one directory share. Windows paths compare without
        // case; only ASCII is folded, so an exotic name spelled two ways reads as two
        // editors and is asked about, never guessed.
        std::string PathKey(const std::filesystem::path& path)
        {
            if (path.empty())
                return {};
            std::error_code ec;
            std::filesystem::path canonical = std::filesystem::weakly_canonical(path, ec);
            if (ec)
                canonical = path.lexically_normal();
            const std::u8string generic = canonical.generic_u8string();
            std::string key(generic.begin(), generic.end());
            while (key.size() > 1 && key.back() == '/')
                key.pop_back();
#if defined(_WIN32)
            std::transform(key.begin(), key.end(), key.begin(),
                           [](unsigned char c)
                           { return c < 0x80 ? static_cast<char>(std::tolower(c)) : static_cast<char>(c); });
#endif
            return key;
        }

        // Is `candidate` the same editor as `previous`, started again? The working
        // directory identifies it: the port may change, and another checkout's editor
        // may take the old port over. Without one (an older editor) the file is all
        // there is.
        bool IsSameEditor(const DiscoveredEditor& previous, const DiscoveredEditor& candidate)
        {
            if (previous.WorkingDirectory.empty() || candidate.WorkingDirectory.empty())
                return previous.File == candidate.File;
            return PathKey(previous.WorkingDirectory) == PathKey(candidate.WorkingDirectory);
        }

        std::string CheckoutName(const DiscoveredEditor& editor)
        {
            const std::filesystem::path root = CheckoutRoot(editor.WorkingDirectory);
            const std::filesystem::path& named = root.empty() ? editor.WorkingDirectory : root;
            return named.empty() ? "unknown" : ToUtf8(named.filename());
        }

        // Port, checkout folder and process: enough to tell editors apart, and no
        // absolute path, so the editor's path redaction is not undone here.
        std::string Describe(const DiscoveredEditor& editor)
        {
            std::string text = "port " + std::to_string(editor.Port) + " (checkout " + CheckoutName(editor);
            if (editor.ProcessId != 0)
                text += ", process " + std::to_string(editor.ProcessId);
            return text + ")";
        }

        std::string DescribeAll(const std::vector<DiscoveredEditor>& editors)
        {
            std::string text;
            for (const DiscoveredEditor& editor : editors)
                text += (text.empty() ? "" : "; ") + Describe(editor);
            return text;
        }

        std::vector<std::string> SignatureOf(const std::vector<DiscoveredEditor>& candidates)
        {
            std::vector<std::string> signature;
            for (const DiscoveredEditor& candidate : candidates)
                signature.push_back(candidate.Url + ' ' + candidate.Token);
            return signature;
        }

        Json RelayTools()
        {
            const Json editor{ { "type", "object" },
                               { "properties",
                                 { { "port", { { "type", "integer" } } },
                                   { "checkout", { { "type", "string" }, { "description", "The folder name of the checkout it runs from." } } },
                                   { "processId", { { "type", "integer" } } },
                                   { "ownCheckout", { { "type", "boolean" }, { "description", "Whether it runs from this session's checkout." } } },
                                   { "attached", { { "type", "boolean" } } },
                                   { "tokenRejected", { { "type", "boolean" }, { "description", "It runs, but refuses the token in its discovery file." } } } } } };
            const Json output{ { "type", "object" },
                               { "properties",
                                 { { "status", { { "type", "string" }, { "description", "'attached', or why there is no editor: 'no-editor', 'editor-restarting', 'choose-editor', 'token-rejected'." } } },
                                   { "message", { { "type", "string" } } },
                                   { "editors", { { "type", "array" }, { "items", editor } } } } },
                               { "required", { "status", "message", "editors" } } };
            return Json::array(
                { Json{ { "name", kEditorsTool },
                        { "title", "Editors the relay can reach" },
                        { "description",
                          "The OloEngine editors running with their MCP server on, which one this session is attached to, "
                          "and why it is attached to none. Answered by the relay itself, so it works with no editor "
                          "running: call it when another tool answers [olo-relay:...]." },
                        { "inputSchema", { { "type", "object" }, { "properties", Json::object() }, { "additionalProperties", false } } },
                        { "outputSchema", output },
                        { "annotations", { { "readOnlyHint", true }, { "openWorldHint", false } } } },
                  Json{ { "name", kSelectTool },
                        { "title", "Attach to one editor" },
                        { "description",
                          "Attach this session to the editor on 'port' (from olo_relay_editors). Needed when several "
                          "editors run, or when only another checkout's editor does. Later calls go to it, also after "
                          "it restarts. Changes nothing in any editor." },
                        { "inputSchema",
                          { { "type", "object" },
                            { "properties", { { "port", { { "type", "integer" }, { "minimum", 1 }, { "maximum", 65535 } } } } },
                            { "required", Json::array({ "port" }) },
                            { "additionalProperties", false } } },
                        { "outputSchema", output },
                        { "annotations",
                          { { "readOnlyHint", false },
                            { "destructiveHint", false },
                            { "idempotentHint", true },
                            { "openWorldHint", false } } } } });
        }
    } // namespace

    const char* ToString(RelayFailure failure)
    {
        switch (failure)
        {
            case RelayFailure::NoEditor:
                return "no-editor";
            case RelayFailure::EditorRestarting:
                return "editor-restarting";
            case RelayFailure::ChooseEditor:
                return "choose-editor";
            case RelayFailure::TokenRejected:
                return "token-rejected";
            case RelayFailure::CallInterrupted:
                return "call-interrupted";
        }
        return "unknown";
    }

    std::filesystem::path CheckoutRoot(const std::filesystem::path& directory)
    {
        if (directory.empty())
            return {};
        std::error_code ec;
        std::filesystem::path current = std::filesystem::weakly_canonical(directory, ec);
        if (ec)
            current = directory.lexically_normal();
        while (!current.empty())
        {
            if (std::filesystem::is_directory(current / "OloEditor", ec) &&
                std::filesystem::is_directory(current / "OloEngine", ec))
            {
                return current;
            }
            const std::filesystem::path parent = current.parent_path();
            if (parent == current)
                break;
            current = parent;
        }
        return {};
    }

    EditorChoice ChooseEditor(const std::vector<DiscoveredEditor>& running, const DiscoveredEditor* previous,
                              const std::set<std::filesystem::path>& bystanders,
                              const std::filesystem::path& workingDirectory)
    {
        const auto onlyOneOf = [](const std::vector<std::size_t>& matches, RelayFailure none) -> EditorChoice
        {
            if (matches.size() == 1)
                return { matches.front(), none };
            return { std::nullopt, matches.empty() ? none : RelayFailure::ChooseEditor };
        };

        std::vector<std::size_t> matches;
        if (previous != nullptr)
        {
            for (std::size_t i = 0; i < running.size(); ++i)
            {
                if (!IsSameEditor(*previous, running[i]))
                    continue;
                if (running[i].File == previous->File)
                    return { i, RelayFailure::EditorRestarting };
                if (!bystanders.contains(running[i].File))
                    matches.push_back(i);
            }
            return onlyOneOf(matches, RelayFailure::EditorRestarting);
        }

        const std::string ownCheckout = PathKey(CheckoutRoot(workingDirectory));
        for (std::size_t i = 0; i < running.size(); ++i)
        {
            if (ownCheckout.empty() || PathKey(CheckoutRoot(running[i].WorkingDirectory)) == ownCheckout)
                matches.push_back(i);
        }
        return onlyOneOf(matches, running.empty() ? RelayFailure::NoEditor : RelayFailure::ChooseEditor);
    }

    RelaySession::RelaySession(RelayOptions options, IEditorTransport& transport,
                               IEditorTransport::NotificationSink toClient)
        : m_Options(std::move(options)), m_Transport(transport), m_ToClient(std::move(toClient)),
          m_OwnCheckout(CheckoutRoot(m_Options.WorkingDirectory))
    {
    }

    RelaySession::~RelaySession()
    {
        if (const auto attachment = Current())
            Detach(attachment);
        std::vector<std::thread> listeners;
        {
            std::scoped_lock lock(m_StateMutex);
            listeners.swap(m_Listeners);
        }
        for (std::thread& listener : listeners)
            listener.join();
    }

    std::shared_ptr<const RelaySession::Attachment> RelaySession::Current() const
    {
        std::scoped_lock lock(m_StateMutex);
        return m_Attachment;
    }

    void RelaySession::Detach(const std::shared_ptr<const Attachment>& attachment)
    {
        attachment->StopListening->store(true);
        std::scoped_lock lock(m_StateMutex);
        if (m_Attachment == attachment)
            m_Attachment.reset();
    }

    EditorRequest RelaySession::MakeRequest(const Attachment& attachment, const Json& message) const
    {
        EditorRequest request;
        request.Url = attachment.Editor.Url;
        request.Token = attachment.Editor.Token;
        request.SessionId = attachment.SessionId;
        request.ProtocolVersion = attachment.ProtocolVersion;
        if (!message.is_null())
            request.Body = message.dump(-1, ' ', false, Json::error_handler_t::replace);
        return request;
    }

    std::vector<DiscoveredEditor> RelaySession::ReadCandidates() const
    {
        std::vector<std::filesystem::path> files;
        if (!m_Options.DiscoveryFile.empty())
            files.push_back(m_Options.DiscoveryFile);
        else if (m_Options.Port != 0)
            files.push_back(DiscoveryPathForPort(m_Options.SearchDirectory, m_Options.Port));
        else
        {
            files = FindDiscoveryFiles(m_Options.SearchDirectory);
            const std::filesystem::path& extra = m_Options.ExtraDiscoveryFile;
            if (!extra.empty() && std::ranges::none_of(files, [&extra](const std::filesystem::path& file)
                                                       { return PathKey(file) == PathKey(extra); }))
            {
                files.push_back(extra);
            }
        }

        std::vector<DiscoveredEditor> candidates;
        for (const std::filesystem::path& file : files)
        {
            std::string ignored; // missing or half-written: not an editor (yet)
            std::optional<DiscoveredEditor> editor = ReadDiscoveryFile(file, ignored);
            // The editor binds loopback and nothing else. A file naming another host
            // is not an editor's, and would send a token off this machine.
            if (editor && IsLoopbackHost(UrlHost(editor->Url)))
                candidates.push_back(std::move(*editor));
        }
        return candidates;
    }

    std::vector<RelaySession::Candidate> RelaySession::Probe(const std::vector<DiscoveredEditor>& candidates)
    {
        // In parallel: a refused loopback connection costs up to the connect timeout
        // on Windows, and every killed editor leaves such a file behind.
        std::vector<std::future<EditorReply>> replies;
        for (const DiscoveredEditor& candidate : candidates)
        {
            replies.push_back(std::async(std::launch::async, [this, &candidate]
                                         {
                EditorRequest request;
                request.Url = candidate.Url;
                request.Token = candidate.Token;
                request.Body = R"({"jsonrpc":"2.0","id":"olo-relay-ping","method":"ping"})";
                request.Timeout = kProbeTimeout;
                return m_Transport.Post(request, {}); }));
        }

        std::vector<Candidate> running;
        std::set<std::string> answeredUrls;
        for (std::size_t i = 0; i < candidates.size(); ++i)
        {
            const EditorReply reply = replies[i].get();
            // Lost: it accepted the connection but did not answer in time. That is a
            // busy editor, not a missing one.
            const bool busy = reply.Result == EditorReply::Outcome::Lost;
            const bool answered = reply.Result == EditorReply::Outcome::Answered;
            const bool rejected = answered && reply.Status == 401;
            if (!busy && !rejected && !(answered && reply.Status == 200))
                continue; // nothing there, or some other program's web server
            if (!rejected)
                answeredUrls.insert(candidates[i].Url);
            running.push_back({ candidates[i], rejected });
        }
        // Two files for one address: the one whose token is refused is a leftover.
        std::erase_if(running, [&answeredUrls](const Candidate& candidate)
                      { return candidate.TokenRejected && answeredUrls.contains(candidate.Editor.Url); });
        return running;
    }

    std::shared_ptr<const RelaySession::Attachment> RelaySession::Ensure(Failure& outFailure)
    {
        std::scoped_lock attachLock(m_AttachMutex);
        const std::vector<DiscoveredEditor> candidates = ReadCandidates();

        if (const auto current = Current())
        {
            // The same file with another token: the editor was restarted. A missing
            // file proves nothing, so the next request decides that case.
            const bool replaced = std::ranges::any_of(candidates, [&current](const DiscoveredEditor& candidate)
                                                      { return candidate.File == current->Editor.File &&
                                                               candidate.Token != current->Editor.Token; });
            if (!replaced)
                return current;
            Detach(current);
        }

        const std::vector<Candidate> probed = Probe(candidates);
        std::vector<DiscoveredEditor> running;
        for (const Candidate& candidate : probed)
            running.push_back(candidate.Editor);

        std::optional<DiscoveredEditor> previous;
        std::set<std::filesystem::path> bystanders;
        {
            std::scoped_lock lock(m_StateMutex);
            previous = m_Editor;
            bystanders = m_Bystanders;
        }

        const bool pinned = !m_Options.DiscoveryFile.empty() || m_Options.Port != 0;
        EditorChoice choice;
        if (!pinned)
            choice = ChooseEditor(running, previous ? &*previous : nullptr, bystanders, m_Options.WorkingDirectory);
        else if (!running.empty())
            choice.Index = 0;
        else
            choice.Failure = previous ? RelayFailure::EditorRestarting : RelayFailure::NoEditor;

        std::shared_ptr<const Attachment> attachment;
        if (choice.Index && probed[*choice.Index].TokenRejected)
        {
            outFailure = { RelayFailure::TokenRejected,
                           "The editor on " + Describe(running[*choice.Index]) +
                               " runs but refuses the token in its discovery file, so the file is not its own. "
                               "Nothing was run. Restart that editor's MCP server (Window > MCP Server)." };
        }
        else if (choice.Index)
        {
            attachment = Attach(running[*choice.Index], outFailure);
        }
        else
        {
            outFailure.Kind = choice.Failure;
            switch (choice.Failure)
            {
                case RelayFailure::EditorRestarting:
                    outFailure.Message = "The editor this session was using, on " + Describe(*previous) +
                                         ", is not answering: it is restarting or was closed. Nothing was run. Repeat the "
                                         "call once it is back; the relay attaches by itself and needs no registration.";
                    if (!running.empty())
                        outFailure.Message += " Other editors are running: " + DescribeAll(running) + ". To use one of them, call " +
                                              kSelectTool + " with its port.";
                    break;
                case RelayFailure::ChooseEditor:
                    outFailure.Message = (running.size() == 1 ? "The only running editor belongs to another checkout: "
                                                              : "Several editors are running and none is the obvious one: ") +
                                         DescribeAll(running) + ". Nothing was run. Call " + kSelectTool +
                                         " with the port of the editor you mean.";
                    break;
                default:
                    outFailure.Message = "No OloEngine editor is running with its MCP server on. Nothing was run. Start one "
                                         "(OLO_MCP_AUTOSTART=1, or Window > MCP Server > Start server) and repeat the call; "
                                         "the relay finds it by itself.";
                    break;
            }
        }

        std::scoped_lock lock(m_StateMutex);
        if (!attachment)
        {
            m_LastFailedCandidates = SignatureOf(candidates);
            return nullptr;
        }
        m_LastFailedCandidates.clear();
        m_Bystanders.clear();
        for (const DiscoveredEditor& editor : running)
        {
            if (editor.File != attachment->Editor.File)
                m_Bystanders.insert(editor.File);
        }
        return attachment;
    }

    std::shared_ptr<const RelaySession::Attachment> RelaySession::Attach(const DiscoveredEditor& editor,
                                                                         Failure& outFailure)
    {
        auto attachment = std::make_shared<Attachment>();
        attachment->Editor = editor;
        attachment->StopListening = std::make_shared<std::atomic<bool>>(false);

        std::string protocol;
        std::set<std::string> subscriptions;
        {
            std::scoped_lock lock(m_StateMutex);
            protocol = m_ClientProtocolVersion;
            subscriptions = m_Subscriptions;
        }
        if (protocol.empty())
            protocol = kProtocolVersions.front();

        const auto send = [this, &attachment](const Json& message)
        {
            EditorRequest request = MakeRequest(*attachment, message);
            request.Timeout = kControlTimeout;
            return m_Transport.Post(request, {});
        };
        const EditorReply reply = send(Json{ { "jsonrpc", "2.0" },
                                             { "id", "olo-relay-initialize" },
                                             { "method", "initialize" },
                                             { "params",
                                               { { "protocolVersion", protocol },
                                                 { "capabilities", Json::object() },
                                                 { "clientInfo", { { "name", "oloctl-relay" }, { "version", "0.1.0" } } } } } });
        const Json answer = Json::parse(reply.Body, nullptr, false);
        if (reply.Result != EditorReply::Outcome::Answered || reply.Status != 200 || !answer.is_object() ||
            !answer.contains("result") || !answer["result"].is_object())
        {
            outFailure = { RelayFailure::EditorRestarting,
                           "The editor on " + Describe(editor) + " answered a ping but not the MCP handshake" +
                               (reply.Result == EditorReply::Outcome::Answered ? " (HTTP " + std::to_string(reply.Status) + ")" : "") +
                               ": it is starting or stopping. Nothing was run. Repeat the call." };
            return nullptr;
        }
        attachment->SessionId = reply.SessionId;
        attachment->ProtocolVersion = answer["result"].value("protocolVersion", protocol);

        static_cast<void>(send(Json{ { "jsonrpc", "2.0" }, { "method", "notifications/initialized" } }));
        // A subscription lives in the editor process, so a restart dropped it.
        for (const std::string& uri : subscriptions)
        {
            static_cast<void>(send(Json{ { "jsonrpc", "2.0" },
                                         { "id", "olo-relay-subscribe" },
                                         { "method", "resources/subscribe" },
                                         { "params", { { "uri", uri } } } }));
        }

        std::scoped_lock lock(m_StateMutex);
        if (!m_Editor)
            m_AttachNote = "This session is attached to the editor on " + Describe(editor) + ".";
        else if (m_Editor->Token != editor.Token && editor.ProcessId != 0 && editor.ProcessId == m_Editor->ProcessId)
            m_AttachNote = "The MCP server of the editor on " + Describe(editor) +
                           " was restarted. It is the same editor process; only its capture resources are gone.";
        else if (m_Editor->Token != editor.Token)
            m_AttachNote = "The editor was restarted since this session last used it; it is now on " + Describe(editor) +
                           ". Its scene, Play mode, write consent, overrides and capture resources are those of a fresh "
                           "start.";
        m_Editor = editor;
        m_Attachment = attachment;
        m_ListsStale = true;
        m_Listeners.emplace_back(
            [this, attachment = std::shared_ptr<const Attachment>(attachment)]
            {
                const std::shared_ptr<std::atomic<bool>> stop = attachment->StopListening;
                m_Transport.Listen(
                    MakeRequest(*attachment, nullptr),
                    [this, stop](const Json& notification)
                    {
                        if (!stop->load())
                            m_ToClient(notification);
                    },
                    *stop);
                // The stream ends when the editor does. It can also end alone, so ask.
                if (!stop->load() && Probe({ attachment->Editor }).empty())
                    Detach(attachment);
            });
        return attachment;
    }

    Json RelaySession::Forward(const Json& message)
    {
        const Json id = message.value("id", Json());
        const bool isToolCall = message.value("method", std::string{}) == "tools/call";
        const auto fail = [&id, isToolCall](const Failure& failure) -> Json
        {
            const std::string text = std::string("[olo-relay:") + ToString(failure.Kind) + "] " + failure.Message;
            // A tool error, so the model reads the sentence; JSON-RPC errors elsewhere.
            if (isToolCall)
                return ToolError(id, text);
            Json error = MakeError(id, kRelayFailure, text);
            error["error"]["data"] = Json{ { "relayStatus", ToString(failure.Kind) } };
            return error;
        };

        Failure failure;
        // Each repeat follows an answer that proves the editor did not run the call.
        for (int attempt = 0; attempt < 3; ++attempt)
        {
            const auto attachment = Ensure(failure);
            if (!attachment)
                return fail(failure);

            const EditorReply reply = m_Transport.Post(MakeRequest(*attachment, message), m_ToClient);
            if (reply.Result == EditorReply::Outcome::Lost)
            {
                Detach(attachment);
                return fail({ RelayFailure::CallInterrupted,
                              "The connection to the editor on " + Describe(attachment->Editor) +
                                  " broke while this call was running, so it may or may not have taken effect. It was not "
                                  "sent again. Check the editor's state before repeating a call that changes something." });
            }
            if (reply.Result == EditorReply::Outcome::NotConnected || reply.Status == 401 || reply.Status == 404)
            {
                Detach(attachment);
                failure = { RelayFailure::EditorRestarting,
                            "The editor on " + Describe(attachment->Editor) + " stopped answering. Nothing was run. Repeat the call." };
                continue;
            }

            if (reply.Body.empty())
                return nullptr; // a notification, or a cancelled call: no response is owed
            Json response = Json::parse(reply.Body, nullptr, false);
            if (response.is_discarded() || !response.is_object())
                return MakeError(id, kInternalError, "The editor answered HTTP " + std::to_string(reply.Status) + " with no JSON-RPC response.");
            // A transport-level refusal (413, 400) carries a null id, which the
            // client could not match to its request.
            if (response.contains("error") && response.value("id", Json()) != id)
                response["id"] = id;
            return response;
        }
        return fail(failure);
    }

    Json RelaySession::HandleInitialize(const Json& id, const Json& params)
    {
        std::string version{ kProtocolVersions.front() };
        if (const auto requested = params.find("protocolVersion"); requested != params.end() && requested->is_string())
        {
            const std::string text = requested->get<std::string>();
            if (std::ranges::find(kProtocolVersions, text) != kProtocolVersions.end())
                version = text;
        }
        {
            std::scoped_lock lock(m_StateMutex);
            m_ClientProtocolVersion = version;
        }
        return MakeResult(
            id, Json{ { "protocolVersion", version },
                      { "capabilities",
                        { { "tools", { { "listChanged", true } } },
                          { "resources", { { "subscribe", true }, { "listChanged", true } } },
                          { "prompts", { { "listChanged", true } } },
                          { "logging", Json::object() } } },
                      { "serverInfo", { { "name", "OloEditorRelay" }, { "title", "OloEngine Editor (relay)" }, { "version", "0.1.0" } } },
                      { "instructions",
                        "Tools of a running OloEngine editor, through a relay that keeps this connection across editor "
                        "restarts. A tool that answers [olo-relay:...] did not reach an editor; the text says why, and "
                        "olo_relay_editors lists what is running. Once an editor is attached: tools/list shows a core "
                        "set, every other tool is callable by name; olo_capability says what exists, olo_tool_search finds "
                        "one and olo_tool_describe gives its input schema. Write tools need consent in the editor." } });
    }

    Json RelaySession::HandleList(const Json& message, const std::string& method)
    {
        const char* member = ListMember(method);
        Json response = Forward(message);

        std::scoped_lock lock(m_StateMutex);
        const auto result = response.find("result");
        if (result != response.end() && result->is_object() && result->contains(member))
        {
            m_EditorLists[method] = (*result)[member];
        }
        else if (const auto error = response.find("error");
                 error != response.end() && error->is_object() && error->contains("data") &&
                 (*error)["data"].is_object() && (*error)["data"].contains("relayStatus"))
        {
            // No editor right now. Listing is not a call, so this is not a failure:
            // the tools the client had stay listed, and calling one says what is wrong.
            const auto known = m_EditorLists.find(method);
            response = MakeResult(message.value("id", Json()),
                                  Json{ { member, known != m_EditorLists.end() ? known->second : Json::array() } });
        }
        else
        {
            return response;
        }
        m_ServedLists[method] = response["result"][member];
        if (method == "tools/list")
        {
            for (Json& tool : RelayTools())
                response["result"][member].push_back(std::move(tool));
        }
        return response;
    }

    Json RelaySession::HandleListEditors()
    {
        Failure failure;
        const auto attachment = Ensure(failure);
        const std::vector<Candidate> running = Probe(ReadCandidates());

        const std::string ownCheckout = PathKey(m_OwnCheckout);
        Json editors = Json::array();
        for (const Candidate& candidate : running)
        {
            const DiscoveredEditor& editor = candidate.Editor;
            Json entry{ { "port", editor.Port },
                        { "checkout", CheckoutName(editor) },
                        { "ownCheckout", !ownCheckout.empty() && PathKey(CheckoutRoot(editor.WorkingDirectory)) == ownCheckout },
                        { "attached", attachment && attachment->Editor.Token == editor.Token },
                        { "tokenRejected", candidate.TokenRejected } };
            if (editor.ProcessId != 0)
                entry["processId"] = editor.ProcessId;
            editors.push_back(std::move(entry));
        }
        return Json{ { "status", attachment ? "attached" : ToString(failure.Kind) },
                     { "message", attachment ? "Attached to the editor on " + Describe(attachment->Editor) + "." : failure.Message },
                     { "editors", std::move(editors) } };
    }

    Json RelaySession::HandleSelectEditor(const Json& arguments)
    {
        const auto port = arguments.find("port");
        if (port == arguments.end() || !port->is_number_integer())
            return Json{ { "__error", "Give 'port', an editor's port from olo_relay_editors." } };
        if (!m_Options.DiscoveryFile.empty() || m_Options.Port != 0)
            return Json{ { "__error", "This relay was started for one editor (--port or --discovery-file), so there is nothing to select." } };

        {
            std::scoped_lock attachLock(m_AttachMutex);
            const std::vector<Candidate> running = Probe(ReadCandidates());
            const auto chosen = std::ranges::find_if(running, [&port](const Candidate& candidate)
                                                     { return candidate.Editor.Port == port->get<long long>(); });
            if (chosen == running.end())
            {
                std::vector<DiscoveredEditor> editors;
                for (const Candidate& candidate : running)
                    editors.push_back(candidate.Editor);
                return Json{ { "__error", "No editor is running on port " + port->dump() + ". Running: " +
                                              (editors.empty() ? std::string("none") : DescribeAll(editors)) + "." } };
            }
            if (chosen->TokenRejected)
                return Json{ { "__error", "The editor on " + Describe(chosen->Editor) + " refuses the token in its discovery file. Restart its MCP server." } };

            const auto current = Current();
            if (!current || current->Editor.Token != chosen->Editor.Token)
            {
                std::optional<DiscoveredEditor> previous;
                {
                    std::scoped_lock lock(m_StateMutex);
                    previous = std::exchange(m_Editor, std::nullopt); // a choice, not a restart
                }
                Failure failure;
                if (!Attach(chosen->Editor, failure))
                {
                    std::scoped_lock lock(m_StateMutex);
                    m_Editor = previous;
                    return Json{ { "__error", failure.Message } };
                }
                if (current)
                    current->StopListening->store(true);
                std::scoped_lock lock(m_StateMutex);
                m_AttachNote.clear(); // the answer to this call says it
                m_Bystanders.clear();
                for (const Candidate& candidate : running)
                {
                    if (candidate.Editor.File != chosen->Editor.File)
                        m_Bystanders.insert(candidate.Editor.File);
                }
            }
        }
        return HandleListEditors();
    }

    void RelaySession::AppendAttachNote(Json& response)
    {
        const auto result = response.find("result");
        if (result == response.end() || !result->is_object() || !result->contains("content") ||
            !(*result)["content"].is_array())
        {
            return;
        }
        std::string note;
        {
            std::scoped_lock lock(m_StateMutex);
            note = std::exchange(m_AttachNote, {});
        }
        if (!note.empty())
            (*result)["content"].push_back(TextBlock("[olo-relay] " + note));
    }

    Json RelaySession::Handle(const Json& message)
    {
        if (!message.is_object())
            return MakeError(nullptr, kInvalidRequest, "Invalid Request: expected one JSON-RPC object (batches are not supported)");
        const Json id = message.value("id", Json());
        const auto methodMember = message.find("method");
        if (methodMember == message.end() || !methodMember->is_string())
        {
            // A response to a request the server never sent, or no JSON-RPC at all.
            return message.contains("result") || message.contains("error") || id.is_null()
                       ? Json()
                       : MakeError(id, kInvalidRequest, "Invalid Request: missing method");
        }
        const std::string method = methodMember->get<std::string>();
        const auto paramsMember = message.find("params");
        const Json params = paramsMember != message.end() && paramsMember->is_object() ? *paramsMember : Json::object();

        if (id.is_null())
        {
            // Only a cancellation concerns the editor, and only one that has the call.
            if (method == "notifications/cancelled")
            {
                if (const auto attachment = Current())
                {
                    EditorRequest request = MakeRequest(*attachment, message);
                    request.Timeout = kControlTimeout;
                    static_cast<void>(m_Transport.Post(request, {}));
                }
            }
            return nullptr;
        }

        if (method == "initialize")
            return HandleInitialize(id, params);
        if (method == "ping")
            return MakeResult(id, Json::object());
        // Never forwarded: an answer would claim a protocol era neither side speaks
        // (docs/agent-rules/mcp-protocol-eras.md, rule 2).
        if (method == "server/discover")
            return MakeError(id, kMethodNotFound, "Method not found: " + method);
        if (ListMember(method) != nullptr)
            return HandleList(message, method);

        if (method == "tools/call")
        {
            const std::string name = params.contains("name") && params["name"].is_string() ? params["name"].get<std::string>() : "";
            if (name.empty())
                return MakeError(id, kInvalidParams, "tools/call needs a tool name");
            if (name == kEditorsTool || name == kSelectTool)
            {
                const Json arguments = params.contains("arguments") && params["arguments"].is_object() ? params["arguments"] : Json::object();
                const Json out = name == kEditorsTool ? HandleListEditors() : HandleSelectEditor(arguments);
                if (const auto error = out.find("__error"); error != out.end())
                    return ToolError(id, error->get<std::string>());
                return MakeResult(id, Json{ { "content", Json::array({ TextBlock(out.dump(2)) }) }, { "structuredContent", out }, { "isError", false } });
            }
            Json response = Forward(message);
            AppendAttachNote(response);
            return response;
        }

        Json response = Forward(message);
        if ((method == "resources/subscribe" || method == "resources/unsubscribe") && response.contains("result") &&
            params.contains("uri") && params["uri"].is_string())
        {
            std::scoped_lock lock(m_StateMutex);
            if (method == "resources/subscribe")
                m_Subscriptions.insert(params["uri"].get<std::string>());
            else
                m_Subscriptions.erase(params["uri"].get<std::string>());
        }
        return response;
    }

    void RelaySession::RefreshLists(const Attachment& attachment)
    {
        for (const auto& [method, member] : kLists)
        {
            {
                std::scoped_lock lock(m_StateMutex);
                if (!m_ServedLists.contains(method))
                    continue; // the client never asked, so nothing it holds is stale
            }
            EditorRequest request = MakeRequest(attachment, Json{ { "jsonrpc", "2.0" }, { "id", "olo-relay-list" }, { "method", method } });
            request.Timeout = kControlTimeout;
            const EditorReply reply = m_Transport.Post(request, {});
            const Json answer = Json::parse(reply.Body, nullptr, false);
            if (!answer.is_object() || !answer.contains("result") || !answer["result"].is_object() ||
                !answer["result"].contains(member))
            {
                continue;
            }
            bool changed = false;
            {
                std::scoped_lock lock(m_StateMutex);
                m_EditorLists[method] = answer["result"][member];
                changed = m_ServedLists[method] != m_EditorLists[method];
            }
            if (changed)
                m_ToClient(Json{ { "jsonrpc", "2.0" }, { "method", "notifications/" + std::string(method) + "_changed" } });
        }
    }

    void RelaySession::Refresh()
    {
        const std::vector<DiscoveredEditor> candidates = ReadCandidates();
        auto attachment = Current();
        {
            std::scoped_lock lock(m_StateMutex);
            if (m_ClientProtocolVersion.empty())
                return; // the client has not introduced itself yet
            if (!attachment && SignatureOf(candidates) == m_LastFailedCandidates)
                return; // nothing changed since the last attempt found no editor
            if (attachment)
            {
                for (const DiscoveredEditor& candidate : candidates)
                {
                    if (candidate.File != attachment->Editor.File)
                        m_Bystanders.insert(candidate.File);
                }
            }
        }
        Failure ignored;
        attachment = Ensure(ignored);
        if (!attachment)
            return;
        {
            std::scoped_lock lock(m_StateMutex);
            if (!std::exchange(m_ListsStale, false))
                return;
        }
        RefreshLists(*attachment);
    }
} // namespace OloCtl
