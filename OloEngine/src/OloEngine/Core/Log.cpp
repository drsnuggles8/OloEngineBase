#include "OloEnginePCH.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <system_error>
#include <utility>
#include <vector>
#include "OloEngine/Core/Log.h"

#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <spdlog/sinks/dist_sink.h>

#if OLO_ASSERT_MESSAGE_BOX
#ifdef OLO_PLATFORM_WINDOWS
#include <Windows.h>
#endif
#endif

namespace OloEngine
{
#if OLO_ASSERT_MESSAGE_BOX && defined(OLO_PLATFORM_WINDOWS)
    namespace
    {
        // Default ON: an interactive developer build should still pop the box.
        // std::atomic because an assert can fire from a worker thread while the
        // host is still starting up.
        std::atomic<bool> s_AssertDialogsEnabled{ true };
    } // namespace

    void SetAssertDialogsEnabled(bool enabled)
    {
        s_AssertDialogsEnabled.store(enabled);
    }

    bool AreAssertDialogsEnabled()
    {
        return s_AssertDialogsEnabled.load();
    }

    void ShowAssertMessageBox(const char* message)
    {
        // The assert has already been written to every log sink by the caller;
        // suppressing the dialog loses nothing but the block.
        if (!s_AssertDialogsEnabled.load())
        {
            return;
        }
        MessageBoxA(nullptr, message, "OloEngine Assert", MB_OK | MB_ICONERROR);
    }
#endif

    namespace
    {
        constexpr const char* kDefaultLogFileName = "OloEngine.log";
    } // namespace

    // Precedence: an explicit SetLogFile() call, then OLO_LOG_FILE from the
    // environment, then the historical default. Every process used to share
    // that default and open it truncating, so whichever started last erased the
    // others' diagnostics.
    std::string Log::ResolveLogFileName()
    {
        if (!s_LogFileName.empty())
        {
            return s_LogFileName;
        }

        // No std::getenv on the MSVC CRT without the deprecation opt-out;
        // _dupenv_s is the sanctioned form and hands back an owned buffer.
#ifdef OLO_PLATFORM_WINDOWS
        char* value = nullptr;
        sizet length = 0;
        if (_dupenv_s(&value, &length, "OLO_LOG_FILE") == 0 && value != nullptr)
        {
            std::string result(value);
            std::free(value);
            if (!result.empty())
            {
                return result;
            }
        }
#else
        if (const char* value = std::getenv("OLO_LOG_FILE"); value != nullptr && *value != '\0')
        {
            return std::string(value);
        }
#endif
        return std::string(kDefaultLogFileName);
    }

    namespace
    {
        // "2026-12-29_17-38-18", local time.
        std::string FileStamp(std::chrono::system_clock::time_point when)
        {
            const std::time_t time = std::chrono::system_clock::to_time_t(when);
            std::tm local{};
#ifdef OLO_PLATFORM_WINDOWS
            if (localtime_s(&local, &time) != 0)
                return {};
#else
            if (localtime_r(&time, &local) == nullptr)
                return {};
#endif
            return fmt::format("{:04}-{:02}-{:02}_{:02}-{:02}-{:02}", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                               local.tm_hour, local.tm_min, local.tm_sec);
        }

        // An earlier run's log.
        struct ArchivedLog
        {
            std::filesystem::path File;
            std::filesystem::file_time_type Written;
            u32 Number = 1; // among those of the same second
        };

        // The number of the log `name`, if it is `prefix`, a FileStamp and ".log": 1, or what stands before
        // the ".log" ("-02"). 0 for any other file.
        u32 ArchiveNumber(std::string_view name, std::string_view prefix)
        {
            constexpr std::string_view shape = "0000-00-00_00-00-00";
            if (!name.starts_with(prefix) || !name.ends_with(".log") || name.size() < prefix.size() + shape.size() + 4)
                return 0;
            name.remove_prefix(prefix.size());
            for (sizet i = 0; i < shape.size(); ++i)
            {
                const bool digit = name[i] >= '0' && name[i] <= '9';
                if (shape[i] == '0' ? !digit : name[i] != shape[i])
                    return 0;
            }
            name.remove_prefix(shape.size());
            name.remove_suffix(4);
            if (name.empty())
                return 1;
            u32 number = 0;
            const char* const end = name.data() + name.size();
            const auto [last, error] = std::from_chars(name.data() + 1, end, number);
            return name[0] == '-' && error == std::errc{} && last == end ? number : 0;
        }
    } // namespace

