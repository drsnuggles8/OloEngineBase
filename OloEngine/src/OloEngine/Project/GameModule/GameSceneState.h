#pragma once

// What one scene holds on behalf of the game module (issue #1731): the queue of
// submitted commands and the store of published state views. Created on first use
// (Scene::GetGameState), never copied: the runtime copy made on Play starts with
// an empty queue and no published views, like every other piece of runtime state.

#include "OloEngine/Project/GameModule/GameCommands.h"
#include "OloEngine/Project/GameModule/GameStateViews.h"

namespace OloEngine
{
    struct GameSceneState
    {
        GameCommandQueue Commands;
        GameStateViewStore Views;
    };
} // namespace OloEngine
