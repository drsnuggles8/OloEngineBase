#include "OloEnginePCH.h"
#include "OloEngine/Atmosphere/TimeOfDaySystem.h"

#include "OloEngine/Atmosphere/Ephemeris.h"
#include "OloEngine/Atmosphere/WeatherSystem.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace OloEngine
{
    namespace
    {
        constexpr f32 kRadToDeg = 180.0f / glm::pi<f32>();

        // Advance the component clock by `dt` real seconds, honouring day
        // length and time scale; wraps hours into [0,24) and increments the
        // day of year on wrap.
        void AdvanceComponentClock(TimeOfDayComponent& tod, f32 dt)
        {
            if (tod.m_Paused)
                return;
            if (!std::isfinite(dt) || dt <= 0.0f)
                return;

            const f32 dayLengthMinutes = std::isfinite(tod.m_DayLengthMinutes)
                                             ? std::max(tod.m_DayLengthMinutes, 0.1f)
                                             : 24.0f;
            const f32 timeScale = std::isfinite(tod.m_TimeScale)
                                      ? std::clamp(tod.m_TimeScale, 0.0f, 1000.0f)
                                      : 1.0f;

            // 24 game hours span dayLengthMinutes real minutes.
            const f32 gameHoursPerRealSecond = 24.0f / (dayLengthMinutes * 60.0f);
            f32 hours = tod.m_TimeOfDayHours;
            if (!std::isfinite(hours))
                hours = 12.0f;
            hours += dt * gameHoursPerRealSecond * timeScale;

            while (hours >= 24.0f)
            {
                hours -= 24.0f;
                tod.m_DayOfYear = (tod.m_DayOfYear % 365) + 1;
            }
            tod.m_TimeOfDayHours = std::max(hours, 0.0f);
        }
    } // namespace

    void TimeOfDaySystem::AdvanceClock(Scene& scene, Timestep ts)
    {
        OLO_PROFILE_FUNCTION();

        auto view = scene.GetAllEntitiesWith<TimeOfDayComponent>();
        for (auto entity : view)
        {
            auto& tod = view.get<TimeOfDayComponent>(entity);
            if (!tod.m_Enabled)
                continue;
            AdvanceComponentClock(tod, ts.GetSeconds());
            return; // one clock drives the scene
        }
    }

    void TimeOfDaySystem::AdvanceClockInEditMode(Scene& scene, Timestep ts)
    {
        auto view = scene.GetAllEntitiesWith<TimeOfDayComponent>();
        for (auto entity : view)
        {
            auto& tod = view.get<TimeOfDayComponent>(entity);
            if (!tod.m_Enabled || !tod.m_AdvanceInEditMode)
                continue;
            AdvanceComponentClock(tod, ts.GetSeconds());
            return;
        }
    }

    entt::entity TimeOfDaySystem::FindClockLight(Scene& scene)
    {
        bool hasClock = false;
        auto clocks = scene.GetAllEntitiesWith<TimeOfDayComponent>();
        for (auto entity : clocks)
            hasClock = hasClock || clocks.get<TimeOfDayComponent>(entity).m_Enabled;
        if (!hasClock)
            return entt::null;

        entt::entity best = entt::null;
        bool bestCasts = false;
        u64 bestId = 0;
        auto lights = scene.GetAllEntitiesWith<IDComponent, TransformComponent, DirectionalLightComponent>();
        for (auto entity : lights)
        {
            const bool casts = lights.get<DirectionalLightComponent>(entity).m_CastShadows;
            const u64 id = static_cast<u64>(lights.get<IDComponent>(entity).ID);
            if (best == entt::null || (casts && !bestCasts) || (casts == bestCasts && id < bestId))
            {
                best = entity;
                bestCasts = casts;
                bestId = id;
            }
        }
        return best;
    }

    ClearAir::Air TimeOfDaySystem::GatherAir(Scene& scene, f32 viewerHeightMetres)
    {
        f32 turbidity = 2.5f;
        f32 altitude = 0.0f;
        ClearAir::Air air;
        auto skyView = scene.GetAllEntitiesWith<ProceduralSkyComponent>();
        if (auto it = skyView.begin(); it != skyView.end())
        {
            const auto& sky = skyView.get<ProceduralSkyComponent>(*it);
            turbidity = sky.m_Turbidity;
            altitude = sky.m_AltitudeMetres;
            air.GroundBrightness = sky.m_GroundBrightness;
        }

        const WeatherStateComponent* weather = WeatherSystem::FindActive(scene);
        const f32 haze = weather ? std::max(weather->m_Blended.Haze, 0.0f) : 1.0f;

        air.Haze = ClearAir::HazeFromTurbidity(turbidity) * haze;
        air.HeightKm = (altitude + viewerHeightMetres) * 0.001f;
        return ClearAir::Sanitize(air);
    }

    f32 TimeOfDaySystem::GatherCloudCover(Scene& scene)
    {
        const WeatherStateComponent* weather = WeatherSystem::FindActive(scene);
        return weather && std::isfinite(weather->m_Blended.SunDimming) ? std::clamp(weather->m_Blended.SunDimming, 0.0f, 1.0f) : 0.0f;
    }

    f32 TimeOfDaySystem::ClosedSky(Scene& scene)
    {
        if (!scene.HasClosedSkyShade())
            return 0.0f;
        auto view = scene.GetAllEntitiesWith<TimeOfDayComponent>();
        const bool clock = std::ranges::any_of(view, [&view](entt::entity entity)
                                               { return view.get<TimeOfDayComponent>(entity).m_Enabled; });
        if (!clock)
            return 0.0f;
        f32 cover = GatherCloudCover(scene);
        // A picture's own weather is in the scene only while the frame is drawn, and the game hands over what stands
        // on the snow before that.
        if (const auto* picture = scene.GetPresentationOverride(); picture && picture->OwnView && picture->Weather)
        {
            if (const WeatherStateComponent* weather = WeatherSystem::FindActive(scene))
                cover = picture->Weather->SunDimming.value_or(WeatherSystem::PresetFor(*weather, picture->Weather->State).SunDimming);
        }
        return std::isfinite(cover) ? glm::smoothstep(0.2f, 0.8f, cover) : 0.0f;
    }

    f32 TimeOfDaySystem::SunStrength(f32 authored, f32 sunElevationRadians)
    {
        return (std::isfinite(authored) ? std::max(authored, 0.0f) : TimeOfDayComponent{}.m_SunIntensityMax) * Ephemeris::EyeAdaptation(sunElevationRadians);
    }

    void TimeOfDaySystem::Apply(Scene& scene, f32 viewerHeightMetres)
    {
        OLO_PROFILE_FUNCTION();
        // A scene without an enabled clock has its fog's density as authored. Apply
        // runs on the render path in Edit and Play alike, so this also clears what a
        // clock left behind when it is disabled or removed.
        Renderer3D::SetFogLowSun(0.0f);
        Renderer3D::SetOvercast(0.0f, glm::vec3(0.0f, 1.0f, 0.0f));

        auto view = scene.GetAllEntitiesWith<TimeOfDayComponent>();
        for (auto entity : view)
        {
            auto& tod = view.get<TimeOfDayComponent>(entity);
            if (!tod.m_Enabled)
                continue;

            EphemerisInputs inputs;
            inputs.TimeOfDayHours = tod.m_TimeOfDayHours;
            inputs.DayOfYear = tod.m_DayOfYear;
            inputs.LatitudeDegrees = tod.m_LatitudeDegrees;
            inputs.NorthOffsetDegrees = tod.m_NorthOffsetDegrees;
            inputs.MoonPhase = tod.m_MoonPhase;
            inputs.MirrorAzimuth = tod.m_MirrorAzimuth;
            const SunMoonState state = Ephemeris::ComputeSunMoon(inputs);

            // Derived script-readable outputs.
            tod.m_SunDirection = state.SunDirection;
            tod.m_MoonDirection = state.MoonDirection;
            tod.m_SunElevationDegrees = state.SunElevationRadians * kRadToDeg;
            tod.m_IsNight = Ephemeris::NightBlend(state.SunElevationRadians) > 0.5f;
            Renderer3D::SetFogLowSun(Ephemeris::LowSunShare(state.SunElevationRadians));

            // Weather director's global sun dimming (cloud cover), if present.
            const f32 dimFactor = 1.0f - GatherCloudCover(scene);
            // Behind a closed cover the sky is brightest round the sun, high up however low that stands.
            const glm::vec2 towards(state.SunDirection.x, state.SunDirection.z);
            const glm::vec2 way = glm::dot(towards, towards) > 1e-6f ? glm::normalize(towards) * std::min(glm::length(towards), 0.8f) : glm::vec2(0.0f);
            Renderer3D::SetOvercast(ClosedSky(scene), glm::vec3(way.x, std::sqrt(1.0f - glm::dot(way, way)), way.y));

            // Sun vs moon: whichever contributes more light drives the single
            // directional light this frame. Both ramp to ~0 through the
            // horizon, so the swap is pop-free.
            const glm::vec3 sunLight = ClearAir::Sunlight(GatherAir(scene, viewerHeightMetres), state.SunElevationRadians) *
                                       (SunStrength(tod.m_SunIntensityMax, state.SunElevationRadians) * dimFactor);
            const f32 sunIntensity = std::max({ sunLight.r, sunLight.g, sunLight.b });
            const f32 moonIntensity =
                Ephemeris::MoonIntensityFactor(state.MoonElevationRadians, state.MoonIlluminatedFraction) *
                std::max(tod.m_MoonIntensityMax, 0.0f) * dimFactor;

            if (const entt::entity driven = FindClockLight(scene); driven != entt::null)
            {
                auto& light = scene.GetAllEntitiesWith<DirectionalLightComponent>().get<DirectionalLightComponent>(driven);
                if (sunIntensity >= moonIntensity)
                {
                    light.m_Direction = -state.SunDirection;
                    light.m_Color = sunIntensity > 0.0f ? sunLight / sunIntensity : glm::vec3(1.0f);
                    light.m_Intensity = sunIntensity;
                }
                else
                {
                    light.m_Direction = -state.MoonDirection;
                    light.m_Color = Ephemeris::MoonColor();
                    light.m_Intensity = moonIntensity;
                }
            }
            return; // one clock drives the scene
        }
    }
} // namespace OloEngine
