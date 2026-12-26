#pragma once

// What the panel of a selected piste says about it (issue #2288): its surface and who skis on
// it now, and its shape on the ground. Presentation only (G-17): every function takes a const
// scene, and nothing here is saved or digested.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <optional>
#include <string>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::PisteReport
{
    // The piste's snow by what a guest feels under the skis, in cells of the snowpack.
    struct Surface
    {
        u32 Smooth = 0; // powder and packed snow
        u32 Bumpy = 0;
        u32 Icy = 0;
        u32 Wet = 0; // wet snow and slush
        u32 Bare = 0;
        // Skiing on it now.
        u32 Guests = 0;
        // Whether last night's shift groomed any of it.
        bool Groomed = false;
    };

    inline constexpr i32 kProfilePoints = 41;

    struct Shape
    {
        f32 Length = 0.0f; // metres along the line on the map
        f32 Top = 0.0f;    // metres above the sea, where it begins and where it ends
        f32 Bottom = 0.0f;
        f32 Narrowest = 0.0f;
        f32 Widest = 0.0f;
        // The steepest stretch, as its difficulty is measured: percent, and where it is, 0 to 1 along the line.
        f32 Steepest = 0.0f;
        f32 SteepestAt = 0.0f;
        // Metres above the sea at even steps along the line, kProfilePoints of them.
        OloEngine::TArray<f32> Heights;
        std::string Signed;       // the difficulty on its signs, by name
        glm::vec3 Colour{ 0.5f }; // of those signs
        std::string Measured;     // the one its steepest stretch calls for
    };

    // Both are empty for a record that is no named piste. The surface has no cells before the snow is
    // first measured, and in a world without a snowpack.
    [[nodiscard]] std::optional<Surface> SurfaceOf(const OloEngine::Scene& scene, u64 record);
    [[nodiscard]] std::optional<Shape> ShapeOf(const OloEngine::Scene& scene, u64 record);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::PisteReport
