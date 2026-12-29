#include "OloEnginePCH.h"

#include "TestStagedFiles.h"

#include "TestTempDir.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        struct SharedCopy
        {
            fs::path File;
            fs::file_time_type Time;
            std::uintmax_t Size = 0;

            [[nodiscard]] bool Unchanged() const
            {
                std::error_code ec;
                return fs::last_write_time(File, ec) == Time && !ec && fs::file_size(File, ec) == Size && !ec;
            }
        };

        std::mutex s_Mutex;
        std::map<fs::path, SharedCopy> s_Copies; // by source file

        const SharedCopy& SharedCopyOf(const fs::path& source)
        {
            const auto known = s_Copies.find(source);
            if (known != s_Copies.end())
            {
                if (known->second.Unchanged())
                    return known->second;
                ADD_FAILURE() << "TestStagedFiles: an earlier case wrote into the shared copy of " << source.string()
                              << ". Call Unshare() before writing a staged file.";
                fs::remove(known->second.File);
            }
            SharedCopy copy;
            copy.File = known != s_Copies.end() ? known->second.File : TempRoot() / "_staged" / std::to_string(s_Copies.size());
            fs::create_directories(copy.File.parent_path());
            try
            {
                fs::copy_file(source, copy.File);
                // An hour old, so that any write changes it: one within the clock tick of this copy would not.
                fs::last_write_time(copy.File, fs::last_write_time(copy.File) - std::chrono::hours(1));
                copy.Time = fs::last_write_time(copy.File);
                copy.Size = fs::file_size(copy.File);
            }
            catch (...)
            {
                // The next file takes the same name: what a full disk left of this one would stop it, and every one after it.
                std::error_code ec;
                fs::remove(copy.File, ec);
                throw;
            }
            return s_Copies.insert_or_assign(source, copy).first->second;
        }
    } // namespace

    void StageFiles(const fs::path& source, const fs::path& destination, const std::function<bool(const fs::path&)>& wanted)
    {
        const std::lock_guard lock(s_Mutex);
        fs::create_directories(destination);
        for (const fs::directory_entry& entry : fs::recursive_directory_iterator(source))
        {
            const fs::path relative = entry.path().lexically_relative(source);
            if (entry.is_directory())
            {
                if (!wanted)
                    fs::create_directories(destination / relative);
                continue;
            }
            if (wanted && !wanted(relative))
                continue;
            const fs::path staged = destination / relative;
            fs::create_directories(staged.parent_path());
            fs::remove(staged); // staged before, by the same case
            fs::create_hard_link(SharedCopyOf(entry.path()).File, staged);
        }
    }

    void Unshare(const fs::path& file)
    {
        fs::remove(file);
    }
} // namespace OloEngine::Tests
