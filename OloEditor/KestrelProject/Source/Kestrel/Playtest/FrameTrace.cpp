#include "OloEnginePCH.h"

#include "Kestrel/Playtest/FrameTrace.h"

#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraDriver.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Scene.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <mono/metadata/object.h>
#endif

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        // Below this a scope or a pass is left out of its list; the totals still hold it.
        constexpr f64 kLeastMs = 0.05;

        // A function signature holds commas, the lists' own separators none.
        std::string Name(std::string_view name)
        {
            std::string text(name);
            std::ranges::replace_if(text, [](char c)
                                    { return c == ',' || c == ';' || c == '"' || c == '='; }, ' ');
            return text;
        }

        // The scope's time and how often it ran in the frame.
        PerFrameData Scope(const std::unordered_map<std::string, PerFrameData>& scopes, const char* name)
        {
            const auto found = scopes.find(name);
            return found != scopes.end() ? found->second : PerFrameData{};
        }

        // "watch 41 s, paused from watch 12 s": those with the most seconds. One alone needs no number.
        std::string Shares(const std::map<std::string, f64>& seconds)
        {
            constexpr sizet kMost = 4;
            const auto name = [](const std::string& text)
            { return text.empty() ? std::string("unknown") : text; };
            if (seconds.size() < 2)
                return seconds.empty() ? "unknown" : name(seconds.begin()->first);
            std::vector<std::pair<f64, std::string>> most;
            for (const auto& [text, spent] : seconds)
                most.emplace_back(spent, name(text));
            std::ranges::sort(most, std::ranges::greater{});
            std::string all;
            for (sizet i = 0; i < std::min(most.size(), kMost); ++i)
                all += std::format("{}{} {:.0f} s", i ? ", " : "", most[i].second, most[i].first);
            return most.size() > kMost ? all + ", others" : all;
        }
    } // namespace

    std::string SpeedState(const KestrelClockComponent& clock)
    {
        const auto& pacing = clock.Pacing;
        if (pacing.Advancing)
            return "advance";
        const auto name = [&clock](u32 speed)
        { return speed == Clock::kWatchSpeed ? std::string("watch") : std::format("{} a second", Clock::RateOf(clock, speed)); };
        if (pacing.Speed != 0)
            return name(pacing.Speed);
        return pacing.LastRunningSpeed != 0 ? "paused from " + name(pacing.LastRunningSpeed) : std::string("paused");
    }

    std::string FormatShadowCache(const CascadeShadowCache::Stats& stats)
    {
        if (stats.CachedCascades == 0u)
            return "off";
        std::string text = std::format("{}/{} rest={} reuse={} hold={} tx_rest={}", stats.Rebuilt, stats.CachedCascades,
                                       stats.Restored, stats.Reused, stats.Held, stats.TexelsRestored);
        if (stats.StillReusedMask != 0u)
            text += std::format(" still={:#x}", stats.StillReusedMask);
        if (stats.RebuiltMask != 0u)
        {
            text += " why=";
            bool first = true;
            for (u32 c = 0; c < 4u; ++c)
            {
                if (((stats.RebuiltMask >> c) & 1u) == 0u)
                    continue;
                if (!first)
                    text += '|';
                first = false;
                const char* reason = stats.RebuildReason[c] ? stats.RebuildReason[c] : "unknown";
                text += std::format("c{}:{}", c, Name(reason));
            }
        }
        return text;
    }

    bool FrameTrace::Open(const std::filesystem::path& file)
    {
        m_File.open(file, std::ios::trunc);
        if (!m_File)
        {
            OLO_ERROR("[Playtest] The frame trace cannot be written to {}", file.string());
            return false;
        }
        // gpu_* describe the frame gpu_age frames before this one: the card's times arrive late.
        m_File << "frame,seconds,state,frame_ms,steps,steps_ms,look_aheads,look_ahead_ms,present_ms,render_ms,swap_ms,gpu_ms,gpu_age,"
                  "now,commands,guests,guest_revision,lift_revision,camera_distance,precipitation,fog_density,shadow_cache,cpu,gpu\n";
        OLO_INFO("[Playtest] Tracing every frame to {}", file.string());
        return true;
    }

    void FrameTrace::Write(Scene& scene, f32 frameMs)
    {
        const auto* clock = Clock::Find(scene);
        const auto* profiler = GetGlobalPerformanceProfiler();
        if (!m_File.is_open() || !clock || !profiler || !std::isfinite(frameMs))
            return;
        m_Seconds += static_cast<f64>(frameMs) / 1000.0;

        const auto& scopes = profiler->GetPreviousFrameData();
        const PerFrameData steps = Scope(scopes, "Scene::SimulateRuntimeStep");
        const PerFrameData ahead = Scope(scopes, "Kestrel.LookAhead");
        const PerFrameData present = Scope(scopes, "GameModule::PresentFrame");
        const PerFrameData render = Scope(scopes, "Scene::RenderRuntime");
        const PerFrameData swap = Scope(scopes, "Application::SwapBuffers");
        const auto timings = GPUPassTimerPool::GetInstance().GetLastFrameTimings();

        const auto* guests = Guests::Find(scene);
        const auto* lifts = Lifts::Find(scene);
        const auto* driver = StrategyCameraDriver::Find(scene);
        const auto& falling = scene.GetPrecipitationSettings();
        const auto& fog = scene.GetFogSettings();

        m_File << std::format("{},{:.4f},{},{:.3f},{},{:.3f},{},{:.3f},{:.3f},{:.3f},{:.3f},{},{},{},{},{},{},{},{:.1f},{:.3f},{:.6f},{},",
                              m_Frame++, m_Seconds, SpeedState(*clock), frameMs, steps.Samples, steps.Time, ahead.Samples, ahead.Time,
                              present.Time, render.Time, swap.Time,
                              timings.Frame.IsValid() ? std::format("{:.3f}", timings.Frame.GpuMs) : std::string{}, timings.AgeFrames,
                              clock->State.Now, scene.GetGameState().Commands.GetAppliedCount(), guests ? guests->Present.Num() : 0,
                              guests ? guests->Revision : 0, lifts ? lifts->Revision : 0, driver ? driver->GetRig().GetDistance() : 0.0f,
                              falling.Enabled ? falling.Intensity : 0.0f, fog.Enabled ? fog.Density : 0.0f,
                              FormatShadowCache(Renderer3D::GetCascadeCacheStats()));

        std::vector<std::pair<f64, std::string>> parts;
        const auto list = [&]()
        {
            std::ranges::sort(parts, std::ranges::greater{});
            for (const auto& [ms, text] : parts)
                m_File << text << ';';
            parts.clear();
        };
        for (const auto& [name, data] : scopes)
        {
            if (static_cast<f64>(data.Time) >= kLeastMs)
                parts.emplace_back(data.Time, std::format("{}={:.3f}x{}", Name(name), data.Time, data.Samples));
        }
        list();
        m_File << ',';
        for (const auto& pass : timings.Passes)
        {
            if (pass.IsValid() && pass.Sample.GpuMs >= kLeastMs)
                parts.emplace_back(pass.Sample.GpuMs, std::format("{}={:.3f}", Name(pass.Name.ToView()), pass.Sample.GpuMs));
        }
        list();
        m_File << '\n';
    }

    f32 PlayedMs(f32 frameMs)
    {
        return std::isfinite(frameMs) ? std::clamp(frameMs, 0.0f, kLongestPlayedMs) : 0.0f;
    }

    std::optional<bool> SlowSeconds::Add(f32 frameMs)
    {
        if (!std::isfinite(frameMs) || frameMs <= 0.0f)
            return std::nullopt;
        m_Ms += frameMs;
        ++m_Frames;
        if (m_Ms < 1000.0f)
            return std::nullopt;
        const bool slow = m_Frames >= kFewestFrames && m_Ms > kSlowMs * static_cast<f32>(m_Frames);
        m_Ms = 0.0f;
        m_Frames = 0;
        return slow;
    }

    std::string WhatIsOpen()
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        Ref<ScriptClass> buildMode = ScriptEngine::GetEntityClass("Kestrel.StrategyBuildMode");
        MonoMethod* method = buildMode ? buildMode->GetMethod("WhatIsOpen", 0) : nullptr;
        if (!method)
            return {};
        for (const UUID id : ScriptEngine::GetEntityInstanceIDs())
        {
            Ref<ScriptInstance> instance = ScriptEngine::GetEntityScriptInstance(id);
            if (!instance || instance->GetScriptClass() != buildMode)
                continue;
            bool threw = false;
            MonoObject* said = buildMode->InvokeMethod(instance->GetManagedObject(), method, nullptr, &threw);
            char* utf8 = said && !threw ? mono_string_to_utf8(reinterpret_cast<MonoString*>(said)) : nullptr;
            std::string text = utf8 ? utf8 : "";
            if (utf8)
                mono_free(utf8);
            return text;
        }
