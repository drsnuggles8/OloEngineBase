#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <glm/vec3.hpp>
#include <optional>

namespace Kestrel
{
    // The terrain's local origin is at BaseElevationMetres. The import tool
    // writes these scene fields from the same recipe that produces the heights.
    struct KestrelGeoReferenceComponent
    {
        OLO_SERIALIZE(Clamp, Min = -90.0f, Max = 90.0f)
        f32 LatitudeDegrees = 0.0f;
        OLO_SERIALIZE(Clamp, Min = -180.0f, Max = 180.0f)
        f32 LongitudeDegrees = 0.0f;
        OLO_SERIALIZE(Clamp, Min = -12000.0f, Max = 12000.0f)
        f32 BaseElevationMetres = 0.0f;
        // Azimuth of north from +Z toward +X. The imported frame reflects
        // compass east/west before rotating north, giving east +X at yaw 180.
        OLO_SERIALIZE(Clamp, Min = -180.0f, Max = 180.0f)
        f32 NorthOffsetDegrees = 0.0f;
        bool MirrorAzimuth = false;

        OLO_SERIALIZE(Skip)
        std::optional<glm::vec3> AuthoredOrigin;
    };
} // namespace Kestrel