    bool Log::ArchiveLogFile(const std::filesystem::path& log, u32 keep)
    {
        namespace fs = std::filesystem;
        // Before any logger exists, so nothing here may throw or report: the log stays then.
        try
        {
            std::error_code ec;
            if (keep == 0 || !fs::is_regular_file(log, ec) || fs::file_size(log, ec) == 0 || ec)
                return false;
            const auto written = fs::last_write_time(log, ec);
            if (ec)
                return false;
            // The file clock has no portable conversion to the calendar; its age has one.
            const auto age = fs::file_time_type::clock::now() - written;
            const std::string stamp =
                FileStamp(std::chrono::system_clock::now() - std::chrono::duration_cast<std::chrono::system_clock::duration>(age));
            if (stamp.empty())
                return false;

            const fs::path folder = log.parent_path() / "Logs";
            fs::create_directories(folder, ec);
            if (ec)
                return false;
            const std::string prefix = log.stem().string() + "-";
            std::vector<ArchivedLog> earlier;
            u32 number = 0; // the highest of this second
            for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
            {
                // Not string(): that throws for a name outside the code page, and it need not be ours.
                const std::u8string utf8 = it->path().filename().u8string();
                const std::string name(utf8.begin(), utf8.end());
                const u32 its = ArchiveNumber(name, prefix);
                if (its == 0)
                    continue;
                if (name.starts_with(prefix + stamp))
                    number = std::max(number, its);
                std::error_code unknown;
                if (const auto when = fs::last_write_time(it->path(), unknown); !unknown)
                    earlier.push_back({ it->path(), when, its });
            }
            if (ec)
                return false;
            // Never a number that was in use: a deleted log leaves its own free.
            const fs::path target = folder / (number == 0 ? prefix + stamp + ".log" : fmt::format("{}{}-{:02}.log", prefix, stamp, number + 1));
            // On Windows this fails while another process has the log open, which keeps it.
            fs::rename(log, target, ec);
            if (ec)
                return false;

            // By the files' own times: the names are in local time, which goes back an hour in autumn. The
            // log just moved is the newest whatever the clock said, so it is not among them.
            std::ranges::sort(earlier, std::ranges::greater{}, [](const ArchivedLog& one)
                              { return std::pair(one.Written, one.Number); });
            for (sizet i = keep - 1; i < earlier.size(); ++i)
                fs::remove(earlier[i].File, ec);
            return true;
        }
        catch (const std::exception&)
        {
            return false;
        }
    }

    void Log::SetGameName(const std::string& name)
    {
        // A name another logger has would be refused with an exception.
        if (name.empty() || spdlog::get(name))
            return;
        auto renamed = m_ClientLogger->clone(name);
        spdlog::drop(m_ClientLogger->name());
        spdlog::register_logger(renamed);
        m_ClientLogger = std::move(renamed);
    }

    void Log::SetFileLevel(Level level)
    {
        if (!m_FileSink)
            return;
        switch (level)
        {
            case Level::Trace:
                m_FileSink->set_level(spdlog::level::trace);
                break;
            case Level::Info:
                m_FileSink->set_level(spdlog::level::info);
                break;
            case Level::Warn:
                m_FileSink->set_level(spdlog::level::warn);
                break;
            case Level::Error:
                m_FileSink->set_level(spdlog::level::err);
                break;
            case Level::Fatal:
                m_FileSink->set_level(spdlog::level::critical);
                break;
        }
    }

    Log& Log::Get()
    {
        // Intentionally leaked to survive static teardown — other statics
        // may still log via PrintMessage* after normal destruction order.
        static auto* instance = new Log();
        return *instance;
    }

