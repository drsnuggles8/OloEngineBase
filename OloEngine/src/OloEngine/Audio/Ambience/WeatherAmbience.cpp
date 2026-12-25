#include "OloEnginePCH.h"
#include "WeatherAmbience.h"

#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <cmath>

namespace OloEngine::Audio
{
    namespace
    {
        // The wind (m/s) at which the steady bed is at full level: a fresh gale.
        constexpr f32 kFullWind = 18.0f;
        // Gusts below this do not whistle; this much above it, they are at full level.
        constexpr f32 kGustOnset = 7.0f;
        constexpr f32 kGustSpan = 18.0f;
        constexpr f32 kRoughnessMetres = 0.1f;

        f32 Finite(f32 value)
        {
            return std::isfinite(value) ? std::max(value, 0.0f) : 0.0f;
        }

        // Wind noise grows faster than the wind itself.
        f32 Loudness(f32 fraction)
        {
            return std::pow(std::clamp(fraction, 0.0f, 1.0f), 1.5f);
        }
    } // namespace

    AmbientWeather ReadSceneWeather(const Scene& scene)
    {
        AmbientWeather weather;
        if (const auto& wind = scene.GetWindSettings(); wind.Enabled)
        {
            weather.WindMetresPerSecond = wind.Speed;
            weather.GustMetresPerSecond = wind.Speed * (1.0f + wind.GustStrength);
        }
        if (const auto& precipitation = scene.GetPrecipitationSettings(); precipitation.Enabled)
        {
            switch (precipitation.Type)
            {
                case PrecipitationType::Snow:
                    weather.Snow = precipitation.Intensity;
                    break;
                case PrecipitationType::Rain:
                case PrecipitationType::Hail:
                    weather.Rain = precipitation.Intensity;
                    break;
                case PrecipitationType::Sleet:
                    weather.Rain = 0.5f * precipitation.Intensity;
                    weather.Snow = 0.5f * precipitation.Intensity;
                    break;
            }
        }
        return weather;
    }

    f32 WindExposure(const f32 heightAboveGroundMetres)
    {
        const f32 height = std::max(Finite(heightAboveGroundMetres), 1.7f);
        const f32 profile = std::log((height + kRoughnessMetres) / kRoughnessMetres) / std::log((10.0f + kRoughnessMetres) / kRoughnessMetres);
        return std::min(profile, 1.5f);
    }

    WeatherBedLevels WeatherLevels(const AmbientWeather& weather)
    {
        const f32 exposure = WindExposure(weather.HeightAboveGroundMetres);
        WeatherBedLevels levels;
        levels.Wind = Loudness(Finite(weather.WindMetresPerSecond) * exposure / kFullWind);
        levels.Gusts = Loudness((Finite(weather.GustMetresPerSecond) * exposure - kGustOnset) / kGustSpan);
        // Drops add in power, so level is the root of the rate.
        levels.Rain = std::sqrt(std::min(Finite(weather.Rain), 1.0f));
        levels.Snow = std::sqrt(std::min(Finite(weather.Snow), 1.0f));
        return levels;
    }
} // namespace OloEngine::Audio