#endif
        return {};
    }

    std::string SlowStretch::Text() const
    {
        const f32 frames = static_cast<f32>(std::max(Asked, 1u));
        std::vector<std::pair<f32, std::string>> most;
        for (const auto& [name, ms] : Scopes)
            most.emplace_back(ms / frames, name);
        std::ranges::sort(most, std::ranges::greater{});
        std::string text = std::format("{:.1f} s at {:.0f} frames a second, {:.0f} s into the game: {}, {:.1f} steps a frame of {:.1f} ms, graphics {:.1f} ms, "
                                       "camera {:.0f} m away, snowfall {:.2f}, fog {:.5f}, {} guests; open: {}",
                                       Seconds, static_cast<f64>(Frames) / std::max(Seconds, 1e-3), At, Shares(States), Steps / frames, StepsMs / std::max(Steps, 1.0f),
                                       GpuMs / static_cast<f32>(std::max(GpuFrames, 1u)), CameraDistance, Snowfall, FogDensity, Guests, Shares(Doings));
        if (ShadowCacheFrames > 0u)
        {
            const f32 cacheFrames = static_cast<f32>(ShadowCacheFrames);
            std::string reasons = "none";
            if (!ShadowRebuildReasons.empty())
            {
                constexpr sizet kMostReasons = 4;
                std::vector<std::pair<u32, std::string>> ranked;
                for (const auto& [why, count] : ShadowRebuildReasons)
                    ranked.emplace_back(count, why);
                std::ranges::sort(ranked, std::ranges::greater{});
                reasons.clear();
                for (sizet i = 0; i < std::min(ranked.size(), kMostReasons); ++i)
                    reasons += std::format("{}{} {}", i ? ", " : "", ranked[i].second, ranked[i].first);
                if (ranked.size() > kMostReasons)
                    reasons += ", others";
            }
            text += std::format("; shadow cache: {:.1f}/{:.0f} rebuilt a frame ({})",
                                static_cast<f32>(ShadowCacheRebuilt) / cacheFrames,
                                static_cast<f32>(ShadowCacheCascades) / cacheFrames, reasons);
        }
        text += std::format("; processor, ms a frame over {} of {} frames:", Asked, Frames);
        for (sizet i = 0; i < std::min<sizet>(most.size(), 12); ++i)
            text += std::format(" {}={:.1f}", most[i].second, most[i].first);
        return text;
    }

    void SlowFrames::Add(Scene& scene, f32 frameMs)
    {
        const auto* clock = Clock::Find(scene);
        const auto* profiler = GetGlobalPerformanceProfiler();
        if (!clock || !profiler)
            return;
        if (frameMs > SlowSeconds::kSlowMs || m_Slow)
        {
            // Fast frames cost nothing here. A slow second has slow frames in it, and those say why.
            const auto& scopes = profiler->GetPreviousFrameData();
            for (const auto& [name, data] : scopes)
                m_Second.Scopes[name] += data.Time;
            const auto steps = Scope(scopes, "Scene::SimulateRuntimeStep");
            m_Second.Steps += static_cast<f32>(steps.Samples);
            m_Second.StepsMs += steps.Time;
            if (const auto gpu = GPUPassTimerPool::GetInstance().GetLastFrameGpuSample(); gpu.IsValid())
            {
                m_Second.GpuMs += static_cast<f32>(gpu.GpuMs);
                ++m_Second.GpuFrames;
            }
            Saw(frameMs, SpeedState(*clock), WhatIsOpen());
            SawShadowCache(Renderer3D::GetCascadeCacheStats());
        }
        if (!Ended(frameMs))
            return;
        // As it was in the last slow second.
        SlowStretch& all = *m_Slow;
        const auto* guests = Guests::Find(scene);
        const auto* driver = StrategyCameraDriver::Find(scene);
        const auto& falling = scene.GetPrecipitationSettings();
        const auto& fog = scene.GetFogSettings();
        all.CameraDistance = driver ? driver->GetRig().GetDistance() : 0.0f;
        all.Snowfall = falling.Enabled ? falling.Intensity : 0.0f;
        all.FogDensity = fog.Enabled ? fog.Density : 0.0f;
        all.Guests = guests ? static_cast<u32>(guests->Present.Num()) - guests->Departed : 0;
    }

    void SlowFrames::Saw(f32 frameMs, const std::string& state, const std::string& open)
    {
        const f64 seconds = static_cast<f64>(PlayedMs(frameMs)) / 1000.0;
        ++m_Second.Asked;
        m_Second.States[state] += seconds;
        m_Second.Doings[open] += seconds;
    }

    void SlowFrames::SawShadowCache(const CascadeShadowCache::Stats& stats)
    {
        if (stats.CachedCascades == 0u)
            return;
        ++m_Second.ShadowCacheFrames;
        m_Second.ShadowCacheRebuilt += stats.Rebuilt;
        m_Second.ShadowCacheCascades += stats.CachedCascades;
        for (u32 c = 0; c < 4u; ++c)
        {
            if (((stats.RebuiltMask >> c) & 1u) != 0u)
            {
                const char* reason = stats.RebuildReason[c] ? stats.RebuildReason[c] : "unknown";
                ++m_Second.ShadowRebuildReasons[reason];
            }
        }
    }

    bool SlowFrames::Ended(f32 frameMs)
    {
        const f64 seconds = static_cast<f64>(PlayedMs(frameMs)) / 1000.0;
        m_Played += seconds;
        if (frameMs > kLongestPlayedMs)
        {
            Close();
            return false;
        }
        ++m_Second.Frames;
        m_Second.Seconds += seconds;
        const auto slow = m_Seconds.Add(frameMs);
        if (!slow)
            return false;
        SlowStretch second = std::exchange(m_Second, SlowStretch{});
        if (!*slow)
        {
            Close();
            return false;
        }
        if (!m_Slow)
        {
            m_Slow.emplace();
            m_Slow->At = m_Played - second.Seconds;
        }
        SlowStretch& all = *m_Slow;
        all.Seconds += second.Seconds;
        all.Frames += second.Frames;
        all.Asked += second.Asked;
        all.Steps += second.Steps;
        all.StepsMs += second.StepsMs;
        all.GpuMs += second.GpuMs;
        all.GpuFrames += second.GpuFrames;
        all.ShadowCacheFrames += second.ShadowCacheFrames;
        all.ShadowCacheRebuilt += second.ShadowCacheRebuilt;
        all.ShadowCacheCascades += second.ShadowCacheCascades;
        for (const auto& [why, count] : second.ShadowRebuildReasons)
            all.ShadowRebuildReasons[why] += count;
        for (const auto& [name, ms] : second.Scopes)
            all.Scopes[name] += ms;
        // The fast frames in between were not asked: their time goes by the shares of those that were.
        const auto share = [&second](std::map<std::string, f64>& to, const std::map<std::string, f64>& from)
        {
            f64 seen = 0.0;
            for (const auto& [name, spent] : from)
                seen += spent;
            for (const auto& [name, spent] : from)
                to[name] += seen > 0.0 ? spent * second.Seconds / seen : 0.0;
        };
        share(all.States, second.States);
        share(all.Doings, second.Doings);
        return true;
    }

    void SlowFrames::Close()
    {
        m_Second = {};
        m_Seconds = {};
        if (!m_Slow)
            return;
        Keep(std::move(*m_Slow));
        m_Slow.reset();
    }

    void SlowFrames::Keep(SlowStretch stretch)
    {
        OLO_WARN("[Playtest] Slow: {}", stretch.Text());
        ++m_Count;
        m_SlowSeconds += stretch.Seconds;
        m_Longest.push_back(std::move(stretch));
        if (m_Longest.size() > kMost)
            m_Longest.erase(std::ranges::min_element(m_Longest, {}, &SlowStretch::Seconds));
    }

    std::vector<SpeedTour::Leg> SpeedTour::Plan(const KestrelClockComponent& clock)
    {
        std::vector<u32> speeds{ Clock::kWatchSpeed };
        for (const u64 rate : kRates)
        {
            for (u32 speed = 1; speed <= Clock::kMaxSpeed; ++speed)
            {
                if (Clock::RateOf(clock, speed) == rate)
                    speeds.push_back(speed);
            }
        }
        std::vector<Leg> plan;
        for (const bool snowfall : { false, true })
        {
            for (const bool distant : { false, true })
            {
                for (u32 round = 0; round < 2; ++round)
                {
                    for (const u32 speed : speeds)
                    {
                        plan.push_back({ speed, distant, snowfall });
                        plan.push_back({ 0, distant, snowfall });
                    }
                }
            }
        }
        return plan;
    }

    SpeedTour::SpeedTour(f32 secondsPerLeg)
        : m_SecondsPerLeg(std::isfinite(secondsPerLeg) ? std::clamp(secondsPerLeg, 1.0f, 120.0f) : 5.0f)
    {
    }

    bool SpeedTour::Fail(const char* why)
    {
        OLO_ERROR("[Playtest] The speed tour stops at leg {} of {}: {}", m_Leg + 1, m_Plan.size(), why);
        return true;
    }

    bool SpeedTour::Begin(Scene& scene)
    {
        const Leg& leg = m_Plan[m_Leg];
        auto* driver = StrategyCameraDriver::Find(scene);
        if (!driver)
            return false;
        if (leg.Far != m_Far)
        {
            const auto& rig = driver->GetRig();
            const auto pose = rig.GetPose();
            const f32 pitch = -pose.Rotation.x;
            const f32 distance = rig.GetDistance();
            const glm::vec3 focus = pose.Position + glm::quat(pose.Rotation) * glm::vec3(0.0f, 0.0f, -distance);
            const auto settings = rig.GetSettings();
            if (!StrategyCameraDriver::LookFrom(scene, driver->GetCamera(), settings, focus, pose.Rotation.y, pitch,
                                                std::clamp(leg.Far ? distance * kFarther : distance / kFarther, settings.MinDistance, settings.MaxDistance)))
                return false;
            m_Far = leg.Far;
        }
        if (!scene.GetGameState().Commands.Submit(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ leg.Speed, 0 }).Accepted)
            return false;
        OLO_INFO("[Playtest] Speed tour, leg {} of {}: speed {}, {}, {}", m_Leg + 1, m_Plan.size(), leg.Speed, leg.Far ? "far" : "near",
                 leg.Snowfall ? "snowfall" : "as found");
        m_InLeg = 0.0f;
        m_Started = true;
        return true;
    }

    bool SpeedTour::Frame(Scene& scene, f32 frameSeconds)
    {
        const auto* clock = Clock::Find(scene);
        if (!clock || !clock->Pacing.Initialized || clock->Pacing.Advancing)
            return false;
        if (m_Plan.empty())
            m_Plan = Plan(*clock);
        if (m_Started)
        {
            m_InLeg += std::isfinite(frameSeconds) ? std::max(frameSeconds, 0.0f) : 0.0f;
            if (m_InLeg < m_SecondsPerLeg)
                return false;
            m_Started = false;
            if (++m_Leg == m_Plan.size())
            {
                OLO_INFO("[Playtest] The speed tour is complete");
                return true;
            }
        }
        const bool first = m_Leg == 0 || !m_Plan[m_Leg - 1].Snowfall;
        const auto& falling = scene.GetPrecipitationSettings();
        if (m_Plan[m_Leg].Snowfall && first && !(falling.Enabled && falling.Type == PrecipitationType::Snow))
        {
            // On to the same hour of the next day.
            if (++m_Days > kMostDays)
                return Fail("no snowfall was found");
            const auto next = scene.GetGameState().Commands.Submit(scene, Clock::kAdvanceToCommand,
                                                                   AdvanceToCommand{ clock->State.Now + kSecondsPerDay, 0, 0 });
            return next.Accepted ? false : Fail("the clock refuses to advance");
        }
        return Begin(scene) ? false : Fail("the camera or the clock refuses");
    }
} // namespace Kestrel
