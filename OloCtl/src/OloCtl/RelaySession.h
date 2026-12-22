#pragma once

// The relay behind `oloctl relay` (issue #2160, docs/adr/0028): one MCP client on
// one side, whichever editor is running on the other. The client's registration is
// a command line, so an editor restart (a new port and a new token) is invisible to
// it; this class notices the restart and attaches again.
//
// Two rules shape everything here:
//   * never answer about the wrong editor. With no unambiguous choice the call
//     fails and says what to choose from; nothing runs.
//   * never run a call twice. A call is sent again only when the editor cannot have
//     dispatched it (connection refused, or a 401/404 it answers before dispatch).
//
// Transport-free: HTTP is behind IEditorTransport, stdin/stdout behind RunRelay
// (RelayStdio.h). No token ever reaches a message, a log or an error text.

#include "OloCtl/EditorDiscovery.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace OloCtl
{
    struct EditorRequest
    {
        std::string Url;
        std::string Token;
        std::string SessionId;       // empty: no header
        std::string ProtocolVersion; // empty: no header
        std::string Body;
        // Zero: as long as the call takes. The client decides when it has waited
        // long enough, and cancels.
        std::chrono::milliseconds Timeout{ 0 };
    };

    struct EditorReply
    {
        enum class Outcome
        {
            Answered,     // an HTTP response arrived; Status and Body hold it
            NotConnected, // no connection was made: the editor never saw the request
            Lost,         // the connection broke afterwards: it may have run
        };
        Outcome Result = Outcome::NotConnected;
        int Status = 0;
        // The JSON-RPC response. Empty for a notification, or when the editor
        // suppressed the response of a cancelled call.
        std::string Body;
        std::string SessionId; // from the Mcp-Session-Id response header
    };

    // The editor's MCP endpoint. Called from several threads at once.
    class IEditorTransport
    {
      public:
        using NotificationSink = std::function<void(const nlohmann::json& notification)>;

        virtual ~IEditorTransport() = default;

        // One POST. A streamed answer's notifications go to `onNotification` as they
        // arrive; the final response is the reply's Body.
        [[nodiscard]] virtual EditorReply Post(const EditorRequest& request, const NotificationSink& onNotification) = 0;

        // The server-push stream (GET). Returns when it ends, or soon after `stop`
        // is set.
        virtual void Listen(const EditorRequest& request, const NotificationSink& onNotification,
                            const std::atomic<bool>& stop) = 0;

        // Break every call in progress and refuse new ones; returns when they have
        // ended. Called once, at exit.
        virtual void Abort() = 0;
    };

    struct RelayOptions
    {
        // At most one of these; either pins the relay to that editor.
        std::filesystem::path DiscoveryFile;
        int Port = 0;
        // Where discovery files are looked for.
        std::filesystem::path SearchDirectory;
        // One more file to consider beside the search (OLO_MCP_DISCOVERY_FILE).
        std::filesystem::path ExtraDiscoveryFile;
        // The directory the client's session works in: its checkout's editor is
        // preferred over every other.
        std::filesystem::path WorkingDirectory;
    };

    // Why a call could not be forwarded.
    enum class RelayFailure
    {
        NoEditor,
        EditorRestarting,
        ChooseEditor,
        TokenRejected,
        CallInterrupted,
    };
    [[nodiscard]] const char* ToString(RelayFailure failure);

    struct EditorChoice
    {
        std::optional<std::size_t> Index; // into the candidates
        RelayFailure Failure = RelayFailure::NoEditor;
    };

    // The engine checkout `directory` lies in (the nearest ancestor holding OloEditor/
    // and OloEngine/), or empty.
    [[nodiscard]] std::filesystem::path CheckoutRoot(const std::filesystem::path& directory);

    // Which running editor to attach to. `previous` is the editor this session was
    // using, or null; `bystanders` are the discovery files of editors that were
    // already running beside it, which are therefore not its restart.
    [[nodiscard]] EditorChoice ChooseEditor(const std::vector<DiscoveredEditor>& running,
                                            const DiscoveredEditor* previous,
                                            const std::set<std::filesystem::path>& bystanders,
                                            const std::filesystem::path& workingDirectory);

    class RelaySession
    {
      public:
        // `toClient` receives server-initiated notifications, from any thread.
        RelaySession(RelayOptions options, IEditorTransport& transport, IEditorTransport::NotificationSink toClient);
        // Ends the push streams. The caller has already called Abort() or closed the
        // editor, so they end promptly.
        ~RelaySession();
        RelaySession(const RelaySession&) = delete;
        RelaySession& operator=(const RelaySession&) = delete;

        // Handle one client message and return the response, or null when there is
        // none to send. Thread-safe; blocks while the editor works.
        [[nodiscard]] nlohmann::json Handle(const nlohmann::json& message);

        // Notice an editor that appeared, restarted or went away, and tell the
        // client when that changed a list it was given. The stdio loop calls it once
        // a second.
        void Refresh();

      private:
        using Json = nlohmann::json;

        struct Attachment
        {
            DiscoveredEditor Editor;
            std::string SessionId;
            std::string ProtocolVersion;
            std::shared_ptr<std::atomic<bool>> StopListening;
        };
        struct Failure
        {
            RelayFailure Kind = RelayFailure::NoEditor;
            std::string Message;
        };
        struct Candidate
        {
            DiscoveredEditor Editor;
            bool TokenRejected = false;
        };

        [[nodiscard]] std::vector<DiscoveredEditor> ReadCandidates() const;
        // The candidates that run: they answer an authenticated ping, or refuse its token.
        [[nodiscard]] std::vector<Candidate> Probe(const std::vector<DiscoveredEditor>& candidates);
        [[nodiscard]] std::shared_ptr<const Attachment> Ensure(Failure& outFailure);
        [[nodiscard]] std::shared_ptr<const Attachment> Attach(const DiscoveredEditor& editor, Failure& outFailure);
        void Detach(const std::shared_ptr<const Attachment>& attachment);
        [[nodiscard]] std::shared_ptr<const Attachment> Current() const;

        [[nodiscard]] EditorRequest MakeRequest(const Attachment& attachment, const Json& message) const;
        [[nodiscard]] Json Forward(const Json& message);
        [[nodiscard]] Json HandleInitialize(const Json& id, const Json& params);
        [[nodiscard]] Json HandleList(const Json& message, const std::string& method);
        [[nodiscard]] Json HandleListEditors();
        [[nodiscard]] Json HandleSelectEditor(const Json& arguments);
        void RefreshLists(const Attachment& attachment);
        void AppendAttachNote(Json& response);

        RelayOptions m_Options;
        IEditorTransport& m_Transport;
        IEditorTransport::NotificationSink m_ToClient;
        std::filesystem::path m_OwnCheckout;

        // Serialises choosing and attaching, so two calls that find the editor gone
        // attach once. Taken before m_StateMutex, never the other way round.
        std::mutex m_AttachMutex;

        mutable std::mutex m_StateMutex; // everything below
        std::shared_ptr<const Attachment> m_Attachment;
        // The editor this session uses, kept while it is away.
        std::optional<DiscoveredEditor> m_Editor;
        std::set<std::filesystem::path> m_Bystanders;
        std::string m_ClientProtocolVersion;
        std::string m_AttachNote;
        // The candidate set of the last attempt that attached to nothing, so the
        // watcher does not ping a dead editor's file every second.
        std::vector<std::string> m_LastFailedCandidates;
        // Per list method: what the editor last answered, and what the client holds.
        std::map<std::string, Json> m_EditorLists;
        std::map<std::string, Json> m_ServedLists;
        bool m_ListsStale = false;
        std::set<std::string> m_Subscriptions;
        std::vector<std::thread> m_Listeners;
    };
} // namespace OloCtl
