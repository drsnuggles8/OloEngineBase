#pragma once

#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Renderer/Crowd/CrowdAnimationComponent.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"

#include <nlohmann/json.hpp>
#include <array>
#include <stdexcept>
#include <string>
#include <string_view>

namespace OloEngine::Tests::BusyView
{
    using Json = nlohmann::json;

    inline void DisableGuestShadows(Scene& scene)
    {
        auto owners = scene.GetAllEntitiesWith<CrowdAnimationComponent, InstancedMeshComponent>();
        if (owners.begin() == owners.end())
            throw std::runtime_error("no crowd render owners");
        for (auto entity : owners)
            owners.get<InstancedMeshComponent>(entity).CastShadows = false;
    }

    inline void EnableAllGuestShadowCascades(Scene& scene)
    {
        auto owners = scene.GetAllEntitiesWith<CrowdAnimationComponent>();
        if (owners.begin() == owners.end())
            throw std::runtime_error("no crowd render owners");
        for (auto entity : owners)
            owners.get<CrowdAnimationComponent>(entity).m_ShadowCascadeMask = 0xFu;
    }

    // Serialize only after the last interval. Keep nested spans and repeated
    // names, so a report can compute self time without summing parent times.
    inline void AttachTrace(PerformanceProfiler& profiler, Json& frames)
    {
        auto& ring = profiler.GetCpuScopeRing();
        ring.Disarm();
        const auto trace = ring.Capture();
        if (trace.FramesOverwritten || trace.LateCompletions || trace.PartialFramesDiscarded ||
            static_cast<sizet>(trace.Frames.Num()) != frames.size())
            throw std::runtime_error("incomplete busy-view CPU trace");
        for (const auto& frame : trace.Frames)
        {
            if (frame.DroppedEvents || !frame.EventCount)
                throw std::runtime_error("missing CPU zones");
            // The report charges children against these two roots. A scope
            // macro compiled out of this target once dropped both silently.
            static constexpr std::array<std::string_view, 2> Roots{ "Stress::Step", "Stress::Render" };
            sizet roots = 0;
            auto& zones = frames.at(frame.Id - 1)["zones"];
            for (u32 i = 0; i < frame.EventCount; ++i)
            {
                const auto& event = trace.Events[static_cast<i32>(frame.EventOffset + i)];
                if (!event.Complete || event.NameTruncated)
                    throw std::runtime_error("incomplete CPU zone");
                if (event.Depth == 0 && (roots == Roots.size() || Roots[roots++] != event.Name.data()))
                    throw std::runtime_error("unexpected busy-view root zone");
                zones.push_back({ event.Name.data(), event.Depth, event.StartMs, event.DurationMs });
            }
            if (roots != Roots.size())
                throw std::runtime_error("missing busy-view root zone");
        }
    }

    // The fixed fixture has one directional light, no local atlas and all
    // cascades active (terrain). Only then does cull slot i mean cascade i.
    // Readbacks stall, so collect one census on the untimed final pose.
    inline Json ShadowCensus(Scene& scene)
    {
        const auto& map = Renderer3D::GetShadowMap();
        Json result{ { "enabled", map.IsEnabled() }, { "resolution", map.GetResolution() }, { "cascades", Json::array() } };
        if (!map.IsEnabled())
            return result;

        const auto& profiler = RendererProfiler::GetInstance();
        const auto& terrain = profiler.GetCascadeTerrainDraws();
        if (!map.IsDirectionalShadowRequested() || map.IsVirtualShadowMapActive() || map.GetAtlasEntryCount() ||
            static_cast<u32>(terrain.Num()) != ShadowMap::MAX_CSM_CASCADES)
            throw std::runtime_error("expected directional cascades only");
        const auto& trees = scene.FindEntityByName("Slice Valley").GetComponent<FoliageComponent>();
        for (u32 i = 0; i < ShadowMap::MAX_CSM_CASCADES; ++i)
        {
            const std::string label = "Shadow CSM cascade " + std::to_string(i);
            u32 draws = 0, instances = 0;
            u64 indices = 0;
            for (const auto& draw : profiler.GetInstancedDrawRecords())
            {
                if (draw.m_Source.ToView() != label)
                    continue;
                ++draws;
                instances += draw.m_InstanceCount;
                indices += static_cast<u64>(draw.m_IndexCount) * draw.m_InstanceCount;
            }
            Json layers = Json::array();
            if (trees.m_Enabled && trees.m_Renderer)
            {
                const auto slot = static_cast<FoliageGPUCuller::ViewSlot>(FoliageGPUCuller::ShadowSlot(i));
                const auto count = trees.m_Renderer->GetLayerCount();
                FoliageGPUCuller::Readback view;
                const bool read = trees.m_Renderer->ReadbackCull(slot, view);
                for (u32 layer = 0; layer < count; ++layer)
                {
                    if (read)
                        layers.push_back({ { "layer", layer },
                                           { "cards", view.CountOf(layer, FoliageGPUCuller::Level::Picture) },
                                           { "meshes", view.CountOf(layer, FoliageGPUCuller::Level::Near) +
                                                           view.CountOf(layer, FoliageGPUCuller::Level::Middle) } });
                    else
                        layers.push_back(nullptr);
                }
            }
            result["cascades"].push_back({ { "meshDraws", draws }, { "meshInstances", instances }, { "meshIndices", indices }, { "terrainDraws", terrain[static_cast<i32>(i)] }, { "treeCull", layers } });
        }
        return result;
    }
} // namespace OloEngine::Tests::BusyView
