#pragma once

#include "Kestrel/Weather/KestrelGeoReferenceComponent.h"

#include <entt/entity/fwd.hpp>
#include <glm/vec2.hpp>

#include <optional>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::GeoReference
{
    struct Frame
    {
        KestrelGeoReferenceComponent Reference;
        entt::entity Terrain;
        f32 BaseWorldY;
        glm::vec3 AbsoluteOrigin;

        [[nodiscard]] f32 WorldYToAltitude(f32 worldY) const;
        [[nodiscard]] f32 AltitudeToWorldY(f32 altitudeMetres) const;
        [[nodiscard]] f32 AbsoluteYToAltitude(f32 absoluteY) const;
        [[nodiscard]] glm::vec2 CompassToWorld(glm::vec2 eastNorth) const;
    };

    [[nodiscard]] std::optional<Frame> Find(const OloEngine::Scene& scene);
    [[nodiscard]] const KestrelGeoReferenceComponent* FindReference(const OloEngine::Scene& scene);
    void PinAuthoredOrigin(OloEngine::Scene& scene);
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::GeoReference
