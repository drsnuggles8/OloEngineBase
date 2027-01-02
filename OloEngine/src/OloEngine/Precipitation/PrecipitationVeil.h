#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Precipitation/PrecipitationView.h"

#include <glm/glm.hpp>

namespace OloEngine
{
    struct PrecipitationSettings;

    // What heavy snow adds to the picture beyond its flakes, without more particles (#2308): two sheets of
    // blurred falling snow in the middle distance, and haze that closes in with the distance, thicker in banks that blow through.
    // The fog pass draws both (include/SnowVeil.glsl), so they need the scene's fog.
    //
    // A sheet is a pattern that lies over the picture and moves as a flake at its distance, in the middle of
    // the picture, would: falling, carried with the camera and held down the screen like the flakes
    // (PrecipitationView.h). It therefore never climbs where they do not.
    class PrecipitationVeil
    {
      public:
        static constexpr glm::vec2 kSheetDistance{ 30.0f, 55.0f }; // metres, the near sheet and the far one
        // A sheet repeats after this many of its cells, and so do the banks of haze after theirs. SnowVeil.glsl has the same.
        static constexpr f32 kPeriod = 256.0f;
        static constexpr f32 kBankMetres = 900.0f; // from one bank of haze to the next, about. SnowVeil.glsl has the same

        // How much of a storm a snowfall of this intensity (0-1) is: nothing for a few flakes, about a quarter
        // for a steady snowfall of half the intensity, 1 for the heaviest.
        [[nodiscard]] static f32 StormShare(f32 intensity);

        // Of that share, what only a storm has: nothing up to a steady snowfall, 1 for the heaviest.
        [[nodiscard]] static f32 StormAlone(f32 share);

        // How large a cell of a sheet is, in half heights of the picture. SnowVeil.glsl has the same.
        [[nodiscard]] static f32 CellSize(f32 distance)
        {
            return 1.5f / distance;
        }

        struct Moment
        {
            f32 Intensity = 0.0f; // that falls now
            glm::vec3 WindDirection{ 1.0f, 0.0f, 0.0f };
            f32 WindSpeed = 0.0f;
            f32 Seconds = 0.0f;
            bool Standing = false; // nothing falls or blows; the camera may still move
            bool AtOnce = false;   // the weather changes without a transition
        };

        void Update(const PrecipitationSettings& settings, const PrecipitationView& before, const PrecipitationView& now, const Moment& moment);

        // FogUBOData::SnowSheets, SnowScroll and SnowBanks.
        [[nodiscard]] const glm::vec4& GetSheets() const
        {
            return m_Sheets;
        }
        [[nodiscard]] const glm::vec4& GetScroll() const
        {
            return m_Scroll;
        }
        [[nodiscard]] const glm::vec4& GetBanks() const
        {
            return m_Banks;
        }
        [[nodiscard]] bool IsVisible() const
        {
            return m_Sheets.x > 0.0f || m_Sheets.y > 0.0f || m_Banks.w > 0.0f;
        }

      private:
        f32 m_Strength = 0.0f;                            // StormShare of what falls, 0 for what is no snow
        glm::vec4 m_Sheets{ 0.0f, 0.0f, kSheetDistance }; // x, y = how thick the near and the far sheet are, zw = their distance
        glm::vec4 m_Scroll{ 0.0f };                       // xy = how far the near sheet has moved, in half heights, zw = the far one
        glm::vec4 m_Banks{ 0.0f };                        // xy = how far the haze has blown, in banks, z = how far from straight down a storm's flakes go over the picture, in radians, w = how thick the haze is
    };
} // namespace OloEngine
