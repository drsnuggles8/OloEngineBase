#pragma once

// The one line an app needs to hand the linked game module to the engine
// (issue #1731).
//
// Include this in the translation unit that defines CreateApplication, and call
// OLO_REGISTER_LINKED_GAME_MODULE() before the Application is constructed. It is a
// macro rather than a function because what it expands to depends on how the
// TARGET was configured: a target that links a game module inherits
// OLO_GAME_MODULE_NAME from it (cmake/GameModule.cmake), and only such a target may
// reference RegisterGameModule, which no other library defines. An inline function
// would have two different bodies across the engine's translation units.

#include "OloEngine/Project/GameModule/GameModuleHost.h"

#ifdef OLO_GAME_MODULE_NAME
#define OLO_REGISTER_LINKED_GAME_MODULE() \
    ::OloEngine::GameModuleHost::RegisterLinkedModule(OLO_GAME_MODULE_NAME, &::OloEngine::RegisterGameModule)
#else
#define OLO_REGISTER_LINKED_GAME_MODULE() ::OloEngine::GameModuleHost::RegisterNoLinkedModule()
#endif
