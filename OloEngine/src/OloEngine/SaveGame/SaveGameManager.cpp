#include "OloEnginePCH.h"
#include "SaveGameManager.h"

#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Task/Task.h"
#include "OloEngine/Task/NamedThreads.h"
#include "Platform/Steam/SteamManager.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <optional>
#include <set>
#include <chrono>
#include <fstream>
#include <mutex>
#include <span>
#include <unordered_map>

namespace OloEngine
{
    std::string_view ToString(SaveLoadResult result)
    {
        switch (result)
        {
            case SaveLoadResult::Success:
                return "Success";
            case SaveLoadResult::FileNotFound:
                return "FileNotFound";
            case SaveLoadResult::CorruptedFile:
                return "CorruptedFile";
            case SaveLoadResult::ChecksumMismatch:
                return "ChecksumMismatch";
            case SaveLoadResult::DecompressionFailed:
                return "DecompressionFailed";
            case SaveLoadResult::SerializationFailed:
                return "SerializationFailed";
            case SaveLoadResult::NoActiveScene:
                return "NoActiveScene";
            case SaveLoadResult::IOError:
                return "IOError";
            case SaveLoadResult::InvalidInput:
                return "InvalidInput";
            case SaveLoadResult::Pending:
                return "Pending";
            case SaveLoadResult::UnsupportedVersion:
                return "UnsupportedVersion";
            case SaveLoadResult::Queued:
                return "Queued";
        }
        return "Unknown";
    }

    namespace
    {
        constexpr std::string_view kQuickSavePrefix = "quicksave_";
        constexpr std::string_view kAutoSavePrefix = "autosave_";

        SaveLoadFailure s_LastLoadFailure;

        // Why a header this build reads is still not loadable here: another game
        // module, or another save version of the active one (#1755).
        struct Incompatibility
        {
            std::string Reason;   // for the load list
            std::string Sentence; // for the player, a whole sentence
        };

        // The hash a header records for the game content a world is pinned to, or
        // for the content the project offers now: 0 without content.
        [[nodiscard]] u64 ContentHash(const std::optional<ContentFingerprint>& fingerprint)
        {
            return fingerprint ? Hash::FNV1a64(fingerprint->ToString()) : 0u;
        }

        [[nodiscard]] u64 ActiveContentHash()
        {
            const GameModuleRegistry* module = GameModuleHost::GetActive();
            if (!module || module->GetContentTypes().empty())
                return 0u;
            const Ref<GameContentState> content = GameModuleHost::GetActiveContent();
            return content && content->Database ? Hash::FNV1a64(content->Database->GetFingerprint().ToString()) : 0u;
        }

        [[nodiscard]] std::optional<Incompatibility> GameModuleIncompatibility(const SaveGameHeader& header)
        {
            const GameModuleRegistry* module = GameModuleHost::GetActive();
            const std::string name(module ? GameModuleHost::GetActiveName() : std::string_view{});
            const u32 activeHash = module ? Hash::GenerateFNVHash(name) : 0u;
            if (header.GameModuleHash != activeHash)
            {
                if (module)
                    return Incompatibility{ "made by another game, not " + name,
                                            "This save was made by another game, not " + name + "." };
                return Incompatibility{ "made by a game this project does not run",
                                        "This save was made by a game this project does not run." };
            }
            if (module && !module->LoadsSaveVersion(header.GameModuleSaveVersion))
            {
                return Incompatibility{ std::format("{} save version {}; this build loads {}", name, header.GameModuleSaveVersion, module->DescribeLoadedSaveVersions()),
                                        std::format("This save was made by another version of {} (save version {}; this build loads {}).",
                                                    name, header.GameModuleSaveVersion, module->DescribeLoadedSaveVersions()) };
            }
            // The content the world was pinned to must be what the project offers
            // (#1755): the payload refuses other content, so the header says so too,
            // and a save about to replace such a file keeps a copy.
            // Older content the module still loads from passes, by name (AddLoadedContent),
            // where there is usable content to go on with: the restore refuses it otherwise.
            const u64 active = ActiveContentHash();
            const bool older = active != 0 && module && std::ranges::any_of(module->GetLoadedContent(), [&](const std::string& fingerprint)
                                                                            { return Hash::FNV1a64(fingerprint) == header.GameContentHash; });
            if (header.GameContentHash != active && !older)
            {
                return Incompatibility{ "made with game content this project does not have",
                                        "This save was made with game content this project does not have." };
            }
            return std::nullopt;
        }

        [[nodiscard]] Incompatibility FormatIncompatibility(const SaveGameHeader& header)
        {
            return { std::format("save format {}; this build loads {}", header.FormatVersion, kSaveGameFormatVersion),
                     std::format("This save was made by another version of the game (save format {}; this build loads {}).",
                                 header.FormatVersion, kSaveGameFormatVersion) };
        }

        // The file's bytes, or nullopt for anything but a readable regular file. A
        // stream over a directory throws on some standard libraries (libstdc++).
        [[nodiscard]] std::optional<std::vector<char>> ReadAll(const std::filesystem::path& path)
        {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec))
                return std::nullopt;
            try
            {
                std::ifstream input(path, std::ios::binary);
                if (!input)
                    return std::nullopt;
                std::vector<char> bytes{ std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
                if (input.bad())
                    return std::nullopt;
                return bytes;
            }
            catch (const std::exception& e)
            {
                OLO_CORE_ERROR("[SaveGameManager] Reading '{}' failed: {}", path.string(), e.what());
                return std::nullopt;
            }
        }

        // Saves this session refused to load and could not copy aside: their header
        // and checksum may be fine while their payload is not, so nothing may
        // overwrite one until a copy exists (BackUpUnloadableSave). Game thread.
        std::set<std::filesystem::path> s_RefusedWithoutCopy;

        // The key a file has in s_RefusedWithoutCopy: one spelling for every path
        // to it, so "Saves/../Saves/x.olosave" finds what "Saves/x.olosave" left.
        [[nodiscard]] std::filesystem::path RefusalKey(const std::filesystem::path& path)
        {
            return std::filesystem::absolute(path).lexically_normal();
        }

        // Copies a save into Incompatible/ beside it, named by its CRC32 so the same
        // file is copied once. An existing copy is reused only when its bytes are
        // the file's; a new one is written under a temporary name and renamed into
        // place, so an interrupted copy never passes for one. Returns the copy, or
        // empty when it could not be made (logged).
        [[nodiscard]] std::filesystem::path CopyToIncompatible(const std::filesystem::path& path)
        {
            const std::optional<std::vector<char>> bytes = ReadAll(path);
            if (!bytes)
            {
                OLO_CORE_ERROR("[SaveGameManager] Cannot back up '{}': it cannot be read", path.string());
                return {};
            }
            const u32 crc = Hash::CRC32(bytes->data(), bytes->size());
            const std::filesystem::path directory = path.parent_path() / "Incompatible";
            const std::filesystem::path copy = directory / std::format("{}-{:08x}{}", path.stem().string(), crc, path.extension().string());
            std::error_code ec;
            if (std::filesystem::is_regular_file(copy, ec))
            {
                if (const auto existing = ReadAll(copy); existing && *existing == *bytes)
                    return copy;
                OLO_CORE_WARN("[SaveGameManager] '{}' exists but is not a copy of '{}'; writing it again", copy.string(), path.string());
            }
            std::filesystem::create_directories(directory, ec);
            const std::filesystem::path partial = copy.string() + ".partial";
            {
                std::ofstream output(partial, std::ios::binary | std::ios::trunc);
                output.write(bytes->data(), static_cast<std::streamsize>(bytes->size()));
                output.close();
                if (!output)
                {
                    OLO_CORE_ERROR("[SaveGameManager] Cannot back up '{}' to '{}': the copy could not be written", path.string(), copy.string());
                    std::filesystem::remove(partial, ec);
                    return {};
                }
            }
            std::filesystem::rename(partial, copy, ec);
            if (ec)
            {
                OLO_CORE_ERROR("[SaveGameManager] Cannot back up '{}' to '{}': {}", path.string(), copy.string(), ec.message());
                std::filesystem::remove(partial, ec);
                return {};
            }
            OLO_CORE_WARN("[SaveGameManager] Backed up '{}' to '{}'", path.string(), copy.string());
            return copy;
        }

