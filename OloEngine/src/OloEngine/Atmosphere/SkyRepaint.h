#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <array>

namespace OloEngine
{
    // When the sky's cube map has to be painted again (issue #2190).
    //
    // Painting it in every frame while the clock runs costs six face renders, a
    // mip chain and their state changes for a change nobody can see: at KESTREL's
    // speed 1 the sun moves a tenth of its own width in a second. So the sky of now
    // is compared with the one the picture was painted for, in steps of what an eye
    // can just notice, and a new picture is painted when they are a step apart: into
    // a second cube map, a face or more per frame, and shown when it is whole. One
    // step is all that ever changes at once.

    // What a sky looks like, small enough to compare in every frame.
    struct SkyLook
    {
        static constexpr u32 kProbes = 11;
        // The light from fixed heights and angles to the sun's compass direction.
        std::array<glm::vec3, kProbes> Light{};
        glm::vec3 SunDirection = glm::vec3(0.0f, 1.0f, 0.0f);
        glm::vec3 MoonDirection = glm::vec3(0.0f, -1.0f, 0.0f);
        f32 StarTurn = 0.0f; // radians
        // How far each may move before it is seen to; 0 = it is not in the picture.
        f32 SunStep = 0.0f;
        f32 MoonStep = 0.0f;
        f32 StarStep = 0.0f;
    };

    // How far two skies are apart, in steps that can just be noticed: below 1 the
    // one may stand for the other. A step is kNoticeableLight of the light from any
    // probe, or the movement the looks give for the sun, the moon and the stars.
    [[nodiscard]] f32 SkyDifference(const SkyLook& a, const SkyLook& b);

    // The same for the light alone, wherever the sun, the moon and the stars are:
    // what the weather is compared by.
    [[nodiscard]] f32 SkyLightDifference(const SkyLook& a, const SkyLook& b);

    // How many noticeable steps a fade from one sky to the other takes: what the
    // blend of the ambient light is drawn by. A fade does not move the sun, the moon
    // or a star, it dims the one here and brightens the one there; so a movement
    // counts too, though never for more than one light that goes and one that comes.
    [[nodiscard]] f32 SkyFadeSteps(const SkyLook& a, const SkyLook& b);

    // The change of light that moves a middle grey of an 8-bit picture by one level:
    // 1 / 128 of its value, which is 2.2 times as much before the display's curve.
    inline constexpr f32 kNoticeableLight = 0.015f;

    // Which faces of the hidden cube map to paint in this frame.
    class SkyPaintPlan
    {
      public:
        struct Step
        {
            bool Starts = false; // take the sky of now for the picture that begins
            u32 FirstFace = 0;
            u32 FaceCount = 0;      // 0 = paint nothing
            bool Completes = false; // the picture is whole after these faces: show it
        };

        // Once per frame. `behind` is the difference between the sky of now and the
        // shown picture, `perFrame` the difference between this frame's sky and the
        // last frame's, both from SkyDifference. A picture is spread over as many
        // frames as the sky takes to move a step, six at most; a sky that moves a
        // step in a frame is painted whole in every frame.
        [[nodiscard]] Step Advance(f32 behind, f32 perFrame);

        // The picture under way is of no use any more.
        void Abandon()
        {
            m_NextFace = 0;
        }

        [[nodiscard]] bool IsPainting() const
        {
            return m_NextFace > 0;
        }

      private:
        u32 m_NextFace = 0; // 0 = no picture under way
    };
} // namespace OloEngine
