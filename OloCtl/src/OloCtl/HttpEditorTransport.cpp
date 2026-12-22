// httplib.h must precede anything that could pull in <windows.h>, so that
// <winsock2.h> wins the include race on Windows.
#include <httplib.h>

#include "OloCtl/HttpEditorTransport.h"

#include "OloCtl/EditorDiscovery.h"
#include "OloCtl/SseDecoder.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <set>
#include <string>
#include <utility>

namespace OloCtl
{
    namespace
    {
        using Json = nlohmann::json;

        // Loopback accepts at once or not at all, even from a busy process. Windows
        // retries a refused connection for about two seconds without this.
        constexpr time_t kConnectTimeoutMicroseconds = 500 * 1000;
        // "As long as it takes". Finite because httplib turns it into an int of
        // milliseconds; a dead editor resets the connection long before.
        constexpr time_t kUnboundedSeconds = 24 * 60 * 60;

        httplib::Headers BuildHeaders(const EditorRequest& request, const char* accept)
        {
            httplib::Headers headers{ { "Authorization", "Bearer " + request.Token }, { "Accept", accept } };
            if (!request.SessionId.empty())
                headers.emplace("Mcp-Session-Id", request.SessionId);
            if (!request.ProtocolVersion.empty())
                headers.emplace("MCP-Protocol-Version", request.ProtocolVersion);
            return headers;
        }

        bool IsEventStream(const httplib::Response& response)
        {
            return response.get_header_value("Content-Type").starts_with("text/event-stream");
        }
    } // namespace

    struct HttpEditorTransport::Impl
    {
        std::mutex Mutex;
        std::condition_variable Finished;
        bool Aborted = false;
        std::set<httplib::Client*> Active;

        // Makes a client findable by Abort() for as long as its request runs.
        class ActiveClient
        {
          public:
            ActiveClient(Impl& owner, httplib::Client& client)
                : m_Owner(owner), m_Client(client)
            {
                std::scoped_lock lock(m_Owner.Mutex);
                m_Allowed = !m_Owner.Aborted;
                if (m_Allowed)
                    m_Owner.Active.insert(&m_Client);
            }
            ~ActiveClient()
            {
                std::scoped_lock lock(m_Owner.Mutex);
                m_Owner.Active.erase(&m_Client);
                m_Owner.Finished.notify_all();
            }
            ActiveClient(const ActiveClient&) = delete;
            ActiveClient& operator=(const ActiveClient&) = delete;

            [[nodiscard]] bool IsAllowed() const
            {
                return m_Allowed;
            }

          private:
            Impl& m_Owner;
            httplib::Client& m_Client;
            bool m_Allowed = false;
        };
    };

    HttpEditorTransport::HttpEditorTransport()
        : m_Impl(std::make_unique<Impl>())
    {
    }

    HttpEditorTransport::~HttpEditorTransport() = default;

    EditorReply HttpEditorTransport::Post(const EditorRequest& request, const NotificationSink& onNotification)
    {
        EditorReply reply;
        std::string base;
        std::string path;
        std::string error;
        if (!SplitUrl(request.Url, base, path, error))
            return reply;

        httplib::Client client(base);
        client.set_connection_timeout(0, kConnectTimeoutMicroseconds);
        const auto milliseconds = static_cast<time_t>(request.Timeout.count());
        if (milliseconds > 0)
            client.set_read_timeout(milliseconds / 1000, (milliseconds % 1000) * 1000);
        else
            client.set_read_timeout(kUnboundedSeconds, 0);

        const Impl::ActiveClient active(*m_Impl, client);
        if (!active.IsAllowed())
            return reply;

        SseDecoder decoder;
        bool eventStream = false;
        const auto onEvent = [&reply, &onNotification](const std::string& data)
        {
            const Json event = Json::parse(data, nullptr, false);
            if (event.is_discarded() || !event.is_object())
                return;
            // A stream carries notifications and then the one response.
            if (event.contains("method"))
            {
                if (onNotification)
                    onNotification(event);
            }
            else
            {
                reply.Body = data;
            }
        };

        httplib::Request http;
        http.method = "POST";
        http.path = path;
        http.headers = BuildHeaders(request, "application/json, text/event-stream");
        http.headers.emplace("Content-Type", "application/json");
        http.body = request.Body;
        http.response_handler = [&eventStream](const httplib::Response& response)
        {
            eventStream = IsEventStream(response);
            return true;
        };
        http.content_receiver = [&](const char* data, std::size_t size, std::size_t /*offset*/, std::size_t /*total*/)
        {
            if (eventStream)
                decoder.Feed({ data, size }, onEvent);
            else
                reply.Body.append(data, size);
            return true;
        };

        const httplib::Result result = client.send(http);
        if (!result)
        {
            // Only these two say that no connection was ever made. Every other
            // failure happened after the request could have been read.
            const httplib::Error failure = result.error();
            const bool neverConnected = failure == httplib::Error::Connection || failure == httplib::Error::ConnectionTimeout;
            reply.Result = neverConnected ? EditorReply::Outcome::NotConnected : EditorReply::Outcome::Lost;
            reply.Body.clear();
            return reply;
        }
        reply.Result = EditorReply::Outcome::Answered;
        reply.Status = result->status;
        reply.SessionId = result->get_header_value("Mcp-Session-Id");
        return reply;
    }

    void HttpEditorTransport::Listen(const EditorRequest& request, const NotificationSink& onNotification,
                                     const std::atomic<bool>& stop)
    {
        std::string base;
        std::string path;
        std::string error;
        if (!SplitUrl(request.Url, base, path, error))
            return;

        httplib::Client client(base);
        client.set_connection_timeout(0, kConnectTimeoutMicroseconds);
        client.set_read_timeout(kUnboundedSeconds, 0);
        const Impl::ActiveClient active(*m_Impl, client);
        if (!active.IsAllowed())
            return;

        SseDecoder decoder;
        const auto onEvent = [&onNotification](const std::string& data)
        {
            const Json event = Json::parse(data, nullptr, false);
            if (event.is_object() && event.contains("method"))
                onNotification(event);
        };
        httplib::Request http;
        http.method = "GET";
        http.path = path;
        http.headers = BuildHeaders(request, "text/event-stream");
        http.response_handler = [](const httplib::Response& response)
        { return response.status == 200 && IsEventStream(response); };
        // The editor sends a heartbeat comment every 15 s, so `stop` is seen even on
        // a quiet stream.
        http.content_receiver = [&](const char* data, std::size_t size, std::size_t /*offset*/, std::size_t /*total*/)
        {
            if (stop.load())
                return false;
            decoder.Feed({ data, size }, onEvent);
            return true;
        };
        static_cast<void>(client.send(http));
    }

    void HttpEditorTransport::Abort()
    {
        std::unique_lock lock(m_Impl->Mutex);
        m_Impl->Aborted = true;
        // Repeated until every request has ended: httplib clears its stop flag when a
        // request starts, so a stop() just before that is lost. No new request can
        // join, so this ends.
        while (!m_Impl->Active.empty())
        {
            for (httplib::Client* client : m_Impl->Active)
                client->stop();
            m_Impl->Finished.wait_for(lock, std::chrono::milliseconds(20));
        }
    }
} // namespace OloCtl
