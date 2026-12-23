#include "OloEnginePCH.h"

#include "Kestrel/Playtest/PictureScreen.h"
#include "Kestrel/Playtest/StyledMenu.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Task/NamedThreads.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        constexpr f32 kPanelWidth = 540.0f;
        constexpr f32 kDegreesPerPixel = 0.12f;
        // A frame longer than this (a window dragged, a view created) moves the camera no further.
        constexpr f32 kLongestFrame = 0.1f;
        constexpr std::array<u32, 3> kScales{ 1, 2, 4 };
        // The focus slider runs from 1 m to 20 km, each step the same factor further.
        constexpr f32 kFocusDecades = 4.301f;

        [[nodiscard]] i32 FocusStep(const f32 metres)
        {
            return std::clamp(static_cast<i32>(std::lround(std::log10(std::max(metres, 1.0f)) / kFocusDecades * 100.0f)), 0, 100);
        }

        [[nodiscard]] std::string FocusLabel(const f32 metres)
        {
            return metres < 10.0f ? std::format("{:.1f} m", metres) : std::format("{:.0f} m", metres);
        }
    } // namespace

    bool PictureScreen::Enter(Scene& running, Picture::Mode::Folders folders)
    {
        if (!m_Mode.Enter(running, std::move(folders)))
        {
            OLO_CORE_WARN("[Picture] Picture mode needs a scene with a camera and a mountain");
            return false;
        }
        m_Hidden = false;
        m_LeaveWanted = false;
        m_Notches = 0.0f;
        m_LastFrame = Clock::now();
        return true;
    }

    void PictureScreen::Leave()
    {
        // The pointer is the game's while the mode is off.
        if (!IsActive())
            return;
        m_Mode.Leave();
        m_Looking = false;
        UpdatePointer();
    }

    void PictureScreen::SceneEnded()
    {
        if (!IsActive())
            return;
        m_Mode.SceneEnded();
        m_Looking = false;
        UpdatePointer();
    }

    bool PictureScreen::ShowsPanel() const
    {
        return IsActive() && !m_Hidden && m_Mode.CurrentShot() == Picture::Shot::None;
    }

    Picture::CameraInput PictureScreen::ReadInput()
    {
        // From the window itself, as the shell reads the cursor: the shell holds the game's input
        // while the mode is on, so Input answers nothing.
        Picture::CameraInput input;
        auto* app = Application::TryGet();
        auto* window = app && !app->IsHeadless() ? static_cast<GLFWwindow*>(app->GetWindow().GetNativeWindow()) : nullptr;
        if (!window || glfwGetWindowAttrib(window, GLFW_FOCUSED) != GLFW_TRUE)
        {
            m_Looking = false;
            m_Notches = 0.0f;
            return input;
        }
        const auto down = [window](const int key)
        { return glfwGetKey(window, key) == GLFW_PRESS ? 1.0f : 0.0f; };
        input.Move = { down(GLFW_KEY_D) - down(GLFW_KEY_A), down(GLFW_KEY_E) - down(GLFW_KEY_Q), down(GLFW_KEY_W) - down(GLFW_KEY_S) };
        input.Fast = down(GLFW_KEY_LEFT_SHIFT) + down(GLFW_KEY_RIGHT_SHIFT) > 0.0f;
        input.Slow = down(GLFW_KEY_LEFT_CONTROL) + down(GLFW_KEY_RIGHT_CONTROL) > 0.0f;
        input.LensNotches = std::exchange(m_Notches, 0.0f);

        glm::dvec2 mouse{ 0.0 };
        glfwGetCursorPos(window, &mouse.x, &mouse.y);
        const bool looking = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
        // The frame the button goes down only notes where the mouse is.
        if (looking && m_Looking)
            input.LookDegrees = glm::vec2(mouse - m_LastMouse) * kDegreesPerPixel * (m_Mode.View().Get().FovDegrees / 45.0f);
        m_LastMouse = mouse;
        if (looking != m_Looking)
        {
            m_Looking = looking;
            UpdatePointer();
            // Taking hold of the pointer moves it.
            glfwGetCursorPos(window, &m_LastMouse.x, &m_LastMouse.y);
        }
        return input;
    }

    void PictureScreen::UpdatePointer()
    {
        const CursorMode wanted = m_Looking ? CursorMode::Locked : IsActive() && !ShowsPanel() ? CursorMode::Hidden
                                                                                               : CursorMode::Normal;
        // Asked, not remembered: whatever else changed it, the next frame puts it right.
        if (Input::GetCursorMode() != wanted)
            Input::SetCursorMode(wanted);
    }

    void PictureScreen::Frame()
    {
        if (!IsActive())
            return;
        const auto now = Clock::now();
        const f32 seconds = std::clamp(std::chrono::duration<f32>(now - m_LastFrame).count(), 0.0f, kLongestFrame);
        m_LastFrame = now;
        const auto input = ReadInput();
        m_Mode.Update(input, seconds);
        if (std::exchange(m_LeaveWanted, false))
        {
            Leave();
            return;
        }
        UpdatePointer();
    }

    void PictureScreen::KeyPressed(const KeyCode key, Menu::Ui& ui)
    {
        // While a picture is taken the scene and its view are in use; it takes a second or two.
        if (!IsActive() || m_Mode.IsTakingPicture())
            return;
        const bool filming = m_Mode.CurrentShot() != Picture::Shot::None;
        switch (key)
        {
            case Key::F9:
                Leave();
                return;
            case Key::Escape:
                if (filming)
                    m_Mode.StopShot();
                else if (m_Hidden)
                    m_Hidden = false;
                else
                    Leave();
                return;
            case Key::H:
                m_Hidden = !filming && !m_Hidden;
                return;
            case Key::P:
                m_Mode.TakePicture();
                return;
            case Key::F:
                m_Mode.FocusOnMiddle();
                return;
            case Key::N:
                if (m_Mode.CurrentShot() == Picture::Shot::Follow)
                    (void)m_Mode.StartFollowing(/*next=*/true);
                return;
            default:
                if (ShowsPanel())
                    (void)ui.OnKey(key);
                return;
        }
    }

    // ── The panel ───────────────────────────────────────────────────────────

    void PictureScreen::Draw(Menu::Ui& ui)
    {
        // A panel the player hid stays away while a picture is taken too: they may be recording.
        if (!ShowsPanel())
            return;
        if (m_Mode.IsTakingPicture())
        {
            // Not in the picture: that is drawn in a view of its own.
            ui.BeginWindow("PictureTaking", kPanelWidth, /*fillHeight=*/false, /*dim=*/false, Menu::Ui::Place::TopRight);
            ui.Text(std::format("Taking the picture... {:.0f} %", m_Mode.PictureProgress() * 100.0f));
            ui.EndWindow();
            return;
        }

        ui.BeginWindow("PictureMode", kPanelWidth, /*fillHeight=*/false, /*dim=*/false, Menu::Ui::Place::TopRight);
        ui.Title("Picture mode", 0.8f);
        constexpr std::array<std::string_view, 4> tabs{ "Picture", "Light", "Film", "Places" };
        m_Tab = static_cast<Tab>(ui.Tabs(tabs, static_cast<u32>(m_Tab)));
        switch (m_Tab)
        {
            case Tab::Picture:
                DrawPicture(ui);
                break;
            case Tab::Light:
                DrawLight(ui);
                break;
            case Tab::Film:
                DrawFilm(ui);
                break;
            case Tab::Places:
                DrawPlaces(ui);
                break;
        }
        ui.Separator();
        if (const auto& message = m_Mode.LastMessage(); !message.Text.IsEmpty())
        {
            if (message.Caution)
                ui.Warning(message.Text.ToView());
            else
                ui.Text(message.Text.ToView(), Menu::Ink::Accent);
        }
        ui.BeginRow(2);
        if (ui.Button("Hide this (H)"))
            m_Hidden = true;
        // Acted on after the frame: leaving gives the scene back, and it is being drawn now.
        if (ui.Button("Leave (F9)"))
            m_LeaveWanted = true;
        ui.EndRow();
        ui.EndWindow();
    }

    void PictureScreen::DrawPicture(Menu::Ui& ui)
    {
        auto& view = m_Mode.View();
        auto& choices = m_Mode.Choices();
        ui.Note("W A S D move, Q and E go down and up. The right mouse button looks round, the wheel zooms, Shift is fast and Ctrl slow.");
        if (i32 fov = static_cast<i32>(std::lround(view.Get().FovDegrees));
            ui.Slider("Field of view", fov, static_cast<i32>(Picture::PictureCamera::kMinFov), static_cast<i32>(Picture::PictureCamera::kMaxFov), "\u00B0"))
            view.SetFov(static_cast<f32>(fov));
        if (i32 tilt = static_cast<i32>(std::lround(view.Get().At.RollDegrees)); ui.Slider("Tilt", tilt, -45, 45, "\u00B0"))
            view.SetRoll(static_cast<f32>(tilt));
        ui.Toggle("Blur what is not in focus", choices.Blur);
        if (choices.Blur)
        {
            const f32 focus = view.Get().FocusMetres;
            if (i32 step = FocusStep(focus); ui.Slider("Focus", step, 0, 100, FocusLabel(focus), "20000 m"))
                view.SetFocus(std::pow(10.0f, static_cast<f32>(step) * 0.01f * kFocusDecades));
            ui.Slider("Blur", choices.BlurStrength, 1, 10, "");
        }
        if (ui.Button("Focus on the middle (F)"))
            m_Mode.FocusOnMiddle();

        const auto at = std::ranges::find(kScales, choices.Scale);
        const sizet index = at == kScales.end() ? 0 : static_cast<sizet>(at - kScales.begin());
        const glm::uvec2 size = m_Mode.PictureSize();
        if (const i32 step = ui.Stepper("Size", std::format("{} x {}", size.x, size.y), index > 0, index + 1 < kScales.size()); step != 0)
            choices.Scale = kScales[static_cast<sizet>(static_cast<i32>(index) + step)];
        if (ui.Button("Take the picture (P)", true, /*primary=*/true))
            m_Mode.TakePicture();
        if (ui.Button("Open the folder"))
        {
            // Made on the first look, so there is always a folder to open.
            std::error_code error;
            std::filesystem::create_directories(m_Mode.Where().Pictures, error);
            FileDialogs::ShowInFileManager(m_Mode.Where().Pictures);
        }
    }

    void PictureScreen::DrawRuns(Menu::Ui& ui)
    {
        bool runs = m_Mode.IsRunning();
        const bool may = runs || m_Mode.CanRun();
        if (ui.Toggle("The mountain runs", runs, may))
            m_Mode.SetRunning(runs);
        if (!may)
            ui.Note("The clock is on its way to the time you chose, so the mountain waits.");
        else if (m_Mode.IsRunning())
            ui.Note(m_Mode.RunsAtWatchSpeed() ? "At the pace of life. Your own speed comes back when you leave." : "At speed 1. Your own speed comes back when you leave.");
    }

    void PictureScreen::DrawLight(Menu::Ui& ui)
    {
        auto& choices = m_Mode.Choices();
        ui.Slider("Brightness", choices.Brightness, -10, 10, "");
        ui.Toggle("Another time of day", choices.OwnTime);
        if (choices.OwnTime)
            ui.Slider("Time", choices.QuarterHour, 0, 95, std::format("{:02}:{:02}", choices.QuarterHour / 4, choices.QuarterHour % 4 * 15), "00:00");
        const i32 weather = static_cast<i32>(choices.Sky);
        if (const i32 step = ui.Stepper("Weather", Picture::WeatherLabel(choices.Sky), weather > 0,
                                        weather + 1 < static_cast<i32>(Picture::Weather::Count), m_Mode.HasWeather());
            step != 0)
            choices.Sky = static_cast<Picture::Weather>(weather + step);
        ui.Note("Time and weather are only for your pictures. The mountain keeps its own.");
        ui.Separator();
        DrawRuns(ui);
    }

    void PictureScreen::DrawFilm(Menu::Ui& ui)
    {
        auto& choices = m_Mode.Choices();
        ui.Note("Start your recording program, then one of these. The panel and the pointer go, and Esc ends the film.");
        DrawRuns(ui);
        ui.Separator();

        const i32 places = m_Mode.FlightPoints();
        ui.Caps("Flight");
        ui.Text(places == 0   ? std::string("Go to where the flight begins and add the view, then to the next place.")
                : places == 1 ? std::string("1 view. Add at least one more.")
                              : std::format("{} views", places));
        ui.BeginRow(2);
        if (ui.Button("Add this view", places < Picture::Mode::kMaxFlightPoints))
            (void)m_Mode.AddFlightPoint();
        if (ui.Button("Remove the last", places > 0))
            m_Mode.RemoveFlightPoint();
        ui.EndRow();
        ui.Slider("Length", choices.FlightSeconds, 5, 60, " s");
        if (ui.Button("Fly", places >= 2, /*primary=*/true))
            (void)m_Mode.StartFlight();

        ui.Separator();
        ui.Caps("Turn");
        ui.Slider("Once round in", choices.TurnSeconds, 20, 180, " s");
        ui.Toggle("The other way round", choices.TurnLeft);
        if (ui.Button("Turn round the middle"))
            (void)m_Mode.StartTurn();

        ui.Separator();
        ui.Caps("Follow");
        const i32 subject = static_cast<i32>(choices.Follow);
        if (const i32 step = ui.Stepper("Who", Picture::SubjectLabel(choices.Follow), subject > 0, subject + 1 < static_cast<i32>(Picture::Subject::Count));
            step != 0)
            choices.Follow = static_cast<Picture::Subject>(subject + step);
        if (ui.Button("Follow the nearest (N: the next)"))
            (void)m_Mode.StartFollowing();
    }

    void PictureScreen::DrawPlaces(Menu::Ui& ui)
    {
        if (ui.Button("Save this view", true, /*primary=*/true))
            (void)m_Mode.SavePlace();
        const i32 count = m_Mode.PlaceCount();
        if (count == 0)
        {
            ui.Note("Views you save are here the next time too, in every resort on this mountain.");
            return;
        }
        // Acted on after the list: a click changes it.
        i32 go = -1;
        i32 remove = -1;
        constexpr i32 kShown = 8;
        const bool scrolls = count > kShown;
        if (scrolls)
            ui.BeginScroll("Places", 460.0f);
        for (i32 i = 0; i < count; ++i)
        {
            ui.BeginRow(2, 0.65f);
            if (ui.Button(std::format("View {}", i + 1)))
                go = i;
            if (ui.Button("Delete"))
                remove = i;
            ui.EndRow();
        }
        if (scrolls)
            ui.EndScroll();
        if (go >= 0)
            m_Mode.GoToPlace(go);
        else if (remove >= 0)
            m_Mode.DeletePlace(remove);
    }
} // namespace Kestrel
