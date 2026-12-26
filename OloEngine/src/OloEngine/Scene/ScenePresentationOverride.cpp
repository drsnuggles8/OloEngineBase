#include "OloEnginePCH.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"

#include "OloEngine/Atmosphere/WeatherSystem.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/UI/UIDataLayer.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace OloEngine
{
    namespace
    {
        // The first enabled one, as the systems that read them choose it.
        template<typename Component>
        [[nodiscard]] entt::entity FirstEnabled(Scene& scene)
        {
            for (const auto view = scene.GetAllEntitiesWith<Component>(); const auto entity : view)
            {
                if (view.template get<Component>(entity).m_Enabled)
                    return entity;
            }
            return entt::null;
        }

        template<typename Component>
        void PutBack(Scene& scene, const std::pair<entt::entity, Component>& saved)
        {
            if (const auto view = scene.GetAllEntitiesWith<Component>(); view.contains(saved.first))
                view.template get<Component>(saved.first) = saved.second;
        }
    } // namespace

    void ScenePresentationOverride::ApplyTo(PostProcessSettings& post, const u32 height) const
    {
        const f32 stops = std::clamp(ExposureStops, -16.0f, 16.0f);
        post.Exposure *= std::exp2(stops);
        post.AutoExposureCompensation += stops;
        // Its limits are the scene's exposure too: unmoved, they would swallow the change.
        post.AutoExposureMinExposure *= std::exp2(stops);
        post.AutoExposureMaxExposure *= std::exp2(stops);
        post.DOFEnabled = DepthOfField.has_value();
        if (DepthOfField)
        {
            post.DOFFocusDistance = DepthOfField->FocusMetres;
            post.DOFFocusRange = DepthOfField->RangeMetres;
            post.DOFBokehRadius = DepthOfField->RadiusAt1080 * static_cast<f32>(height) / 1080.0f;
        }
        post.VignetteEnabled = false;
        post.ChromaticAberrationEnabled = false;
    }

    glm::mat4 ScenePresentationOverride::CameraTransform(const Scene& scene) const
    {
        return glm::translate(glm::mat4(1.0f), scene.AbsoluteToRebased(Position)) * glm::mat4_cast(Orientation);
    }

    glm::mat4 ScenePresentationOverride::Projection(const f32 aspect) const
    {
        return glm::perspective(VerticalFovRadians, aspect, NearClip, FarClip);
    }

    bool ScenePresentationOverride::IsUsable() const
    {
        if (!OwnView)
            return true;
        const auto finite = [](const f32 value)
        { return std::isfinite(value); };
        if (!Math::IsFinite(Position) || !finite(Orientation.x) || !finite(Orientation.y) || !finite(Orientation.z) ||
            !finite(Orientation.w) || std::abs(glm::length(Orientation) - 1.0f) > 1.0e-3f)
            return false;
        if (!finite(VerticalFovRadians) || VerticalFovRadians <= 0.0f || VerticalFovRadians >= 3.1f || !finite(NearClip) || !finite(FarClip) ||
            NearClip <= 0.0f || FarClip <= NearClip || !finite(ExposureStops))
            return false;
        if (TimeOfDayHours && (!finite(*TimeOfDayHours) || *TimeOfDayHours < 0.0f || *TimeOfDayHours > 24.0f))
            return false;
        const auto share = [](const std::optional<f32>& value)
        { return !value || (std::isfinite(*value) && *value >= 0.0f && *value <= 1.0f); };
        if (Weather && (!share(Weather->CloudCoverage) || !share(Weather->SunDimming) || !share(Weather->Precipitation)))
            return false;
        return !DepthOfField || (finite(DepthOfField->FocusMetres) && DepthOfField->FocusMetres > 0.0f && finite(DepthOfField->RangeMetres) &&
                                 DepthOfField->RangeMetres > 0.0f && finite(DepthOfField->RadiusAt1080) && DepthOfField->RadiusAt1080 >= 0.0f);
    }

    struct ScopedScenePresentation::Saved
    {
        PostProcessSettings Post;
        bool UIEnabled = true;
        std::optional<std::pair<entt::entity, TimeOfDayComponent>> Sun;
        // The time of day and the weather's sun dimming are drawn through the first light.
        std::optional<std::pair<entt::entity, DirectionalLightComponent>> Light;

        struct SkyBefore
        {
            std::pair<entt::entity, WeatherStateComponent> Director;
            WindSettings SceneWind, Wind;
            FogSettings SceneFog, Fog;
            PrecipitationSettings ScenePrecipitation, Precipitation;
            SnowAccumulationSettings SceneAccumulation, Accumulation;
            f32 FogAirLeft = 1.0f;
        };
        std::optional<SkyBefore> Weather;
    };

    ScopedScenePresentation::ScopedScenePresentation(Scene& scene, const ScenePresentationOverride& presentation, const u32 height)
        : m_Scene(scene), m_Saved(std::make_unique<Saved>())
    {
        m_Saved->Post = Renderer3D::GetPostProcessSettings();
        m_Saved->UIEnabled = scene.GetUIData().Enabled;
        if (presentation.HideUI)
            scene.GetUIData().Enabled = false;
        if (!presentation.OwnView)
            return;
        presentation.ApplyTo(Renderer3D::GetPostProcessSettings(), height);

        const entt::entity sun = FirstEnabled<TimeOfDayComponent>(scene);
        // Saved whenever a clock drives the light, not only with an hour of our own: the light
        // the scene keeps between frames is then the one its own time and weather gave it.
        if (sun != entt::null && (presentation.TimeOfDayHours || presentation.Weather))
        {
            auto& clock = scene.GetAllEntitiesWith<TimeOfDayComponent>().get<TimeOfDayComponent>(sun);
            m_Saved->Sun.emplace(sun, clock);
            if (const auto lights = scene.GetAllEntitiesWith<DirectionalLightComponent>(); lights.begin() != lights.end())
                m_Saved->Light.emplace(*lights.begin(), lights.get<DirectionalLightComponent>(*lights.begin()));
            if (presentation.TimeOfDayHours)
                clock.m_TimeOfDayHours = std::fmod(*presentation.TimeOfDayHours, 24.0f);
        }

        if (!presentation.Weather)
            return;
        const entt::entity director = FirstEnabled<WeatherStateComponent>(scene);
        if (director == entt::null)
            return;
        auto& weather = scene.GetAllEntitiesWith<WeatherStateComponent>().get<WeatherStateComponent>(director);
        m_Saved->Weather.emplace(Saved::SkyBefore{
            { director, weather },
            scene.GetWindSettings(),
            Renderer3D::GetWindSettings(),
            scene.GetFogSettings(),
            Renderer3D::GetFogSettings(),
            scene.GetPrecipitationSettings(),
            Renderer3D::GetPrecipitationSettings(),
            scene.GetSnowAccumulationSettings(),
            Renderer3D::GetSnowAccumulationSettings(),
            Renderer3D::GetFogAirLeft(),
        });
        const auto& sky = *presentation.Weather;
        WeatherPreset shown = WeatherSystem::PresetFor(weather, sky.State);
        shown.CloudCoverage = sky.CloudCoverage.value_or(shown.CloudCoverage);
        shown.SunDimming = sky.SunDimming.value_or(shown.SunDimming);
        if (sky.Precipitation)
        {
            shown.PrecipitationIntensity = *sky.Precipitation;
            shown.PrecipitationEnabled = *sky.Precipitation > 0.0f;
            shown.PrecipitationKind = sky.State == WeatherStateId::Snow ? WeatherPrecipitationType::Snow : WeatherPrecipitationType::Rain;
        }
        // Snow that lies stays when the picture's weather is gone, so none may fall to lie.
        shown.SnowAccumulationEnabled = false;
        shown.SnowAccumulationRate = 0.0f;
        weather.m_Wetness = shown.WetnessTarget;
        WeatherSystem::ApplyPreset(scene, weather, shown);
    }

    ScopedScenePresentation::~ScopedScenePresentation()
    {
        Renderer3D::GetPostProcessSettings() = m_Saved->Post;
        m_Scene.GetUIData().Enabled = m_Saved->UIEnabled;
        if (m_Saved->Sun)
            PutBack(m_Scene, *m_Saved->Sun);
        if (m_Saved->Light)
            PutBack(m_Scene, *m_Saved->Light);
        if (const auto& sky = m_Saved->Weather)
        {
            PutBack(m_Scene, sky->Director);
            m_Scene.GetWindSettings() = sky->SceneWind;
            m_Scene.GetFogSettings() = sky->SceneFog;
            m_Scene.GetPrecipitationSettings() = sky->ScenePrecipitation;
            m_Scene.GetSnowAccumulationSettings() = sky->SceneAccumulation;
            Renderer3D::GetWindSettings() = sky->Wind;
            Renderer3D::GetFogSettings() = sky->Fog;
            Renderer3D::GetPrecipitationSettings() = sky->Precipitation;
            Renderer3D::GetSnowAccumulationSettings() = sky->Accumulation;
            Renderer3D::SetFogAirLeft(sky->FogAirLeft);
        }
    }
} // namespace OloEngine
