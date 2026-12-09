#pragma once

#include "OloEngine/Atmosphere/Climate.h"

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
        f32 GroundWorldY;
    };

    [[nodiscard]] std::shared_ptr<const MicroclimateGrid> BakeMicroclimate(const OloEngine::Scene& scene, const GeoReference::Frame& geo);
    [[nodiscard]] std::optional<TerrainClimate> SampleMicroclimate(const MicroclimateGrid& grid, glm::vec2 worldXZ);
    [[nodiscard]] std::optional<glm::vec3> ViewGround(const MicroclimateGrid& grid, glm::vec3 eye, glm::vec3 forward);
    [[nodiscard]] u64 MicroclimateFingerprint(const MicroclimateGrid& grid);
    void SerializeMicroclimate(OloEngine::FArchive& archive, std::shared_ptr<const MicroclimateGrid>& grid);
} // namespace Kestrel::Weather
