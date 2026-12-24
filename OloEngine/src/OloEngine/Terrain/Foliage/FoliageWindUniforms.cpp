#include "OloEnginePCH.h"
#include "OloEngine/Terrain/Foliage/FoliageWindUniforms.h"

#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Shadow/FoliageShadowInvalidation.h"
#include "OloEngine/Terrain/Foliage/FoliageWind.h"
#include "OloEngine/Wind/WindSystem.h"

#include <cmath>

namespace OloEngine
{
    void ApplyFoliageWind(ShaderBindingLayout::FoliageUBO& ubo, f32 strength, f32 speed, const glm::vec4& weights,
                          f32 time, f32 prevTime)
    {
        const auto wind = WindSystem::GetGPUData();
        ubo.Time = time;
        ubo.PrevTime = prevTime;
        ubo.WindStrength = strength;
        ubo.WindSpeed = speed;
        ubo.WindWeights = weights;
        ubo.WindDirection = wind.DirectionAndSpeed;
        ubo.WindGust = glm::vec4(wind.GustAndTurbulence.x, wind.GustAndTurbulence.y, 0.0f, 0.0f);
        ubo.WindFlags = glm::vec4(Renderer3D::GetRenderOrigin(), wind.TimeAndFlags.y);
        ubo.WindHistoryValid = WindSystem::HasStableParameters() ? 1.0f : 0.0f;
    }

    void ApplyFoliageWindReach(ShaderBindingLayout::FoliageUBO& ubo, const glm::mat4& terrainTransform)
    {
        const f32 peakSpeed = ubo.WindDirection.w * (1.0f + std::abs(ubo.WindGust.x));
        const f32 displacement = FoliageWindCurrentDisplacement(ubo.WindStrength, ubo.WindWeights, ubo.WindFlags.w > 0.5f, peakSpeed) *
                                 FoliageShadowInvalidation::StretchBound(terrainTransform);
        // Last frame's reach under this frame's wind: where the wind itself has
        // changed there is no wind history, and the shader does not read it.
        ubo.WindGust.z = ComputeFoliageWindReach(displacement, Renderer3D::GetPreviousViewPixelsPerMetre());
        ubo.WindGust.w = ComputeFoliageWindReach(displacement, Renderer3D::GetViewPixelsPerMetre());
        // w is the draw's own ViewDistance (issue #2204), which only its writer has.
        ubo.PrevMeshViewPos = glm::vec4(MakePositionRelative(Renderer3D::GetPreviousViewPosition(), Renderer3D::GetRenderOrigin()), ubo.PrevMeshViewPos.w);
    }
} // namespace OloEngine
