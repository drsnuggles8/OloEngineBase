#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Timestep.h"

namespace OloEngine
{
    inline constexpr f32 kMinimumCloudLayerThicknessMetres = 100.0f;
    class Scene;
    struct WeatherPreset;
    struct WeatherStateComponent;
    enum class WeatherStateId : i32;

    // Weather director (issue #633, Pillar A). Owns the cross-blend between
    // the named weather states authored on the scene's WeatherStateComponent
    // and applies the blended result coherently to every coupled subsystem:
    // the scene-level Wind/Fog/Precipitation/SnowAccumulation settings (read
    // by gameplay systems like ClothWindSystem), their Renderer3D global
    // twins (read by the render pipeline's per-frame system updates), and the
    // derived wetness / cloud-coverage / sun-dimming signals the other two
    // pillars consume.
    //
    // Registered in Scene::GetGameplayScheduler() as "Weather"
    // (Before("PhysicsKick") — cloth reads wind settings inside the kick).
    // In edit mode the scheduler doesn't run; Scene::OnUpdateEditor calls
    // ApplyImmediate every editor tick so edits preview live without Play.
    class WeatherSystem
    {
      public:
        // Scheduler tick: advance the transition + wetness dynamics on the
        // first enabled WeatherStateComponent, then apply the blend.
        static void Tick(Scene& scene, Timestep ts);

        // Apply the component's current state without advancing time
        // (editor preview after an inspector edit, play-start coherence).
        static void ApplyImmediate(Scene& scene);

        // The director Tick drives, for everyone who reads its weather: the first
        // enabled one. Null without one, and before its first update has blended.
        [[nodiscard]] static const WeatherStateComponent* FindActive(Scene& scene);

        // Retarget an in-flight or settled director, including when a caller
        // edits the values of the same named target. Keep the current blend
        // as the origin so it stays continuous.
        static void RestartTransition(WeatherStateComponent& component);

        // Show `preset` at once: write it into the component's blend and apply it to the scene
        // and the renderer. The component's own states and transition are left alone, so the
        // next Tick or ApplyImmediate shows its weather again. ScopedScenePresentation uses it
        // for a picture's weather and puts everything it wrote back.
        static void ApplyPreset(Scene& scene, WeatherStateComponent& component, const WeatherPreset& preset);

        // ── Pure helpers (unit-tested by WeatherBlendTest.cpp) ──

        // Smoothstep ease used for every transition parameter.
        [[nodiscard]] static f32 EaseSmoothstep(f32 t);

        // Blend two authored presets at eased factor t in [0,1].
        // Continuous fields lerp; a disabled endpoint contributes zero
        // fog density / precipitation intensity / snow rate so toggles ramp
        // instead of popping; the precipitation kind switches at t >= 0.5;
        // fog colour uses the enabled endpoint's colour when only one side
        // has fog.
        [[nodiscard]] static WeatherPreset BlendPresets(const WeatherPreset& from,
                                                        const WeatherPreset& to, f32 t);

        // Wetness integrator: rises toward `target` at riseRate while
        // precipitating (targetActive), decays toward target (usually lower)
        // at dryRate otherwise. Returns the new wetness in [0,1].
        [[nodiscard]] static f32 AdvanceWetness(f32 current, f32 target, bool precipitating,
                                                f32 riseRate, f32 dryRate, f32 dt);

        // The authored preset for a named state on this component.
        [[nodiscard]] static const WeatherPreset& PresetFor(const WeatherStateComponent& component,
                                                            WeatherStateId id);

        // The part of a clear day's clean air share (FogSettings::AirShare) that is left at a
        // density: the air stays, what makes the haze thicker is water and takes all colours alike.
        // 1 where the clear day has no fog to compare with.
        [[nodiscard]] static f32 CleanAirLeft(const WeatherPreset& clear, f32 density);

      private:
        // Transition bookkeeping: detect target edits, snapshot the blend
        // origin, advance progress, recompute m_Blended. dt = 0 recomputes
        // without advancing (editor preview).
        static void UpdateTransition(WeatherStateComponent& component, f32 dt);

        // Write the component's m_Blended into the scene settings + the
        // Renderer3D global settings twins.
        static void ApplyBlended(Scene& scene, WeatherStateComponent& component);
    };
} // namespace OloEngine
