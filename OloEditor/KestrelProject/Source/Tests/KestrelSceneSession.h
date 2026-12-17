#pragma once

#include "OloEngine/Scene/Scene.h"

namespace Kestrel::Tests
{
    // Declare after the owning scene reference so even a failed fixture or
    // trace preparation clears the script context before the scene dies.
    class SceneSession
    {
      public:
        explicit SceneSession(OloEngine::Scene& scene) : m_Scene(scene)
        {
            m_Scene.OnRuntimeStart();
        }

        ~SceneSession()
        {
            m_Scene.OnRuntimeStop();
        }

        SceneSession(const SceneSession&) = delete;
        SceneSession& operator=(const SceneSession&) = delete;

      private:
        OloEngine::Scene& m_Scene;
    };
} // namespace Kestrel::Tests
