#include "OloCtl/EditorDiscovery.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace OloCtl
{
    namespace
    {
        using Json = nlohmann::json;

        // McpServer::DiscoveryFilePath names the file `oloengine-mcp-<port>.json`
        // for every port, the default one included.
        constexpr const char* kDiscoveryPrefix = "oloengine-mcp-";

        bool IsOwnedByCurrentUser([[maybe_unused]] const std::filesystem::path& path)
        {
#if defined(_WIN32)
            return true; // %TEMP% is the user's own directory
#else
            struct stat info{};
            // lstat: a link in a shared directory says nothing about its target.
            return ::lstat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == ::geteuid();
#endif
        }
    } // namespace

    std::optional<std::string> EnvVar(const char* name)
    {
#if defined(_WIN32)
        char* buffer = nullptr;
        std::size_t size = 0;
        if (_dupenv_s(&buffer, &size, name) != 0 || buffer == nullptr)
            return std::nullopt;
        std::string value(buffer);
        std::free(buffer);
        if (value.empty())
            return std::nullopt;
        return value;
#else
        const char* value = std::getenv(name);
        if (value == nullptr || *value == '\0')
            return std::nullopt;
        return std::string(value);
#endif
    }

    std::filesystem::path DiscoveryPathForPort(const std::filesystem::path& directory, int port)
    {
        return directory / (std::string(kDiscoveryPrefix) + std::to_string(port) + ".json");
    }

    std::optional<std::filesystem::path> DiscoveryDirectory(std::string& outError)
    {
        std::error_code ec;
        std::filesystem::path directory = std::filesystem::temp_directory_path(ec);
        if (ec)
        {
            outError = "the system temp directory is unreadable (" + ec.message() +
                       "), so no editor discovery file can be found. Pass --url and --token, or "
                       "--discovery-file.";
            return std::nullopt;
        }
        return directory;
    }

    std::optional<DiscoveredEditor> ReadDiscoveryFile(const std::filesystem::path& path, std::string& outError)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
        {
            outError = "cannot read " + path.string();
            return std::nullopt;
        }
        std::ostringstream buffer;
        buffer << in.rdbuf();

        Json parsed = Json::parse(buffer.str(), nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object())
        {
            outError = path.string() + " is not valid JSON";
            return std::nullopt;
        }
        const auto url = parsed.find("url");
        const auto token = parsed.find("token");
        if (url == parsed.end() || !url->is_string() || token == parsed.end() || !token->is_string())
        {
            outError = path.string() + " has no string `url` and `token`";
            return std::nullopt;
        }
        DiscoveredEditor editor;
        editor.File = path;
        editor.Url = url->get<std::string>();
        editor.Token = token->get<std::string>();
        if (const auto port = parsed.find("port"); port != parsed.end() && port->is_number_integer())
            editor.Port = port->get<int>();
        if (const auto pid = parsed.find("processId"); pid != parsed.end() && pid->is_number_integer())
            editor.ProcessId = pid->get<long long>();
        if (const auto cwd = parsed.find("workingDirectory"); cwd != parsed.end() && cwd->is_string())
        {
            const std::string text = cwd->get<std::string>();
            editor.WorkingDirectory = std::filesystem::path(std::u8string(text.begin(), text.end()));
        }
        return editor;
    }

    std::vector<std::filesystem::path> FindDiscoveryFiles(const std::filesystem::path& directory)
    {
        // u8string and an error_code increment, because this walks a directory full
        // of other programs' files while they come and go: string() throws on a name
        // the ANSI code page cannot hold, and operator++ throws on a failed read.
        const std::u8string prefix = std::filesystem::path(kDiscoveryPrefix).u8string();
        std::vector<std::filesystem::path> found;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
        {
            const std::u8string name = it->path().filename().u8string();
            if (name.starts_with(prefix) && name.ends_with(u8".json") && IsOwnedByCurrentUser(it->path()))
                found.push_back(it->path());
        }
        std::sort(found.begin(), found.end());
        return found;
    }

    // The host of an http(s) URL, lowercased: everything between "://" and the
    // next ':' or '/', with an IPv6 literal's brackets stripped.
    std::string UrlHost(const std::string& url)
    {
        const std::size_t schemeEnd = url.find("://");
        if (schemeEnd == std::string::npos)
            return {};
        const std::size_t start = schemeEnd + 3;
        std::size_t end = url.size();
        if (start < url.size() && url[start] == '[')
        {
            const std::size_t close = url.find(']', start);
            if (close == std::string::npos)
                return {};
            std::string host = url.substr(start + 1, close - start - 1);
            std::transform(host.begin(), host.end(), host.begin(),
                           [](unsigned char c)
                           { return static_cast<char>(std::tolower(c)); });
            return host;
        }
        for (std::size_t i = start; i < url.size(); ++i)
        {
            if (url[i] == ':' || url[i] == '/')
            {
                end = i;
                break;
            }
        }
        std::string host = url.substr(start, end - start);
        std::transform(host.begin(), host.end(), host.begin(),
                       [](unsigned char c)
                       { return static_cast<char>(std::tolower(c)); });
        return host;
    }

    // Is this host this machine?
    //
    // It decides whether an ENVIRONMENT-supplied token may be attached, so it is
    // deliberately a small allowlist rather than a "does it look remote" test: a
    // name that fails to parse, or any host not provably local, gets no token.
    // 127.0.0.0/8 in full, because the editor binds 127.0.0.1 and a forwarder may
    // sit on another address in that block.
    bool IsLoopbackHost(const std::string& host)
    {
        if (host == "localhost" || host == "::1" || host == "0:0:0:0:0:0:0:1")
            return true;
        if (host.rfind("127.", 0) != 0)
            return false;
        // Every remaining label must be a plain decimal octet, so "127.evil.com"
        // does not pass on its prefix alone.
        int labels = 1;
        std::size_t start = 4;
        while (start <= host.size())
        {
            const std::size_t dot = host.find('.', start);
            const std::string label = host.substr(start, dot == std::string::npos ? std::string::npos
                                                                                  : dot - start);
            if (label.empty() || label.size() > 3 ||
                !std::all_of(label.begin(), label.end(),
                             [](unsigned char c)
                             { return std::isdigit(c) != 0; }))
            {
                return false;
            }
            ++labels;
            if (dot == std::string::npos)
                break;
            start = dot + 1;
        }
        return labels == 4;
    }

    // Split "http://127.0.0.1:7345/mcp" into the scheme+authority httplib::Client
    // takes and the path it posts to.
    bool SplitUrl(const std::string& url, std::string& outBase, std::string& outPath, std::string& outError)
    {
        const std::size_t schemeEnd = url.find("://");
        if (schemeEnd == std::string::npos)
        {
            outError = "'" + url + "' is not an http(s) URL";
            return false;
        }
        const std::size_t pathStart = url.find('/', schemeEnd + 3);
        outBase = pathStart == std::string::npos ? url : url.substr(0, pathStart);
        outPath = pathStart == std::string::npos ? "/mcp" : url.substr(pathStart);
        return true;
    }
} // namespace OloCtl
