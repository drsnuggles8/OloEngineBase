#pragma once

// What one scene holds on behalf of the game module (issue #1731): the queue of
// submitted commands and the store of published state views. Created on first use
// (Scene::GetGameState), never copied: the runtime copy made on Play starts with
// an empty queue and no published views, like every other piece of runtime state.

#include "OloEngine/Project/GameModule/GameCommands.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameStateViews.h"

#include <functional>
#include <memory>

namespace OloEngine
{
    class GameTraceRecorder;

    struct GameSceneState
    {
        GameCommandQueue Commands;
        GameStateViewStore Views;
        // Holds the exact database (or refusal) the world started with.
        Ref<GameContentState> Content;
        // The module's NewWorld ran for this scene (Scene::PrepareNewGameWorld).
        bool WorldPrepared = false;
        // Called at the end of every simulation step, after its systems: where a
        // trace recorder takes its checkpoints (GameTrace.h). Empty when nothing
        // records.
        std::function<void(Scene&)> AfterStep;
        // The trace recorder watching this scene, if any (GameTraceRecorder::Find).
        std::shared_ptr<GameTraceRecorder> Recorder;
    };
} // namespace OloEngine