        // The header of a file this build cannot load, with the reason; nullopt for
        // a loadable or missing file.
        [[nodiscard]] std::optional<Incompatibility> HeaderIncompatibility(const std::filesystem::path& path, SaveGameHeader& header)
        {
            switch (SaveGameFile::ProbeHeader(path, header))
            {
                case SaveGameFile::HeaderStatus::Ok:
                    return GameModuleIncompatibility(header);
                case SaveGameFile::HeaderStatus::UnsupportedVersion:
                    return FormatIncompatibility(header);
                case SaveGameFile::HeaderStatus::Unreadable:
                    break;
            }
            return Incompatibility{ "not a readable save file", "This file is not a readable save." };
        }

        // A load that did not complete: records why for the player and, when the
        // file itself is at fault, copies it before anything can overwrite it
        // (#1755). `loaded`: the world was replaced before the failure.
        SaveLoadResult RecordLoadFailure(const std::filesystem::path& path, SaveLoadResult result, const std::string& sentence,
                                         bool backUp, bool loaded = false)
        {
            s_LastLoadFailure = {};
            s_LastLoadFailure.Result = result;
            s_LastLoadFailure.Slot = path.stem().string();
            s_LastLoadFailure.Backup = backUp ? CopyToIncompatible(path) : std::filesystem::path{};
            if (backUp && s_LastLoadFailure.Backup.empty())
                s_RefusedWithoutCopy.insert(RefusalKey(path));
            s_LastLoadFailure.Message = sentence + (loaded ? "" : " It was not loaded.");
            if (backUp)
            {
                s_LastLoadFailure.Message += s_LastLoadFailure.Backup.empty()
                                                 ? " A copy could not be made, so the file was left where it is (see OloEngine.log)."
                                                 : " A copy is kept at " + s_LastLoadFailure.Backup.string() + ".";
            }
            OLO_CORE_ERROR("[SaveGameManager] {}: {}", path.string(), s_LastLoadFailure.Message);
            return result;
        }

        // Records a restore that did not complete; Success for one that did.
        SaveLoadResult RecordRestoreResult(const std::filesystem::path& path, SaveGameRestoreResult restore)
        {
            switch (restore)
            {
                case SaveGameRestoreResult::Restored:
                    return SaveLoadResult::Success;
                case SaveGameRestoreResult::IncompatibleModuleVersion:
                    return RecordLoadFailure(path, SaveLoadResult::UnsupportedVersion,
                                             "This save was made by another game or another version of it (see OloEngine.log).", true);
                case SaveGameRestoreResult::StateMismatch:
                    return RecordLoadFailure(path, SaveLoadResult::SerializationFailed,
                                             "This save does not restore the world it recorded (see OloEngine.log).", true);
                case SaveGameRestoreResult::Refused:
                    return RecordLoadFailure(path, SaveLoadResult::SerializationFailed, "This save could not be restored (see OloEngine.log).", true);
                case SaveGameRestoreResult::Busy:
                    return RecordLoadFailure(path, SaveLoadResult::SerializationFailed,
                                             "A save cannot be loaded while the world is being stopped or restored.", false);
                case SaveGameRestoreResult::PartiallyRestored:
                    return RecordLoadFailure(path, SaveLoadResult::SerializationFailed,
                                             "This save was loaded, but a script could not restore its own saved state from it (see OloEngine.log).",
                                             true, true);
            }
            return SaveLoadResult::SerializationFailed;
        }

        // Read before the file's contents: a file replaced in between then has another write
        // time than the one described, never the other way round.
        [[nodiscard]] std::filesystem::file_time_type WriteTimeOf(const std::filesystem::path& path)
        {
            std::error_code ec;
            const auto written = std::filesystem::last_write_time(path, ec);
            return ec ? std::filesystem::file_time_type{} : written;
        }

