#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/SaveGame/SaveGameTypes.h"

#include <vector>

namespace OloEngine
{
    class Scene;

    enum class SaveGameRestoreResult : u8
    {
        Restored,
        // Malformed, truncated, unknown content, or refused by a block's reader.
        Refused,
        // Written by another game module, by none while one is active, or under
        // another module save version (#1755). Not migrated.
        IncompatibleModuleVersion,
        // The staged world does not reproduce the save's state digest (#1755).
        StateMismatch,
        // Asked for during teardown or another restore's commit: not the save's fault.
        Busy,
        // The world was replaced, and then a script's ISaveable reader refused its
        // block. Those readers run against the live script instances, after the
        // commit, so no validation can run them earlier.
        PartiallyRestored
    };

    // Captures and restores full scene state (components + settings) to/from binary.
    // Used by SaveGameManager for saving/loading game states.
    class SaveGameSerializer
    {
      public:
        // The largest component block either side accepts (#1979): the bytes after a
        // block's typeHash and size fields, framing included (a module block's two
        // identifying hashes count). The reader refuses a larger block, so the writer
        // fails the capture, naming the component, instead of writing one.
        static constexpr u32 kMaxComponentBlockBytes = 100u * 1024u * 1024u;
        // What a native game module's save serializer may write for one component:
        // the block bound less the module and component hashes the block starts with.
        static constexpr u32 kMaxModuleComponentPayloadBytes = kMaxComponentBlockBytes - 2u * sizeof(u32);

        // Capture all entity components + scene settings to binary blob.
        // outEntityCount receives the number of entities the blob holds, which
        // excludes runtime-owned entities (#1712), so a header or a slot list
        // never counts the dialogue UI or debris the save left out.
        static std::vector<u8> CaptureSceneState(Scene& scene, u32* outEntityCount = nullptr);

        // Clear scene and restore entities + settings from a blob written by
        // CaptureSceneState in this build (kSaveGameFormatVersion; the file header is
        // checked before this is called). Every settings struct and every component is a
        // length-prefixed block that must be consumed exactly, so a truncated or
        // otherwise malformed blob fails and leaves the scene untouched. So does a
        // blob of another game module or module save version, and one whose staged
        // world does not reproduce the state digest it recorded (#1755).
        static SaveGameRestoreResult Restore(Scene& scene, const std::vector<u8>& data);
        // Everything Restore checks, staged and discarded: the scene is never
        // touched. Restored means a Restore of the same blob into the same scene
        // would commit. A load queued from inside a tick runs this first, so its
        // caller hears of a bad save at once (#2001).
        static SaveGameRestoreResult Validate(Scene& scene, const std::vector<u8>& data);
        // Restore(...) == SaveGameRestoreResult::Restored.
        static bool RestoreSceneState(Scene& scene, const std::vector<u8>& data);

      private:
        static SaveGameRestoreResult RestoreOrValidate(Scene& scene, const std::vector<u8>& data, bool commit);
    };

} // namespace OloEngine