    Log::Log()
    {
        // Create the ringbuffer sink (keeps last 200 messages for crash reports)
        m_RingbufferSink = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(200);
        m_RingbufferSink->set_pattern("[%T] [%l] %n: %v");

        // ABSOLUTE, resolved against the cwd at the moment the sink opens the file.
        // GetLogFileName() is read back later (olo_asset_pack_build re-reads the
        // build's warnings from it), and a relative name would then resolve
        // against whatever the cwd is by then: the renderer tests move it to
        // OloEditor/, so a later reader opened a different OloEngine.log and saw
        // none of the lines this sink wrote.
        // Kept relative if the absolute form cannot be expressed as a narrow
        // string (a cwd outside the active code page): a log that opens beats a
        // constructor that throws before any logger exists.
        m_ResolvedLogFileName = ResolveLogFileName();
        const bool isDefaultName = m_ResolvedLogFileName == kDefaultLogFileName;
        bool keptRelative = true;
        try
        {
            std::error_code ec;
            const std::filesystem::path absolute = std::filesystem::absolute(m_ResolvedLogFileName, ec);
            if (!ec)
            {
                m_ResolvedLogFileName = absolute.string();
                keptRelative = false;
            }
        }
        catch (const std::exception&)
        {
            // Keep the relative name; reported below once a logger exists.
        }
        std::vector<spdlog::sink_ptr> logSinks;
        logSinks.emplace_back(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());
        logSinks.emplace_back(m_RingbufferSink);
        if (isDefaultName)
            (void)ArchiveLogFile(m_ResolvedLogFileName, s_KeptLogs);
        // In a folder that cannot be written the sink throws, before main() has any error
        // handling: the process ended without a word (#2163).
        try
        {
            auto fileSink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(m_ResolvedLogFileName, true);
            fileSink->set_pattern("[%T] [%l] %n: %v");
            m_FileSink = fileSink;
            logSinks.emplace_back(std::move(fileSink));
        }
        catch (const std::exception& error)
        {
            m_LogFileError = error.what();
        }
        m_AttachedSinks = std::make_shared<spdlog::sinks::dist_sink_mt>();
        logSinks.emplace_back(m_AttachedSinks);

        logSinks[0]->set_pattern("%^[%T] %n: %v%$");

        m_CoreLogger = std::make_shared<spdlog::logger>("OloEngine", begin(logSinks), end(logSinks));
        spdlog::register_logger(m_CoreLogger);
        m_CoreLogger->set_level(spdlog::level::trace);
        m_CoreLogger->flush_on(spdlog::level::trace);

        m_ClientLogger = std::make_shared<spdlog::logger>("APP", begin(logSinks), end(logSinks));
        spdlog::register_logger(m_ClientLogger);
        m_ClientLogger->set_level(spdlog::level::trace);
        m_ClientLogger->flush_on(spdlog::level::trace);

        // Editor console logger — same sinks as core/client so messages
        // reach the file log and ringbuffer (crash reports) too.
        m_EditorConsoleLogger = std::make_shared<spdlog::logger>("EditorConsole", begin(logSinks), end(logSinks));
        spdlog::register_logger(m_EditorConsoleLogger);
        m_EditorConsoleLogger->set_level(spdlog::level::trace);
        m_EditorConsoleLogger->flush_on(spdlog::level::trace);

        SetDefaultTagSettings();

        // The lines hold the time of day only.
        m_CoreLogger->info("Log started {}", FileStamp(std::chrono::system_clock::now()));
        if (!m_LogFileError.empty())
            m_CoreLogger->error("The log file could not be opened, so nothing is kept of this run: {}", m_LogFileError);
        if (keptRelative)
        {
            m_CoreLogger->warn("Log file name '{}' could not be made absolute; a reader that resolves it after the "
                               "working directory changes will open a different file.",
                               m_ResolvedLogFileName);
        }

        s_Initialized.store(true, std::memory_order_release);
    }

    Log::~Log()
    {
        s_Initialized.store(false, std::memory_order_relaxed);

        // Intentionally do NOT call spdlog::shutdown() here.
        // This destructor runs during static teardown, and other statics
        // may still log via PrintMessage* after this point.  Destroying
        // the process-wide spdlog registry would cause use-after-free.
        m_RingbufferSink.reset();
        // release tags explicitly
        m_Tags.store(nullptr, std::memory_order_release);
    }

    std::vector<std::string> Log::GetRecentLogMessages(std::size_t const count) const
    {
        if (m_RingbufferSink)
        {
            return m_RingbufferSink->last_formatted(count);
        }
        return {};
    }

    void Log::SetDefaultTagSettings()
    {
        auto tags = std::make_shared<TagMap>();

        // Default tag for untagged messages
        (*tags)[""] = { true, Level::Trace };

        // Set up some common tags with their default settings
        (*tags)["Renderer"] = { true, Level::Trace };
        (*tags)["Core"] = { true, Level::Trace };
        (*tags)["Asset"] = { true, Level::Trace };
        (*tags)["Scene"] = { true, Level::Trace };
        (*tags)["Input"] = { true, Level::Info };
        (*tags)["Event"] = { true, Level::Info };
        (*tags)["Script"] = { true, Level::Trace };
        (*tags)["Audio"] = { true, Level::Trace };
        (*tags)["Physics"] = { true, Level::Trace };
        (*tags)["UI"] = { true, Level::Trace };
        (*tags)["FileSystem"] = { true, Level::Info };
        (*tags)["Memory"] = { true, Level::Warn };
        (*tags)["Performance"] = { true, Level::Info };

        // store defaults if needed for resets
        m_DefaultTagDetails = *tags;

        // publish snapshot
        m_Tags.store(tags, std::memory_order_release);
    }

