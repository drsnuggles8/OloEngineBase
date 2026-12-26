#pragma once

// How a built piste is marked on the mountain in normal play (#2206): a prepared surface a shade
// darker and bluer than the snow beside it, and a line in the piste's difficulty colour along both
// edges. From farther away the lines get wider and the whole piste takes the colour, with arrow
// heads that point downhill: one for the easiest grade, two and three for the harder ones, so the grade
// does not depend on colour alone. A closed piste has broken lines and no prepared surface.
//
// The marks tint the ground (OloEngine/Terrain/GroundMark.h), so they have its light and shadow. The
// numbered markers and signs beside the piste are #2186's, the snow's own surface #2165's.
//
// Presentation only (G-17): derived from the piste network, never saved, read by no simulation.
// Every distance and strength here is a proposal (EXP-05).

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/UUID.h"
#include "OloEngine/Terrain/GroundMark.h"

#include <glm/glm.hpp>

#include <array>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace OloEngine
{
    class Scene;
}

namespace Kestrel::PisteMarks
{
    // The marks' entity name: a picture can leave them out (the picture mode's "Piste lines").
    inline constexpr std::string_view kMarkName = "Piste Mark";

    // One piste's stretch between two of its junctions: one mark for each detail.
    struct Band
    {
        u64 Segment = 0;
        // The centre line, in absolute metres on X/Z, from the top.
        OloEngine::TArray<OloEngine::GroundBandPoint> Line;
        // Metres from the piste's start to the line's first point, and the ground's heights under it.
        f32 Start = 0.0f;
        f32 Low = 0.0f;
        f32 High = 0.0f;
        glm::vec3 Color{ 0.5f };
        // 1 for the easiest grade of the piste's convention, at most 3.
        u32 Difficulty = 1;
        bool Open = false;
        bool OnSnow = false; // its ground is covered at the thinnest place
        // Where a run begins or ends at a lift's station on this band's ground: its lines open there
        // instead of closing round the station.
        OloEngine::TArray<glm::vec2> Stations;
        // The bands whose ground may touch this one's, by their index. The earlier one of two paints
        // the ground they share.
        OloEngine::TArray<i32> Neighbours;
    };

    // Seen from near, from the height the player builds at, and across the mountain.
    inline constexpr u32 kDetails = 3;

    // Every built piste's bands, in piste and then downhill order. A stretch two pistes share is
    // marked once, as the first of them.
    [[nodiscard]] OloEngine::TArray<Band> BuildBands(const OloEngine::Scene& scene);

    // How strongly each detail shows at a distance from the camera in metres. They add up to 1.
    [[nodiscard]] std::array<f32, kDetails> Strengths(f32 distance);

    [[nodiscard]] OloEngine::GroundBandStyle StyleOf(const Band& band, u32 detail);

    // The image of one band in one detail, in absolute metres.
    [[nodiscard]] OloEngine::GroundMarkImage Bake(const OloEngine::TArray<Band>& bands, i32 index, u32 detail);

    struct World
    {
        enum class Image : u8
        {
            None,
            Drawn,
            // Shown until its new image is made, so a change nearby does not make it blink.
            Stale,
            // Could not be made: said once, and tried again when the band changes.
            Failed
        };
        struct Marks
        {
            u64 Key = 0;
            std::array<OloEngine::UUID, kDetails> Ids;
            std::array<Image, kDetails> Images{};
            std::array<f32, kDetails> Opacity{};
        };
        OloEngine::TArray<Band> Bands;
        std::unordered_map<u64, Marks> BySegment;
        u64 Source = 0;
        bool Built = false;
    };

    // Brings the marks to the network and the camera, a few images a frame. Without `draw` (a headless
    // run) it only derives the bands.
    void Present(OloEngine::Scene& scene, World& world, bool draw);
} // namespace Kestrel::PisteMarks

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::PisteMarks::Band>
    {
        using Band = Kestrel::PisteMarks::Band;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Band::Line)> && TIsTriviallyRelocatable_V<decltype(Band::Neighbours)> &&
                                      TIsTriviallyRelocatable_V<decltype(Band::Stations)> &&
                                      TIsTriviallyRelocatable_V<decltype(Band::Color)>;
    };
} // namespace OloEngine
