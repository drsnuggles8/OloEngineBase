#pragma once

// Shared pieces of Kestrel-Tests, KESTREL's own GoogleTest target (issue #1731).
// It is built only with -DOLO_GAME_PROJECT=KestrelProject and is the one place
// KESTREL's code is tested; OloEngine-Tests never links the module.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Core/Timestep.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <gtest/gtest.h>

#include <filesystem>

#ifndef OLO_GAME_PROJECT_DIR
#error "OLO_GAME_PROJECT_DIR must be defined by the test target's CMake (cmake/GameModule.cmake)"
#endif
#ifndef OLO_TEST_EDITOR_ROOT
#error "OLO_TEST_EDITOR_ROOT must be defined by the test target's CMake (cmake/GameModule.cmake)"
#endif

namespace Kestrel::Tests
{
    [[nodiscard]] inline std::filesystem::path ProjectDirectory()
    {
        return std::filesystem::path{ OLO_GAME_PROJECT_DIR };
    }

    [[nodiscard]] inline std::filesystem::path RepositoryRoot()
    {
        return std::filesystem::path{ OLO_TEST_EDITOR_ROOT }.parent_path();
    }

    // A headless scene driven by the real Scene::OnUpdateRuntime, with the KESTREL
    // project open (KestrelTestMain opens it once for the process), so the module
    // is active exactly as it is in the editor and the runtime.
    class KestrelSceneTest : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            m_Scene = OloEngine::Scene::Create();
            // No GL context in this process: keep OnUpdateRuntime out of the renderer.
            m_Scene->SetRenderingEnabled(false);
            OloEngine::Renderer3D::ResetFrameCamera();
            OloEngine::Renderer3D::ResetSceneState();
        }

        void TearDown() override
        {
            m_Scene.Reset();
            OloEngine::Renderer3D::ResetSceneState();
        }

        void RunFrames(u32 count, f32 dtSeconds = kStep)
        {
            for (u32 i = 0; i < count; ++i)
                m_Scene->OnUpdateRuntime(OloEngine::Timestep{ dtSeconds });
        }

        static constexpr f32 kStep = 1.0f / 60.0f;
        OloEngine::Ref<OloEngine::Scene> m_Scene;
    };
} // namespace Kestrel::Tests
