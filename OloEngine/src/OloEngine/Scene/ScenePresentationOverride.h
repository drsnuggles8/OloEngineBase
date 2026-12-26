#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <memory>
#include <optional>

namespace OloEngine
{
    class Scene;
    enum class WeatherStateId : i32;
    struct PostProcessSettings;

    // A picture's own sky (ScenePresentationOverride::Weather).
    struct PictureSky
    {
        // The scene's preset for this state, and what is changed in it: a game that drives
        // its presets from a climate leaves the last day's numbers in them.
        WeatherStateId State{};
        std::optional<f32> CloudCoverage; // 0 to 1
        std::optional<f32> SunDimming;    // 0 to 1
        // 0 to 1; none falls at 0. Rain in the rain and storm states, snow in the snow state.
        std::optional<f32> Precipitation;
    };

    // A picture's own depth of field (ScenePresentationOverride::DepthOfField).
    struct PictureBlur
    {
        f32 FocusMetres = 10.0f;
        // The distance from the focus at which the blur is full.
        f32 RangeMetres = 5.0f;
        // The full blur's radius in pixels of a picture 1080 lines high. Every other size
        // scales it, so a picture has the same blur at every size.
        f32 RadiusAt1080 = 3.0f;
    };

    // How a running scene is drawn while someone takes pictures of it, instead of how the game
    // shows it (Scene::SetPresentationOverride): a free camera, the picture's own time of day,
    // weather, brightness and blur, and no interface.
    //
    // Presentation only. The scene applies it around the drawing of each frame and puts
    // everything back before that call returns, so a simulation step, a script, a save and a
    // state digest never see any of it, and clearing it leaves no trace. It is not copied or
    // saved with the scene. The game's own camera entity keeps its place meanwhile.
    //
    // With OwnView off the game is shown as it always is, only without its interface: for a player
    // who records it with a program of their own.
    struct ScenePresentationOverride
    {
        // False: the game's own camera, light and lens. Only "What is left out" below applies, and
        // nothing between here and there is read.
        bool OwnView = true;

        // ── Camera ──────────────────────────────────────────────────────
        // Absolute world metres (Scene::RebasedToAbsolute), so a floating-origin rebase does not
        // move it. The world stays streamed and rebased around the game's camera: both change
        // what a save holds.
        glm::vec3 Position{ 0.0f };
        glm::quat Orientation{ 1.0f, 0.0f, 0.0f, 0.0f }; // looks along its own -Z
        f32 VerticalFovRadians = 0.785398f;
        f32 NearClip = 0.1f;
        f32 FarClip = 1000.0f;

        // ── Light ───────────────────────────────────────────────────────
        // The sun's hour, 0 to 24, on the scene's own day of the year. Unset: the scene's.
        std::optional<f32> TimeOfDayHours;
        // A sky of the picture's own, at once instead of blended in. The wind stays the world's
        // when the game supplies it, and no snow is accumulated by it. Unset: the scene's
        // weather. Needs a WeatherStateComponent.
        std::optional<PictureSky> Weather;
        // Brightness in stops over the scene's own exposure, automatic or fixed.
        f32 ExposureStops = 0.0f;

        // ── Lens ────────────────────────────────────────────────────────
        // Unset: nothing is blurred, whatever the quality preset asks.
        std::optional<PictureBlur> DepthOfField;

        // ── What is left out ────────────────────────────────────────────
        // The scene's own interface. The screen overlay (Scene::SetUIOverlay) still draws.
        bool HideUI = true;
        // Entities with one of these names are out of the picture: markers, previews, overlays.
        TArray<FString> HiddenEntities;

        // The post-processing a view `height` pixels high draws with, over `post`. Vignette and
        // chromatic aberration are switched off: they are measured from the middle of a frame, so
        // a picture put together from tiles could not have them.
        void ApplyTo(PostProcessSettings& post, u32 height) const;
        [[nodiscard]] glm::mat4 CameraTransform(const Scene& scene) const;
        [[nodiscard]] glm::mat4 Projection(f32 aspect) const;
        // False for a camera or a lens that cannot be drawn (not finite, a flipped range).
        [[nodiscard]] bool IsUsable() const;
    };

    // Applies an override's light, lens and interface to `scene` and the active view for its
    // lifetime. The scene uses it around the drawing of a frame; the camera and the hidden
    // entities are the scene's part (Scene::RenderRuntime).
    class ScopedScenePresentation
    {
      public:
        ScopedScenePresentation(Scene& scene, const ScenePresentationOverride& presentation, u32 height);
        ~ScopedScenePresentation();
        ScopedScenePresentation(const ScopedScenePresentation&) = delete;
        ScopedScenePresentation& operator=(const ScopedScenePresentation&) = delete;

      private:
        struct Saved;
        Scene& m_Scene;
        std::unique_ptr<Saved> m_Saved;
    };
} // namespace OloEngine
