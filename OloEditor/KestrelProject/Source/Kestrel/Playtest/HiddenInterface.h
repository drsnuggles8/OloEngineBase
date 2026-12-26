#pragma once

// The running game with nothing drawn over it (issue #2347), for a player who records it with a
// program of their own: no panel, message, sign, map overlay, piste line, tool mark or pointer.
// Unlike in picture mode (PictureScreen.h) the game goes on, from its own camera.
//
//   F10   in and out; also from the pause menu
//   Esc   back, and nothing else
//
// Presentation only: the scene draws through ScenePresentationOverride, which no save and no digest
// sees. The HUD's scripts run on, so nothing they show is lost; they ask Interface_GetHidden and then
// take only what moves the camera and the clock (InterfaceState.cs). Game thread only.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/KeyCodes.h"
#include "OloEngine/Core/Ref.h"

#include <string_view>
#include <utility>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
    struct ScenePresentationOverride;
} // namespace OloEngine

namespace Kestrel
{
    class HiddenInterface
    {
      public:
        // The line that names the key: once each time the game is started.
        static constexpr f32 kHintSeconds = 2.0f;
        // The clock stands still for a frame between the parts of a long way to a chosen time. Only
        // a stop that lasts is one the player has to know about.
        static constexpr f32 kStopSeconds = 0.5f;

        // How many saves have ended, and whether the last one failed.
        struct Saves
        {
            u32 Ended = 0;
            bool Failed = false;
        };

        static void Register(OloEngine::GameModuleRegistry& registry);
        // What the scene is drawn with meanwhile.
        [[nodiscard]] static OloEngine::ScenePresentationOverride Look();

        HiddenInterface() = default;
        ~HiddenInterface();
        HiddenInterface(const HiddenInterface&) = delete;
        HiddenInterface& operator=(const HiddenInterface&) = delete;

        // False when it is hidden already or something else shows the scene its own way.
        bool Hide(OloEngine::Scene& running, u32 savesEnded = 0);
        // Everything as it was.
        void Show();
        // The scene is going away or was replaced: nothing of it is touched any more.
        void SceneEnded();
        [[nodiscard]] bool IsActive() const
        {
            return m_Scene != nullptr;
        }

        // After each drawn frame of the running scene, hidden or not. A save that failed and a clock that
        // stopped by itself bring the interface back: the player has to see why.
        void Frame(const OloEngine::Scene& running, f32 seconds, const Saves& saves);
        // True once after the interface came back, however it did.
        [[nodiscard]] bool TakeCameBack()
        {
            return std::exchange(m_CameBack, false);
        }
        // A key the front end is offered first. True when it ends here. The camera's and the clock's
        // keys are the scripts', which read them for themselves.
        bool KeyPressed(OloEngine::KeyCode key);
        // What the player is told now; mostly nothing.
        [[nodiscard]] std::string_view Hint() const;

      private:
        void UpdatePointer();
        [[nodiscard]] static bool HasStoppedByItself(const OloEngine::Scene& scene);

        // Held: the host drops a scene before it says that another one runs.
        OloEngine::Ref<OloEngine::Scene> m_Scene;
        u32 m_SavesEnded = 0;
        // How long the clock has stood since it stopped by itself, while the interface was as it is now.
        f32 m_StoppedFor = 0.0f;
        bool m_StopIsKnown = false; // the player saw this stop before they hid the interface
        f32 m_HintLeft = kHintSeconds;
        bool m_PointerHidden = false;
        bool m_CameBack = false;
    };
} // namespace Kestrel
