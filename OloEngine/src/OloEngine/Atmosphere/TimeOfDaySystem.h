#pragma once

#include "OloEngine/Atmosphere/ClearAir.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Timestep.h"

namespace OloEngine
{
    class Scene;

    // Astronomical time-of-day driver (issue #633, Pillar B).
    //
    // Split responsibilities:
    //  - AdvanceClock: advances TimeOfDayComponent's clock. Registered in the
    //    gameplay scheduler as "TimeOfDay" (play/simulate only). The editor
    //    tick calls AdvanceClockInEditMode instead, which only moves when the
    //    component opted in via m_AdvanceInEditMode.
    //  - Apply: runs on the RENDER path in BOTH editor and runtime (right
    //    before Scene::LoadAndRenderSkybox, which is followed by the light
    //    gather in ProcessScene3DSharedLogic) — computes the ephemeris and
    //    drives the scene's FIRST DirectionalLightComponent (direction,
    //    colour, intensity; swapped sun↔moon across the horizon with the
    //    weather director's sun-dimming folded in) plus the component's
    //    derived script-readable outputs. The sun's light is what the air
    //    lets through (ClearAir), so it always fits the sky, which is made
    //    of the rest (issue #2190). This makes the TimeOfDayComponent
    //    the single authoritative sun source: the fog/contact-shadow/caustics
    //    channels and the AtmosphereSky bake all follow the directional light.
    //
    // Apply deliberately mutates the DirectionalLightComponent every frame
    // while a TimeOfDayComponent is enabled (same precedent as the retired
    // m_LinkSunToDirectionalLight pull, in the opposite — correct — direction).
    class TimeOfDaySystem
    {
      public:
        static void AdvanceClock(Scene& scene, Timestep ts);
        static void AdvanceClockInEditMode(Scene& scene, Timestep ts);
        // `viewerHeightMetres` is the camera's height over the world's y = 0.
        static void Apply(Scene& scene, f32 viewerHeightMetres = 0.0f);

        // The air a clock-driven sky and sun see: the first ProceduralSkyComponent's
        // haze, ground and altitude, the weather's haze, and the viewer's height.
        [[nodiscard]] static ClearAir::Air GatherAir(Scene& scene, f32 viewerHeightMetres);

        // The share of the sun the weather's clouds keep from the ground, 0 without
        // a weather director.
        [[nodiscard]] static f32 GatherCloudCover(Scene& scene);

        // The light of the sun above the air at a height of the sun: the authored
        // strength, with the eye opened for the evening. For sun, sky, fog and clouds alike.
        [[nodiscard]] static f32 SunStrength(f32 authored, f32 sunElevationRadians);
    };
} // namespace OloEngine
