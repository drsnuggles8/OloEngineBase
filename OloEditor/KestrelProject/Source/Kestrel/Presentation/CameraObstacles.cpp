#include "OloEnginePCH.h"

#include "Kestrel/Presentation/CameraObstacles.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"

#include "OloEngine/Gameplay/Strategy/StrategyCameraDriver.h"
#include "OloEngine/Scene/Scene.h"

#include <cmath>
#include <span>

namespace Kestrel::CameraObstacles
{
    using namespace OloEngine;

    namespace
    {
        // Round a station's post: its wheel, deck and signal mast, whichever way the line runs.
        constexpr f32 kStationHalfWidth = 3.0f;
        constexpr f32 kStationTop = 2.5f; // above the rope
    } // namespace

    TArray<StrategyCameraObstacle> Collect(const Scene& scene)
    {
        TArray<StrategyCameraObstacle> obstacles;
        const auto* site = Construction::Find(scene);
        if (!site)
            return obstacles;
        for (const auto& record : site->Records)
        {
            if (!record.Present)
                continue;
            if (record.Kind == Construction::Kind::Building)
            {
                const glm::vec3 half = record.Size * 0.5f;
                const f32 c = std::abs(std::cos(record.TargetHeight));
                const f32 s = std::abs(std::sin(record.TargetHeight));
                obstacles.Add({ record.Center, { c * half.x + s * half.z, half.y, s * half.x + c * half.z } });
            }
            else if (record.Kind == Construction::Kind::Lift && record.Supports.Num() >= 2 && record.Shape.Points.Num() >= 2)
            {
                const auto station = [&obstacles](const glm::vec2 at, const Construction::LiftSupport& support)
                {
                    const f32 halfHeight = 0.5f * (support.Height + kStationTop);
                    obstacles.Add({ { at.x, support.Ground + halfHeight, at.y }, { kStationHalfWidth, halfHeight, kStationHalfWidth } });
                };
                station(record.Shape.Points[0], record.Supports[0]);
                station(record.Shape.Points.Last(), record.Supports.Last());
            }
        }
        return obstacles;
    }

    void Present(Scene& scene)
    {
        auto* camera = StrategyCameraDriver::Find(scene);
        const auto* site = Construction::Find(scene);
        if (!camera || !site || camera->GetObstacleRevision() == site->Revision)
            return;
        const auto obstacles = Collect(scene);
        camera->SetObstacles(std::span<const StrategyCameraObstacle>(obstacles.GetData(), static_cast<sizet>(obstacles.Num())), site->Revision);
    }
} // namespace Kestrel::CameraObstacles
