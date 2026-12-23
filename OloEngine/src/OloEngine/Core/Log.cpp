#include "OloEnginePCH.h"

#include <atomic>
#include <filesystem>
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
        return std::string("OloEngine.log");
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
        // In a folder that cannot be written the sink throws, before main() has any error
        // handling: the process ended without a word (#2163).
        try
        {
            auto fileSink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(m_ResolvedLogFileName, true);
            fileSink->set_pattern("[%T] [%l] %n: %v");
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
