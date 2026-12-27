#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/SaveGame/SaveGameTypes.h"

#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine
{
    class Scene;

    // Describes a save file on disk (from enumeration)
    struct SaveFileInfo
    {
        std::filesystem::path FilePath;
        SaveGameMetadata Metadata;
        u64 FileSizeBytes = 0;
        // When the file was written. TimestampUTC counts whole seconds, so this orders two saves
        // of the same second.
        std::filesystem::file_time_type WrittenAt{};
        // The header's checksum of everything after it. With WrittenAt it tells whether the file is
        // still the one described here (IsUnchanged): file times alone can be 2 seconds coarse.
        u32 Checksum = 0;
        bool HasThumbnail = false;
        // False for a save this build cannot load: another save format, another
        // game module or another module save version (#1755). It is listed so the
        // player sees it and why; loading it is refused and backs it up. Metadata
        // is empty when the save format is another one.
        bool Compatible = true;
        std::string IncompatibleReason;

        // Whether this save is newer than `other`.
        [[nodiscard]] bool IsNewerThan(const SaveFileInfo& other) const
        {
            if (Metadata.TimestampUTC != other.Metadata.TimestampUTC)
                return Metadata.TimestampUTC > other.Metadata.TimestampUTC;
            return WrittenAt > other.WrittenAt;
        }

        // Whether the file on disk is still the save described here.
        [[nodiscard]] bool IsUnchanged() const;

        // When the save was made, for display (seconds since the epoch, 0 when unknown).
        // TimestampUTC orders saves, so a quick save made after the clock was set back carries a
        // time that has not come yet; the file has the real one. A copied file can be younger
        // than its save, so the earlier of the two is shown.
        [[nodiscard]] i64 ShownTimestampUTC() const;
    };

    // Save/Load operation result
    enum class SaveLoadResult : u8
    {
        Success = 0,
        FileNotFound,
        CorruptedFile,
        ChecksumMismatch,
        DecompressionFailed,
        SerializationFailed,
        NoActiveScene,
        IOError,
        InvalidInput,
        Pending,            // Async save dispatched, result delivered via callback
        UnsupportedVersion, // An .olosave of another FormatVersion; re-save it with the build that wrote it
        Queued              // A load asked for inside a tick: checked, and restored when the tick returns (#2001)
    };

    // The enumerator's name ("UnsupportedVersion"), for logs and messages.
    [[nodiscard]] std::string_view ToString(SaveLoadResult result);

    // What BackUpUnloadableSave did: Copy is the copy it made (empty when the
    // file needed none); Failed is set when the file needed one and the copy
    // could not be made, and nothing may overwrite the file then.
    struct SaveBackup
    {
        std::filesystem::path Copy;
        bool Failed = false;
    };

    // Why the last load failed, worded for the player (#1755). Game thread.
    struct SaveLoadFailure
    {
        SaveLoadResult Result = SaveLoadResult::Success;
        std::string Slot;
        // Empty after a load that succeeded or was queued.
        std::string Message;
        // The copy of the refused save under Saves/Incompatible/, when one was made.
        std::filesystem::path Backup;
    };

    // Which rotation a quick-save or an auto-save joins, and its name in the load list.
    struct RotatingSaveOptions
    {
        // Empty: the slots quicksave_0 to quicksave_2 (autosave_0 to _2). A group has its
        // own three, quicksave_<Group>_0 to _2 (autosave_<Group>_0 to _2), so one
        // playthrough never replaces another's saves, and an auto-save never a quick-save.
        // A valid slot name (letters, digits, '-').
        std::string Group;
        // Empty: "Quick Save" or "Auto Save".
        std::string DisplayName;
        // How long this playthrough has been played, for the load list (the metadata's
        // PlaytimeSeconds). 0: unknown.
        f32 PlaytimeSeconds = 0.0f;
    };

    // Callback for async save completion
    using SaveLoadCompletionCallback = std::function<void(SaveLoadResult result, const std::string& slotName)>;

    // High-level save game manager — public API for saving and loading game state.
    // Handles file naming, directory management, auto-save, quick-save slots,
    // thumbnail capture, and async I/O via the Task system.
    //
    // Save operations (Save, QuickSave, AutoSave) are asynchronous:
    // - Scene capture/serialization happens on the calling thread (must be game thread)
    // - Compression and disk I/O are dispatched to a background worker thread
    // - The completion callback is invoked on the game thread on the next frame
    // - Returns SaveLoadResult::Pending on successful dispatch
    //
    // Load operations (Load, QuickLoad) are synchronous between ticks. Called
    // inside a tick (Scene::DefersCheckpointLoads: a script's OnUpdate, a
    // dialogue action, a visual-script node, a physics contact) they check the
    // file, queue the restore on the scene and return SaveLoadResult::Queued; the
    // scene restores it when the tick returns (#2001).
    class SaveGameManager
    {
      public:
        // Initialize the manager (call once at startup)
        static void Initialize();

        // Shutdown and cleanup (call once at exit)
        static void Shutdown();

        // --- Save Operations ---

        // Save to a named slot (async by default). `playtimeSeconds` is
        // RotatingSaveOptions::PlaytimeSeconds.
        static SaveLoadResult Save(Scene& scene,
                                   const std::string& slotName,
                                   const std::string& displayName = {},
                                   const std::vector<u8>& thumbnailPNG = {},
                                   SaveLoadCompletionCallback callback = nullptr,
                                   f32 playtimeSeconds = 0.0f);

        // Quick-save to an empty slot of the group, else over its oldest save. The files
        // decide, not a counter, so the first save after a restart never replaces the
        // newest one (#2163).
        static SaveLoadResult QuickSave(Scene& scene,
                                        const std::vector<u8>& thumbnailPNG = {},
                                        SaveLoadCompletionCallback callback = nullptr,
                                        const RotatingSaveOptions& options = {});

        // The group of a quick-save or auto-save slot ("quicksave_resort-4_1" and
        // "autosave_resort-4_1" are "resort-4"); empty for an ungrouped one and for any
        // other slot.
        [[nodiscard]] static std::string RotatingSaveGroupOf(std::string_view slotName);

        // Auto-save to an empty auto-save slot of the group, else over its oldest auto-save,
        // as QuickSave does with its own slots.
        static SaveLoadResult AutoSave(Scene& scene,
                                       const std::vector<u8>& thumbnailPNG = {},
                                       SaveLoadCompletionCallback callback = nullptr,
                                       const RotatingSaveOptions& options = {});

        // --- Load Operations ---

        // Load from a named slot
        static SaveLoadResult Load(Scene& scene, const std::string& slotName);

        // Load from the most recent quick-save, whatever its group
        static SaveLoadResult QuickLoad(Scene& scene);

        // Load the save file at `path`: what Load does once the slot is resolved.
        // A save this build cannot load (another save format, game module or module
        // save version, a damaged file, or a world that does not reproduce its
        // recorded digest) is refused with the scene unchanged, copied to
        // Incompatible/ beside it, and explained in GetLastLoadFailure() (#1755).
        static SaveLoadResult LoadFile(Scene& scene, const std::filesystem::path& path);

        // The last Load / LoadFile / QuickLoad's failure; Result is Success after
        // one that succeeded or was queued.
        [[nodiscard]] static const SaveLoadFailure& GetLastLoadFailure();

        // Records the active game module, its save version and the content `scene`
        // is pinned to in a header, as every save this manager writes does. A
        // header without a module (or content) keeps 0 there.
        static void StampGameModule(SaveGameHeader& header, const Scene& scene);

        // Restores a payload LoadFile validated and queued on `scene` during a tick
        // (Scene calls this when the tick returns). Records only a failure in
        // GetLastLoadFailure: a success leaves whatever was asked for since.
        static SaveLoadResult ApplyQueuedLoad(Scene& scene, const std::filesystem::path& path, const std::vector<u8>& payload);

        // Copies the save at `path` to Incompatible/<stem>-<crc32>.olosave beside it
        // when this build cannot load it (its header, its content or a failed
        // checksum), once per distinct file. A loadable or missing file needs no
        // copy, and neither does one whose header matches `replacement` (the save
        // about to overwrite it: an older state of the same world). A save about to
        // overwrite a slot calls it first and is refused when the copy failed.
        static SaveBackup BackUpUnloadableSave(const std::filesystem::path& path, const SaveGameHeader* replacement = nullptr);

        // --- Enumeration ---

        // Enumerate all save files in the save directory.
        //
        // GAME THREAD ONLY. Since #644 this also unions in Steam-Cloud-only slots, and reaching
        // Steam means calling SteamManager, which is game-thread-only (Steamworks is not
        // thread-safe the way an engine worker pool would need). It is a synchronous call that
        // may download cloud files, so it is not free — call it when opening a load menu, not
        // per frame.
        static std::vector<SaveFileInfo> EnumerateSaves();

        // Get info for a specific slot
        static bool GetSaveInfo(const std::string& slotName, SaveFileInfo& outInfo);

        // Read thumbnail PNG from a save file
        static bool ReadThumbnail(const std::string& slotName, std::vector<u8>& outPNG);

        // --- Deletion ---

        // Delete a save file, locally and from Steam Cloud.
        //
        // GAME THREAD ONLY, for the same reason as EnumerateSaves: since #644 it also deletes the
        // cloud copy via SteamManager, which is game-thread-only. Deleting only locally would let
        // the next EnumerateSaves re-download the save the player just removed.
        static bool DeleteSave(const std::string& slotName);

        // --- Auto-Save Configuration ---

        // Set auto-save interval in seconds (0 = disabled)
        static void SetAutoSaveInterval(f32 intervalSeconds);

        // Get current auto-save interval
        static f32 GetAutoSaveInterval();

        // Call every frame during play mode to handle auto-save timing
        static void Tick(f32 deltaTime, Scene& scene);

        // --- Utility ---

        // Get the save directory path
        static std::filesystem::path GetSaveDirectory();

        // Get the file path for a slot name
        static std::filesystem::path GetSaveFilePath(const std::string& slotName);

        // Check if a save file has a valid checksum
        static bool ValidateSave(const std::string& slotName);

        // For tests: a save whose file `fails` answers true for is written in full and then
        // abandoned before it replaces that file, as a full disk or a crash during the write
        // leaves it. Empty (the default): every write goes through.
        static void SetWriteFailureForTesting(std::function<bool(const std::filesystem::path& target)> fails);

        // The save-file extension. PUBLIC because it is part of the on-disk format contract, not
        // an implementation detail: the Steam Cloud mirror (#644) maps "<slot>.olosave" between
        // the flat cloud namespace and the local Saves/ directory, and its tests need the same
        // constant. Re-spelling ".olosave" at each of those sites would be a second copy of a
        // fact that must not drift.
        static constexpr std::string_view kSaveFileExtension = ".olosave";

      private:
        // Capture scene state on the calling thread, then dispatch compression + I/O to background.
        // onWorkerComplete runs on the worker thread after I/O finishes (before game-thread callback).
        // The save is stamped with the current time, or with `notBefore` when that is later.
        static SaveLoadResult SaveAsync(Scene& scene,
                                        const std::string& slotName,
                                        const std::string& displayName,
                                        SaveSlotType slotType,
                                        std::vector<u8> thumbnailPNG,
                                        SaveLoadCompletionCallback callback,
                                        std::function<void()> onWorkerComplete = nullptr,
                                        i64 notBefore = 0,
                                        f32 playtimeSeconds = 0.0f);

        // Ensure save directory exists
        static void EnsureSaveDirectory();

        [[nodiscard]] static std::function<bool(const std::filesystem::path&)> WriteFailureForTesting();

        static std::atomic<f32> s_AutoSaveInterval;
        static std::atomic<f32> s_AutoSaveTimer;
        static std::atomic<bool> s_Initialized;

        static constexpr u32 kRotatingSlots = 3;
        using SlotFlags = std::array<std::atomic<bool>, kRotatingSlots>;

        // Saves to `prefix`0..2: an empty slot, else the oldest save, never the newest.
        static SaveLoadResult SaveRotating(Scene& scene, const std::string& prefix, const std::string& displayName,
                                           SaveSlotType slotType, const std::vector<u8>& thumbnailPNG,
                                           SaveLoadCompletionCallback callback, SlotFlags& inFlight, f32 playtimeSeconds = 0.0f);

        static SlotFlags s_QuickSaveInFlight;
        static SlotFlags s_AutoSaveInFlight;
        // Every save still being written, whatever its slot: Shutdown waits for all of them.
        static std::atomic<u32> s_SavesInFlight;
    };

} // namespace OloEngine
