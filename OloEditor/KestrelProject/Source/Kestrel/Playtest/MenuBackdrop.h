#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"

#include <glm/vec2.hpp>

#include <array>

namespace OloEngine
{
    class Texture2D;
} // namespace OloEngine

// The evening over the valley behind the main menu (issue #2208, the owner's choice of 2026-12-23):
// a picture of the game's own mountain (Assets/Menu/Evening.jpg) that drifts slowly, with a running
// lift and falling snow over it.
//
// A picture and not the valley itself: opening the start scene keeps the game thread busy for
// seconds (4 to 6 s on the owner's PC, #2073), and the menu must answer at once. It costs the same
// on every computer and is there with the menu's first frame.
//
// Everything is a function of the time shown, so two frames at one time are the same and nothing
// has to be stepped or saved.
namespace Kestrel::Menu
{
    class Ui;

    class Backdrop
    {
      public:
        // A rectangle in framebuffer pixels.
        struct Area
        {
            glm::vec2 Min{ 0.0f };
            glm::vec2 Size{ 0.0f };
        };
        // Where the picture lies on a screen of `screen` pixels at `seconds`: it always covers the
        // screen, whatever its shape, and never shows an edge.
        [[nodiscard]] static Area PictureAt(glm::vec2 screen, f64 seconds);

        // The chairs of both ropes, in parts of the picture (0 to 1), and how large each looks: 1 at
        // the valley station, less towards the top.
        struct Chair
        {
            glm::vec2 At{ 0.0f };
            f32 Size = 1.0f;
        };
        static constexpr u32 kChairsPerRope = 26;
        [[nodiscard]] static std::array<Chair, 2 * kChairsPerRope> ChairsAt(f64 seconds);

        // A snowflake, in units of a screen 1080 high (its width follows the screen's).
        struct Flake
        {
            glm::vec2 At{ 0.0f };
            f32 Radius = 1.0f;
            f32 Alpha = 1.0f;
        };
        static constexpr u32 kFlakes = 190;
        [[nodiscard]] static Flake FlakeAt(u32 index, f32 width, f64 seconds);

        // Reads the pictures once: at the shell's start, never while a frame draws. False when one is
        // missing (logged); the menu then stands on a plain evening blue.
        bool Load();
        // Records the picture, the lift, the shade under the text and the snow, before any window.
        void Draw(Ui& ui, f64 seconds) const;

      private:
        OloEngine::Ref<OloEngine::Texture2D> m_Evening;
        OloEngine::Ref<OloEngine::Texture2D> m_Shade;
    };
} // namespace Kestrel::Menu
