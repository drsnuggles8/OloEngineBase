#include "OloCtl/RelayStdio.h"

#include "OloCtl/HelpText.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <istream>
#include <iterator>
#include <list>
#include <mutex>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

namespace OloCtl
{
    namespace
    {
        using Json = nlohmann::json;

        constexpr std::chrono::seconds kRefreshInterval{ 1 };
        // What a client that closed stdin still gets answered. Longer than any quick
        // call, shorter than a client's patience before it kills the process.
        constexpr std::chrono::seconds kDrainTime{ 2 };

        struct Worker
        {
            std::thread Thread;
            bool Done = false; // guarded by the loop's mutex
        };
    } // namespace

    std::optional<int> ParseRelayCommand(const ParsedCommandLine& command, RelayOptions& outOptions, std::ostream& out,
                                         std::ostream& err)
    {
        const auto usage = [&err](const std::string& message)
        {
            err << "oloctl: " << message << "\nRun `oloctl relay --help`.\n";
            return ExitCode::Usage;
        };
        if (!command.Ok)
            return usage(command.Error);
        if (command.Options.Help)
        {
            out << RenderRelayHelp();
            return ExitCode::Ok;
        }
        if (!command.Options.Url.empty() || !command.Options.Token.empty())
            return usage("`relay` takes no --url or --token: both change when the editor restarts, which is what the relay is for.");
        if (command.Options.Port != 0 && !command.Options.DiscoveryFile.empty())
            return usage("give --port or --discovery-file, not both.");

        std::error_code ec;
        outOptions.WorkingDirectory = std::filesystem::current_path(ec);
        for (std::size_t i = 1; i < command.Rest.size(); ++i)
        {
            const std::string& argument = command.Rest[i];
            constexpr std::string_view inlineForm = "--checkout=";
            if (argument.starts_with(inlineForm))
                outOptions.WorkingDirectory = argument.substr(inlineForm.size());
            else if (argument == "--checkout" && i + 1 < command.Rest.size())
                outOptions.WorkingDirectory = command.Rest[++i];
            else
                return usage("`relay` does not take '" + argument + "'.");
        }

        std::string error;
        const std::optional<std::filesystem::path> directory = DiscoveryDirectory(error);
        if (!directory && command.Options.DiscoveryFile.empty())
        {
            err << "oloctl: " << error << '\n';
            return ExitCode::Connection;
        }
        outOptions.SearchDirectory = directory.value_or(std::filesystem::path{});
        outOptions.Port = command.Options.Port;
        outOptions.DiscoveryFile = command.Options.DiscoveryFile;
        if (const std::optional<std::string> extra = EnvVar("OLO_MCP_DISCOVERY_FILE"))
            outOptions.ExtraDiscoveryFile = *extra;
        return std::nullopt;
    }

    int RunRelay(const RelayOptions& options, IEditorTransport& transport, std::istream& in, std::ostream& out)
    {
        std::mutex outMutex;
        const auto send = [&out, &outMutex](const Json& message)
        {
            // One message is one line; dump() escapes every newline inside it.
            const std::string line = message.dump(-1, ' ', false, Json::error_handler_t::replace);
            std::scoped_lock lock(outMutex);
            out << line << '\n'
                << std::flush;
        };

        RelaySession session(options, transport, send);
        const auto handle = [&session, &send](const Json& message)
        {
            Json response;
            try
            {
                response = session.Handle(message);
            }
            catch (const std::exception& error)
            {
                const Json id = message.is_object() ? message.value("id", Json()) : Json();
                if (id.is_null())
                    return;
                response = Json{ { "jsonrpc", "2.0" },
                                 { "id", id },
                                 { "error", { { "code", -32603 }, { "message", std::string("relay failure: ") + error.what() } } } };
            }
            if (!response.is_null())
                send(response);
        };

        std::mutex mutex;
        std::condition_variable changed;
        bool ending = false;
        std::list<Worker> workers;

        std::thread watcher([&]
                            {
            std::unique_lock lock(mutex);
            while (!changed.wait_for(lock, kRefreshInterval, [&ending] { return ending; }))
            {
                lock.unlock();
                try
                {
                    session.Refresh();
                }
                catch (const std::exception&)
                {
                    // A temp directory in flux; the next pass reads it again.
                }
                lock.lock();
            } });

        const auto reap = [&workers, &mutex]
        {
            std::list<Worker> finished;
            {
                std::scoped_lock lock(mutex);
                for (auto it = workers.begin(); it != workers.end();)
                {
                    const auto next = std::next(it);
                    if (it->Done)
                        finished.splice(finished.end(), workers, it);
                    it = next;
                }
            }
            for (Worker& worker : finished)
                worker.Thread.join();
        };

        std::string line;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty())
                continue;
            Json message = Json::parse(line, nullptr, false);
            if (message.is_discarded())
            {
                send(Json{ { "jsonrpc", "2.0" }, { "id", nullptr }, { "error", { { "code", -32700 }, { "message", "Parse error" } } } });
                continue;
            }
            // In order, on this thread: everything after `initialize` may depend on it.
            if (message.is_object() && message.value("method", Json()) == "initialize")
            {
                handle(message);
                continue;
            }

            reap();
            std::scoped_lock lock(mutex);
            Worker& worker = workers.emplace_back();
            worker.Thread = std::thread([&handle, &mutex, &changed, &worker, message = std::move(message)]
                                        {
                handle(message);
                std::scoped_lock done(mutex);
                worker.Done = true;
                changed.notify_all(); });
        }

        {
            std::unique_lock lock(mutex);
            changed.wait_for(lock, kDrainTime, [&workers]
                             { return std::ranges::all_of(workers, &Worker::Done); });
            ending = true;
        }
        changed.notify_all();
        // Whatever still runs is ended here, not left to the client's kill.
        transport.Abort();
        watcher.join();
        for (Worker& worker : workers)
            worker.Thread.join();
        return ExitCode::Ok;
    }
} // namespace OloCtl
