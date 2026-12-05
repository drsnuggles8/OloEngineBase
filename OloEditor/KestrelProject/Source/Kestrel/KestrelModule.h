#pragma once

// KESTREL's native game module: the entry point the engine calls, and the one place
// that lists what the module is made of. See ../CMakeLists.txt for how it is built
// and docs/guides/native-game-module.md for what belongs here.
//
// The entry point itself is OloEngine::RegisterGameModule, declared by the engine
// (OloEngine/Project/GameModule/GameModule.h) and defined in KestrelModule.cpp.

#include <string_view>

namespace Kestrel
{
    // The name Kestrel.oloproj asks for in `GameModule:`. Decided by this module's
    // CMake target (olo_add_game_module(Kestrel ...)); repeated here for the tests.
    inline constexpr std::string_view kModuleName = "Kestrel";
} // namespace Kestrel
