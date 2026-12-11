#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/SaveGame/SaveGameTypes.h"

#include <vector>

namespace OloEngine
{
    class Scene;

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
        // otherwise malformed blob fails and leaves the scene untouched.
        static bool RestoreSceneState(Scene& scene, const std::vector<u8>& data);
    };

} // namespace OloEngine
