#pragma once

#include "Kestrel/Picture/PictureMode.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/KeyCodes.h"

#include <glm/glm.hpp>

#include <chrono>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

// The player's side of picture mode (issue #2183): its panel in the styled UI, the keys, the mouse
// and the pointer. The playtest shell (PlaytestShell.cpp) calls it; Picture::Mode does the work.
//
//   F9        in and out; also from the pause menu
//   W A S D, Q E, right mouse, wheel, Shift, Ctrl   the camera
//   P         take a picture    F   focus on the middle    H   hide or show the panel
//   N         follow the next   Esc  end the film, show the panel, or leave
namespace Kestrel
{
    namespace Menu
    {
        class Ui;
    } // namespace Menu

    class PictureScreen
    {
      public:
        enum class Tab : u8
        {
            Picture,
            Light,
            Film,
            Places
        };

        // False when the running scene has no mountain to take pictures of. The pictures and
        // places go to the player's own folders unless a test names others.
        bool Enter(OloEngine::Scene& running, Picture::Mode::Folders folders = { Picture::PicturesFolder(), Picture::PlacesFile() });
        void Leave();
        void SceneEnded();
        [[nodiscard]] bool IsActive() const
        {
            return m_Mode.IsActive();
        }

        // After each drawn frame: the camera, the film, the picture.
        void Frame();
        // The panel, while there is one to show. Records nothing else: a hidden panel leaves the
        // screen to the mountain.
        void Draw(Menu::Ui& ui);
        // Every key belongs to the mode while it is on; the panel's own (arrows, Enter) go to `ui`.
        void KeyPressed(OloEngine::KeyCode key, Menu::Ui& ui);
        // A wheel notch that was not over the panel.
        void Zoom(f32 notches)
        {
            m_Notches += notches;
        }
        // Whether the mouse turns the camera now: its position is then no place on the screen.
        [[nodiscard]] bool IsLooking() const
        {
            return m_Looking;
        }
        // For tests and captures.
        [[nodiscard]] Picture::Mode& Mode()
        {
            return m_Mode;
        }
        void Show(Tab tab)
        {
            m_Tab = tab;
        }
        [[nodiscard]] bool ShowsPanel() const;

      private:
        using Clock = std::chrono::steady_clock;

        [[nodiscard]] Picture::CameraInput ReadInput();
        void UpdatePointer();
        void DrawPicture(Menu::Ui& ui);
        void DrawLight(Menu::Ui& ui);
        void DrawFilm(Menu::Ui& ui);
        void DrawPlaces(Menu::Ui& ui);
        void DrawRuns(Menu::Ui& ui);

        Picture::Mode m_Mode;
        Tab m_Tab = Tab::Picture;
        bool m_Hidden = false;
        bool m_LeaveWanted = false;
        Clock::time_point m_LastFrame{};
        f32 m_Notches = 0.0f;
        bool m_Looking = false;
        glm::dvec2 m_LastMouse{ 0.0 };
        OloEngine::CursorMode m_Pointer = OloEngine::CursorMode::Normal;
    };
} // namespace Kestrel
