#pragma once

#include "OloEngine/Core/Base.h"

namespace OloEngine
{
    class Scene;
}

namespace OloEngine::Audio
{
    /// The weather at the listener, as the sound beds need it.
    struct AmbientWeather
    {
        f32 WindMetresPerSecond = 0.0f; // sustained, at the standard 10 m above ground
        f32 GustMetresPerSecond = 0.0f; // peak
        f32 HeightAboveGroundMetres = 10.0f;
        f32 Rain = 0.0f; // 0..1
        f32 Snow = 0.0f; // 0..1
    };

    /// 0..1 per bed.
    struct WeatherBedLevels
    {
        f32 Wind = 0.0f;
        f32 Gusts = 0.0f;
        f32 Rain = 0.0f;
        f32 Snow = 0.0f;
    };

    /// The scene's wind and precipitation settings, which WeatherSystem blends every tick
    /// and the renderer draws from: what is heard follows what is seen. A game with its own
    /// local weather overrides the wind fields.
    [[nodiscard]] AmbientWeather ReadSceneWeather(const Scene& scene);

    /// How much of the 10 m wind reaches a listener at this height: the logarithmic wind
    /// profile over rough ground, 0.6 at head height and levelling off at 1.5.
    [[nodiscard]] f32 WindExposure(f32 heightAboveGroundMetres);

    [[nodiscard]] WeatherBedLevels WeatherLevels(const AmbientWeather& weather);
} // namespace OloEngine::Audio
