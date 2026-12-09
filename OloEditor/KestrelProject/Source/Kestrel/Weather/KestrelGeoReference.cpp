#include "OloEnginePCH.h"

#include "Kestrel/Weather/KestrelGeoReference.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"

#include <cmath>
#include <glm/trigonometric.hpp>

namespace Kestrel::GeoReference
{
    using namespace OloEngine;

    namespace
    {
        bool IsValid(const KestrelGeoReferenceComponent& reference)
        {
            return std::abs(reference.LatitudeDegrees) <= 90.0f &&
                   std::abs(reference.LongitudeDegrees) <= 180.0f &&
                   std::abs(reference.BaseElevationMetres) <= 12000.0f &&
                   std::abs(reference.NorthOffsetDegrees) <= 180.0f;
        }

        auto FindEntity(const Scene& scene)
        {
            auto view = scene.GetAllEntitiesWith<IDComponent, KestrelGeoReferenceComponent>();
            entt::entity terrain = entt::null;
            u64 lowest = 0;
            for (const auto entity : view)
            {
                const auto id = static_cast<u64>(view.get<IDComponent>(entity).ID);
                if (terrain == entt::null || id < lowest)
                {
                    terrain = entity;
                    lowest = id;
                }
            }
            const auto* reference = terrain != entt::null ? &view.get<KestrelGeoReferenceComponent>(terrain) : nullptr;
            return std::pair{ terrain, reference && IsValid(*reference) ? reference : nullptr };
        }
    } // namespace

    f32 Frame::WorldYToAltitude(f32 worldY) const
    {
        return Reference.BaseElevationMetres + (worldY - BaseWorldY);
    }

    f32 Frame::AltitudeToWorldY(f32 altitudeMetres) const
    {
        return BaseWorldY + (altitudeMetres - Reference.BaseElevationMetres);
    }

    f32 Frame::AbsoluteYToAltitude(f32 absoluteY) const
    {
        return Reference.BaseElevationMetres + (absoluteY - AbsoluteOrigin.y);
    }

    glm::vec2 Frame::CompassToWorld(glm::vec2 eastNorth) const
    {
        const f32 yaw = glm::radians(Reference.NorthOffsetDegrees);
        const glm::vec2 north{ std::sin(yaw), std::cos(yaw) };
        const glm::vec2 east = Reference.MirrorAzimuth ? glm::vec2{ -north.y, north.x } : glm::vec2{ north.y, -north.x };
        return eastNorth.x * east + eastNorth.y * north;
    }

    std::optional<Frame> Find(const Scene& scene)
    {
        const auto [terrain, reference] = FindEntity(scene);
        if (!reference)
            return std::nullopt;
        const auto world = glm::vec3(scene.ComputeWorldTransform(terrain)[3]);
        const auto absolute = reference->AuthoredOrigin.value_or(scene.RebasedToAbsolute(world));
        if (!Math::IsFinite(world) || !Math::IsFinite(absolute))
            return std::nullopt;
        return Frame{ *reference, terrain, world.y, absolute };
    }

    const KestrelGeoReferenceComponent* FindReference(const Scene& scene)
    {
        return FindEntity(scene).second;
    }

    void PinAuthoredOrigin(Scene& scene)
    {
        const auto [entity, reference] = FindEntity(scene);
        if (!reference || reference->AuthoredOrigin)
            return;
        const glm::vec3 absolute = scene.RebasedToAbsolute(glm::vec3(scene.ComputeWorldTransform(entity)[3]));
        if (Math::IsFinite(absolute))
            scene.GetAllEntitiesWith<KestrelGeoReferenceComponent>().get<KestrelGeoReferenceComponent>(entity).AuthoredOrigin = absolute;
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<KestrelGeoReferenceComponent>([](FArchive& archive, KestrelGeoReferenceComponent& reference)
                                                                     {
                                                                         archive << reference.LatitudeDegrees << reference.LongitudeDegrees
                                                                                 << reference.BaseElevationMetres << reference.NorthOffsetDegrees << reference.MirrorAzimuth;
                                                                         bool hasOrigin = reference.AuthoredOrigin.has_value();
                                                                         archive << hasOrigin;
                                                                         if (archive.IsLoading())
                                                                             reference.AuthoredOrigin = hasOrigin ? std::optional(glm::vec3(0.0f)) : std::nullopt;
                                                                         if (reference.AuthoredOrigin)
                                                                         {
                                                                             auto& origin = *reference.AuthoredOrigin;
                                                                             archive << origin.x << origin.y << origin.z;
                                                                             if (archive.IsLoading() && !Math::IsFinite(origin))
                                                                                 archive.SetError();
                                                                         }
                                                                         if (archive.IsLoading() && !IsValid(reference))
                                                                             archive.SetError(); });
    }
} // namespace Kestrel::GeoReference
