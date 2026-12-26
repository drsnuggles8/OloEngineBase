#pragma once

#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"

#include <gtest/gtest.h>

#include <chrono>

namespace OloEngine::Tests
{
    // Renders frames until a changed layer's plants stand. A worker places them, so how many
    // frames that takes depends on the machine, and a fixed count is too few on a fast GPU or
    // minutes too many on a software one. The deadline is for a hang: one frame that compiles
    // its shaders on a slow software rasteriser takes a minute or more.
    template<typename RunOneFrame>
    void WaitForPlants(Entity terrain, RunOneFrame runOneFrame)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(10);
        do
        {
            runOneFrame();
            const auto& foliage = terrain.GetComponent<FoliageComponent>();
            if (foliage.m_Renderer && !foliage.m_NeedsRebuild && !foliage.m_Renderer->IsRebuilding())
                return;
        } while (std::chrono::steady_clock::now() < deadline);
        FAIL() << "the plants were not placed within ten minutes";
    }
} // namespace OloEngine::Tests
