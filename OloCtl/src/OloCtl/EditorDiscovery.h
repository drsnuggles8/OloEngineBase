#pragma once

// The discovery files a running editor writes (McpServer::DiscoveryFilePath), and
// the URL checks that decide where a token may go. Shared by the one-shot CLI
// (McpHttpCommandSource) and the relay (RelaySession), so there is one reading of
// the file and one definition of "this machine".

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace OloCtl
{
    // One discovery file. It says an editor WAS started with this token; a killed
    // editor leaves its file behind, so only a request can say whether it runs.
    struct DiscoveredEditor
    {
        std::filesystem::path File;
        std::string Url;
        std::string Token;
        int Port = 0;
        // Both absent (0 / empty) in a file written before issue #2160.
        long long ProcessId = 0;
        std::filesystem::path WorkingDirectory;
    };

    // The value of an environment variable; nullopt when unset or empty.
    [[nodiscard]] std::optional<std::string> EnvVar(const char* name);

    // `<directory>/oloengine-mcp-<port>.json`.
    [[nodiscard]] std::filesystem::path DiscoveryPathForPort(const std::filesystem::path& directory, int port);

    // The system temp directory, or a sentence saying why it cannot be searched.
    [[nodiscard]] std::optional<std::filesystem::path> DiscoveryDirectory(std::string& outError);

    // Read one file. Fails rather than half-succeeds: a truncated token would look
    // like a wrong one.
    [[nodiscard]] std::optional<DiscoveredEditor> ReadDiscoveryFile(const std::filesystem::path& path,
                                                                    std::string& outError);

    // Every discovery file in `directory`, sorted. A file another user owns is left
    // out: in a shared /tmp anyone can create one that points at their own server.
    [[nodiscard]] std::vector<std::filesystem::path> FindDiscoveryFiles(const std::filesystem::path& directory);

    // The host of an http(s) URL, lowercased, an IPv6 literal without its brackets.
    [[nodiscard]] std::string UrlHost(const std::string& url);

    // Is this host provably this machine? A small allowlist: anything that fails to
    // parse is not.
    [[nodiscard]] bool IsLoopbackHost(const std::string& host);

    // Split "http://127.0.0.1:7345/mcp" into the scheme+authority httplib::Client
    // takes and the path it posts to.
    [[nodiscard]] bool SplitUrl(const std::string& url, std::string& outBase, std::string& outPath,
                                std::string& outError);
} // namespace OloCtl