    Log::TagDetails Log::GetTagDetails(std::string_view tag) const
    {
        // fast-path: snapshot current tags (no locks)
        if (auto current = m_Tags.load(std::memory_order_acquire); current)
        {
            if (auto it = current->find(std::string(tag)); it != current->end())
            {
                return it->second;
            }
        }

        // not found → perform copy-on-write insert
        // we must loop because another writer may have swapped while we prepared the new map
        for (;;)
        {
            auto snapshot = m_Tags.load(std::memory_order_acquire);
            if (!snapshot)
            {
                // initialise empty snapshot if needed
                auto newMap = std::make_shared<TagMap>();
                auto [insertIt, _] = newMap->emplace(std::string(tag), TagDetails{});
                if (m_Tags.compare_exchange_strong(snapshot, newMap, std::memory_order_release, std::memory_order_acquire))
                {
                    return insertIt->second;
                }
                else
                {
                    continue; // try again with updated snapshot
                }
            }

            // make a copy of the current map, insert, and attempt atomic swap
            auto newMap = std::make_shared<TagMap>(*snapshot);
            auto [insertIt, inserted] = newMap->emplace(std::string(tag), TagDetails{});
            if (!inserted)
            {
                // tag already exists in our snapshot - return existing value
                return insertIt->second;
            }

            if (m_Tags.compare_exchange_strong(snapshot, newMap, std::memory_order_release, std::memory_order_acquire))
            {
                return insertIt->second;
            }
            // else another writer swapped in parallel — retry loop
        }
    }

    bool Log::HasTag(const std::string& tag) const
    {
        auto current = m_Tags.load(std::memory_order_acquire);
        if (!current)
        {
            return false;
        }
        return current->find(tag) != current->end();
    }

    std::unordered_map<std::string, Log::TagDetails> Log::GetEnabledTags() const
    {
        auto current = m_Tags.load(std::memory_order_acquire);
        if (!current)
        {
            return {};
        }
        std::unordered_map<std::string, TagDetails> result;
        for (auto const& [tag, details] : *current)
        {
            if (details.Enabled)
            {
                result.emplace(tag, details);
            }
        }
        return result;
    }

    void Log::SetTagEnabled(const std::string& tag, bool enabled, Level level)
    {
        for (;;)
        {
            auto snapshot = m_Tags.load(std::memory_order_acquire);
            if (!snapshot)
            {
                auto newMap = std::make_shared<TagMap>();
                (*newMap)[tag] = { enabled, level };
                if (m_Tags.compare_exchange_strong(snapshot, newMap, std::memory_order_release, std::memory_order_acquire))
                {
                    return;
                }
                else
                {
                    continue;
                }
            }

            auto newMap = std::make_shared<TagMap>(*snapshot);
            (*newMap)[tag] = { enabled, level };
            if (m_Tags.compare_exchange_strong(snapshot, newMap, std::memory_order_release, std::memory_order_acquire))
            {
                return;
            }
            // else retry
        }
    }

    void Log::RemoveTag(const std::string& tag)
    {
        for (;;)
        {
            auto snapshot = m_Tags.load(std::memory_order_acquire);
            if (!snapshot)
            {
                return;
            }

            auto newMap = std::make_shared<TagMap>(*snapshot);
            newMap->erase(tag);
            if (m_Tags.compare_exchange_strong(snapshot, newMap, std::memory_order_release, std::memory_order_acquire))
            {
                return;
            }
            // else retry
        }
    }

    void Log::ClearAllTags()
    {
        auto newMap = std::make_shared<TagMap>();
        m_Tags.store(newMap, std::memory_order_release);
    }
} // namespace OloEngine

namespace OloEngine
{
    void Log::AttachSink(const spdlog::sink_ptr& sink)
    {
        std::static_pointer_cast<spdlog::sinks::dist_sink_mt>(m_AttachedSinks)->add_sink(sink);
    }

    void Log::DetachSink(const spdlog::sink_ptr& sink)
    {
        std::static_pointer_cast<spdlog::sinks::dist_sink_mt>(m_AttachedSinks)->remove_sink(sink);
    }
} // namespace OloEngine
