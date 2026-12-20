// =============================================================================
// FuzzUserSettingsYaml.cpp
//
// libFuzzer harness for `UserSettings::Parse` (issue #1759): a player's
// per-user settings file, which any program or a half-written save can leave
// in any state. Parse must answer every input with File or
// DefaultsAfterError and never throw, crash or read past the bytes; the bytes
// go unmodified through yaml-cpp and then the schema code.
// =============================================================================

#include "OloEnginePCH.h"
#include "OloEngine/Core/UserSettings.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    // A settings file is a few hundred bytes; 1 MB bounds yaml-cpp's work under ASan.
    if (size > 1024 * 1024)
        return 0;
    (void)OloEngine::UserSettings::Parse(std::string_view(reinterpret_cast<const char*>(data), size));
    return 0;
}