        // A save file as the load list shows it, including one this build cannot
        // load, with the reason (#1755). nullopt for a file that is not a save.
        [[nodiscard]] std::optional<SaveFileInfo> DescribeSaveFile(const std::filesystem::path& path)
        {
            SaveFileInfo info;
            info.FilePath = path;
            info.WrittenAt = WriteTimeOf(path);
            SaveGameHeader header;
            switch (SaveGameFile::ProbeHeader(path, header))
            {
                case SaveGameFile::HeaderStatus::Ok:
                    if (!SaveGameFile::ReadMetadata(path, header, info.Metadata))
                        return std::nullopt;
                    info.Checksum = header.ChecksumCRC32;
                    if (const auto incompatible = GameModuleIncompatibility(header))
                    {
                        info.Compatible = false;
                        info.IncompatibleReason = incompatible->Reason;
                    }
                    break;
                case SaveGameFile::HeaderStatus::UnsupportedVersion:
                    info.Checksum = header.ChecksumCRC32;
                    info.Compatible = false;
                    info.IncompatibleReason = FormatIncompatibility(header).Reason;
                    break;
                case SaveGameFile::HeaderStatus::Unreadable:
                    return std::nullopt;
            }
            std::error_code ec;
            info.FileSizeBytes = std::filesystem::file_size(path, ec);
            if (ec)
                info.FileSizeBytes = 0;
            info.HasThumbnail = info.Compatible && info.Metadata.ThumbnailAvailable;
            return info;
        }
    } // namespace

    // Static member definitions
    std::atomic<f32> SaveGameManager::s_AutoSaveInterval{ 0.0f };
    std::atomic<f32> SaveGameManager::s_AutoSaveTimer{ 0.0f };
    std::atomic<bool> SaveGameManager::s_Initialized{ false };
    SaveGameManager::SlotFlags SaveGameManager::s_QuickSaveInFlight{};
    SaveGameManager::SlotFlags SaveGameManager::s_AutoSaveInFlight{};
    std::atomic<u32> SaveGameManager::s_SavesInFlight{ 0 };

    // --- Steam Cloud mirror (#644) --------------------------------------------------------
    //
    // The local atomic-rename write in SaveGameFile stays EXACTLY as it is and remains the source
    // of truth; the cloud copy is a mirror pushed afterwards. Local-first is deliberate: Steam
    // Cloud is unavailable for a large fraction of sessions (offline, Cloud switched off
    // account-wide or per-app, no Steam at all), and a save must never depend on it.
    //
    // Every function here is a no-op when Steam or Cloud is unavailable, so the SaveGame system
    // behaves identically on a machine that has never had Steam.
    namespace
    {
        // Steam Cloud is a FLAT namespace — no directories — so the on-disk
        // "<project>/Saves/<slot>.olosave" becomes just "<slot>.olosave" in the cloud.
        [[nodiscard]] std::string CloudNameForSlot(const std::string& slotName)
        {
            return slotName + std::string(SaveGameManager::kSaveFileExtension);
        }

        [[nodiscard]] std::string SlotForCloudName(const std::string& cloudName)
        {
            const std::string ext{ SaveGameManager::kSaveFileExtension };
            if (cloudName.size() > ext.size() && cloudName.ends_with(ext))
            {
                return cloudName.substr(0, cloudName.size() - ext.size());
            }
            return {};
        }

        // Per-slot generation counter for cloud mirroring (#644).
        //
        // Saves complete on WORKER threads, and two saves to the same slot can finish out of
        // order — the general Save() has no per-slot in-flight guard (only the quick/auto rotating
        // slots do). Without a guard the older worker's mirror task could run last and overwrite
        // the newer save in the cloud, leaving cloud and local disagreeing with no error anywhere.
        //
        // Each dispatch takes a ticket; the mirror task uploads only if its ticket is still the
        // latest for that slot. A superseded task drops its bytes silently, which is correct: the
        // newer save's own mirror task is already queued behind it.
        //
        // Guards the CLOUD side only. Local writes are unaffected — they were already
        // last-writer-wins through SaveGameFile's atomic rename, which is pre-existing behaviour
        // and not something this change should quietly alter.
        std::mutex s_CloudGenerationMutex;
        std::unordered_map<std::string, u64> s_CloudGeneration;

        [[nodiscard]] bool IsLatestCloudGeneration(const std::string& slotName, u64 generation)
        {
            const std::lock_guard lock(s_CloudGenerationMutex);
            const auto found = s_CloudGeneration.find(slotName);
            return found != s_CloudGeneration.end() && found->second == generation;
        }

        [[nodiscard]] bool ReadWholeFile(const std::filesystem::path& path, std::vector<u8>& outBytes)
        {
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            if (!in)
            {
                return false;
            }
            const std::streamoff size = in.tellg();
            if (size <= 0)
            {
                return false;
            }
            in.seekg(0, std::ios::beg);
            outBytes.resize(static_cast<sizet>(size));
            return static_cast<bool>(in.read(reinterpret_cast<char*>(outBytes.data()), size));
        }

        // Read the just-written save AND take its cloud ticket as ONE atomic step.
        //
        // Doing these separately reintroduces the very reordering the ticket exists to prevent,
        // because the ticket order then need not match the byte order:
        //
        //   worker A  writes v1, reads v1
        //   worker B  writes v2, reads v2, takes ticket 1
        //   worker A                        takes ticket 2   <-- A now "wins" carrying v1
        //
        // A's older bytes hold the higher ticket, so the newest upload is the stale one and cloud
        // silently disagrees with local — exactly the failure the generation counter was added for.
        // Holding the lock across both makes "read last" and "ticket highest" the same event.
        //
        // The lock spans a file read, which serialises concurrent mirrors across slots too. That
        // is accepted: saves are infrequent, this is a worker thread and not frame-critical, and a
        // per-slot lock would buy contention we have no evidence of needing.
        [[nodiscard]] bool ReadSaveAndTakeCloudTicket(const std::filesystem::path& path, const std::string& slotName,
                                                      std::vector<u8>& outBytes, u64& outGeneration)
        {
            const std::lock_guard lock(s_CloudGenerationMutex);
            if (!ReadWholeFile(path, outBytes))
            {
                return false;
            }
            outGeneration = ++s_CloudGeneration[slotName];
            return true;
        }

        // MUST run on the game thread — SteamManager is game-thread-only. The save write finishes
        // on a WORKER thread, so the caller there hops via EnqueueGameThreadTask rather than
        // calling this directly.
        //
        // Takes the bytes ALREADY READ rather than a path, deliberately. Re-reading the file here
        // would put save-sized disk I/O on the frame thread for no reason: the worker that just
        // wrote the file is a perfectly good place to read it back, and it is not frame-critical.
        // Only the Steam call itself is forced onto this thread.
        //
        // Remaining caveat, stated rather than hidden: ISteamRemoteStorage::FileWrite is itself a
        // synchronous call on the game thread. It was not observably slow against App ID 480, but
        // that quota is 4096 bytes, so this is NOT evidence about realistic save sizes. If a game
        // with real saves sees a hitch here, the fix is an async backend write, not moving the
        // call off-thread — Steamworks would not tolerate that.
        void MirrorSaveToCloud(std::vector<u8> bytes, const std::string& slotName, u64 generation)
        {
            if (!SteamManager::IsCloudEnabled() || bytes.empty())
            {
                return;
            }

            // A newer save for this slot was dispatched while this task waited. Uploading now
            // would push the OLDER bytes over the newer ones, so drop them — the newer save's own
            // mirror task is already queued and will carry the current state.
            if (!IsLatestCloudGeneration(slotName, generation))
            {
                OLO_CORE_TRACE("[SaveGameManager] Skipping a superseded Steam Cloud mirror of '{}'.", slotName);
                return;
            }

            const SteamResult result = SteamManager::CloudWrite(CloudNameForSlot(slotName), std::span<const u8>{ bytes });
            if (SteamSucceeded(result))
            {
                OLO_CORE_TRACE("[SaveGameManager] Mirrored '{}' to Steam Cloud ({} bytes).", slotName, bytes.size());
            }
            else
            {
                // Not an error for the player: the local save already succeeded. Worth a warning
                // because the usual cause is an exhausted cloud quota, which is silent otherwise.
                OLO_CORE_WARN("[SaveGameManager] Steam Cloud mirror of '{}' failed ({}). The local save is intact.",
                              slotName, SteamResultToString(result));
            }
        }

        // Pull a cloud-only save down to disk so the normal local load path can handle it
        // unchanged. Returns true when the file now exists locally.
        [[nodiscard]] bool RestoreSaveFromCloud(const std::filesystem::path& path, const std::string& slotName)
        {
            if (!SteamManager::IsCloudEnabled())
            {
                return false;
            }

            const std::string cloudName = CloudNameForSlot(slotName);
            if (!SteamManager::CloudExists(cloudName))
            {
                return false;
            }

            std::vector<u8> bytes;
            if (!SteamSucceeded(SteamManager::CloudRead(cloudName, bytes)) || bytes.empty())
            {
                return false;
            }

            // Written atomically, matching SaveGameFile's own atomicity: a process killed
            // mid-restore must not leave a half-written save that then fails its checksum.
            //
            // VALIDATE BEFORE THE RENAME. Cloud bytes are untrusted — a partially-synced file, a
            // save from a newer build, or plain corruption all arrive looking like a normal blob.
            //
            // Validating here rather than after is what keeps a bad copy from being permanently
            // stuck: SaveGameManager::Load tests `exists(path)` FIRST and only falls back to
            // cloud when there is no local file. So a corrupt blob renamed into place would be
            // found by every later Load, fail its checksum, and return ChecksumMismatch forever —
            // shadowing a cloud copy that might since have finished syncing and become good. By
            // failing here the local path stays empty and the fallback remains available to retry.
            //
            // The same two checks Load applies, in the same order, run on the written
            // temporary just before it would replace the local path.
            const auto validateCloudCopy = [&slotName](const std::filesystem::path& temp)
            {
                if (!SaveGameFile::ValidateChecksum(temp))
                {
                    OLO_CORE_WARN("[SaveGameManager] Steam Cloud copy of '{}' failed checksum validation; discarding it "
                                  "rather than letting it shadow the cloud copy on future loads.",
                                  slotName);
                    return false;
                }

                SaveGameHeader header;
                SaveGameMetadata metadata;
                if (!SaveGameFile::ReadMetadata(temp, header, metadata))
                {
                    OLO_CORE_WARN("[SaveGameManager] Steam Cloud copy of '{}' has an unreadable header; discarding it.",
                                  slotName);
                    return false;
                }
                return true;
            };
            if (!FileSystem::WriteFileAtomically(path, std::span<const u8>(bytes),
                                                 { .CreateParentDirectories = true, .BeforeReplace = validateCloudCopy }))
            {
                return false;
            }

            OLO_CORE_INFO("[SaveGameManager] Restored '{}' from Steam Cloud ({} bytes).", slotName, bytes.size());
            return true;
        }
    } // namespace

    // Reject slot names containing path separators, "..", reserved Windows names, or other dangerous patterns
    static bool IsValidSlotName(const std::string& slotName)
    {
        OLO_PROFILE_FUNCTION();

        if (slotName.empty())
        {
            return false;
        }
        if (slotName.find("..") != std::string::npos)
        {
            return false;
        }
        for (char c : slotName)
        {
            // Reject control characters, path separators, and Windows-invalid filename characters
            if (c <= 31 || c == '/' || c == '\\' || c == ':' || c == '\0' || c == '?' || c == '*' || c == '<' || c == '>' || c == '"' || c == '|')
            {
                return false;
            }
        }

        // Reject trailing dot or space (Windows silently strips them)
        if (slotName.back() == '.' || slotName.back() == ' ')
        {
            return false;
        }

        // Extract stem (part before first dot) for reserved-name check
        std::string stem = slotName.substr(0, slotName.find('.'));
        // Case-insensitive comparison
        std::string upperStem;
        upperStem.reserve(stem.size());
        for (char ch : stem)
        {
            upperStem += static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        }

        // Windows reserved device names
        static constexpr std::array kReserved = {
            "CON", "PRN", "AUX", "NUL",
            "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
            "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"
        };
        for (const char* reserved : kReserved)
        {
            if (upperStem == reserved)
            {
                return false;
            }
        }

        return true;
    }

    // ========================================================================
    // Initialize / Shutdown
    // ========================================================================

    void SaveGameManager::Initialize()
    {
        OLO_PROFILE_FUNCTION();

        if (s_Initialized.load(std::memory_order_acquire))
        {
            return;
        }

        s_AutoSaveInterval.store(0.0f, std::memory_order_relaxed);
        s_AutoSaveTimer.store(0.0f, std::memory_order_relaxed);
        s_Initialized.store(true, std::memory_order_release);

        EnsureSaveDirectory();

        OLO_CORE_INFO("[SaveGameManager] Initialized. Save directory: {}", GetSaveDirectory().string());
    }

    void SaveGameManager::Shutdown()
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Initialized.exchange(false, std::memory_order_acq_rel))
        {
            return;
        }

        // Wait for all in-flight save workers to finish so no callbacks are
        // enqueued to the game thread after Shutdown returns.
        while (s_SavesInFlight.load(std::memory_order_acquire) > 0)
        {
            std::this_thread::yield();
        }

        OLO_CORE_INFO("[SaveGameManager] Shutdown");
    }

    // ========================================================================
    // Save Operations
    // ========================================================================

    SaveLoadResult SaveGameManager::Save(Scene& scene,
                                         const std::string& slotName,
                                         const std::string& displayName,
                                         const std::vector<u8>& thumbnailPNG,
                                         SaveLoadCompletionCallback callback,
                                         const f32 playtimeSeconds)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsValidSlotName(slotName))
        {
            OLO_CORE_ERROR("[SaveGameManager] Invalid slot name: '{}'", slotName);
            if (callback)
            {
                Tasks::EnqueueGameThreadTask(
                    [callback, slotName]()
                    { callback(SaveLoadResult::InvalidInput, slotName); },
                    "SaveValidationFailed");
            }
            return SaveLoadResult::InvalidInput;
        }

        // Reject manager-reserved slot prefixes (case-insensitive)
        std::string lowerSlot;
        lowerSlot.reserve(slotName.size());
        for (char ch : slotName)
        {
            lowerSlot += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (lowerSlot.starts_with(kQuickSavePrefix) || lowerSlot.starts_with(kAutoSavePrefix))
        {
            OLO_CORE_ERROR("[SaveGameManager] Slot name '{}' uses a reserved prefix", slotName);
            if (callback)
            {
                Tasks::EnqueueGameThreadTask(
                    [callback, slotName]()
                    { callback(SaveLoadResult::InvalidInput, slotName); },
                    "SaveReservedPrefix");
            }
            return SaveLoadResult::InvalidInput;
        }

        std::string name = displayName.empty() ? slotName : displayName;
        return SaveAsync(scene, slotName, name, SaveSlotType::Manual, thumbnailPNG, callback, nullptr, 0, playtimeSeconds);
    }

    namespace
    {
        // A rotating slot as the disk has it.
        struct RotatingSlot
        {
            u32 Index = 0;
            bool Empty = true;
            // When it was saved: 0 for a file whose metadata this build cannot read,
            // which is copied to Incompatible/ before anything replaces it.
            i64 SavedAt = 0;
            // Orders saves of the same second.
            std::filesystem::file_time_type WrittenAt{};
        };

        [[nodiscard]] RotatingSlot DescribeRotatingSlot(const std::filesystem::path& path, const u32 index)
        {
            RotatingSlot slot;
            slot.Index = index;
            std::error_code ec;
            slot.Empty = !std::filesystem::exists(path, ec) && !ec;
            if (slot.Empty)
                return slot;
            SaveGameHeader header;
            SaveGameMetadata metadata;
            if (SaveGameFile::ProbeHeader(path, header) == SaveGameFile::HeaderStatus::Ok && SaveGameFile::ReadMetadata(path, header, metadata))
                slot.SavedAt = metadata.TimestampUTC;
            slot.WrittenAt = WriteTimeOf(path);
            return slot;
        }
    } // namespace

    SaveLoadResult SaveGameManager::SaveRotating(Scene& scene, const std::string& prefix, const std::string& displayName,
                                                 SaveSlotType slotType, const std::vector<u8>& thumbnailPNG,
                                                 SaveLoadCompletionCallback callback, SlotFlags& inFlight, const f32 playtimeSeconds)
    {
        OLO_PROFILE_FUNCTION();

        const auto fail = [&callback](const SaveLoadResult result, const std::string& slotName)
        {
            if (callback)
            {
                Tasks::EnqueueGameThreadTask(
                    [callback, result, slotName]()
                    { callback(result, slotName); },
                    "RotatingSaveRefused");
            }
            return result;
        };
        if (!IsValidSlotName(prefix + "0"))
        {
            OLO_CORE_ERROR("[SaveGameManager] Invalid save group: '{}'", prefix);
            return fail(SaveLoadResult::InvalidInput, prefix);
        }

        // Read before the files: a save finishing in between is then still busy, not an old
        // file that is safe to replace. Only this thread sets the flags.
        std::array<bool, kRotatingSlots> writing{};
        for (u32 i = 0; i < kRotatingSlots; ++i)
            writing[i] = inFlight[i].load(std::memory_order_acquire);

        // In the order they may be written: empty slots first, then oldest to newest.
        std::array<RotatingSlot, kRotatingSlots> slots;
        for (u32 i = 0; i < kRotatingSlots; ++i)
            slots[i] = DescribeRotatingSlot(GetSaveFilePath(prefix + std::to_string(i)), i);
        std::ranges::sort(slots, [](const RotatingSlot& a, const RotatingSlot& b)
                          {
                              if (a.Empty != b.Empty)
                                  return a.Empty;
                              if (a.SavedAt != b.SavedAt)
                                  return a.SavedAt < b.SavedAt;
                              if (a.WrittenAt != b.WrittenAt)
                                  return a.WrittenAt < b.WrittenAt;
                              return a.Index < b.Index; });

        // Always after the newest save of these slots, also when the computer's clock was set
        // back: with an earlier stamp the new save would be the oldest, and the next one would
        // replace it.
        i64 newest = 0;
        for (const RotatingSlot& slot : slots)
            newest = std::max(newest, slot.SavedAt);

        SaveGameHeader stamp;
        StampGameModule(stamp, scene);
        bool backupFailed = false;
        for (u32 i = 0; i < kRotatingSlots; ++i)
        {
            const RotatingSlot& slot = slots[i];
            // The newest save on disk is the last one here. It is written only when it is
            // empty: while the other slots are busy or cannot be replaced, it is the only
            // finished save there is.
            if (i + 1 == kRotatingSlots && !slot.Empty)
                break;
            if (writing[slot.Index])
                continue;
            std::atomic<bool>& busy = inFlight[slot.Index];
            busy.store(true, std::memory_order_release);
            const std::string slotName = prefix + std::to_string(slot.Index);
            // A file this build cannot load is copied aside before it is replaced; one that
            // cannot be copied keeps its slot, and the next oldest is used instead.
            if (BackUpUnloadableSave(GetSaveFilePath(slotName), &stamp).Failed)
            {
                backupFailed = true;
                busy.store(false, std::memory_order_release);
                continue;
            }
            const auto result = SaveAsync(scene, slotName, displayName, slotType, thumbnailPNG, callback, [&busy]()
                                          { busy.store(false, std::memory_order_release); }, newest + 1, playtimeSeconds);
            // Early failure before the worker launched: release the slot.
            if (result != SaveLoadResult::Pending)
                busy.store(false, std::memory_order_release);
            return result;
        }

        OLO_CORE_WARN("[SaveGameManager] No free slot for '{}*': {}", prefix,
                      backupFailed ? "a save this build cannot load could not be copied aside" : "earlier saves are still being written");
        return fail(SaveLoadResult::IOError, prefix);
    }

    SaveLoadResult SaveGameManager::QuickSave(Scene& scene,
                                              const std::vector<u8>& thumbnailPNG,
                                              SaveLoadCompletionCallback callback,
                                              const RotatingSaveOptions& options)
    {
        OLO_PROFILE_FUNCTION();

        const std::string prefix = std::string(kQuickSavePrefix) + (options.Group.empty() ? std::string{} : options.Group + "_");
        return SaveRotating(scene, prefix, options.DisplayName.empty() ? "Quick Save" : options.DisplayName,
                            SaveSlotType::QuickSave, thumbnailPNG, std::move(callback), s_QuickSaveInFlight, options.PlaytimeSeconds);
    }

    std::string SaveGameManager::RotatingSaveGroupOf(const std::string_view slotName)
    {
        std::string_view rest;
        if (slotName.starts_with(kQuickSavePrefix))
            rest = slotName.substr(kQuickSavePrefix.size());
        else if (slotName.starts_with(kAutoSavePrefix))
            rest = slotName.substr(kAutoSavePrefix.size());
        else
            return {};
        const auto separator = rest.rfind('_');
        return separator == std::string_view::npos ? std::string{} : std::string(rest.substr(0, separator));
    }

    SaveLoadResult SaveGameManager::AutoSave(Scene& scene,
                                             const std::vector<u8>& thumbnailPNG,
                                             SaveLoadCompletionCallback callback,
                                             const RotatingSaveOptions& options)
    {
        OLO_PROFILE_FUNCTION();

        const std::string prefix = std::string(kAutoSavePrefix) + (options.Group.empty() ? std::string{} : options.Group + "_");
        return SaveRotating(scene, prefix, options.DisplayName.empty() ? "Auto Save" : options.DisplayName, SaveSlotType::AutoSave,
                            thumbnailPNG, std::move(callback), s_AutoSaveInFlight, options.PlaytimeSeconds);
    }

    // ========================================================================
    // Load Operations
    // ========================================================================

    SaveLoadResult SaveGameManager::Load(Scene& scene, const std::string& slotName)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsValidSlotName(slotName))
        {
            OLO_CORE_ERROR("[SaveGameManager] Invalid slot name: '{}'", slotName);
            s_LastLoadFailure = { SaveLoadResult::InvalidInput, slotName, "That is not a valid save name.", {} };
            return SaveLoadResult::InvalidInput;
        }

        auto path = GetSaveFilePath(slotName);
        if (!std::filesystem::exists(path))
        {
            // Steam Cloud fallback (#644). LOCAL IS PREFERRED — this only runs when there is no
            // local file at all, so a cloud copy can never silently overwrite newer local
            // progress. The typical case is a fresh machine where Steam has synced the slot but
            // the player has not saved locally yet.
            //
            // Restores to disk and then falls through to the normal load path rather than
            // deserializing from memory, so checksum validation, header/version gating and every
            // other guard below apply to a cloud save exactly as they do to a local one.
            if (!RestoreSaveFromCloud(path, slotName))
            {
                OLO_CORE_ERROR("[SaveGameManager] Save file not found: {}", path.string());
                s_LastLoadFailure = { SaveLoadResult::FileNotFound, slotName, "This save could not be found.", {} };
                return SaveLoadResult::FileNotFound;
            }
        }

        return LoadFile(scene, path);
    }

    SaveLoadResult SaveGameManager::LoadFile(Scene& scene, const std::filesystem::path& path)
    {
        OLO_PROFILE_FUNCTION();

        const std::string slotName = path.stem().string();
        s_LastLoadFailure = {};
        s_LastLoadFailure.Slot = slotName;

        if (!std::filesystem::exists(path))
            return RecordLoadFailure(path, SaveLoadResult::FileNotFound, "This save could not be found.", false);

        // Header before checksum: a save of another FormatVersion is rejected as such, with
        // the message naming the fix (SaveGameFile::ProbeHeader), not reported as corruption.
        SaveGameHeader header;
        switch (SaveGameFile::ProbeHeader(path, header))
        {
            case SaveGameFile::HeaderStatus::Ok:
                break;
            case SaveGameFile::HeaderStatus::UnsupportedVersion:
                return RecordLoadFailure(path, SaveLoadResult::UnsupportedVersion, FormatIncompatibility(header).Sentence, true);
            case SaveGameFile::HeaderStatus::Unreadable:
                return RecordLoadFailure(path, SaveLoadResult::CorruptedFile, "This file is not a readable save.", true);
        }
        if (const auto incompatible = GameModuleIncompatibility(header))
            return RecordLoadFailure(path, SaveLoadResult::UnsupportedVersion, incompatible->Sentence, true);

        if (!SaveGameFile::ValidateChecksum(path))
            return RecordLoadFailure(path, SaveLoadResult::ChecksumMismatch, "This save is damaged: its checksum does not match its contents.", true);

        std::vector<u8> payload;
        if (!SaveGameFile::ReadPayload(path, payload))
            return RecordLoadFailure(path, SaveLoadResult::IOError, "This save could not be read or decompressed.", true);

        // Inside a tick the registry cannot be replaced under the caller and the
        // loops above it (#2001). The save is staged and checked now, so a bad one
        // is refused to this caller; a good one's payload is queued (the file is not
        // read again), and the scene restores it when the tick returns.
        if (scene.DefersCheckpointLoads())
        {
            if (const SaveLoadResult refused = RecordRestoreResult(path, SaveGameSerializer::Validate(scene, payload));
                refused != SaveLoadResult::Success)
                return refused;
            scene.QueueCheckpointLoad(path.string(), std::move(payload));
            OLO_CORE_INFO("[SaveGameManager] Load of '{}' requested inside a tick: queued until the tick ends", slotName);
            return SaveLoadResult::Queued;
        }

        if (const SaveLoadResult result = RecordRestoreResult(path, SaveGameSerializer::Restore(scene, payload)); result != SaveLoadResult::Success)
            return result;
        OLO_CORE_INFO("[SaveGameManager] Loaded save: {}", slotName);
        return SaveLoadResult::Success;
    }

    SaveLoadResult SaveGameManager::ApplyQueuedLoad(Scene& scene, const std::filesystem::path& path, const std::vector<u8>& payload)
    {
        OLO_PROFILE_FUNCTION();

        // A success leaves GetLastLoadFailure alone: it belongs to whatever was
        // asked for since this load was queued. A failure replaces it, as the news
        // the caller of the queued load has not had yet.
        if (const SaveLoadResult result = RecordRestoreResult(path, SaveGameSerializer::Restore(scene, payload)); result != SaveLoadResult::Success)
            return result;
        OLO_CORE_INFO("[SaveGameManager] Loaded save: {} (queued during the last tick)", path.stem().string());
        return SaveLoadResult::Success;
    }

    const SaveLoadFailure& SaveGameManager::GetLastLoadFailure()
    {
        return s_LastLoadFailure;
    }

    void SaveGameManager::StampGameModule(SaveGameHeader& header, const Scene& scene)
    {
        const GameModuleRegistry* module = GameModuleHost::GetActive();
        header.GameModuleHash = module ? Hash::GenerateFNVHash(GameModuleHost::GetActiveName()) : 0u;
        header.GameModuleSaveVersion = module ? module->GetSaveVersion() : 0u;
        header.GameContentHash = module && !module->GetContentTypes().empty()
                                     ? ContentHash(GameModuleHost::GetSceneContentFingerprint(scene))
                                     : 0u;
    }

    SaveBackup SaveGameManager::BackUpUnloadableSave(const std::filesystem::path& path, const SaveGameHeader* replacement)
    {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec))
            return {};
        // A header this build loads and an intact checksum: the file is a save this
        // build can load, and replacing it loses nothing it could not save again.
        SaveGameHeader header;
        const bool loadable = !HeaderIncompatibility(path, header);
        // So is one the replacement matches (same format, module, save version and
        // content): an older state of the same world, as loadable as the new one.
        // A world pinned to content the project no longer offers (D-1) would
        // otherwise copy its previous save on every autosave.
        const bool sameAsReplacement = replacement && header.Magic == kSaveGameMagic && header.FormatVersion == kSaveGameFormatVersion &&
                                       header.GameModuleHash == replacement->GameModuleHash &&
                                       header.GameModuleSaveVersion == replacement->GameModuleSaveVersion &&
                                       header.GameContentHash == replacement->GameContentHash;
        // A save this session refused to load (its payload, not its header) and
        // could not copy is not taken for loadable however its header reads.
        const std::filesystem::path key = RefusalKey(path);
        const bool refusedWithoutCopy = s_RefusedWithoutCopy.contains(key);
        if (!refusedWithoutCopy && (loadable || sameAsReplacement) && SaveGameFile::ValidateChecksum(path))
            return {};
        SaveBackup backup;
        backup.Copy = CopyToIncompatible(path);
        backup.Failed = backup.Copy.empty();
        if (!backup.Failed)
            s_RefusedWithoutCopy.erase(key);
        return backup;
    }

    SaveLoadResult SaveGameManager::QuickLoad(Scene& scene)
    {
        OLO_PROFILE_FUNCTION();

        // Find the most recent quick-save of any group
        std::string bestSlot;
        SaveFileInfo best;

        std::error_code ec;
        for (std::filesystem::directory_iterator it(GetSaveDirectory(), ec), end; !ec && it != end; it.increment(ec))
        {
            const std::string slotName = it->path().stem().string();
            if (it->path().extension() != kSaveFileExtension || !slotName.starts_with(kQuickSavePrefix))
                continue;
            SaveFileInfo info;
            if (GetSaveInfo(slotName, info) && info.IsNewerThan(best))
            {
                if (!ValidateSave(slotName))
                {
                    OLO_CORE_WARN("[SaveGameManager] Skipping corrupt quick-save: {}", slotName);
                    continue;
                }
                best = info;
                bestSlot = slotName;
            }
        }

        if (bestSlot.empty())
        {
            OLO_CORE_WARN("[SaveGameManager] No quick-save found");
            s_LastLoadFailure = { SaveLoadResult::FileNotFound, {}, "There is no quick-save to load.", {} };
            return SaveLoadResult::FileNotFound;
        }

        return Load(scene, bestSlot);
    }

    // ========================================================================
    // Enumeration
    // ========================================================================

    std::vector<SaveFileInfo> SaveGameManager::EnumerateSaves()
    {
        OLO_PROFILE_FUNCTION();

        std::vector<SaveFileInfo> saves;
        auto saveDir = GetSaveDirectory();

        std::error_code ec;
        if (std::filesystem::exists(saveDir))
        {
            for (const auto& entry : std::filesystem::directory_iterator(saveDir, ec))
            {
                if (!entry.is_regular_file(ec))
                {
                    continue;
                }

                if (entry.path().extension() != kSaveFileExtension)
                {
                    continue;
                }

                if (auto info = DescribeSaveFile(entry.path()))
                {
                    saves.push_back(std::move(*info));
                }
            }
        }

        // Union in CLOUD-ONLY slots (#644).
        //
        // Without this, a player on a fresh machine sees an empty load menu even though Steam has
        // their saves — the files exist in the cloud but not yet on disk, so the directory scan
        // above finds nothing. That is the single most visible way a cloud integration can look
        // broken while working perfectly.
        //
        // Cloud entries are added ONLY when the slot has no local file: a local save always wins,
        // and this must never shadow it with a possibly-older cloud copy. Metadata comes from
        // pulling the file down (the same restore the load path uses), because the header lives
        // inside the file and there is no cheaper way to read it — and having done so, the slot is
        // no longer cloud-only, so the next enumerate finds it locally.
        if (SteamManager::IsCloudEnabled())
        {
            for (const std::string& cloudName : SteamManager::CloudEnumerate())
            {
                const std::string slotName = SlotForCloudName(cloudName);
                if (slotName.empty() || !IsValidSlotName(slotName))
                {
                    continue;
                }

                const auto localPath = GetSaveFilePath(slotName);
                if (localPath.empty() || std::filesystem::exists(localPath))
                {
                    continue; // local wins
                }

                if (!RestoreSaveFromCloud(localPath, slotName))
                {
                    continue;
                }

                if (auto info = DescribeSaveFile(localPath))
                {
                    saves.push_back(std::move(*info));
                }
            }
        }

        // Sort by timestamp, most recent first
        std::ranges::sort(saves,
                          [](const SaveFileInfo& a, const SaveFileInfo& b)
                          {
                              return a.IsNewerThan(b);
                          });

        return saves;
    }

    bool SaveFileInfo::IsUnchanged() const
    {
        std::error_code ec;
        if (std::filesystem::last_write_time(FilePath, ec) != WrittenAt || ec)
        {
            return false;
        }
        SaveGameHeader header;
        return SaveGameFile::ProbeHeader(FilePath, header) != SaveGameFile::HeaderStatus::Unreadable && header.ChecksumCRC32 == Checksum;
    }

    i64 SaveFileInfo::ShownTimestampUTC() const
    {
        if (WrittenAt == std::filesystem::file_time_type{})
        {
            return Metadata.TimestampUTC;
        }
        const auto written = std::chrono::clock_cast<std::chrono::system_clock>(WrittenAt);
        const i64 seconds = std::chrono::duration_cast<std::chrono::seconds>(written.time_since_epoch()).count();
        return Metadata.TimestampUTC > 0 ? std::min(Metadata.TimestampUTC, seconds) : seconds;
    }

    bool SaveGameManager::GetSaveInfo(const std::string& slotName, SaveFileInfo& outInfo)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsValidSlotName(slotName))
        {
            return false;
        }

        auto path = GetSaveFilePath(slotName);
        if (!std::filesystem::exists(path))
        {
            return false;
        }

        outInfo.WrittenAt = WriteTimeOf(path);
        SaveGameHeader header;
        if (!SaveGameFile::ReadMetadata(path, header, outInfo.Metadata))
        {
            return false;
        }
        outInfo.Checksum = header.ChecksumCRC32;

        std::error_code ec;
        outInfo.FilePath = path;
        outInfo.FileSizeBytes = std::filesystem::file_size(path, ec);
        if (ec)
        {
            outInfo.FileSizeBytes = 0;
        }
        outInfo.HasThumbnail = outInfo.Metadata.ThumbnailAvailable;
        return true;
    }

    bool SaveGameManager::ReadThumbnail(const std::string& slotName, std::vector<u8>& outPNG)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsValidSlotName(slotName))
        {
            return false;
        }

        auto path = GetSaveFilePath(slotName);
        return SaveGameFile::ReadThumbnail(path, outPNG);
    }

    // ========================================================================
    // Deletion
    // ========================================================================

    bool SaveGameManager::DeleteSave(const std::string& slotName)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsValidSlotName(slotName))
        {
            OLO_CORE_ERROR("[SaveGameManager] Invalid slot name: '{}'", slotName);
            return false;
        }

        auto path = GetSaveFilePath(slotName);

        // Keep the bytes so a failed LOCAL delete can put the cloud copy back (#644).
        //
        // There is no two-phase commit across the filesystem and Steam Cloud, so some ordering
        // always loses. Deleting cloud-then-local and failing on the local step would report
        // failure while having already destroyed the cloud copy — the player retries, sees it
        // fail again, and their off-machine copy is silently gone. Holding the bytes lets that
        // case be undone, so a reported failure really does mean "nothing was removed".
        //
        // Read before touching anything, and only when there is something to lose. Deletes are
        // rare and user-initiated, so the read cost is acceptable where it would not be on a
        // per-frame path.
        std::vector<u8> localBytesForRollback;
        const bool localExisted = std::filesystem::exists(path);
        if (localExisted)
        {
            // Best-effort: if this fails we simply cannot roll back, which is no worse than
            // before. Do not abort the delete over it.
            (void)ReadWholeFile(path, localBytesForRollback);
        }

        // Delete the cloud copy too (#644), BEFORE the local-existence check below.
        //
        // Without this a deleted save comes straight back: EnumerateSaves unions in cloud-only
        // slots, so the next load menu would re-download the very file the player just deleted.
        // A cloud-only slot must also be deletable, which is why this runs even when there is no
        // local file — hence its placement above the early return.
        bool removedFromCloud = false;
        if (SteamManager::IsCloudEnabled())
        {
            const std::string cloudName = CloudNameForSlot(slotName);
            if (SteamManager::CloudExists(cloudName))
            {
                removedFromCloud = SteamSucceeded(SteamManager::CloudDelete(cloudName));
                if (!removedFromCloud)
                {
                    // ABORT — do NOT fall through and delete the local copy.
                    //
                    // Deleting locally while the cloud copy survives is strictly worse than
                    // failing: EnumerateSaves unions in cloud-only slots, so the very next load
                    // menu re-downloads the save the player just deleted. It comes back from the
                    // dead, which reads as the delete being ignored — and meanwhile the local
                    // file, the only copy they could still have loaded, is gone.
                    //
                    // Failing with both copies intact keeps the two in sync and leaves the player
                    // able to retry.
                    OLO_CORE_ERROR("[SaveGameManager] Could not delete '{}' from Steam Cloud; keeping the local copy "
                                   "too so the two stay in sync (deleting locally would let the cloud copy "
                                   "reappear on the next enumerate).",
                                   slotName);
                    return false;
                }
            }
        }

        if (!std::filesystem::exists(path))
        {
            // Nothing local, but a cloud-only slot really was removed — report success so a load
            // menu refreshes rather than telling the player the delete failed.
            return removedFromCloud;
        }

        std::error_code ec;
        bool removed = std::filesystem::remove(path, ec);
        if (removed)
        {
            OLO_CORE_INFO("[SaveGameManager] Deleted save: {}", slotName);
            return true;
        }

        // Local delete failed — typically the file is locked or permissions changed.
        //
        // If the cloud copy was already removed above, restore it. Otherwise this returns false
        // having destroyed the player's off-machine copy while telling them nothing was deleted,
        // which is the worst of both outcomes: they retry, it fails again, and the cloud copy
        // never comes back.
        if (removedFromCloud && !localBytesForRollback.empty())
        {
            const SteamResult restored =
                SteamManager::CloudWrite(CloudNameForSlot(slotName), std::span<const u8>{ localBytesForRollback });
            if (SteamSucceeded(restored))
            {
                OLO_CORE_WARN("[SaveGameManager] Could not delete '{}' locally ({}); restored the Steam Cloud copy so "
                              "both copies survive and the delete can be retried.",
                              slotName, ec.message());
            }
            else
            {
                // Both the local delete and the rollback failed. Nothing further to try, but say
                // so plainly — this is the one path where the two copies genuinely disagree.
                OLO_CORE_ERROR("[SaveGameManager] Could not delete '{}' locally ({}) AND could not restore its Steam "
                               "Cloud copy ({}). The local save remains; the cloud copy is gone.",
                               slotName, ec.message(), SteamResultToString(restored));
            }
        }
        else if (removedFromCloud)
        {
            OLO_CORE_ERROR("[SaveGameManager] Could not delete '{}' locally ({}) and had no bytes to restore its "
                           "Steam Cloud copy. The local save remains; the cloud copy is gone.",
                           slotName, ec.message());
        }

        return false;
    }

    // ========================================================================
    // Auto-Save
    // ========================================================================

    void SaveGameManager::SetAutoSaveInterval(f32 intervalSeconds)
    {
        OLO_PROFILE_FUNCTION();
        s_AutoSaveInterval.store(std::max(0.0f, intervalSeconds), std::memory_order_relaxed);
        s_AutoSaveTimer.store(0.0f, std::memory_order_relaxed);
    }

    namespace
    {
        std::mutex s_WriteFailureMutex;
        std::function<bool(const std::filesystem::path&)> s_WriteFailure;
    } // namespace

    void SaveGameManager::SetWriteFailureForTesting(std::function<bool(const std::filesystem::path& target)> fails)
    {
        std::scoped_lock lock(s_WriteFailureMutex);
        s_WriteFailure = std::move(fails);
    }

    std::function<bool(const std::filesystem::path&)> SaveGameManager::WriteFailureForTesting()
    {
        std::scoped_lock lock(s_WriteFailureMutex);
        return s_WriteFailure;
    }

    f32 SaveGameManager::GetAutoSaveInterval()
    {
        OLO_PROFILE_FUNCTION();
        return s_AutoSaveInterval.load(std::memory_order_relaxed);
    }

    void SaveGameManager::Tick(f32 deltaTime, Scene& scene)
    {
        OLO_PROFILE_FUNCTION();

        const f32 interval = s_AutoSaveInterval.load(std::memory_order_relaxed);
        if (interval <= 0.0f)
        {
            return;
        }

        f32 timer = s_AutoSaveTimer.load(std::memory_order_relaxed) + deltaTime;
        if (timer >= interval)
        {
            timer = 0.0f;
            auto result = AutoSave(scene);
            if (result != SaveLoadResult::Pending && result != SaveLoadResult::Success)
            {
                OLO_CORE_TRACE("[SaveGameManager] AutoSave skipped (result: {})", static_cast<int>(result));
            }
        }
        s_AutoSaveTimer.store(timer, std::memory_order_relaxed);
    }

    // ========================================================================
    // Utility
    // ========================================================================

    std::filesystem::path SaveGameManager::GetSaveDirectory()
    {
        OLO_PROFILE_FUNCTION();

        return Project::GetProjectDirectory() / "Saves";
    }

    std::filesystem::path SaveGameManager::GetSaveFilePath(const std::string& slotName)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsValidSlotName(slotName))
        {
            OLO_CORE_ERROR("[SaveGameManager] GetSaveFilePath called with invalid slot name: '{}'", slotName);
            return {};
        }
        return GetSaveDirectory() / (slotName + std::string(SaveGameManager::kSaveFileExtension));
    }

    bool SaveGameManager::ValidateSave(const std::string& slotName)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsValidSlotName(slotName))
        {
            return false;
        }

        auto path = GetSaveFilePath(slotName);
        return SaveGameFile::ValidateChecksum(path);
    }

    // ========================================================================
    // Internal Implementation
    // ========================================================================

    SaveLoadResult SaveGameManager::SaveAsync(Scene& scene,
                                              const std::string& slotName,
                                              const std::string& displayName,
                                              SaveSlotType slotType,
                                              std::vector<u8> thumbnailPNG,
                                              SaveLoadCompletionCallback callback,
                                              std::function<void()> onWorkerComplete,
                                              const i64 notBefore,
                                              const f32 playtimeSeconds)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsValidSlotName(slotName))
        {
            OLO_CORE_ERROR("[SaveGameManager] SaveAsync called with invalid slot name: '{}'", slotName);
            if (callback)
            {
                Tasks::EnqueueGameThreadTask(
                    [callback, slotName]()
                    { callback(SaveLoadResult::InvalidInput, slotName); },
                    "SaveAsyncValidationFailed");
            }
            return SaveLoadResult::InvalidInput;
        }

        EnsureSaveDirectory();

        // --- Main-thread work: capture scene state to binary ---
        u32 entityCount = 0;
        std::vector<u8> payload = SaveGameSerializer::CaptureSceneState(scene, &entityCount);
        if (payload.empty())
        {
            OLO_CORE_ERROR("[SaveGameManager] Failed to capture scene state");
            if (callback)
            {
                Tasks::EnqueueGameThreadTask(
                    [callback, slotName]()
                    { callback(SaveLoadResult::SerializationFailed, slotName); },
                    "SaveAsyncCaptureFailed");
            }
            return SaveLoadResult::SerializationFailed;
        }

        // Build metadata (needs Scene access, so must be on caller thread)
        SaveGameMetadata metadata;
        metadata.DisplayName = displayName;
        metadata.SceneName = scene.GetName();
        metadata.TimestampUTC = std::chrono::duration_cast<std::chrono::seconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count();
        metadata.TimestampUTC = std::max(metadata.TimestampUTC, notBefore);
        metadata.PlaytimeSeconds = playtimeSeconds;
        metadata.SlotType = slotType;
        metadata.ThumbnailAvailable = !thumbnailPNG.empty();

        // What the payload holds, not the live registry: runtime-owned entities
        // (the dialogue UI, debris) are not in the save (#1712).
        metadata.EntityCount = entityCount;

        auto path = GetSaveFilePath(slotName);

        // The module and its save version, read on the game thread like the rest of
        // the capture (#1755). A file in this slot that this build cannot load is
        // copied aside before the write below replaces it: nothing is silently lost.
        SaveGameHeader moduleStamp;
        StampGameModule(moduleStamp, scene);
        if (moduleStamp.GameContentHash != ActiveContentHash())
        {
            OLO_CORE_WARN("[SaveGameManager] Saving '{}' from a world pinned to game content this project no longer offers: "
                          "the save loads only where that content is present. Start a new world to save on the current content.",
                          slotName);
        }
        if (BackUpUnloadableSave(path, &moduleStamp).Failed)
        {
            OLO_CORE_ERROR("[SaveGameManager] Not saving to '{}': it holds a save this build cannot load, and it could not "
                           "be copied to Incompatible/ first. Save to another slot, or free the disk and try again.",
                           path.string());
            if (callback)
            {
                Tasks::EnqueueGameThreadTask(
                    [callback, slotName]()
                    { callback(SaveLoadResult::IOError, slotName); },
                    "SaveAsyncBackupFailed");
            }
            return SaveLoadResult::IOError;
        }

        // --- Dispatch compression + I/O to background thread ---
        s_SavesInFlight.fetch_add(1, std::memory_order_acq_rel);
        Tasks::Launch(
            "SaveGameToDisk",
            [payload = std::move(payload),
             thumbnailPNG = std::move(thumbnailPNG),
             metadata,
             entityCount,
             moduleStamp,
             path,
             slotName,
             callback,
             onWorkerComplete = std::move(onWorkerComplete)]() mutable
            {
                OLO_PROFILE_SCOPE("SaveGameToDisk");

                // Compress payload
                std::vector<u8> compressedPayload;
                bool compressed = SaveGameFile::Compress(payload, compressedPayload);
                if (compressed && compressedPayload.size() >= payload.size())
                {
                    compressed = false;
                }

                // Build header
                SaveGameHeader header;
                header.EntityCount = entityCount;
                header.GameModuleHash = moduleStamp.GameModuleHash;
                header.GameModuleSaveVersion = moduleStamp.GameModuleSaveVersion;
                header.GameContentHash = moduleStamp.GameContentHash;
                if (compressed)
                {
                    header.SetCompression(SaveGameCompression::Zlib);
                    header.PayloadUncompressedSize = payload.size();
                }

                // Write to disk
                const auto& writePayload = compressed ? compressedPayload : payload;
                SaveLoadResult result = SaveLoadResult::Success;
                std::function<bool(const std::filesystem::path&)> beforeReplace;
                if (auto fails = WriteFailureForTesting())
                {
                    beforeReplace = [fails = std::move(fails), path](const std::filesystem::path&)
                    { return !fails(path); };
                }
                if (!SaveGameFile::Write(path, header, metadata, thumbnailPNG, writePayload, std::move(beforeReplace)))
                {
                    OLO_CORE_ERROR("[SaveGameManager] Failed to write save file: {}", path.string());
                    result = SaveLoadResult::IOError;
                }
                else
                {
                    std::error_code ec;
                    auto fileSize = std::filesystem::file_size(path, ec);
                    if (ec)
                    {
                        OLO_CORE_WARN("[SaveGameManager] Could not read file size for '{}': {}", path.string(), ec.message());
                    }
                    OLO_CORE_INFO("[SaveGameManager] Saved '{}' ({} entities, {:.1f} KB)",
                                  slotName, entityCount,
                                  ec ? 0.0f : static_cast<f32>(fileSize) / 1024.0f);

                    // Steam Cloud mirror (#644). We are on a WORKER thread here and SteamManager
                    // is game-thread-only, so hop rather than calling it inline — this is the one
                    // place the cloud integration could have introduced a data race.
                    //
                    // Read the bytes HERE, on the worker, and move them into the task. The game
                    // thread then only makes the Steam call, never touches the disk: re-reading a
                    // save-sized file on the frame thread would be a hitch for no benefit, since
                    // this thread just finished writing it and is not frame-critical.
                    //
                    // Enqueued without checking Steam availability first — querying it from this
                    // thread would itself violate the game-thread contract — so the task re-checks
                    // and no-ops when Steam is absent. The read is skipped in that case only by
                    // the emptiness guard inside, which is the price of not being able to ask.
                    //
                    // Deliberately AFTER the local write succeeded, and it cannot affect `result`:
                    // a cloud failure must never turn a good local save into a reported error.
                    std::vector<u8> cloudBytes;
                    u64 generation = 0;
                    if (ReadSaveAndTakeCloudTicket(path, slotName, cloudBytes, generation))
                    {
                        Tasks::EnqueueGameThreadTask(
                            [bytes = std::move(cloudBytes), slotName, generation]() mutable
                            {
                                MirrorSaveToCloud(std::move(bytes), slotName, generation);
                            },
                            "SteamCloudMirror");
                    }
                    else
                    {
                        OLO_CORE_WARN("[SaveGameManager] Could not re-read '{}' to mirror it to Steam Cloud; "
                                      "the local save is intact.",
                                      path.string());
                    }
                }

                // Worker-thread completion hook (e.g., release in-flight slot)
                if (onWorkerComplete)
                {
                    onWorkerComplete();
                }

                // Dispatch callback back to game thread
                if (callback)
                {
                    Tasks::EnqueueGameThreadTask(
                        [callback, result, slotName]()
                        {
                            callback(result, slotName);
                        },
                        "SaveGameComplete");
                }
                // Last: after this, Shutdown may return.
                s_SavesInFlight.fetch_sub(1, std::memory_order_acq_rel);
            });

        return SaveLoadResult::Pending;
    }

    void SaveGameManager::EnsureSaveDirectory()
    {
        OLO_PROFILE_FUNCTION();

        auto saveDir = GetSaveDirectory();
        if (!std::filesystem::exists(saveDir))
        {
            std::error_code ec;
            std::filesystem::create_directories(saveDir, ec);
            if (ec)
            {
                OLO_CORE_ERROR("[SaveGameManager] Failed to create save directory '{}': {}", saveDir.string(), ec.message());
            }
        }
    }

} // namespace OloEngine
