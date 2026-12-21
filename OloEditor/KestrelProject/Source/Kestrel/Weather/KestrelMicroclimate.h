#pragma once

#include "OloEngine/Atmosphere/Climate.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <memory>
#include <optional>

namespace OloEngine
{
    class FArchive;
    class Scene;
} // namespace OloEngine

namespace Kestrel::GeoReference
{
    struct Frame;
}

namespace Kestrel::Weather
{
    struct MicroclimateGrid;

    struct TerrainClimate
    {
        OloEngine::Climate::Microclimate Local;
        f32 GroundAbsoluteY;
    };

    [[nodiscard]] std::shared_ptr<const MicroclimateGrid> BakeMicroclimate(const OloEngine::Scene& scene, const GeoReference::Frame& geo);
    // Convert an absolute ground point to the pinned terrain's [0,1] square.
    // Pass short distances as the offset. Far from the world's origin an f32
    // position is coarser than a snow cell.
    [[nodiscard]] std::optional<glm::vec2> TerrainUV(const MicroclimateGrid& grid, glm::vec2 absoluteXZ, glm::vec2 offset = glm::vec2(0.0f));
    [[nodiscard]] std::optional<TerrainClimate> SampleMicroclimate(const MicroclimateGrid& grid, glm::vec2 absoluteXZ);
    // Inside the pinned terrain, UV in [0,1]². Direction uses the same
    // projection without the absolute position offset.
    [[nodiscard]] TerrainClimate SampleTerrainUV(const MicroclimateGrid& grid, glm::vec2 uv);
    [[nodiscard]] glm::vec2 DirectionToUV(const MicroclimateGrid& grid, glm::vec2 worldXZ);
    [[nodiscard]] std::optional<glm::vec3> ViewGround(const MicroclimateGrid& grid, glm::vec3 absoluteEye, glm::vec3 forward);
    [[nodiscard]] u64 MicroclimateFingerprint(const MicroclimateGrid& grid);
    void SerializeMicroclimate(OloEngine::FArchive& archive, std::shared_ptr<const MicroclimateGrid>& grid);
} // namespace Kestrel::Weather
