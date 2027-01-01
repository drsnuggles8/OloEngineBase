#include "OloEnginePCH.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Terrain/TerrainStreamer.h"
#include <limits>
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Task/Scheduler.h"
#include "OloEngine/Task/ParallelFor.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Terrain/Foliage/FoliageWind.h"
#include "OloEngine/Terrain/Foliage/FoliageWindUniforms.h"
#include "OloEngine/Terrain/Foliage/FoliageAlphaCoverage.h"
#include "OloEngine/Terrain/Foliage/FoliageInteraction.h"
#include "OloEngine/Wind/WindSystem.h"
#include "FoliageRenderer.h"
#include "OloEngine/Terrain/Foliage/FoliageClearingEdit.h"
#include "FoliageKinds.h"
#include "ForestLoading.h"
#include "FoliageStreamingPayload.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Debug/RendererMemoryFormat.h"
#include "OloEngine/Renderer/AlphaCoverageMips.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Renderer/IndexBuffer.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/Buffer.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Project/ContentPath.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RayTracing/VegetationDiagnostics.h"
#include "OloEngine/Renderer/RayTracing/VegetationSurfaceCache.h"
#include "OloEngine/Renderer/Passes/DeferredLightingPass.h"
#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Shadow/FoliageShadowInvalidation.h"
#include "OloEngine/Renderer/Shadow/VirtualShadowMap.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/Instancing/InstanceBuffer.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Snow/SnowSurfaceMap.h"
#include "OloEngine/Terrain/TerrainMaterial.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/Impostor/ImpostorBaker.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/Model.h"
#include "OloEngine/Renderer/MaterialKind.h"

#include <glm/gtc/constants.hpp>

#include <bit>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace OloEngine
{
    // THE CARD IS THE MESH'S BAKE ONLY WHEN THE MESH HAS ITS OWN TEXTURES.
    // Every imported plant carries its own (its .mtl), and its card is the
    // vegetation import's billboard of it, over the mesh's own frame. A mesh with
    // no material of its own is drawn with the layer's albedo, which is then a
    // texture for the mesh's UVs rather than a picture of the plant: drawn as a
    // bake, the procedural pine.obj with grass.png that the foliage fixtures
    // author turned from a 1 m strip into a 10 m grass tuft. So any part that
    // borrows the layer's albedo keeps the whole layer on the legacy card.
    f32 FoliageRenderer::MeshLayerCardLane(const LayerRenderData& data)
    {
        if (!data.CardUsesMeshBake)
            return 0.0f;
        return FoliageLod::CardNormalLane(data.CardNormalTilt);
    }

    void FoliageRenderer::QueueRayTracing(u64 owner, const glm::vec3& cameraPosition) const
    {
        if (!Renderer3D::WantsRayTracingVegetation())
            return;
        OLO_PERF_SCOPE_AUTO("Vegetation::Queue");
        auto& cache = Renderer3D::GetVegetationSurfaceCache();
        const auto field = WindSystem::GetGPUData();
        // sqrt(||A||_1 * ||A||_infinity) bounds the spectral norm and retains
        // norm 1 for an identity terrain (unlike the Frobenius bound).
        f32 maxColumn = 0.0f, maxRow = 0.0f;
        for (u32 axis = 0u; axis < 3u; ++axis)
        {
            f32 column = 0.0f, row = 0.0f;
            for (u32 lane = 0u; lane < 3u; ++lane)
            {
                column += std::abs(m_TerrainTransform[axis][lane]);
                row += std::abs(m_TerrainTransform[lane][axis]);
            }
            maxColumn = std::max(maxColumn, column);
            maxRow = std::max(maxRow, row);
        }
        const f32 transformNorm = std::sqrt(maxColumn * maxRow);
        const bool reflectionsReadVegetation = Renderer3D::GetPostProcessSettings().RayTracedReflection.Enabled;
        const auto& rayTracingScene = Renderer3D::GetRayTracingScene();
        // What one group of `plants` occupies, staged and as acceleration
        // structures: one BLAS per part, each over the group's whole vertex
        // stream, sized by the device (#1533). The cache budgets both.
        const auto geometryBytes = [](const LayerRenderData& layer, bool mesh, u64 plants) -> u64
        {
            return plants * ((mesh ? static_cast<u64>(layer.MeshVertexCount) : 4u) * sizeof(Vertex) +
                             (mesh ? static_cast<u64>(layer.MeshRayTracingIndices.Num()) : 6u) * sizeof(u32) + sizeof(FoliageInstanceData));
        };
        const auto accelerationBytes = [&](const LayerRenderData& layer, bool mesh, u64 plants) -> u64
        {
            const u64 vertices = plants * (mesh ? static_cast<u64>(layer.MeshVertexCount) : 4u);
            if (vertices > std::numeric_limits<u32>::max())
                return std::numeric_limits<u64>::max();
            if (!mesh)
                return rayTracingScene.EstimateDeformedBlasBytes(static_cast<u32>(vertices), static_cast<u32>(plants * 2u));
            u64 bytes = 0u;
            for (const auto& part : layer.MeshParts)
                if (part.IndexCount > 0u)
                    bytes += rayTracingScene.EstimateDeformedBlasBytes(static_cast<u32>(vertices),
                                                                       static_cast<u32>(plants * (part.IndexCount / 3u)));
            return bytes;
        };
        // How fast a layer's plants can move, world units a second. One bound
        // for every representation: an impostor sways under the same wind
        // model as the mesh it stands in for (#1502).
        const auto velocityBound = [&](const LayerRenderData& layer) -> f32
        {
            f32 bound = RayTracing::VegetationPolicy::WindVelocityBound(
                layer.WindStrength, layer.WindSpeed, layer.WindWeights.y, layer.WindWeights.z,
                field.TimeAndFlags.y > 0.5f, field.DirectionAndSpeed.w,
                field.GustAndTurbulence.x, field.GustAndTurbulence.y, transformNorm);
            // A running actor moves a plant far faster than wind does,
            // and ProxyAgeLimit is error/velocity — so a bound that
            // ignored interaction would keep serving a snapshot taken
            // before the actor arrived. Reported by the field from its
            // own springs rather than estimated here.
            if (const f32 bendRate = FoliageInteractionField::GetMaximumBendRate();
                std::isfinite(bendRate) && std::isfinite(bound))
                bound += bendRate * layer.InteractionResponse * transformNorm;
            return bound;
        };
        // Where a casting group stops refreshing every frame (#1354, and
        // queueGroup's DetailedDistance below).
        const auto castingDetailedDistance = [](const LayerRenderData& layer, bool mesh)
        {
            return mesh ? std::max(50.0f, layer.MeshFadeStartDistance) : RayTracing::VegetationPolicy::DetailedCardDistance;
        };
        // One group of one layer's plants in one representation, described and
        // queued -- or refused, counted against that layer's completeness.
        const auto queueGroup = [&](const LayerRenderData& layer, u32 representation,
                                    std::span<const FoliageInstanceRecord* const> records, u64 estimatedBytes,
                                    u64 estimatedAccelerationBytes, f32 distanceToView)
        {
            const bool mesh = representation != 2u;
            const bool impostor = representation == 1u;
            const u32 memoryScale = RayTracing::VegetationDiagnostics::GetMemoryScale();
            const u64 accelerationLimit = RayTracing::VegetationPolicy::AccelerationByteLimit(memoryScale);
            if (!cache.HasQueueCapacity() || estimatedBytes > RayTracing::VegetationPolicy::GeometryByteLimit(memoryScale) ||
                estimatedAccelerationBytes > accelerationLimit)
            {
                using RayTracing::VegetationPressure;
                cache.Refuse(layer.CastShadows, estimatedAccelerationBytes > accelerationLimit
                                                    ? VegetationPressure::AccelerationMemory
                                                : cache.GetQueuedGroups() >= RayTracing::VegetationPolicy::ResidentGroups
                                                    ? VegetationPressure::ResidentGroups
                                                    : VegetationPressure::GeometryMemory);
                return;
            }
            RayTracing::VegetationSurfaceInput input;
            input.Owner = owner;
            input.FirstPlantId = records[0]->m_Id;
            input.Rest = mesh ? layer.MeshVBO : layer.QuadVBO;
            input.VertexCount = mesh ? layer.MeshVertexCount : 4u;
            input.WorldTransform = m_TerrainTransform;
            // A reflection-only layer is a SNAPSHOT everywhere (#1533): its wind is
            // refreshed within the proxies' error deadline, not every frame, which
            // is what lets the lawn's near field fit the per-frame budget at all.
            input.DetailedDistance = !layer.CastShadows ? 0.0f : castingDetailedDistance(layer, mesh);
            input.DistanceToView = distanceToView;
            const u32 partCount = mesh ? static_cast<u32>(layer.MeshParts.Num()) : 1u;
            bool validParts = true;
            for (u32 part = 0u; part < partCount; ++part)
            {
                RayTracing::VegetationSurfacePart surface;
                surface.Slot = part;
                if (mesh)
                {
                    const auto& range = layer.MeshParts[part];
                    if (range.IndexCount == 0u)
                        continue;
                    if (static_cast<u64>(range.BaseIndex) + range.IndexCount > layer.MeshRayTracingIndices.Num())
                    {
                        validParts = false;
                        break;
                    }
                    surface.Indices.Append(layer.MeshRayTracingIndices.GetData() + range.BaseIndex,
                                           static_cast<i32>(range.IndexCount));
                }
                else
                    surface.Indices = { 0u, 1u, 2u, 2u, 3u, 0u };
                surface.Material.m_BaseColorFactor = glm::vec4(layer.BaseColor, 1.0f);
                surface.Material.m_RoughnessFactor = layer.LeafRoughness;
                surface.Material.m_AlphaMode = std::to_underlying(AlphaMode::Mask);
                surface.Material.m_AlphaCutoff = layer.AlphaCutoff;
                surface.Material.m_MaterialKind = std::to_underlying(MaterialKind::Foliage);
                surface.Material.m_Flags = GPUSceneMaterialFlagTwoSided | GPUSceneMaterialFlagDepthTest;
                const auto albedo = mesh && layer.MeshParts[part].Albedo ? layer.MeshParts[part].Albedo : layer.AlbedoTexture;
                if (albedo && albedo->IsLoaded())
                {
                    surface.Material.m_Albedo.m_Handle = albedo->GetRHIHandle();
                    surface.Material.m_Albedo.m_HeapOffset = HeapBinding::ResolveRecordTextureOffset(
                                                                 albedo->GetRHIHandle(), HeapBinding::MaterialTexture2DSampler())
                                                                 .Value;
                }
                input.Parts.Add(std::move(surface));
            }
            if (!validParts)
            {
                cache.Refuse(layer.CastShadows, RayTracing::VegetationPressure::InvalidContent);
                return;
            }
            // The rows' content key (#1533): the registry generation advances on
            // any change to a plant, so it, the plant ids and the layer values
            // written into each row name the rows exactly. A group the cache
            // already holds under it is sent without rows.
            u64 contentKey = 0x9e3779b97f4a7c15ull;
            const auto mixKey = [&contentKey](u64 value)
            {
                contentKey = (contentKey ^ value) * 0x100000001b3ull;
                contentKey ^= contentKey >> 29u;
            };
            mixKey(m_Canonical->Registry.GetGeneration());
            mixKey(RHI::HashKey(input.Rest->GetRHIHandle()));
            mixKey(input.VertexCount);
            mixKey(std::bit_cast<u32>(layer.BaseColor.x) | (static_cast<u64>(std::bit_cast<u32>(layer.BaseColor.y)) << 32u));
            mixKey(std::bit_cast<u32>(layer.BaseColor.z) | (static_cast<u64>(std::bit_cast<u32>(layer.AlphaCutoff)) << 32u));
            // And the plants' identity without their order (#1354), which the
            // cache reads to tell a regroup from a representation change.
            u64 plantSet = 0u;
            for (const FoliageInstanceRecord* record : records)
            {
                mixKey(record->m_Id);
                plantSet += RayTracing::VegetationPlantTerm(record->m_Id);
            }
            input.ContentKey = contentKey != 0u ? contentKey : 1u;
            input.PlantSetSum = plantSet != 0u ? plantSet : 1u;
            input.ContentGeneration = m_Canonical->Registry.GetGeneration();
            if (cache.HoldsContent(owner, input.FirstPlantId, input.Rest, input.ContentKey))
                input.HeldPlantCount = static_cast<u32>(records.size());
            else
            {
                input.Rows.Reserve(static_cast<i32>(records.size()));
                for (const FoliageInstanceRecord* plantRecord : records)
                {
                    const auto& record = *plantRecord;
                    input.Rows.Add({ glm::vec4(record.m_Position, record.m_Scale),
                                     glm::vec4(record.m_Rotation, record.m_Height, 1.0f, FoliageWindPhase(record.m_Id)),
                                     glm::vec4(layer.BaseColor, layer.AlphaCutoff) });
                }
            }
            auto& wind = input.Wind;
            ApplyFoliageWind(wind, layer.WindStrength, layer.WindSpeed, layer.WindWeights, m_Time, m_PrevTime);
            wind.MeshParams.x = mesh ? 1.0f : 0.0f;
            wind.MeshParams.z = impostor ? 1.0f : 0.0f;
            // A mesh layer's card is the mesh's bake (#1533): sized like
            // the mesh, with the mesh's mean normal (the lane). Kept at the
            // plant's own yaw here, unlike the raster card: a proxy turned
            // to the main view would be neither a ray-space silhouette nor
            // a cacheable one.
            wind.MeshParams.w = mesh ? 0.0f : MeshLayerCardLane(layer);
            wind.ImpostorParams1.x = impostor ? 1.0f : 0.0f;
            // The ray-traced vegetation representation (issue #1240)
            // takes the same influence set as the raster passes, so a
            // plant a character is standing on casts a bent ray-traced
            // shadow too. It is a SNAPSHOT: the cache's refresh key
            // deliberately excludes time (see VegetationSurfaceCache),
            // so interaction reaches RT on the same cadence wind phase
            // does, not per frame. The velocity bound below is what
            // keeps that cadence honest.
            ApplyFoliageInteraction(wind, layer.InteractionResponse);
            input.HistoryContinuous = WindSystem::HasStableParameters() && m_Time >= m_PrevTime;
            input.CastShadows = layer.CastShadows;
            input.AccelerationBytes = estimatedAccelerationBytes;
            input.VelocityBound = velocityBound(layer);
            input.ScheduleVelocityBound = layer.RayTracingScheduleBound;
            input.ScheduleFrameStep = m_PlanScheduleStep;
            cache.Queue(std::move(input));
        };
        // What the cached split was taken from, besides the camera: every
        // layer field that decides a plant's group, tier or cost.
        u64 layersKey = 0xcbf29ce484222325ull;
        const auto mixLayers = [&layersKey](u64 value)
        {
            layersKey = (layersKey ^ value) * 0x100000001b3ull;
            layersKey ^= layersKey >> 29u;
        };
        for (const auto& layer : m_Layers)
        {
            mixLayers(layer.CastShadows ? 1u : 0u);
            mixLayers(std::bit_cast<u32>(layer.ViewDistance) | (static_cast<u64>(std::bit_cast<u32>(layer.MeshViewDistance)) << 32u));
            mixLayers((layer.UseImpostor ? 1u : 0u) | (layer.Impostor.IsValid() ? 2u : 0u));
            mixLayers(layer.MeshVBO ? RHI::HashKey(layer.MeshVBO->GetRHIHandle()) : 0u);
            mixLayers(layer.QuadVBO ? RHI::HashKey(layer.QuadVBO->GetRHIHandle()) : 0u);
            mixLayers(layer.MeshVertexCount | (static_cast<u64>(layer.MeshRayTracingIndices.Num()) << 32u));
            for (const auto& part : layer.MeshParts)
                mixLayers(part.IndexCount);
        }
        const bool splitReused = reflectionsReadVegetation && m_ReflectionSplit.Valid &&
                                 m_ReflectionSplit.RecordsEpoch == m_Canonical->Registry.GetRecordsEpoch() &&
                                 m_ReflectionSplit.LayersKey == layersKey &&
                                 Math::BitwiseEqual(m_ReflectionSplit.Terrain, m_TerrainTransform) &&
                                 glm::length(cameraPosition - m_ReflectionSplit.Camera) < kReflectionSplitTolerance;
        auto& reflectionCandidates = m_ReflectionSplit.Candidates;
        auto& reflectionRecords = m_ReflectionSplit.Records;
        if (!splitReused)
        {
            reflectionCandidates.Reset();
            reflectionRecords.Reset();
        }
        // The casting groups, planned before any is queued (#1354): a caster
        // that does not fit is no longer refused on its own, taking every
        // ray-traced effect with it, while a complete cheaper tier would fit.
        struct CastingCandidate
        {
            u32 LayerIndex = 0u;
            u32 Representation = 0u;
            RayTracing::VegetationPolicy::CastingGroupCost Cost;
            /// The registry cell the group was sliced from: the hysteresis key.
            u32 Cell = 0u;
            f32 Distance = 0.0f;
            u64 FirstId = 0u;
            u32 FirstRecord = 0u;
            u32 RecordCount = 0u;
        };
        TArray<CastingCandidate> castingCandidates;
        // The wind clock's step since the last plan, which sets how often a
        // proxy refreshes. Every layer's wind runs on the scene animation clock
        // (#1502), and so does the cache (VegetationSurfaceCache's WindTime).
        // A clock that did not move since the last plan (a second view this
        // frame, a paused scene) keeps the last real step: a zero step would
        // charge no refresh and flip every group to the mesh until it moves.
        const auto stepSince = [](f32 now, f32 last, f32& kept) -> f32
        {
            if (last >= 0.0f && std::isfinite(now) && now > last)
                kept = now - last;
            return kept;
        };
        const f32 animationStep = stepSince(m_Time, m_PlanAnimationTime, m_PlanAnimationStep);
        // The step the cache cuts its refresh period on, and the plan charges
        // (VegetationPolicy::ScheduleFrameStep, #1870): stable under jitter.
        m_PlanScheduleStep = RayTracing::VegetationPolicy::ScheduleFrameStep(m_PlanScheduleStep, animationStep);
        m_PlanAnimationTime = m_Time;
        // Per layer, once: the velocity bound and clock step.
        struct LayerRates
        {
            f32 Velocity = 0.0f;
            f32 Step = 0.0f;
        };
        TArray<LayerRates> layerRates;
        layerRates.Reserve(m_Layers.Num());
        f32 frameSeconds = 0.0f;
        for (const auto& layer : m_Layers)
        {
            // One schedule bound per layer, with hysteresis (#1870): the plan
            // charges it and every group of the layer is scheduled on it, so
            // the plan pays for exactly the cadence the cache keeps.
            layer.RayTracingScheduleBound = RayTracing::VegetationPolicy::ScheduleVelocityBound(layer.RayTracingScheduleBound,
                                                                                                velocityBound(layer));
            const LayerRates rates{ layer.RayTracingScheduleBound, animationStep };
            frameSeconds = std::max(frameSeconds, rates.Step);
            layerRates.Add(rates);
        }
        const bool forceDetailed = RayTracing::VegetationDiagnostics::GetForceDetailed();
        TArray<const FoliageInstanceRecord*> castingRecords;
        // Keyed by registry cell, which a camera move does not re-slice, and by
        // representation: a cell's mesh and impostor groups both have a card
        // tier since #1870, and one's upgrade must not waive the other's margin.
        const auto castingKey = [](u32 layerIndex, u32 cell, u32 representation)
        {
            return RayTracing::VegetationPlantTerm(static_cast<u64>(cell) ^ (static_cast<u64>(representation) << 40u) ^
                                                   (static_cast<u64>(layerIndex) << 48u));
        };
        // A tier's memory and the full refresh of it, in the backend's units:
        // one build per part, each over the group's whole vertex stream.
        const auto groupCost = [&](const LayerRenderData& layer, bool mesh, u64 plants) -> RayTracing::VegetationPolicy::GroupCost
        {
            RayTracing::VegetationPolicy::GroupCost cost;
            cost.GeometryBytes = geometryBytes(layer, mesh, plants);
            cost.AccelerationBytes = accelerationBytes(layer, mesh, plants);
            if (!mesh)
            {
                cost.RefreshVertices = 4u * plants;
                cost.RefreshTriangles = 2u * plants;
                cost.RefreshBuilds = 1u;
                return cost;
            }
            for (const auto& part : layer.MeshParts)
            {
                if (part.IndexCount == 0u)
                    continue;
                cost.RefreshVertices += plants * layer.MeshVertexCount;
                cost.RefreshTriangles += plants * (part.IndexCount / 3u);
                ++cost.RefreshBuilds;
            }
            return cost;
        };
        // A casting layer's far card plants, grouped by area after the loop
        // (VegetationPolicy::GroupsCardByArea, #1578): sorted by area key,
        // then by canonical id, so a group's first plant -- the cache key --
        // does not move while the camera does.
        struct AreaPlant
        {
            u64 AreaKey = 0u;
            u64 Id = 0u;
            const FoliageInstanceRecord* Record = nullptr;
            f32 Distance = 0.0f;
        };
        TArray<AreaPlant> areaPlants;
        // Each layer's area cell, in registry cells, from its view distance in
        // terrain-local units (the registry slices local positions).
        TArray<u32> areaRatios;
        areaRatios.Reserve(m_Layers.Num());
        for (const auto& layer : m_Layers)
        {
            const f32 localViewDistance = transformNorm > 0.0f && std::isfinite(transformNorm) ? layer.ViewDistance / transformNorm
                                                                                               : layer.ViewDistance;
            areaRatios.Add(RayTracing::VegetationPolicy::CastingAreaCellRatio(localViewDistance, FoliageInstanceRegistry::kGroupSize));
        }
        const auto areaKey = [](u32 layerIndex, glm::ivec2 registryCell, u32 ratio) -> u64
        {
            // 16 bits of layer, 24 of each signed area coordinate (a 16 m
            // registry cell reaches 2^23 * 16 m before this wraps).
            const auto lane = [](i32 coordinate) -> u64
            { return static_cast<u64>(static_cast<u32>(coordinate) & 0xffffffu); };
            return (static_cast<u64>(layerIndex & 0xffffu) << 48u) |
                   (lane(RayTracing::VegetationPolicy::CastingAreaCoordinate(registryCell.x, ratio)) << 24u) |
                   lane(RayTracing::VegetationPolicy::CastingAreaCoordinate(registryCell.y, ratio));
        };
        u32 cell = 0u;
        for (const auto& group : m_Canonical->Registry.GetGroups())
        {
            const u32 groupCell = cell++;
            if (group.m_LayerIndex >= m_Layers.Num())
                continue;
            const auto& layer = m_Layers[group.m_LayerIndex];
            if (!RayTracing::VegetationPolicy::TracesLayer(layer.CastShadows, reflectionsReadVegetation))
                continue; // no ray this frame reads a layer that casts no shadow
            if (layer.UseImpostor && layer.Impostor.IsValid() && !layer.MeshVBO)
            {
                // An atlas without its source mesh cannot produce a ray-space
                // canopy. Count refusal and retain the whole raster tier.
                cache.Refuse(layer.CastShadows, RayTracing::VegetationPressure::InvalidContent);
                continue;
            }
            if (!layer.CastShadows && splitReused)
                continue; // its groups are in the cached split
            TArray<const FoliageInstanceRecord*> meshRecords, impostorRecords, cardRecords;
            TArray<f32> meshDistances, impostorDistances, cardDistances;
            // RebuildGroups keeps these in ascending canonical ID for us, with
            // each one's record index alongside: no lookup per plant.
            const auto& allRecords = m_Canonical->Registry.GetRecords();
            for (const u32 index : group.m_RecordIndices)
            {
                const auto* record = &allRecords[static_cast<i32>(index)];
                const glm::vec3 worldRoot = glm::vec3(m_TerrainTransform * glm::vec4(record->m_Position, 1.0f));
                const f32 distance = glm::length(worldRoot - cameraPosition);
                if (distance > layer.ViewDistance)
                    continue;
                // Retain the authored canopy for an octahedral far LOD: a
                // single main-view-facing card is not a ray-space silhouette.
                const bool mesh = layer.MeshVBO && (!layer.MeshParts.IsEmpty()) &&
                                  ((layer.UseImpostor && layer.Impostor.IsValid()) || distance <= layer.MeshViewDistance);
                const bool impostor = mesh && layer.UseImpostor && layer.Impostor.IsValid() &&
                                      distance > layer.MeshViewDistance;
                if (!mesh && RayTracing::VegetationPolicy::GroupsCardByArea(layer.CastShadows, distance))
                {
                    areaPlants.Add({ areaKey(group.m_LayerIndex, group.m_Cell, areaRatios[static_cast<i32>(group.m_LayerIndex)]),
                                     record->m_Id, record, distance });
                    continue;
                }
                (impostor ? impostorRecords : (mesh ? meshRecords : cardRecords)).Add(record);
                (impostor ? impostorDistances : (mesh ? meshDistances : cardDistances)).Add(distance);
            }
            for (const u32 representation : { 0u, 1u, 2u })
            {
                const bool mesh = representation != 2u;
                const bool impostor = representation == 1u;
                const auto& records = impostor ? impostorRecords : (mesh ? meshRecords : cardRecords);
                const auto& distances = impostor ? impostorDistances : (mesh ? meshDistances : cardDistances);
                const u32 plantsPerGroup = mesh ? RayTracing::VegetationPolicy::PlantsPerGroup : RayTracing::VegetationPolicy::CardPlantsPerGroup;
                for (sizet first = 0u; first < records.Num(); first += plantsPerGroup)
                {
                    const sizet count = std::min(records.Num() - first, static_cast<sizet>(plantsPerGroup));
                    const std::span<const FoliageInstanceRecord* const> slice{ records.GetData() + first, count };
                    const f32 nearest = *std::min_element(distances.GetData() + first, distances.GetData() + first + count);
                    const u64 estimatedBytes = geometryBytes(layer, mesh, count);
                    if (!layer.CastShadows)
                    {
                        // Reflection-only: a card group, with a mesh tier in
                        // the mesh distance, admitted nearest first, below.
                        ReflectionCandidate candidate;
                        candidate.LayerIndex = group.m_LayerIndex;
                        candidate.MeshRepresentation = representation;
                        candidate.Cost.CardGeometryBytes = geometryBytes(layer, false, count);
                        candidate.Cost.CardAccelerationBytes = accelerationBytes(layer, false, count);
                        if (mesh)
                        {
                            candidate.Cost.MeshGeometryBytes = estimatedBytes;
                            candidate.Cost.MeshAccelerationBytes = accelerationBytes(layer, true, count);
                        }
                        candidate.FirstId = slice.front()->m_Id;
                        candidate.FirstRecord = static_cast<u32>(reflectionRecords.Num());
                        candidate.RecordCount = static_cast<u32>(slice.size());
                        reflectionRecords.Append(slice.data(), static_cast<i32>(slice.size()));
                        candidate.Distance = nearest;
                        reflectionCandidates.Add(std::move(candidate));
                        continue;
                    }
                    // A caster's complete lower-cost tier is its card, for an
                    // impostor layer only when the card is the mesh's own
                    // bake (VegetationPolicy::CastingHasCardTier, #1870).
                    CastingCandidate candidate;
                    candidate.LayerIndex = group.m_LayerIndex;
                    candidate.Representation = representation;
                    candidate.Cost.Requested = groupCost(layer, mesh, count);
                    candidate.Cost.HasFallback = RayTracing::VegetationPolicy::CastingHasCardTier(
                        representation == 2u, static_cast<bool>(layer.QuadVBO), layer.UseImpostor && layer.Impostor.IsValid(),
                        layer.CardUsesMeshBake);
                    if (candidate.Cost.HasFallback)
                        candidate.Cost.Fallback = groupCost(layer, false, count);
                    candidate.FirstId = slice.front()->m_Id;
                    candidate.Cell = groupCell;
                    candidate.Cost.WasRequested = m_CastingRequested.contains(castingKey(group.m_LayerIndex, groupCell, representation));
                    // The steady refresh demand of each tier (RefreshRate), at
                    // the BASE error bound even with a far-error reference set:
                    // the cache refreshes on bucket boundaries, in bursts, so a
                    // plan charged the far bound's average rate admitted frames
                    // whose burst the cache then refused, and one refused caster
                    // withholds the shadow TLAS (#1578, meadow edge). The far
                    // bound only lets the cache reuse and hold longer.
                    const LayerRates& rates = layerRates[static_cast<i32>(group.m_LayerIndex)];
                    candidate.Cost.RequestedRate = RayTracing::VegetationPolicy::RefreshRate(
                        forceDetailed || nearest <= castingDetailedDistance(layer, mesh), rates.Velocity, rates.Step, m_PlanScheduleStep);
                    candidate.Cost.FallbackRate = RayTracing::VegetationPolicy::RefreshRate(
                        forceDetailed || nearest <= castingDetailedDistance(layer, false), rates.Velocity, rates.Step, m_PlanScheduleStep);
                    candidate.Distance = nearest;
                    candidate.FirstRecord = static_cast<u32>(castingRecords.Num());
                    candidate.RecordCount = static_cast<u32>(slice.size());
                    castingRecords.Append(slice.data(), static_cast<i32>(slice.size()));
                    castingCandidates.Add(std::move(candidate));
                }
            }
        }
        // THE FAR CASTING CARDS, one group per area cell (#1578). Cards have
        // no lower tier, so each is requested at its card cost, refreshed on
        // the card's proxy deadline like the per-cell card groups it replaces.
        if (!areaPlants.IsEmpty())
        {
            std::ranges::sort(areaPlants, [](const AreaPlant& a, const AreaPlant& b)
                              { return std::make_pair(a.AreaKey, a.Id) < std::make_pair(b.AreaKey, b.Id); });
            TArray<u64> keys;
            keys.Reserve(areaPlants.Num());
            for (const AreaPlant& plant : areaPlants)
                keys.Add(plant.AreaKey);
            RayTracing::VegetationPolicy::SliceCastingAreas(
                std::span<const u64>{ keys.GetData(), static_cast<sizet>(keys.Num()) }, [&](sizet first, sizet count)
                {
                    const u32 layerIndex = static_cast<u32>(areaPlants[static_cast<i32>(first)].AreaKey >> 48u);
                    const auto& layer = m_Layers[static_cast<i32>(layerIndex)];
                    const LayerRates& rates = layerRates[static_cast<i32>(layerIndex)];
                    CastingCandidate candidate;
                    candidate.LayerIndex = layerIndex;
                    candidate.Representation = 2u;
                    candidate.Cost.Requested = groupCost(layer, false, count);
                    candidate.Cost.HasFallback = false;
                    candidate.FirstId = areaPlants[static_cast<i32>(first)].Id;
                    candidate.FirstRecord = static_cast<u32>(castingRecords.Num());
                    candidate.RecordCount = static_cast<u32>(count);
                    f32 nearest = std::numeric_limits<f32>::max();
                    for (sizet i = first; i < first + count; ++i)
                    {
                        const AreaPlant& plant = areaPlants[static_cast<i32>(i)];
                        nearest = std::min(nearest, plant.Distance);
                        castingRecords.Add(plant.Record);
                    }
                    candidate.Distance = nearest;
                    candidate.Cost.RequestedRate = RayTracing::VegetationPolicy::RefreshRate(
                        forceDetailed || nearest <= castingDetailedDistance(layer, false), rates.Velocity, rates.Step, m_PlanScheduleStep);
                    candidate.Cost.FallbackRate = candidate.Cost.RequestedRate;
                    castingCandidates.Add(std::move(candidate)); });
        }

        // THE CASTING GROUPS, nearest first (VegetationPolicy::ChooseCastingTiers):
        // every one at its cheapest complete tier, then the nearest at their
        // requested tier while that fits, memory and refresh demand alike.
        // The room is what the shared cache has left: another terrain's
        // foliage queued this frame has already spent part of it.
        {
            OLO_PERF_SCOPE_AUTO("Vegetation::QueueCasters");
            using RayTracing::VegetationPolicy;
            std::ranges::sort(castingCandidates, [](const CastingCandidate& a, const CastingCandidate& b)
                              { return std::make_pair(a.Distance, a.FirstId) < std::make_pair(b.Distance, b.FirstId); });
            TArray<VegetationPolicy::CastingGroupCost> costs;
            TArray<VegetationPolicy::CastingTier> tiers;
            costs.Reserve(castingCandidates.Num());
            for (const CastingCandidate& candidate : castingCandidates)
            {
                costs.Add(candidate.Cost);
                tiers.Add(VegetationPolicy::CastingTier::Out);
            }
            VegetationPolicy::PlanRoom room = VegetationPolicy::PlanRoom::Scaled(RayTracing::VegetationDiagnostics::GetBudgetDivisor(),
                                                                                 RayTracing::VegetationDiagnostics::GetBudgetScale(),
                                                                                 RayTracing::VegetationDiagnostics::GetMemoryScale());
            const auto& held = cache.GetStats();
            room.Take(cache.GetStagedBytes(), cache.GetStagedAccelerationBytes(), cache.GetQueuedGroups(), held.CastingDemandVertices,
                      held.CastingDemandTriangles, held.CastingDemandBuilds);
            const VegetationPolicy::CastingPlan plan = VegetationPolicy::ChooseCastingTiers(
                std::span<const VegetationPolicy::CastingGroupCost>{ costs.GetData(), static_cast<sizet>(costs.Num()) },
                std::span<VegetationPolicy::CastingTier>{ tiers.GetData(), static_cast<sizet>(tiers.Num()) }, room);
            m_CastingRequested.clear();
            f32 nearestFallback = 0.0f;
            bool anyFallback = false;
            for (i32 i = 0; i < castingCandidates.Num(); ++i)
            {
                const CastingCandidate& candidate = castingCandidates[i];
                const auto& layer = m_Layers[candidate.LayerIndex];
                const std::span<const FoliageInstanceRecord* const> records{ castingRecords.GetData() + candidate.FirstRecord,
                                                                             candidate.RecordCount };
                switch (tiers[i])
                {
                    case VegetationPolicy::CastingTier::Requested:
                        if (candidate.Cost.HasFallback)
                            m_CastingRequested.insert(castingKey(candidate.LayerIndex, candidate.Cell, candidate.Representation));
                        queueGroup(layer, candidate.Representation, records, candidate.Cost.Requested.GeometryBytes,
                                   candidate.Cost.Requested.AccelerationBytes, candidate.Distance);
                        break;
                    case VegetationPolicy::CastingTier::Fallback:
                        if (!anyFallback)
                            nearestFallback = candidate.Distance; // nearest first: the first is the nearest
                        anyFallback = true;
                        queueGroup(layer, 2u, records, candidate.Cost.Fallback.GeometryBytes, candidate.Cost.Fallback.AccelerationBytes,
                                   candidate.Distance);
                        break;
                    case VegetationPolicy::CastingTier::Out:
                        cache.Refuse(true, plan.Pressure);
                        break;
                }
            }
            cache.CountCastingPlan(plan, nearestFallback, frameSeconds);
        }

        // THE REFLECTION-ONLY GROUPS, nearest first: cards while they fit what
        // the casting layers left, then the nearest upgraded to the mesh
        // (VegetationPolicy::ChooseReflectionTiers). The rest are left out of
        // the scene and counted, not refused, so the TLAS stays (#1533).
        OLO_PERF_SCOPE_AUTO("Vegetation::QueueAdmit");
        if (!splitReused)
        {
            std::ranges::sort(reflectionCandidates, [](const ReflectionCandidate& a, const ReflectionCandidate& b)
                              { return std::make_pair(a.Distance, a.FirstId) < std::make_pair(b.Distance, b.FirstId); });
            m_ReflectionSplit.Valid = reflectionsReadVegetation;
            m_ReflectionSplit.Camera = cameraPosition;
            m_ReflectionSplit.Terrain = m_TerrainTransform;
            m_ReflectionSplit.RecordsEpoch = m_Canonical->Registry.GetRecordsEpoch();
            m_ReflectionSplit.LayersKey = layersKey;
        }
        using RayTracing::VegetationPolicy;
        TArray<VegetationPolicy::ReflectionGroupCost> costs;
        TArray<VegetationPolicy::ReflectionTier> tiers;
        costs.Reserve(reflectionCandidates.Num());
        for (const ReflectionCandidate& candidate : reflectionCandidates)
        {
            costs.Add(candidate.Cost);
            tiers.Add(VegetationPolicy::ReflectionTier::Out);
        }
        // The stress lever takes the same share of the reflection room.
        const u32 divisor = RayTracing::VegetationDiagnostics::GetBudgetDivisor();
        const u32 memoryScale = RayTracing::VegetationDiagnostics::GetMemoryScale();
        const auto withheld = [divisor](u64 limit) -> u64
        { return limit - limit / divisor; };
        VegetationPolicy::ChooseReflectionTiers(std::span<const VegetationPolicy::ReflectionGroupCost>{ costs.GetData(), static_cast<sizet>(costs.Num()) },
                                                cache.GetStagedBytes() + withheld(VegetationPolicy::GeometryByteLimit(memoryScale)),
                                                cache.GetStagedAccelerationBytes() + withheld(VegetationPolicy::AccelerationByteLimit(memoryScale)),
                                                std::span<VegetationPolicy::ReflectionTier>{ tiers.GetData(), static_cast<sizet>(tiers.Num()) },
                                                cache.GetQueuedGroups() + static_cast<u32>(withheld(VegetationPolicy::ResidentGroups)),
                                                memoryScale);
        f32 reach = 0.0f;
        f32 detailReach = 0.0f;
        u32 groupsLeftOut = 0u;
        u32 plantsLeftOut = 0u;
        for (i32 i = 0; i < reflectionCandidates.Num(); ++i)
        {
            const ReflectionCandidate& candidate = reflectionCandidates[i];
            const std::span<const FoliageInstanceRecord* const> records{ reflectionRecords.GetData() + candidate.FirstRecord,
                                                                         candidate.RecordCount };
            const auto& layer = m_Layers[candidate.LayerIndex];
            switch (tiers[i])
            {
                case VegetationPolicy::ReflectionTier::Mesh:
                    queueGroup(layer, candidate.MeshRepresentation, records, candidate.Cost.MeshGeometryBytes,
                               candidate.Cost.MeshAccelerationBytes, candidate.Distance);
                    reach = std::max(reach, candidate.Distance);
                    detailReach = std::max(detailReach, candidate.Distance);
                    break;
                case VegetationPolicy::ReflectionTier::Card:
                    queueGroup(layer, 2u, records, candidate.Cost.CardGeometryBytes, candidate.Cost.CardAccelerationBytes,
                               candidate.Distance);
                    reach = std::max(reach, candidate.Distance);
                    break;
                case VegetationPolicy::ReflectionTier::Out:
                    ++groupsLeftOut;
                    plantsLeftOut += candidate.RecordCount;
                    break;
            }
        }
        if (!reflectionCandidates.IsEmpty())
            cache.CountBeyondReflectionBudget(groupsLeftOut, plantsLeftOut, reach, detailReach);
    }

    FoliageRenderer::~FoliageRenderer()
    {
        m_StreamingMemoryReporter.Reset();
        ShutdownRebuilds();
        m_StreamingLoads.Shutdown();
        for (auto& [index, state] : m_StreamingLayers)
            DropStreamingLayer(state);
        RepresentationStreaming::Get().Release(m_StreamingPinnedKey);
        if (m_StreamingStats.CanonicalCpuBytes)
            OLO_TRACK_DEALLOC(&m_Canonical);
        if (m_StreamingStats.PreparedCpuBytes)
            OLO_TRACK_DEALLOC(&m_StreamingLoads);
        for (auto& layer : m_Layers)
            ImpostorBaker::Free(layer.Impostor);
        if (LowLevelTasks::FScheduler::Get().GetNumWorkers() > 0)
            (void)Tasks::Launch("RetireDestroyedFoliageRegistry", [canonical = std::move(m_Canonical)]() {}, Tasks::ETaskPriority::BackgroundNormal);
    }

    void FoliageRenderer::BuildQuadGeometry(LayerRenderData& data) const
    {
        // Billboard quad: 4 vertices, centered at bottom.
        // Positions in local space, billboard rotation handled in shader.
        //
        // The layout is the ENGINE's Vertex (position, normal, texcoord) rather
        // than the old 20-byte {position, texcoord}: since #1233 the same
        // vertex stage draws this card AND an authored plant mesh, and one
        // stream layout for both is what keeps the beauty, G-Buffer and shadow
        // programs from each needing a card variant and a mesh variant to drift
        // apart. The card's normal is +Y — exactly the constant the vertex
        // stage used to hard-code — so the card renders bit-identically.
        const Vertex quadVertices[] = {
            { { -0.5f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f } }, // bottom-left
            { { 0.5f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f } },  // bottom-right
            { { 0.5f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 1.0f } },  // top-right
            { { -0.5f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f } }, // top-left
        };

        u32 indices[] = { 0, 1, 2, 2, 3, 0 };

        data.QuadVBO = VertexBuffer::Create(quadVertices, static_cast<u32>(sizeof(quadVertices)));
        data.QuadVBO->SetLayout(Vertex::GetLayout());

        data.IBO = IndexBuffer::Create(indices, 6);
        data.IndexCount = 6;
    }

    namespace
    {
        // A plant mesh as FoliageRenderer draws it: ONE vertex/index buffer,
        // each submesh a plain [BaseIndex, IndexCount) range with its own
        // albedo, plus the surfaces the alpha-coverage diagnostic samples and
        // the real bounds. Extracted ONCE, here, for both consumers — the near
        // mesh (BuildMeshGeometry) and the impostor bake (UpdateImpostorAtlas)
        // — because the impostor has to be made of exactly the parts and
        // materials of the mesh it replaces. Before #1399 the bake drew
        // Model::GetMesh(0)'s vertex array with the layer's BILLBOARD texture:
        // on a cold import that vertex array is the trunk alone, and the
        // billboard painted over the pine's atlas UVs passed 12% of its surface.
        struct PlantGeometry
        {
            Ref<MeshSource> Source; // owns the vertices
            TArray<u32> Indices;
            TArray<FoliageLayerDrawPart> Parts;
            TArray<TArray<glm::vec2>> PartSurfaceUVs;
            BoundingBox Box;
            f32 CrownRadius = 0.0f; // FoliageLayerRenderData::MeshCrownRadius
        };

        [[nodiscard]] f32 MeasureCrownRadius(std::span<const Vertex> vertices, const BoundingBox& box)
        {
            const glm::vec3 middle = 0.5f * (box.Min + box.Max);
            f32 squared = 0.0f;
            for (const Vertex& vertex : vertices)
            {
                const glm::vec2 out(vertex.Position.x - middle.x, vertex.Position.z - middle.z);
                squared = std::max(squared, glm::dot(out, out));
            }
            return std::sqrt(squared);
        }

        [[nodiscard]] Ref<FFoliageSurfaceSamples> ShareSurface(const TArray<glm::vec2>& uvs)
        {
            auto surface = Ref<FFoliageSurfaceSamples>::Create();
            surface->UVs = uvs;
            return surface;
        }

        // nullptr on success, otherwise why the model yields nothing drawable.
        [[nodiscard]] const char* ExtractPlantGeometry(const Model& model, PlantGeometry& out,
                                                       const std::filesystem::path& meshDir = {})
        {
            OLO_PROFILE_FUNCTION();

            // The combined source's indices are already GLOBAL:
            // Submesh::m_BaseVertex describes the submesh's vertex RANGE, it is
            // not an offset still to be applied (AssimpMeshExporter and
            // MeshCookingFactory subtract it to get back to local indices).
            // Adding it again pushed every submesh past the first onto the
            // wrong vertices or past the end of the buffer — a shipped pine drew
            // its bark on shifted triangles and its canopy out of range (found
            // by the #1399 coverage measurement, which sampled those triangles
            // and got nothing back).
            out.Source = model.CreateCombinedMeshSource();
            if (!out.Source || out.Source->GetVertices().Num() == 0 || out.Source->GetIndices().Num() == 0)
                return "it loaded but carries no geometry";

            const auto& srcVertices = out.Source->GetVertices();
            const auto& srcIndices = out.Source->GetIndices();
            const auto& submeshes = out.Source->GetSubmeshes();
            out.Indices.Reserve(srcIndices.Num());

            const sizet submeshCount = submeshes.Num() > 0 ? static_cast<sizet>(submeshes.Num()) : 1;
            for (sizet i = 0; i < submeshCount; ++i)
            {
                FoliageLayerDrawPart part;
                part.BaseIndex = static_cast<u32>(out.Indices.Num());

                if (submeshes.Num() > 0)
                {
                    const auto& sub = submeshes[static_cast<i32>(i)];
                    for (u32 k = 0; k < sub.m_IndexCount; ++k)
                    {
                        const u32 srcSlot = sub.m_BaseIndex + k;
                        if (srcSlot >= static_cast<u32>(srcIndices.Num()))
                            break;
                        out.Indices.Add(srcIndices[static_cast<i32>(srcSlot)]);
                    }
                    part.IndexCount = static_cast<u32>(out.Indices.Num()) - part.BaseIndex;
                    // Per-submesh material assignment, through the submesh's OWN
                    // material index — NOT the loop index.
                    //
                    // Model::m_Materials holds one entry per UNIQUE aiMaterial
                    // (ProcessMesh dedups through m_MaterialIndexMap), while
                    // CreateCombinedMeshSource emits one submesh per mesh. Those
                    // two counts only coincide when every submesh has a distinct
                    // material, so indexing by submesh ordinal silently picks
                    // the wrong material the moment a plant reuses one — e.g. a
                    // tree whose trunk and branches share bark. Model.cpp
                    // carries the same warning from #629, where rebuilding the
                    // array per-mesh made warm and cold loads resolve different
                    // materials.
                    //
                    // UINT32_MAX is the "no material resolved" sentinel
                    // (Model.cpp sets it when the lookup misses); the bounds
                    // check covers it the same way every other consumer in
                    // Model.cpp does.
                    if (sub.m_MaterialIndex < static_cast<u32>(model.GetMaterialCount()))
                    {
                        if (const Ref<Material>& material = model.GetMaterial(sub.m_MaterialIndex); material)
                        {
                            part.Albedo = material->GetAlbedoMap();
                            std::string texHint;
                            if (part.Albedo && !part.Albedo->GetPath().empty())
                            {
                                const std::filesystem::path texPath(part.Albedo->GetPath());
                                if (!meshDir.empty())
                                {
                                    const std::filesystem::path rel = texPath.lexically_relative(meshDir);
                                    if (!rel.empty() && *rel.begin() != "..")
                                        texHint = rel.generic_string();
                                }
                                if (texHint.empty())
                                {
                                    const std::filesystem::path parentName = texPath.parent_path().filename();
                                    texHint = parentName.empty()
                                                  ? texPath.filename().string()
                                                  : (parentName / texPath.filename()).generic_string();
                                }
                            }
                            part.IsBark = ForestCanopy::IsBarkMaterial(material->GetName().ToView(), texHint);
                        }
                    }
                }
                else
                {
                    for (i32 k = 0; k < srcIndices.Num(); ++k)
                        out.Indices.Add(srcIndices[k]);
                    part.IndexCount = static_cast<u32>(out.Indices.Num());
                }

                if (part.IndexCount > 0)
                    out.Parts.Add(std::move(part));
            }

            if (out.Parts.IsEmpty() || out.Indices.IsEmpty())
                return "it produced no drawable submesh range";

            // The surfaces the alpha-coverage diagnostic measures (issue #1399),
            // one per part, sampled here because this is where the CPU vertices
            // are in hand.
            const std::span<const Vertex> vertexSpan(srcVertices.GetData(), static_cast<sizet>(srcVertices.Num()));
            for (auto& part : out.Parts)
            {
                out.PartSurfaceUVs.Add(FoliageAlphaCoverage::SampleSurfaceUVs(
                    vertexSpan, std::span<const u32>(out.Indices.GetData() + part.BaseIndex, part.IndexCount)));
                part.Surface = ShareSurface(out.PartSurfaceUVs.Last());
            }

            // Measured from the vertices, not from MeshSource::GetBoundingBox():
            // that field is populated on a fresh assimp import and comes back
            // empty on the warm .omesh cache path, so reading it made the bound
            // — and the impostor's framing — depend on whether the mesh had been
            // imported before in this process. A foliage mesh is small, so
            // measuring is cheaper than trusting.
            // Braces, not parentheses: `BoundingBox box(glm::vec3(a), glm::vec3(b))`
            // is a function declaration, not a variable (most vexing parse).
            out.Box = BoundingBox{ glm::vec3(std::numeric_limits<f32>::max()),
                                   glm::vec3(std::numeric_limits<f32>::lowest()) };
            for (i32 i = 0; i < srcVertices.Num(); ++i)
            {
                const glm::vec3& position = srcVertices[i].Position;
                out.Box.Min = glm::min(out.Box.Min, position);
                out.Box.Max = glm::max(out.Box.Max, position);
            }
            out.CrownRadius = MeasureCrownRadius(vertexSpan, out.Box);
            return nullptr;
        }

        // The elevation of a plant's mean FRONT-FACING normal (#1533): its face
        // normals flipped toward +Z, the card bake's eye (bake_billboard projects
        // along -Z), area-weighted, averaged and normalised. The far card faces
        // the eye and takes this as its normal's rise, so it is lit the way the
        // near plant is on average rather than as an upward-facing sheet.
        [[nodiscard]] f32 MeanFrontFacingNormalElevation(const TArray<Vertex>& vertices, const TArray<u32>& indices)
        {
            glm::dvec3 sum(0.0);
            for (i32 i = 0; i + 2 < indices.Num(); i += 3)
            {
                const u32 a = indices[i];
                const u32 b = indices[i + 1];
                const u32 c = indices[i + 2];
                if (a >= static_cast<u32>(vertices.Num()) || b >= static_cast<u32>(vertices.Num()) ||
                    c >= static_cast<u32>(vertices.Num()))
                    continue;
                const glm::dvec3 pa(vertices[static_cast<i32>(a)].Position);
                // The cross product's length is twice the face's area: the weight.
                glm::dvec3 face = glm::cross(glm::dvec3(vertices[static_cast<i32>(b)].Position) - pa,
                                             glm::dvec3(vertices[static_cast<i32>(c)].Position) - pa);
                if (face.z < 0.0)
                    face = -face;
                sum += face;
            }
            const f64 length = glm::length(sum);
            if (!(length > 0.0) || !std::isfinite(length))
                return 0.0f;
            return static_cast<f32>(std::clamp(sum.y / length, -0.95, 0.95));
        }
    } // namespace

    bool FoliageRenderer::BuildMeshGeometry(LayerRenderData& data, const FoliageLayer& layer) const
    {
        OLO_PROFILE_FUNCTION();
        // Eager authoring uploads use the same owner as streamed detail. This
        // preserves physical retiring accounting when streaming is enabled live.
        RendererMemoryOwnerScope detailOwner("Foliage streaming detail", MemoryLifetime::Asset);

        data.MeshVAO = nullptr;
        data.MeshVBO = nullptr;
        data.MeshIBO = nullptr;
        data.MeshParts.Reset();
        data.MiddleParts.Reset();
        data.MiddleVertexCount = 0;
        data.MiddleIndexCount = 0;
        data.MeshPartSurfaceUVs.Reset();
        data.AlphaCoverageDirty = true;
        data.MeshRayTracingIndices.Reset();
        data.MeshModel = nullptr;
        data.MeshVertexCount = 0;
        data.MeshIndexCount = 0;
        data.MeshBounds = BoundingBox{};
        data.MeshCrownRadius = 0.0f;
        data.MeshGeometryPath.Empty();
        data.GeometryBoundsProfile = FoliageBoundsProfile{};
        data.CardNormalTilt = 0.0f;
        data.CardUsesMeshBake = false;

        // Project-relative for project content, working-directory-relative for
        // engine content (#1496). An unresolvable path is logged by the resolver
        // and takes the same did-not-load branch as a file Assimp rejects.
        const std::filesystem::path meshFile = ResolveContentPath(layer.MeshPath.ToView());
        Ref<Model> model = meshFile.empty() ? Ref<Model>{} : Ref<Model>::Create(meshFile.generic_string());
        if (!model || model->GetMeshCount() == 0)
        {
            OLO_CORE_ERROR("FoliageRenderer: layer '{}' asks for the authored mesh '{}' and it did not load. The "
                           "layer draws its flat card at ALL distances instead; the census counts the variant as "
                           "unavailable. Fix the path or clear UseAuthoredMesh.",
                           layer.Name.ToView(), layer.MeshPath.ToView());
            return false;
        }

        // ONE private vertex/index buffer for the whole plant, each submesh a
        // plain [BaseIndex, IndexCount) range of it, so the per-submesh draws
        // differ only in a first-index offset and a texture — no base-vertex
        // plumbing through the command packet, and one vertex array.
        PlantGeometry plant;
        if (const char* failure = ExtractPlantGeometry(*model, plant, meshFile.parent_path()))
        {
            OLO_CORE_ERROR("FoliageRenderer: layer '{}' mesh '{}': {}. Drawing the flat card instead.",
                           layer.Name.ToView(), layer.MeshPath.ToView(), failure);
            return false;
        }

        const auto& srcVertices = plant.Source->GetVertices();
        data.MeshParts = std::move(plant.Parts);
        data.MeshPartSurfaceUVs = std::move(plant.PartSurfaceUVs);

        // The middle level (#2093), appended behind the near mesh. It is optional: a
        // file that will not load leaves the near mesh to the far hand-over and says so.
        BoundingBox drawnBox = plant.Box;
        TArray<Vertex> drawnVertices = srcVertices;
        TArray<u32> drawnIndices = plant.Indices;
        if (!layer.MiddleMeshPath.IsEmpty())
        {
            const std::filesystem::path middleFile = ResolveContentPath(layer.MiddleMeshPath.ToView());
            Ref<Model> middleModel = middleFile.empty() ? Ref<Model>{} : Ref<Model>::Create(middleFile.generic_string());
            PlantGeometry middle;
            const char* failure = !middleModel || middleModel->GetMeshCount() == 0
                                      ? "it did not load"
                                      : ExtractPlantGeometry(*middleModel, middle, middleFile.parent_path());
            if (failure)
            {
                OLO_CORE_ERROR("FoliageRenderer: layer '{}' middle mesh '{}': {}. The near mesh is drawn up to the far "
                               "hand-over instead, at its full triangle count.",
                               layer.Name.ToView(), layer.MiddleMeshPath.ToView(), failure);
            }
            else
            {
                const auto& vertices = middle.Source->GetVertices();
                const auto firstVertex = static_cast<u32>(drawnVertices.Num());
                const auto firstIndex = static_cast<u32>(drawnIndices.Num());
                drawnVertices.Append(vertices.GetData(), vertices.Num());
                drawnIndices.Reserve(drawnIndices.Num() + middle.Indices.Num());
                for (const u32 vertex : middle.Indices)
                    drawnIndices.Add(firstVertex + vertex);
                for (auto& part : middle.Parts)
                {
                    part.BaseIndex += firstIndex;
                    data.MiddleParts.Add(std::move(part));
                }
                data.MiddleVertexCount = static_cast<u32>(vertices.Num());
                data.MiddleIndexCount = static_cast<u32>(middle.Indices.Num());
                drawnBox = drawnBox.Union(middle.Box);
            }
        }
        ShareLoadedPartAlbedos(data, layer.AlphaCutoff);

        data.MeshVBO = VertexBuffer::Create(drawnVertices.GetData(),
                                            static_cast<u32>(drawnVertices.Num() * sizeof(Vertex)));
        data.MeshVBO->SetLayout(Vertex::GetLayout());
        data.MeshIBO = IndexBuffer::Create(drawnIndices.GetData(), static_cast<u32>(drawnIndices.Num()));
        data.MeshRayTracingIndices = plant.Indices;
        data.MeshVertexCount = static_cast<u32>(srcVertices.Num());
        data.MeshIndexCount = static_cast<u32>(plant.Indices.Num());
        data.MeshBounds = plant.Box;
        data.MeshCrownRadius = plant.CrownRadius;
        data.MeshModel = model;
        data.MeshGeometryPath = layer.MeshPath;
        data.HasResidentCanopyMean = false;
        data.CardNormalTilt = MeanFrontFacingNormalElevation(srcVertices, plant.Indices);
        data.CardUsesMeshBake = std::ranges::all_of(data.MeshParts, [](const auto& part)
                                                    { return static_cast<bool>(part.Albedo); });

        // Conservative bounds from the REAL geometry (issue #1233, second
        // criterion). A quad's box is not a pine's: the canopy is wider than
        // 0.5 and the trunk can start below the origin, and culling against the
        // quad's box pops the tree out at the screen edge. The horizontal
        // half-extent is the largest XZ radius of the source AABB's corners, so
        // it holds for ANY of the per-instance Y rotations. Both meshes count:
        // whichever one is drawn has to stay inside.
        const BoundingBox& box = drawnBox;

        const f32 radiusXZ = std::max(std::max(std::abs(box.Min.x), std::abs(box.Max.x)),
                                      std::max(std::abs(box.Min.z), std::abs(box.Max.z)));
        // The profile keeps the CARD terms as well, because a layer with a mesh
        // still draws its card past MeshViewDistance — the bound has to hold
        // for both shapes, not just the near one.
        data.GeometryBoundsProfile = FoliageBoundsProfile{};
        data.GeometryBoundsProfile.m_HalfExtentXZHeightScaled = std::max(radiusXZ * glm::root_two<f32>(), 1e-3f);
        data.GeometryBoundsProfile.m_MinY = std::min(box.Min.y, 0.0f);
        data.GeometryBoundsProfile.m_MaxY = std::max(box.Max.y, 1.0f);

        // The authoring convention both this path and the impostor bake assume:
        // base at the origin, unit height. Neither rescales — a mesh authored at
        // some other size is drawn at the wrong size in BOTH, consistently — so
        // say so rather than let the author discover it as "my tree is tiny".
        constexpr f32 kUnitTolerance = 0.05f;
        if (std::abs(box.Max.y - 1.0f) > kUnitTolerance || std::abs(box.Min.y) > kUnitTolerance)
        {
            OLO_CORE_WARN("FoliageRenderer: layer '{}' mesh '{}' spans y in [{:.3f}, {:.3f}], not the base-at-origin "
                          "unit height ([0, 1]) foliage authoring assumes. It is scaled by the instance's "
                          "height * scale as-is, so every plant is drawn {:.2f}x the authored height — near mesh and "
                          "far impostor alike. Re-author the mesh or compensate with MinHeight/MaxHeight.",
                          layer.Name.ToView(), layer.MeshPath.ToView(), box.Min.y, box.Max.y,
                          std::max(box.Max.y - std::min(box.Min.y, 0.0f), 1e-3f));
        }

        OLO_CORE_INFO("FoliageRenderer: layer '{}' authored mesh '{}' ready — {} vertices, {} indices, {} submesh(es); "
                      "middle mesh {} vertices, {} indices; {:.1f} KiB geometry",
                      layer.Name.ToView(), layer.MeshPath.ToView(), data.MeshVertexCount, data.MeshIndexCount, data.MeshParts.Num(),
                      data.MiddleVertexCount, data.MiddleIndexCount,
                      static_cast<f32>(drawnVertices.Num() * sizeof(Vertex) + drawnIndices.Num() * sizeof(u32)) / 1024.0f);
        return true;
    }

    void FoliageRenderer::ShareLoadedPartAlbedos(LayerRenderData& data, f32 alphaCutoff) const
    {
        const f32 cutoff = AlphaCoverageMips::SanitizeCutoff(alphaCutoff);
        const auto sharedFrom = [](const TArray<FoliageLayerDrawPart>& parts, const FoliageLayerDrawPart* end,
                                   std::string_view path) -> Ref<Texture2D>
        {
            for (const auto& part : parts)
            {
                if (&part == end)
                    break;
                if (part.Albedo && part.Albedo->IsLoaded() && part.Albedo->GetPath() == path)
                    return part.Albedo;
            }
            return {};
        };
        for (auto* parts : { &data.MeshParts, &data.MiddleParts })
        {
            for (auto& part : *parts)
            {
                if (!part.Albedo || std::string_view(part.Albedo->GetPath()).empty())
                    continue;
                const std::string path(part.Albedo->GetPath());
                // This layer's own earlier parts first, near mesh before middle.
                Ref<Texture2D> shared = sharedFrom(data.MeshParts, &part, path);
                if (!shared && parts == &data.MiddleParts)
                    shared = sharedFrom(data.MiddleParts, &part, path);
                for (i32 i = 0; !shared && i < m_Layers.Num() && data.Family >= 0; ++i)
                {
                    const auto& other = m_Layers[i];
                    if (&other == &data || other.Family != data.Family)
                        continue;
                    // The cutoff is part of a texture's mip chain, so only a chain built
                    // for this one is the same texture.
                    if (auto found = sharedFrom(other.MeshParts, nullptr, path);
                        found && Math::BitwiseEqual(found->GetAlphaCoverageCutoff(), cutoff))
                        shared = std::move(found);
                }
                if (shared)
                    part.Albedo = std::move(shared);
            }
        }
    }

    Ref<Texture2D> FoliageRenderer::FindLoadedLeafMap(const LayerRenderData& data, const FString& path) const
    {
        for (const auto& other : m_Layers)
        {
            if (&other == &data || other.Family < 0 || other.Family != data.Family)
                continue;
            if (other.LeafNormalTexture && other.LoadedNormalPath == path)
                return other.LeafNormalTexture;
            if (other.LeafRoughnessTexture && other.LoadedRoughnessPath == path)
                return other.LeafRoughnessTexture;
            if (other.LeafThicknessTexture && other.LoadedThicknessPath == path)
                return other.LeafThicknessTexture;
        }
        return {};
    }

    namespace
    {
        std::atomic<u64> s_FoliageStreamingKey{ 0xf100000000000001ull };
        std::atomic<u64> s_FoliageTextureRevision{ 1u };
        // SyncCanopyIfNeeded and RequestRebuild attempts (each behind its 60-frame
        // backoff) to measure an atlas's canopy mean after its bake's readback
        // failed, before it is dropped.
        constexpr u32 kImpostorCanopyMeanRetries = 5;

        [[nodiscard]] u64 NextFoliageTextureRevision() noexcept
        {
            return s_FoliageTextureRevision.fetch_add(1u, std::memory_order_relaxed);
        }

        [[nodiscard]] u64 FoliageTextureBytes(const Ref<Texture2D>& texture)
        {
            if (!texture)
                return 0u;
            const auto& spec = texture->GetSpecification();
            return RendererMemoryFormat::ImageBytes(spec.Format, spec.Width, spec.Height, texture->GetMipLevelCount(), 1u, spec.Samples).value_or(0u);
        }

        [[nodiscard]] u64 LayerMeshGeometryBytes(const FoliageLayerRenderData& data)
        {
            if (!data.MeshVBO)
                return 0u;
            return (static_cast<u64>(data.MeshVertexCount) + data.MiddleVertexCount) * sizeof(Vertex) +
                   (static_cast<u64>(data.MeshIndexCount) + data.MiddleIndexCount) * sizeof(u32);
        }

        // Parts and layers can share a texture object; `counted` makes each count once.
        using FCountedTextures = std::unordered_set<const Texture2D*>;

        [[nodiscard]] u64 LayerMeshPartTextureBytes(const FoliageLayerRenderData& data, FCountedTextures& counted)
        {
            if (!data.MeshVBO)
                return 0u;
            u64 bytes = 0u;
            for (const auto* parts : { &data.MeshParts, &data.MiddleParts })
                for (const auto& part : *parts)
                    if (part.Albedo && counted.insert(part.Albedo.Raw()).second)
                        bytes += FoliageTextureBytes(part.Albedo);
            return bytes;
        }

        [[nodiscard]] u64 FoliageDetailPhysicalLiveBytes()
        {
            const auto report = RendererMemoryTracker::GetInstance().BuildReport();
            for (const auto& owner : report.Owners)
                if (owner.Owner.ToView() == "Foliage streaming detail")
                    return owner.GpuLiveBytes;
            return 0u;
        }

    } // namespace

    FoliageRenderer::FoliageRenderer()
        : m_StreamingPinnedKey(s_FoliageStreamingKey.fetch_add(1u, std::memory_order_relaxed)),
          m_StreamingMemoryReporter([this](TArray<MemoryCapacityRow>& rows)
                                    {
                                       const auto append = [&](const char* category, u64 bytes, bool gpu)
                                       {
                                           MemoryCapacityRow row;
                                           row.Owner = "FoliageRenderer";
                                           row.Category = category;
                                           row.Lifetime = MemoryLifetime::Asset;
                                           row.IsGpu = gpu;
                                           row.CapacityBytes = bytes;
                                           row.ActiveDemandBytes = bytes;
                                           rows.Add(std::move(row));
                                       };
                                       // By category (#1391). The pinned rows add up to
                                       // FFoliageStreamingStats::PinnedGpuBytes as of its last
                                       // refresh; read live, so a view's first cull shows at once.
                                       const FFoliageMemoryBreakdown memory = GetMemoryBreakdown();
                                       const u64 mainStream = memory.CullStreamBytes[static_cast<u32>(FoliageGPUCuller::ViewSlot::Main)];
                                       append("Pinned: tree table, plants", memory.InstanceBufferBytes, true);
                                       append("Pinned: tree table, chunks and layers", memory.CullLayerBytes, true);
                                       append("Pinned: GPU cull streams, main view", mainStream, true);
                                       append("Pinned: GPU cull streams, shadow views", memory.CullStreamTotalBytes() - mainStream, true);
                                       append("Pinned: card geometry", memory.CardGeometryBytes, true);
                                       append("Pinned: card albedo and leaf maps", memory.CardTextureBytes, true);
                                       append("Pinned: impostor atlases (albedo + normal-depth)", memory.ImpostorAtlasBytes, true);
                                       append("Optional: authored mesh vertex/index copies", memory.MeshGeometryBytes, true);
                                       append("Optional: authored mesh part textures", memory.MeshPartTextureBytes, true);
                                       append("Canonical instance and spatial-group arrays (CPU)", m_StreamingStats.CanonicalCpuBytes, false);
                                       append("Prepared optional representation payloads (CPU)", m_StreamingStats.PreparedCpuBytes, false);
                                       u64 metadataBytes = 0;
                                       for (const auto& layer : m_Layers)
                                       {
                                           metadataBytes += layer.MeshRayTracingIndices.GetAllocatedSize() + layer.MeshParts.GetAllocatedSize() +
                                                            layer.MeshPartSurfaceUVs.GetAllocatedSize() + layer.ImpostorPartSurfaceUVs.GetAllocatedSize() +
                                                            layer.ImpostorPartTextures.GetAllocatedSize() + layer.ImpostorPartCoverage.GetAllocatedSize();
                                           for (const auto& part : layer.MeshParts)
                                               metadataBytes += part.AlbedoSourcePath.GetAllocatedSize();
                                           for (const auto& uvs : layer.MeshPartSurfaceUVs)
                                               metadataBytes += uvs.GetAllocatedSize();
                                           for (const auto& uvs : layer.ImpostorPartSurfaceUVs)
                                               metadataBytes += uvs.GetAllocatedSize();
                                           for (const auto& path : layer.ImpostorPartTextures)
                                               metadataBytes += path.GetAllocatedSize();
                                       }
                                       append("Mesh and pinned impostor index, surface and coverage metadata (CPU)", metadataBytes, false); })
    {
        m_StreamingLoads.SetStagingBudget(64u * 1024u * 1024u);
    }

    void FoliageRenderer::DropStreamingLayer(FStreamingLayer& state)
    {
        (void)m_StreamingLoads.Cancel(state.Key);
        m_StreamingLoads.ClearFailure(state.Key);
        state.Ready.Reset();
        if (state.StagingTicket)
            m_StreamingLoads.ReleaseStaging(state.StagingTicket);
        RepresentationStreaming::Get().Release(state.Key);
        state.StagingTicket = 0;
    }

    void FoliageRenderer::EvictStreamingMesh(LayerRenderData& data, bool notifyCanopy)
    {
        const bool hadMeshParts = !data.MeshParts.IsEmpty();
        // Vertex arrays retain their streams. Drop EVERY view's alias before
        // releasing backing, which the resource classes retire on their queues.
        data.MeshVAO.Reset();
        for (auto& arrays : data.CulledArrays)
            arrays.Mesh.Reset();
        // The slots' commands still name this mesh's draws.
        for (auto& slot : m_CullSlots)
            slot.Active = false;
        data.MeshVBO.Reset();
        data.MeshIBO.Reset();
        data.MeshModel.Reset();
        data.MeshParts.Empty();
        data.MiddleParts.Empty();
        data.MiddleVertexCount = 0;
        data.MiddleIndexCount = 0;
        data.MeshRayTracingIndices.Empty();
        data.MeshPartSurfaceUVs.Empty();
        data.MeshVertexCount = 0;
        data.MeshIndexCount = 0;
        data.MeshBounds = BoundingBox{};
        data.MeshCrownRadius = 0.0f;
        data.AlphaCoverageDirty = true;
        m_ReflectionSplit.Valid = false;
        m_MainViewCulled = false;
        // When a pinned impostor survives mesh eviction, keep canopy preparation
        // aligned with the exact texture revision baked into that atlas (which
        // may differ from a later re-admitted mesh revision). When no impostor
        // survives, the layer falls back to its pinned card.
        // The evicted mesh's textures are released now: a pending atlas mean is
        // measured from them one last time, or dropped.
        SettleImpostorCanopyMean(data);
        if (data.Impostor.IsValid())
        {
            if (data.HasImpostorCanopyMean)
            {
                const bool changed = !data.HasResidentCanopyMean ||
                                     !Math::BitwiseEqual(data.ResidentCanopyMean, data.ImpostorCanopyMean);
                data.ResidentCanopyMean = data.ImpostorCanopyMean;
                data.HasResidentCanopyMean = true;
                if (changed && notifyCanopy)
                {
                    data.ResidentTextureRevision = NextFoliageTextureRevision();
                    if (!m_Canopy.IsEmpty())
                        m_CanopyNeedsResync = true;
                }
            }
            else if (data.HasResidentCanopyMean)
            {
                // An atlas with no recorded mean was baked from the card albedo
                // (an untextured part), while the evicted mesh published its own
                // mean, possibly of textures the atlas never drew. Resync, so the
                // canopy publishes the atlas's card colour, not the evicted mesh's.
                data.HasResidentCanopyMean = false;
                if (notifyCanopy)
                {
                    data.ResidentTextureRevision = NextFoliageTextureRevision();
                    if (!m_Canopy.IsEmpty())
                        m_CanopyNeedsResync = true;
                }
            }
        }
        else if (hadMeshParts || data.HasResidentCanopyMean)
        {
            data.HasResidentCanopyMean = false;
            if (notifyCanopy)
            {
                data.ResidentTextureRevision = NextFoliageTextureRevision();
                if (!m_Canopy.IsEmpty())
                    m_CanopyNeedsResync = true;
            }
        }
        // GeometryBoundsProfile, CardNormalTilt and CardUsesMeshBake describe the pinned
        // card too and intentionally survive. Identity and instances survive.
    }

    void FoliageRenderer::SetStreamingEnabled(bool enabled)
    {
        if (m_StreamingEnabled == enabled)
            return;
        m_StreamingEnabled = enabled;
        m_StreamingModeChanged = true;
        if (enabled)
        {
            // The private raster streams already own the drawable geometry and
            // MeshParts owns its textures. Drop the eager Model's duplicate GPU
            // geometry before adopting detail into bounded residency.
            auto& tracker = RendererMemoryTracker::GetInstance();
            const auto retagBuffer = [&tracker](const auto& buffer)
            {
                if (buffer)
                    (void)tracker.ReattributeBackingResource(RHI::HashKey(buffer->GetRHIHandle()), "Foliage streaming detail", MemoryLifetime::Asset);
            };
            const auto retagVertexArrayStreams = [&retagBuffer](const Ref<VertexArray>& vao)
            {
                if (!vao)
                    return;
                // Includes the bone, lightmap UV and constant UV stub streams.
                for (const auto& buffer : vao->GetVertexBuffers())
                    retagBuffer(buffer);
                retagBuffer(vao->GetIndexBuffer());
            };
            for (auto& layer : m_Layers)
            {
                // These streams and material textures survive Model.Reset and
                // are adopted below. Their later retirement belongs to detail
                // too, including a refused or distant adoption.
                retagBuffer(layer.MeshVBO);
                retagBuffer(layer.MeshIBO);
                for (const auto* parts : { &layer.MeshParts, &layer.MiddleParts })
                    for (const auto& part : *parts)
                        retagBuffer(part.Albedo);
                if (layer.MeshModel)
                {
                    for (const auto& mesh : layer.MeshModel->GetMeshes())
                    {
                        if (!mesh)
                            continue;
                        const auto source = mesh->GetMeshSource();
                        if (!source)
                            continue;
                        // MeshSource stamps its own eager owner. Transfer only
                        // this model's exact backing before Reset retires it;
                        // repeated handles are harmless, and aliases do not move.
                        if (source->HasVertexBuffer())
                            retagBuffer(source->GetVertexBuffer());
                        if (source->IsBuilt() && source->HasVertexBuffer())
                            retagBuffer(source->GetIndexBuffer());
                        if (source->HasBoneInfluenceBuffer())
                            retagBuffer(source->GetBoneInfluenceBuffer());
                        retagVertexArrayStreams(source->GetVertexArray());
                        retagVertexArrayStreams(source->GetShadowVertexArray());
                    }
                }
                layer.MeshModel.Reset();
            }
        }
        if (!enabled)
        {
            for (auto& [index, state] : m_StreamingLayers)
                DropStreamingLayer(state);
            m_StreamingLayers.clear();
            RepresentationStreaming::Get().Release(m_StreamingPinnedKey);
            // Restore the synchronous authoring mode on the next reconcile.
            for (auto& layer : m_Layers)
                if (layer.MeshRequested && !layer.MeshVBO)
                    layer.MeshGeometryPath.Empty();
        }
    }

    bool FoliageRenderer::UploadStreamingMesh(LayerRenderData& data, FStreamingLayer& state, const FoliageLayer& layer)
    {
        if (!state.Ready)
            return false;
        auto payloadOwner = state.Ready.As<FFoliageStreamingPayload>();
        const auto& payload = payloadOwner;
        u64 textureWorkingBytes = 0;
        for (const auto* parts : { &payload->Parts, &payload->MiddleParts })
            for (const auto& part : *parts)
                textureWorkingBytes = std::max(textureWorkingBytes, part.AlbedoDecodeBytes);
        const auto textureStaging = textureWorkingBytes ? FFoliageTextureStaging::Reserve(textureWorkingBytes) : Ref<FFoliageTextureStaging>{};
        if (textureWorkingBytes && !textureStaging)
            return false; // no GPU allocation or decode precedes this admission
        FRepresentationDescriptor descriptor = state.Descriptor;
        descriptor.CpuBytes = FAssetByteSize::Actual(payload->GetCpuBytes());
        descriptor.GpuBytes = std::max(payload->GetGpuBytes(), state.Descriptor.GpuBytes);
        descriptor.UploadBytes = payload->GetUploadBytes(layer.AlphaCutoff);
        if (!RepresentationStreaming::Get().TryAdmit(state.Key, descriptor))
            return false;
        const u64 detailBefore = FoliageDetailPhysicalLiveBytes();
        const auto uploadStart = std::chrono::steady_clock::now();
        RendererMemoryOwnerScope detailOwner("Foliage streaming detail", MemoryLifetime::Asset);
        data.MeshVBO = VertexBuffer::Create(payload->Vertices.GetData(), static_cast<u32>(payload->Vertices.Num() * sizeof(Vertex)));
        data.MeshVBO->SetLayout(Vertex::GetLayout());
        // The legacy upload API takes mutable storage, but both backends copy
        // the source without modifying it. Keep the prepared payload immutable.
        data.MeshIBO = IndexBuffer::Create(const_cast<u32*>(payload->Indices.GetData()), static_cast<u32>(payload->Indices.Num()));
        data.MeshVertexCount = payload->NearVertexCount;
        data.MeshIndexCount = payload->NearIndexCount;
        data.MiddleVertexCount = static_cast<u32>(payload->Vertices.Num()) - payload->NearVertexCount;
        data.MiddleIndexCount = static_cast<u32>(payload->Indices.Num()) - payload->NearIndexCount;
        data.MeshRayTracingIndices.Reset();
        data.MeshRayTracingIndices.Append(payload->Indices.GetData(), static_cast<i32>(payload->NearIndexCount));
        data.MiddleParts.Empty();
        data.MeshParts.Empty();
        data.MeshPartSurfaceUVs.Empty();
        u64 uploadedBytes = static_cast<u64>(payload->Vertices.Num()) * sizeof(Vertex) + static_cast<u64>(payload->Indices.Num()) * sizeof(u32);
        std::optional<glm::vec4> preferredPartMean;
        std::optional<glm::vec4> fallbackPartMean;
        bool hasAnyTexturedPart = false;
        bool hasUntexturedPart = false;
        const bool needCanopyMean = layer.UseImpostor || !m_Canopy.IsEmpty();
        // An image that will not decode refuses the whole detail: the layer stays on its
        // pinned card rather than drawing a plant with a white crown.
        const auto refuse = [&]() -> bool
        {
            EvictStreamingMesh(data, /*notifyCanopy=*/false);
            RepresentationStreaming::Get().Release(state.Key);
            state.UploadFailed = true;
            state.Ready.Reset();
            // payload remains alive through this function; release its
            // reservation only after dropping our local immutable view.
            m_StreamingStats.UploadedBytes += uploadedBytes;
            RepresentationStreaming::Get().RecordUpload(uploadedBytes, static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                                                            std::chrono::steady_clock::now() - uploadStart)
                                                                                            .count()));
            return false;
        };
        const auto createAlbedo = [&](const FFoliageStreamingPart& source, const FFoliageStreamingImage& image) -> Ref<Texture2D>
        {
            TextureSpecification spec;
            spec.Width = image.Width;
            spec.Height = image.Height;
            spec.Format = ImageFormat::RGBA8;
            spec.SRGB = true;
            auto texture = Texture2D::Create(spec);
            // SetData copies to backend staging; it never writes source bytes.
            texture->SetData(const_cast<u8*>(image.Pixels.GetData()), static_cast<u32>(image.Pixels.Num()));
            // Configure coverage mips while the decode/upload working-set
            // lease is held; the later reconcile sees an unchanged cutoff.
            texture->SetAlphaCoverageCutoff(layer.AlphaCutoff);
            uploadedBytes += source.AlbedoUploadBytes;
            if (AlphaCoverageMips::SanitizeCutoff(layer.AlphaCutoff) > 0.0f)
                uploadedBytes += FoliageTextureBytes(texture); // second base plus CPU-built effective mips
            return texture;
        };
        for (const auto& source : payload->Parts)
        {
            FoliageLayerDrawPart part;
            part.BaseIndex = source.BaseIndex;
            part.IndexCount = source.IndexCount;
            part.IsBark = source.IsBark;
            auto surfaceUVs = FoliageAlphaCoverage::SampleSurfaceUVs(
                { payload->Vertices.GetData(), static_cast<sizet>(payload->Vertices.Num()) },
                { payload->Indices.GetData() + source.BaseIndex, source.IndexCount });
            if (!source.AlbedoPath.IsEmpty())
            {
                const auto image = DecodeFoliageStreamingAlbedo(source, textureStaging);
                if (!image)
                    return refuse();
                hasAnyTexturedPart = true;
                if (needCanopyMean)
                {
                    const std::span<const glm::vec2> surface(surfaceUVs.GetData(), static_cast<sizet>(surfaceUVs.Num()));
                    if (!source.IsBark && !preferredPartMean.has_value())
                    {
                        const glm::vec4 mean = ForestCanopy::ComputeSurfaceMeanFromRgba(image->Pixels.GetData(), image->Width, image->Height, layer.AlphaCutoff, surface);
                        if (mean.a >= 0.5f)
                            preferredPartMean = mean;
                    }
                    else if (source.IsBark && !fallbackPartMean.has_value())
                    {
                        const glm::vec4 mean = ForestCanopy::ComputeSurfaceMeanFromRgba(image->Pixels.GetData(), image->Width, image->Height, layer.AlphaCutoff, surface);
                        if (mean.a >= 0.5f)
                            fallbackPartMean = mean;
                    }
                }
                part.Albedo = createAlbedo(source, *image);
                part.AlbedoSourcePath = source.AlbedoPath;
                for (const auto& uv : surfaceUVs)
                    part.SampledAlphaCoverage.Add(image->AlphaAt(uv));
            }
            else
            {
                hasUntexturedPart = true;
            }
            part.Surface = ShareSurface(surfaceUVs);
            data.MeshParts.Add(std::move(part));
            data.MeshPartSurfaceUVs.Add(std::move(surfaceUVs));
        }
        // The middle level draws from the near mesh's textures wherever it names the same
        // file; the payload charged such a part nothing (SharesNearAlbedo).
        for (const auto& source : payload->MiddleParts)
        {
            FoliageLayerDrawPart part;
            part.BaseIndex = source.BaseIndex;
            part.IndexCount = source.IndexCount;
            part.IsBark = source.IsBark;
            part.AlbedoSourcePath = source.AlbedoPath;
            if (source.SharesNearAlbedo)
            {
                for (const auto& nearPart : data.MeshParts)
                    if (nearPart.AlbedoSourcePath == source.AlbedoPath)
                        part.Albedo = nearPart.Albedo;
            }
            else if (!source.AlbedoPath.IsEmpty())
            {
                const auto image = DecodeFoliageStreamingAlbedo(source, textureStaging);
                if (!image)
                    return refuse();
                part.Albedo = createAlbedo(source, *image);
            }
            data.MiddleParts.Add(std::move(part));
        }
        // Compute the decoded mesh canopy mean without any synchronous GPU readback.
        // Returns std::nullopt when the mesh falls back to the pinned card albedo.
        auto computePromotedMeshMean = [&]() -> std::optional<glm::vec4>
        {
            if (preferredPartMean.has_value())
                return *preferredPartMean;
            if (fallbackPartMean.has_value())
                return *fallbackPartMean;
            if (!hasAnyTexturedPart || hasUntexturedPart)
                return std::nullopt;
            return glm::vec4(0.0f);
        };
        data.CardUsesMeshBake = std::ranges::all_of(data.MeshParts, [](const auto& part)
                                                    { return part.Albedo && part.Albedo->IsLoaded(); });
        data.CardNormalTilt = MeanFrontFacingNormalElevation(payload->Vertices, data.MeshRayTracingIndices);
        data.MeshBounds = payload->Bounds; // the near mesh, which the impostor is baked from
        data.MeshCrownRadius = MeasureCrownRadius({ payload->Vertices.GetData(), static_cast<sizet>(payload->NearVertexCount) }, payload->Bounds);
        const BoundingBox box = payload->MiddleParts.IsEmpty() ? payload->Bounds : payload->Bounds.Union(payload->MiddleBounds);
        const f32 radius = std::max({ std::abs(box.Min.x), std::abs(box.Max.x), std::abs(box.Min.z), std::abs(box.Max.z) });
        data.GeometryBoundsProfile.m_HalfExtentXZHeightScaled = std::max(data.GeometryBoundsProfile.m_HalfExtentXZHeightScaled, radius * glm::root_two<f32>());
        data.GeometryBoundsProfile.m_MinY = std::min(data.GeometryBoundsProfile.m_MinY, box.Min.y);
        data.GeometryBoundsProfile.m_MaxY = std::max(data.GeometryBoundsProfile.m_MaxY, box.Max.y);
        data.AlphaCoverageDirty = true;
        // Bake the pinned atlas from this SAME held preparation and geometry.
        const Texture2D* oldImpostorAlbedo = data.Impostor.Albedo.Raw();
        if (layer.UseImpostor)
        {
            RendererMemoryOwnerScope floorOwner("Foliage pinned representations", MemoryLifetime::Asset);
            UpdateImpostorAtlas(data, layer, /*callerAssignsCanopyMean=*/true);
        }
        const bool impostorBakedNow = data.Impostor.IsValid() && data.Impostor.Albedo.Raw() != oldImpostorAlbedo;
        const std::optional<glm::vec4> promotedMean = needCanopyMean ? computePromotedMeshMean() : std::nullopt;
        if (impostorBakedNow)
        {
            if (promotedMean.has_value())
            {
                data.ImpostorCanopyMean = *promotedMean;
                data.HasImpostorCanopyMean = true;
            }
            else
            {
                data.HasImpostorCanopyMean = false;
            }
        }
        RebuildVertexArrays(data);
        const u64 detailAfter = FoliageDetailPhysicalLiveBytes();
        descriptor.GpuBytes = detailAfter >= detailBefore ? detailAfter - detailBefore : descriptor.GpuBytes;
        auto& budget = RepresentationStreaming::Get();
        budget.Release(state.Key);
        FRepresentationDescriptor physical = descriptor;
        physical.UploadBytes = 0; // the upload has already spent this frame's allowance
        if (!budget.TryAdmit(state.Key, physical))
        {
            state.Descriptor = descriptor; // remember the measured requirement for future admission
            if (impostorBakedNow && data.HasImpostorCanopyMean)
            {
                // The pinned impostor survived mesh eviction and reflects the decoded pixels.
                data.ResidentCanopyMean = data.ImpostorCanopyMean;
                data.HasResidentCanopyMean = true;
                data.ResidentTextureRevision = NextFoliageTextureRevision();
                if (!m_Canopy.IsEmpty())
                    m_CanopyNeedsResync = true;
            }
            EvictStreamingMesh(data, /*notifyCanopy=*/false);
            ++m_StreamingStats.Evictions;
            m_StreamingStats.UploadedBytes += uploadedBytes;
            budget.RecordUpload(uploadedBytes, static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                                    std::chrono::steady_clock::now() - uploadStart)
                                                                    .count()));
            return false;
        }
        if (promotedMean.has_value())
        {
            data.ResidentCanopyMean = *promotedMean;
            data.HasResidentCanopyMean = true;
        }
        else
        {
            data.HasResidentCanopyMean = false;
        }
        data.ResidentTextureRevision = NextFoliageTextureRevision();
        if (!m_Canopy.IsEmpty())
            m_CanopyNeedsResync = true;
        if (state.WasResident)
            ++m_StreamingStats.Reloads;
        state.WasResident = true;
        state.Descriptor = descriptor;
        m_StreamingStats.UploadedBytes += uploadedBytes;
        RepresentationStreaming::Get().RecordUpload(uploadedBytes, static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                                                        std::chrono::steady_clock::now() - uploadStart)
                                                                                        .count()));
        state.Ready.Reset();
        payloadOwner.Reset(); // release our final consumer alias before returning its charge
        m_StreamingLoads.ReleaseStaging(state.StagingTicket);
        state.StagingTicket = 0;
        m_WindHistory.Reset();
        m_ReflectionSplit.Valid = false;
        return true;
    }

    bool FoliageRenderer::UpdateStreamingAlphaCutoffs(LayerRenderData& data, FStreamingLayer& state, const FoliageLayer& layer)
    {
        auto& budget = RepresentationStreaming::Get();
        const f32 cutoff = AlphaCoverageMips::SanitizeCutoff(layer.AlphaCutoff);
        bool changed = false;
        TArray<Ref<Texture2D>> albedos;
        for (const auto* parts : { &data.MeshParts, &data.MiddleParts })
            for (const auto& part : *parts)
                albedos.Add(part.Albedo);
        for (Ref<Texture2D> texture : albedos)
        {
            if (!texture || Math::BitwiseEqual(texture->GetAlphaCoverageCutoff(), cutoff))
                continue;
            const auto& spec = texture->GetSpecification();
            const u64 baseBytes = static_cast<u64>(spec.Width) * spec.Height * 4u;
            const auto staging = FFoliageTextureStaging::Reserve(baseBytes * 8u + 65536u);
            if (!staging)
                continue;
            // The old image remains charged in this key. Admit replacement
            // backing and conservative transfer before readback/recreation.
            FRepresentationDescriptor transient = state.Descriptor;
            const u64 replacementBytes = baseBytes * 4u + 8192u;
            if (transient.GpuBytes > std::numeric_limits<u64>::max() - replacementBytes)
                continue;
            transient.GpuBytes += replacementBytes;
            transient.UploadBytes = cutoff > 0.0f ? baseBytes * 3u : baseBytes;
            if (!budget.TryAdmit(state.Key, transient))
                continue;
            const u64 before = FoliageDetailPhysicalLiveBytes();
            const auto start = std::chrono::steady_clock::now();
            RendererMemoryOwnerScope owner("Foliage streaming detail", MemoryLifetime::Asset);
            const f32 previousCutoff = texture->GetAlphaCoverageCutoff();
            texture->SetAlphaCoverageCutoff(cutoff);
            changed |= !Math::BitwiseEqual(previousCutoff, texture->GetAlphaCoverageCutoff());
            const u64 transferred = cutoff > 0.0f ? FoliageTextureBytes(texture) : baseBytes;
            m_StreamingStats.UploadedBytes += transferred;
            budget.RecordUpload(transferred, static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()));
            const u64 after = FoliageDetailPhysicalLiveBytes();
            const u64 resident = after >= before ? state.Descriptor.GpuBytes + after - before : state.Descriptor.GpuBytes - std::min(state.Descriptor.GpuBytes, before - after);
            budget.Release(state.Key);
            FRepresentationDescriptor physical = state.Descriptor;
            physical.GpuBytes = resident;
            physical.UploadBytes = 0;
            if (!budget.TryAdmit(state.Key, physical))
            {
                EvictStreamingMesh(data);
                ++m_StreamingStats.Evictions;
                m_WindHistory.Reset();
                return true;
            }
            state.Descriptor.GpuBytes = resident;
        }
        // The resident mean was measured at the previous cutoff.
        if (changed)
            data.HasResidentCanopyMean = false;
        return changed;
    }

    bool FoliageRenderer::UpdateStreamingResidency(const TArray<FoliageLayer>& authored, const glm::vec3& cameraPosition)
    {
        const TArray<FoliageLayer>& layers = WithKinds(authored);
        if (IsRebuilding() || (!m_PublishedLayers.IsEmpty() && m_PublishedLayers != layers))
            return false;
        bool changed = std::exchange(m_StreamingModeChanged, false);
        m_StreamingLoads.ReapAbandoned();
        TArray<FCompletedRepresentationLoad> completed;
        m_StreamingLoads.RetrieveCompleted(completed);
        for (auto& load : completed)
        {
            auto found = std::ranges::find_if(m_StreamingLayers, [&](const auto& pair)
                                              { return pair.second.Key == load.Key; });
            if (found == m_StreamingLayers.end() || !load.Payload)
            {
                load.Payload.Reset();
                m_StreamingLoads.ReleaseStaging(load.StagingTicket);
                continue;
            }
            found->second.Ready = std::move(load.Payload);
            found->second.StagingTicket = load.StagingTicket;
        }
        if (!m_StreamingEnabled)
        {
            RefreshStreamingStats();
            return changed;
        }
        bool inactiveDetailEvicted = false;
        for (u32 i = 0; i < static_cast<u32>(m_Layers.Num()); ++i)
        {
            auto& data = m_Layers[static_cast<i32>(i)];
            const bool active = i < static_cast<u32>(layers.Num()) && layers[static_cast<i32>(i)].Enabled &&
                                layers[static_cast<i32>(i)].UseAuthoredMesh && !layers[static_cast<i32>(i)].MeshPath.IsEmpty() &&
                                data.InstanceCount > 0;
            if (active)
                continue;
            const bool hasPrivateDetail = data.MeshVAO || data.MeshVBO || data.MeshIBO || data.MeshModel || !data.MeshParts.IsEmpty() ||
                                          std::ranges::any_of(data.CulledArrays, [](const auto& arrays)
                                                              { return static_cast<bool>(arrays.Mesh); });
            if (!hasPrivateDetail)
                continue;
            // Eager generation builds detail before placement, so a layer
            // rejected by its habitat can own GPU resources without ever
            // receiving a streaming state. Sweep the actual private holders
            // too; state-only pruning would leave that detail unbudgeted.
            EvictStreamingMesh(data);
            ++m_StreamingStats.Evictions;
            inactiveDetailEvicted = true;
        }
        if (inactiveDetailEvicted)
        {
            m_WindHistory.Reset();
            changed = true;
        }
        for (auto it = m_StreamingLayers.begin(); it != m_StreamingLayers.end();)
        {
            if (it->first >= static_cast<u32>(layers.Num()) || it->first >= static_cast<u32>(m_Layers.Num()) ||
                !layers[static_cast<i32>(it->first)].Enabled || !layers[static_cast<i32>(it->first)].UseAuthoredMesh ||
                m_Layers[static_cast<i32>(it->first)].InstanceCount == 0 ||
                it->second.Path != layers[static_cast<i32>(it->first)].MeshPath ||
                it->second.MiddlePath != layers[static_cast<i32>(it->first)].MiddleMeshPath)
            {
                if (it->first < static_cast<u32>(m_Layers.Num()))
                    EvictStreamingMesh(m_Layers[static_cast<i32>(it->first)]);
                DropStreamingLayer(it->second);
                it = m_StreamingLayers.erase(it);
                changed = true;
            }
            else
                ++it;
        }
        for (u32 i = 0; i < static_cast<u32>(std::min(layers.Num(), m_Layers.Num())); ++i)
        {
            const auto& layer = layers[static_cast<i32>(i)];
            auto& data = m_Layers[static_cast<i32>(i)];
            if (!layer.Enabled || !layer.UseAuthoredMesh || layer.MeshPath.IsEmpty() || data.InstanceCount == 0)
                continue;
            auto& state = m_StreamingLayers[i];
            if (state.Key == 0)
            {
                state.Key = s_FoliageStreamingKey.fetch_add(1u, std::memory_order_relaxed);
                state.Path = layer.MeshPath;
                state.MiddlePath = layer.MiddleMeshPath;
            }
            // Ground cover surrounds the camera and has no groups.
            f32 nearest = layer.CoverRadius > 0.0f ? 0.0f : std::numeric_limits<f32>::max();
            for (const auto& group : m_Canonical->Registry.GetGroups())
            {
                if (group.m_LayerIndex != i)
                    continue;
                const glm::vec3 closest = glm::clamp(cameraPosition, group.m_WorldBounds.Min, group.m_WorldBounds.Max);
                nearest = std::min(nearest, glm::length(cameraPosition - closest));
            }
            const f32 distance = std::isfinite(layer.MeshViewDistance) ? std::max(layer.MeshViewDistance, 0.0f) : 30.0f;
            const bool wanted = nearest <= distance * (data.MeshVBO ? 1.1f : 1.0f);
            auto& budget = RepresentationStreaming::Get();
            const bool pressure = budget.IsUnderPressure();
            if (!wanted || pressure)
            {
                if (data.MeshVBO)
                {
                    EvictStreamingMesh(data);
                    budget.Release(state.Key);
                    ++m_StreamingStats.Evictions;
                    m_WindHistory.Reset();
                    changed = true;
                }
                (void)m_StreamingLoads.Cancel(state.Key);
                state.Ready.Reset();
                if (state.StagingTicket)
                    m_StreamingLoads.ReleaseStaging(std::exchange(state.StagingTicket, 0u));
                continue;
            }
            if (data.MeshVBO)
            {
                // Adopt pre-existing authoring geometry when streaming is enabled
                // live. Refuse it if the optional budget cannot hold it.
                if (!budget.IsResident(state.Key))
                {
                    TArray<u64> backingKeys;
                    backingKeys.Add(RHI::HashKey(data.MeshVBO->GetRHIHandle()));
                    if (data.MeshIBO)
                        backingKeys.Add(RHI::HashKey(data.MeshIBO->GetRHIHandle()));
                    for (const auto* parts : { &data.MeshParts, &data.MiddleParts })
                        for (const auto& part : *parts)
                            if (part.Albedo && !backingKeys.Contains(RHI::HashKey(part.Albedo->GetRHIHandle())))
                                backingKeys.Add(RHI::HashKey(part.Albedo->GetRHIHandle()));
                    const auto physicalBytes = RendererMemoryTracker::GetInstance().GetLiveBackingGpuBytes(
                        std::span<const u64>(backingKeys.GetData(), static_cast<sizet>(backingKeys.Num())));
                    if (physicalBytes)
                        state.Descriptor.GpuBytes = *physicalBytes;
                    // A logical-size fallback would hide missing or padded
                    // backing accounting. Unknown detail stays on pinned cards.
                    if (!physicalBytes || !budget.TryAdmit(state.Key, state.Descriptor))
                    {
                        EvictStreamingMesh(data);
                        ++m_StreamingStats.Evictions;
                        changed = true;
                    }
                    else
                        state.WasResident = true;
                }
                if (data.MeshVBO)
                    changed |= UpdateStreamingAlphaCutoffs(data, state, layer);
                continue;
            }
            if (state.Ready)
            {
                changed |= UploadStreamingMesh(data, state, layer);
                if (state.UploadFailed && state.StagingTicket)
                    m_StreamingLoads.ReleaseStaging(std::exchange(state.StagingTicket, 0u));
                continue;
            }
            if (state.UploadFailed || m_StreamingLoads.IsPending(state.Key) || m_StreamingLoads.HasFailed(state.Key))
                continue;
            const auto file = ResolveContentPath(layer.MeshPath.ToView());
            std::error_code error;
            u64 fileBytes = file.empty() ? 0u : std::filesystem::file_size(file, error);
            if (file.empty() || error || fileBytes > std::numeric_limits<u64>::max() / 32u)
                continue;
            const auto middleFile = layer.MiddleMeshPath.IsEmpty() ? std::filesystem::path{} : ResolveContentPath(layer.MiddleMeshPath.ToView());
            if (!middleFile.empty())
            {
                std::error_code middleError;
                const u64 middleBytes = std::filesystem::file_size(middleFile, middleError);
                fileBytes += middleError ? 0u : std::min(middleBytes, std::numeric_limits<u64>::max() / 32u);
            }
            // Source size estimates admission. Preparation reports actual OBJ,
            // material and image-probe reads through the payload's IOStats.
            state.Descriptor.DiskBytes = FAssetByteSize::Estimate(fileBytes);
            state.Descriptor.CpuBytes = FAssetByteSize::Estimate(std::max<u64>(1024u * 1024u, fileBytes * 16u));
            (void)m_StreamingLoads.Request(state.Key, state.Descriptor, [file, middleFile]() -> Ref<FRepresentationPayload>
                                           { return LoadFoliageStreamingPayload(file, middleFile); });
        }
        RefreshStreamingStats();
        return changed;
    }

    FFoliageMemoryBreakdown FoliageRenderer::GetMemoryBreakdown() const
    {
        FFoliageMemoryBreakdown out;
        FCountedTextures counted;
        const auto cardBytes = [&counted](const Ref<Texture2D>& texture) -> u64
        {
            return texture && counted.insert(texture.Raw()).second ? FoliageTextureBytes(texture) : 0u;
        };
        if (m_PlantParent)
            out.InstanceBufferBytes += m_PlantParent->GetSize();
        if (m_Table.IsValid())
        {
            out.CullLayerBytes = m_Table.GetChunkBytes();
            out.InstanceBufferBytes += m_Table.GetGpuBytes() - out.CullLayerBytes;
        }
        for (const auto& [index, cover] : m_Cover)
            out.InstanceBufferBytes += cover.Table.GetGpuBytes();
        for (u32 slot = 0; slot < FoliageGPUCuller::kViewSlotCount; ++slot)
        {
            out.CullStreamBytes[slot] = m_CullSlots[slot].Resources.GetGpuBytes();
            if (m_CullSlots[slot].Resources.State)
                out.CullScratchBytes += m_CullSlots[slot].Resources.State->GetSize();
        }
        for (const auto& data : m_Layers)
        {
            if (data.AllRefs)
                out.InstanceBufferBytes += static_cast<u64>(data.InstanceCount) * sizeof(u32);
            if (data.QuadVBO)
                out.CardGeometryBytes += 4u * sizeof(Vertex) + 6u * sizeof(u32);
            out.CardTextureBytes += cardBytes(data.AlbedoTexture) + cardBytes(data.LeafNormalTexture) +
                                    cardBytes(data.LeafRoughnessTexture) + cardBytes(data.LeafThicknessTexture);
            out.ImpostorAtlasBytes += FoliageTextureBytes(data.Impostor.Albedo) + FoliageTextureBytes(data.Impostor.NormalDepth);
            out.MeshGeometryBytes += LayerMeshGeometryBytes(data);
            out.MeshPartTextureBytes += LayerMeshPartTextureBytes(data, counted);
        }
        return out;
    }

    void FoliageRenderer::RefreshStreamingStats()
    {
        const u64 previouslyTrackedCpu = m_StreamingStats.CanonicalCpuBytes;
        const u64 previouslyPreparedCpu = m_StreamingStats.PreparedCpuBytes;
        m_StreamingStats.PinnedGpuBytes = 0;
        m_StreamingStats.OptionalGpuBytes = 0;
        m_StreamingStats.CanonicalCpuBytes = m_Canonical->Registry.GetCanonicalArrayBytes();
        m_StreamingStats.ResidentLayers = 0;
        m_StreamingStats.PendingLayers = 0;
        m_StreamingStats.FallbackLayers = 0;
        m_StreamingStats.PreparedCpuBytes = 0;
        const FFoliageMemoryBreakdown breakdown = GetMemoryBreakdown();
        m_StreamingStats.PinnedGpuBytes = breakdown.PinnedBytes();
        FCountedTextures counted;
        u32 layerIndex = 0;
        for (const auto& data : m_Layers)
        {
            const auto streamed = m_StreamingLayers.find(layerIndex++);
            if (data.MeshVBO)
            {
                ++m_StreamingStats.ResidentLayers;
                // A resident streamed layer is charged what the budget
                // admitted it at (its physical bytes); anything else at the
                // logical size the breakdown carries.
                if (m_StreamingEnabled && streamed != m_StreamingLayers.end() && RepresentationStreaming::Get().IsResident(streamed->second.Key))
                    m_StreamingStats.OptionalGpuBytes += streamed->second.Descriptor.GpuBytes;
                else
                    m_StreamingStats.OptionalGpuBytes += LayerMeshGeometryBytes(data) + LayerMeshPartTextureBytes(data, counted);
            }
            else if (data.MeshRequested && data.InstanceCount > 0)
                ++m_StreamingStats.FallbackLayers;
        }
        for (const auto& [index, state] : m_StreamingLayers)
        {
            if (state.Ready || m_StreamingLoads.IsPending(state.Key))
                ++m_StreamingStats.PendingLayers;
            if (state.Ready)
                m_StreamingStats.PreparedCpuBytes += state.Ready->GetCpuBytes();
        }
        m_StreamingStats.PendingCpuBytes = m_StreamingLoads.GetStats().StagingBytes;
        RendererMemoryOwnerScope owner("Foliage canonical arrays", MemoryLifetime::Asset);
        if (previouslyTrackedCpu != m_StreamingStats.CanonicalCpuBytes)
        {
            if (previouslyTrackedCpu)
                OLO_TRACK_DEALLOC(&m_Canonical);
            if (m_StreamingStats.CanonicalCpuBytes)
                OLO_TRACK_CPU_ALLOC(&m_Canonical, m_StreamingStats.CanonicalCpuBytes, RendererMemoryTracker::ResourceType::Other, "Foliage canonical arrays");
        }
        if (previouslyPreparedCpu != m_StreamingStats.PreparedCpuBytes)
        {
            if (previouslyPreparedCpu)
                OLO_TRACK_DEALLOC(&m_StreamingLoads);
            if (m_StreamingStats.PreparedCpuBytes)
                OLO_TRACK_CPU_ALLOC(&m_StreamingLoads, m_StreamingStats.PreparedCpuBytes, RendererMemoryTracker::ResourceType::Other, "Foliage prepared payloads");
        }
        auto& budget = RepresentationStreaming::Get();
        budget.Release(m_StreamingPinnedKey);
        if (m_StreamingEnabled)
        {
            FRepresentationDescriptor floor;
            floor.GpuBytes = m_StreamingStats.PinnedGpuBytes;
            (void)budget.TryAdmit(m_StreamingPinnedKey, floor, true);
        }
    }

    void FoliageRenderer::RebuildVertexArrays(LayerRenderData& data) const
    {
        RebuildUncompactedVertexArrays(data);

        // The GPU cull's arrays stream the SAME geometry over a different
        // instance buffer, so a geometry change invalidates them too (issue
        // #1235). Rebuilding here rather than at each call site is the same
        // argument this function was split out for.
        for (u32 slot = 0; slot < FoliageGPUCuller::kViewSlotCount; ++slot)
            RebuildCulledVertexArrays(data, slot);
    }

    void FoliageRenderer::RebuildUncompactedVertexArrays(LayerRenderData& data) const
    {
        // The ref stream has to be bound into EVERY vertex array the layer
        // draws from, so the arrays
        // are rebuilt from the surviving geometry buffers rather than each call
        // site remembering to re-add it to both.
        if (data.QuadVBO && data.IBO)
        {
            data.VAO = VertexArray::Create();
            data.VAO->AddVertexBuffer(data.QuadVBO);
            data.VAO->SetIndexBuffer(data.IBO);
            if (data.AllRefs)
                data.VAO->AddInstanceBuffer(data.AllRefs);
        }

        if (data.MeshVBO && data.MeshIBO)
        {
            data.MeshVAO = VertexArray::Create();
            data.MeshVAO->AddVertexBuffer(data.MeshVBO);
            data.MeshVAO->SetIndexBuffer(data.MeshIBO);
            if (data.AllRefs)
                data.MeshVAO->AddInstanceBuffer(data.AllRefs);
        }
    }

    void FoliageRenderer::RebuildCulledVertexArrays(LayerRenderData& data, u32 slot) const
    {
        auto& arrays = data.CulledArrays[slot];
        arrays.Card.Reset();
        arrays.Mesh.Reset();

        const Ref<VertexBuffer>& stream = m_CullSlots[slot].Resources.Stream;
        if (!stream)
            return;

        if (data.QuadVBO && data.IBO)
        {
            arrays.Card = VertexArray::Create();
            arrays.Card->AddVertexBuffer(data.QuadVBO);
            arrays.Card->SetIndexBuffer(data.IBO);
            arrays.Card->AddInstanceBuffer(stream);
        }
        if (data.MeshVBO && data.MeshIBO)
        {
            arrays.Mesh = VertexArray::Create();
            arrays.Mesh->AddVertexBuffer(data.MeshVBO);
            arrays.Mesh->SetIndexBuffer(data.MeshIBO);
            arrays.Mesh->AddInstanceBuffer(stream);
        }
    }

    void FoliageRenderer::EnsureUncompactedStreams()
    {
        if (!m_Table.IsValid())
            return;
        TArray<u32> refs;
        for (i32 i = 0; i < m_Layers.Num(); ++i)
        {
            auto& layer = m_Layers[i];
            if (layer.InstanceCount == 0 || layer.AllRefs || m_Cover.contains(i) || i >= m_Table.GetSource()->GetLayers().Num())
                continue;
            const RendererMemoryOwnerScope memoryOwner("Foliage pinned representations", MemoryLifetime::Asset);
            refs.Reset();
            m_Table.GetSource()->AppendRefs(static_cast<u32>(i), refs);
            layer.AllRefs = FoliageGPUCuller::CreateRefStream(static_cast<u32>(refs.Num()), refs.GetData());
            // Only the arrays that stream it. A shadow view gets here after the main view's draws
            // were submitted, and those name the culled arrays. None names these two: a draw
            // takes them only once AllRefs exists.
            RebuildUncompactedVertexArrays(layer);
        }
    }

    namespace
    {
        // The two FoliageUBO lanes, from the sanitised parameters. ONE
        // definition of the packing (issue #1237): the beauty submission path,
        // the shadow path, the direct Render() path and the cull state header
        // all take their lanes from here, so a reordering cannot leave one
        // site reading `end` where another writes `minFraction`.
        [[nodiscard]] glm::vec4 FoliageLodTransition0(const FoliageLod::Params& lod)
        {
            return glm::vec4(FoliageLod::PackFlags(lod), lod.Start, lod.End, lod.MinFraction);
        }

        [[nodiscard]] glm::vec4 FoliageLodTransition1(const FoliageLod::Params& lod)
        {
            return glm::vec4(lod.FadeFraction, lod.MaxScale, lod.TransitionSpread, lod.Hysteresis);
        }
    } // namespace

    FoliageLod::Params FoliageRenderer::ActiveLod(const LayerRenderData& data)
    {
        FoliageLod::Params lod = data.Lod;
        if (Levers::FoliageNoDensityLod())
            lod.Enabled = false;
        return lod;
    }

    f32 FoliageRenderer::ActiveScreenReach(const LayerRenderData& data) const
    {
        return Levers::FoliageNoFarLevels() ? 0.0f : FoliageLod::ScreenReach(m_PixelScale, data.MinScreenHeight);
    }

    void FoliageRenderer::EnumerateLayerDraws(const LayerRenderData& data, TArray<LayerDraw>& out) const
    {
        out.Reset();
        if (data.InstanceCount == 0)
            return;

        const FoliageLod::Params lod = ActiveLod(data);

        const bool meshDrawable = data.MeshVAO && !data.MeshParts.IsEmpty() && data.MeshViewDistance > 0.0f;
        // The card is the mesh's bake whenever a textured mesh LOADED (#1533),
        // whatever its hand-over distance: the card texture was baked from it
        // either way (MeshLayerCardLane).
        const f32 cardLane = MeshLayerCardLane(data);
        const f32 handoverStart = meshDrawable ? data.MeshFadeStartDistance : 0.0f;
        const f32 handoverEnd = meshDrawable ? data.MeshViewDistance : 0.0f;
        const bool middleDrawable = meshDrawable && !data.MiddleParts.IsEmpty() && data.MiddleMeshDistance > 0.0f;
        const f32 middleStart = middleDrawable ? data.MiddleMeshFadeStartDistance : 0.0f;
        const f32 middleEnd = middleDrawable ? data.MiddleMeshDistance : 0.0f;
        // Every foliage fragment samples diffuse unconditionally. Match the
        // bake and depth fallback instead of inheriting the last draw's atlas.
        const auto albedo = data.AlbedoTexture ? data.AlbedoTexture : Renderer3D::GetWhiteTexture();

        // Near field: the authored plant mesh, one draw per submesh so a plant
        // whose bark and leaves are different materials renders as authored
        // (issue #1233, first criterion), then its middle level the same way (#2093).
        for (const f32 level : { FoliageLod::kNearLevel, FoliageLod::kMiddleLevel })
        {
            const bool isNear = level < FoliageLod::kMiddleLevel;
            if (!(isNear ? meshDrawable : middleDrawable))
                continue;
            for (const auto& part : isNear ? data.MeshParts : data.MiddleParts)
            {
                LayerDraw draw;
                draw.VAO = data.MeshVAO;
                draw.BaseIndex = part.BaseIndex;
                draw.IndexCount = part.IndexCount;
                draw.Albedo = part.Albedo ? part.Albedo : albedo;
                draw.IsAuthoredMesh = true;
                draw.Level = level;
                draw.MiddleStart = middleStart;
                draw.MiddleEnd = middleEnd;
                draw.HandoverStart = handoverStart;
                draw.HandoverEnd = handoverEnd;
                draw.CardNormalLane = cardLane;
                draw.FadeStart = data.FadeStartDistance;
                draw.ViewDistance = data.ViewDistance;
                draw.LodTransition0 = FoliageLodTransition0(lod);
                draw.LodTransition1 = FoliageLodTransition1(lod);
                out.Add(std::move(draw));
            }
        }

        // Far field: the flat card, which the impostor path also rides. It
        // carries the SAME hand-over band as the mesh draws above, and keeps
        // exactly the pixels they do not. With no mesh the band is zero-width
        // and this is the single draw the layer has always emitted.
        if (data.VAO && data.IndexCount > 0)
        {
            LayerDraw draw;
            draw.VAO = data.VAO;
            draw.BaseIndex = 0;
            draw.IndexCount = data.IndexCount;
            draw.Albedo = albedo;
            draw.IsAuthoredMesh = false;
            draw.Level = FoliageLod::kPictureLevel;
            draw.MiddleStart = middleStart;
            draw.MiddleEnd = middleEnd;
            draw.HandoverStart = handoverStart;
            draw.HandoverEnd = handoverEnd;
            draw.CardNormalLane = cardLane;
            draw.FadeStart = data.FadeStartDistance;
            draw.ViewDistance = data.ViewDistance;
            draw.LodTransition0 = FoliageLodTransition0(lod);
            draw.LodTransition1 = FoliageLodTransition1(lod);
            out.Add(std::move(draw));
        }
    }

    FFoliageGenerationLayerSpec FoliageRenderer::PrepareLayerRenderData(LayerRenderData& renderData, const FoliageLayer& layer)
    {
        auto stageStart = std::chrono::steady_clock::now();
        const auto finishStage = [&stageStart](f64& accumulatedMs)
        {
            const auto now = std::chrono::steady_clock::now();
            accumulatedMs += std::chrono::duration<f64, std::milli>(now - stageStart).count();
            stageStart = now;
        };
        // Geometry. The card is always built — it is what covers the
        // distance band and what a layer with no authored mesh draws
        // everywhere. The authored mesh (issue #1233) is built beside it,
        // never instead of it, and only re-imported when the path changes.
        bool geometryChanged = false;
        if (!renderData.QuadVBO)
        {
            BuildQuadGeometry(renderData);
            geometryChanged = true;
        }

        // The layers of one family share the texture files they have in common.
        if (const auto index = static_cast<i32>(&renderData - m_Layers.GetData()); index >= 0 && index < m_Layers.Num())
            renderData.Family = layer.KindOf >= 0 ? layer.KindOf : index;

        const bool meshRequested = layer.UseAuthoredMesh && !layer.MeshPath.IsEmpty();
        if (!meshRequested)
        {
            if (renderData.MeshVBO || !renderData.MeshGeometryPath.IsEmpty())
            {
                renderData.MeshVAO = nullptr;
                renderData.MeshVBO = nullptr;
                renderData.MeshIBO = nullptr;
                renderData.MeshParts.Reset();
                renderData.MiddleParts.Reset();
                renderData.MiddleVertexCount = 0;
                renderData.MiddleIndexCount = 0;
                renderData.MiddleGeometryPath.Empty();
                renderData.MeshPartSurfaceUVs.Reset();
                renderData.AlphaCoverageDirty = true;
                renderData.MeshModel = nullptr;
                renderData.MeshVertexCount = 0;
                renderData.MeshIndexCount = 0;
                renderData.MeshBounds = BoundingBox{};
                renderData.MeshCrownRadius = 0.0f;
                renderData.MeshGeometryPath.Empty();
                renderData.CardUsesMeshBake = false;
                renderData.CardNormalTilt = 0.0f;
                renderData.GeometryBoundsProfile = FoliageBoundsProfile{};
                geometryChanged = true;
            }
        }
        else if (renderData.MeshGeometryPath != layer.MeshPath || renderData.MiddleGeometryPath != layer.MiddleMeshPath)
        {
            if (!m_StreamingEnabled)
                BuildMeshGeometry(renderData, layer);
            else
            {
                EvictStreamingMesh(renderData, /*notifyCanopy=*/false);
                renderData.GeometryBoundsProfile = FoliageBoundsProfile{};
                renderData.CardUsesMeshBake = false;
                renderData.CardNormalTilt = 0.0f;
            }
            // Recorded even when the import FAILED, so a broken path is
            // reported once per edit rather than re-imported and re-logged
            // on every regeneration.
            renderData.MeshGeometryPath = layer.MeshPath;
            renderData.MiddleGeometryPath = layer.MiddleMeshPath;
            geometryChanged = true;
        }
        renderData.MeshRequested = meshRequested;

        if (geometryChanged || !renderData.VAO)
        {
            RebuildVertexArrays(renderData);
        }

        renderData.BoundsProfile = renderData.GeometryBoundsProfile;

        // Store layer render properties
        renderData.ViewDistance = layer.ViewDistance;
        renderData.FadeStartDistance = layer.FadeStartDistance;
        renderData.WindStrength = layer.WindStrength;
        renderData.WindSpeed = layer.WindSpeed;
        renderData.WindWeights = SanitizeFoliageWind(layer.WindStiffness, layer.WindBranchWeight, layer.WindLeafWeight, layer.WindDebugDisplacement);
        // Sanitised here, once, rather than at each of the three UBO-fill
        // sites: this number scales a displacement AND derives the bound
        // that displacement is padded into, so the two must come from the
        // same value or a layer can bend further than its own AABB.
        renderData.InteractionResponse =
            std::isfinite(layer.InteractionResponse) ? std::clamp(layer.InteractionResponse, 0.0f, 8.0f) : 1.0f;
        renderData.BaseColor = layer.BaseColor;
        renderData.AlphaCutoff = layer.AlphaCutoff;
        renderData.CastShadows = layer.CastShadows;

        // LOD transitions + coverage-preserving density (issue #1237).
        // Sanitised HERE, once, for the same reason InteractionResponse
        // above is: these numbers reach a smoothstep and a reciprocal
        // square root in four shader stages AND the cull kernel's drop
        // test, and the cull may only remove plants the draw would have
        // drawn transparent — which is only true while both sides read the
        // same sanitised value.
        {
            FoliageLod::Params authored;
            authored.Enabled = layer.UseDensityLod;
            authored.StochasticCoverage = layer.LodStochasticCoverage;
            authored.SolidFade = layer.LodSolidFade;
            authored.Start = layer.DensityLodStartDistance;
            authored.End = layer.DensityLodEndDistance;
            authored.MinFraction = layer.DensityLodMinFraction;
            authored.FadeFraction = layer.DensityLodFadeFraction;
            authored.MaxScale = layer.DensityLodMaxScale;
            authored.TransitionSpread = layer.LodTransitionSpread;
            authored.Hysteresis = layer.LodHysteresis;
            renderData.Lod = FoliageLod::Sanitise(authored);
            renderData.MinScreenHeight = std::isfinite(layer.MinScreenHeight) ? std::max(layer.MinScreenHeight, 0.0f) : 0.0f;
        }

        // Near-field hand-over band (issue #1233). Sanitised here rather
        // than trusted: these reach a smoothstep in the vertex and fragment
        // stages, where a NaN or an inverted band silently drops the layer.
        const bool meshDrawable = meshRequested && renderData.MeshVBO && !renderData.MeshParts.IsEmpty();
        if (meshDrawable)
        {
            renderData.MeshViewDistance = std::isfinite(layer.MeshViewDistance)
                                              ? std::max(layer.MeshViewDistance, 0.0f)
                                              : 30.0f;
            renderData.MeshFadeStartDistance = std::isfinite(layer.MeshFadeStartDistance)
                                                   ? std::clamp(layer.MeshFadeStartDistance, 0.0f,
                                                                renderData.MeshViewDistance)
                                                   : std::min(22.0f, renderData.MeshViewDistance);
        }
        else
        {
            // No mesh: the card covers everything, exactly as before #1233.
            renderData.MeshViewDistance = 0.0f;
            renderData.MeshFadeStartDistance = 0.0f;
        }

        // The near-to-middle band (issue #2093). It ends where the far one begins at the
        // latest, so no plant is in both hand-overs and each stays a two-way dither.
        renderData.MiddleMeshDistance = 0.0f;
        renderData.MiddleMeshFadeStartDistance = 0.0f;
        if (meshDrawable && !renderData.MiddleParts.IsEmpty() && std::isfinite(layer.MiddleMeshDistance) &&
            layer.MiddleMeshDistance > 0.0f)
        {
            renderData.MiddleMeshDistance = std::min(layer.MiddleMeshDistance, renderData.MeshFadeStartDistance);
            renderData.MiddleMeshFadeStartDistance =
                std::isfinite(layer.MiddleMeshFadeStartDistance)
                    ? std::clamp(layer.MiddleMeshFadeStartDistance, 0.0f, renderData.MiddleMeshDistance)
                    : 0.7f * renderData.MiddleMeshDistance;
        }

        // Load the albedo — foliage albedo is authored colour and needs
        // sRGB->linear conversion on sample. Keyed on the PATH, the same
        // rule as the leaf maps below: it used to load only while the Ref
        // was null, so editing Albedo Path in the inspector kept drawing
        // the first texture forever — and re-baked the impostor with that
        // old texture while recording the new path as baked.
        if (renderData.LoadedAlbedoPath != layer.AlbedoPath)
        {
            // An atlas baked from this card with no recorded mean keeps drawing the
            // card's colour (a streamed re-bake can be deferred). Record that mean
            // before the card is released, so the canopy never re-reads a path whose
            // file may have changed since; a failed readback keeps the card for the
            // pending-mean retries.
            if (renderData.Impostor.IsValid() && !renderData.HasImpostorCanopyMean &&
                renderData.ImpostorCanopyMeanRetriesLeft == 0 &&
                renderData.ImpostorBakedAlbedoPath == renderData.LoadedAlbedoPath)
            {
                // A card that did not resolve baked as white.
                if (!renderData.AlbedoTexture)
                {
                    renderData.ImpostorCanopyMean = glm::vec4(1.0f);
                    renderData.HasImpostorCanopyMean = true;
                }
                else if (const auto mean = ForestCanopy::TryComputeTextureMeanFromResident(
                             *renderData.AlbedoTexture, renderData.ImpostorBakedAlphaCutoff))
                {
                    renderData.ImpostorCanopyMean = *mean;
                    renderData.HasImpostorCanopyMean = true;
                }
                else
                {
                    renderData.PendingImpostorMeanParts.Reset();
                    renderData.PendingImpostorMeanCard = renderData.AlbedoTexture;
                    renderData.ImpostorCanopyMeanRetriesLeft = kImpostorCanopyMeanRetries;
                }
            }
            renderData.LoadedAlbedoPath = layer.AlbedoPath;
            // An albedo path that resolves to no file (logged by the resolver)
            // draws with no albedo texture, never a read against the cwd.
            const std::filesystem::path albedoFile =
                layer.AlbedoPath.IsEmpty() ? std::filesystem::path{} : ResolveContentPath(layer.AlbedoPath.ToView());
            renderData.AlbedoTexture = albedoFile.empty()
                                           ? nullptr
                                           : Texture2D::Create(albedoFile.generic_string(), /*srgb=*/true);
            renderData.AlphaCoverageDirty = true;
        }

        // Every albedo this layer draws is alpha-tested at the LAYER's
        // cutoff, the card's and each mesh part's alike, so each gets the
        // mip chain that keeps its passing fraction at every level (issue
        // #1441). A plain box chain thins a cutout with distance. A no-op
        // when the cutoff is unchanged, so this costs nothing per
        // regeneration; editing the cutoff rebuilds the chains.
        if (renderData.AlbedoTexture)
            renderData.AlbedoTexture->SetAlphaCoverageCutoff(layer.AlphaCutoff);
        for (const auto* parts : { &renderData.MeshParts, &renderData.MiddleParts })
        {
            for (const auto& part : *parts)
            {
                // By value: Ref<T> propagates the constness of the handle.
                if (Ref<Texture2D> partAlbedo = part.Albedo)
                {
                    if (!m_StreamingEnabled)
                        partAlbedo->SetAlphaCoverageCutoff(layer.AlphaCutoff);
                }
            }
        }

        // ── The leaf material (issue #1234) ─────────────────────────────
        // All three maps are LINEAR data, not authored colour: a tangent
        // normal, a roughness and a thickness. sRGB-decoding any of them
        // would bend the normals and darken the roughness by a gamma
        // nobody could see in the inspector.
        //
        // Keyed on the PATH: a changed path re-opens, an unchanged one does
        // not, and CLEARING the path drops the Ref so the map bitfield goes
        // back to "not authored" instead of leaving the last texture bound.
        const auto loadLeafMap = [this, &renderData](const FString& path, FString& loadedPath,
                                                     Ref<Texture2D>& texture)
        {
            // The PATH is the cache key, and it is recorded even when the
            // load FAILS — same rule as the authored mesh above, for the
            // same reason: a broken path is re-opened and re-logged on
            // every regeneration otherwise. Clearing the path in the
            // inspector drops the Ref, so the map bitfield goes back to
            // "not authored" rather than leaving the last texture bound.
            if (loadedPath == path)
                return;
            loadedPath = path;
            texture = path.IsEmpty() ? Ref<Texture2D>{} : FindLoadedLeafMap(renderData, path);
            if (texture)
                return;
            const std::filesystem::path file =
                path.IsEmpty() ? std::filesystem::path{} : ResolveContentPath(path.ToView());
            texture = file.empty() ? nullptr : Texture2D::Create(file.generic_string(), /*srgb=*/false);

            // Texture2D::Create NEVER RETURNS NULL — a file that will not
            // open still yields a Ref, and IsLoaded() is the only thing
            // that says so. Dropping the Ref here is what makes the failure
            // behave as "no map authored" (the shader uses the layer's
            // constant, because the map bitfield is derived from the
            // HANDLE) instead of sampling whatever the failed texture
            // object contains. Never a silent fallback: a leaf shaded by a
            // normal the author did not write is worse than one shaded by
            // the constant they did.
            if (texture && !texture->IsLoaded())
            {
                OLO_CORE_WARN("FoliageRenderer - leaf map '{}' could not be loaded; the layer shades with its "
                              "authored constant instead of the map.",
                              path.ToView());
                texture = nullptr;
            }
        };
        loadLeafMap(layer.NormalMapPath, renderData.LoadedNormalPath, renderData.LeafNormalTexture);
        loadLeafMap(layer.RoughnessMapPath, renderData.LoadedRoughnessPath, renderData.LeafRoughnessTexture);
        loadLeafMap(layer.ThicknessMapPath, renderData.LoadedThicknessPath, renderData.LeafThicknessTexture);

        // The scalars, sanitised here as well as at both deserializers —
        // the inspector writes straight into the component, so a value
        // typed into the editor never passes through either of those.
        // Every one of these reaches a pow() exponent, a normalize() or a
        // clamp bound in the shared shader evaluation.
        const auto finiteOr = [](f32 v, f32 fallback, f32 lo, f32 hi)
        { return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback; };
        renderData.LeafRoughness = finiteOr(layer.Roughness, 0.8f, 0.02f, 1.0f);
        renderData.LeafNormalStrength = finiteOr(layer.NormalStrength, 1.0f, 0.0f, 4.0f);
        renderData.LeafThickness = finiteOr(layer.Thickness, 0.5f, 0.0f, 1.0f);
        renderData.LeafTransmissionStrength = finiteOr(layer.TransmissionStrength, 0.0f, 0.0f, 8.0f);
        renderData.LeafTransmissionColor =
            glm::vec3(finiteOr(layer.TransmissionColor.x, 0.42f, 0.0f, 1.0f),
                      finiteOr(layer.TransmissionColor.y, 0.62f, 0.0f, 1.0f),
                      finiteOr(layer.TransmissionColor.z, 0.18f, 0.0f, 1.0f));
        renderData.LeafTransmissionDistortion = finiteOr(layer.TransmissionDistortion, 0.35f, 0.0f, 1.0f);
        renderData.LeafTransmissionPower = finiteOr(layer.TransmissionPower, 4.0f, 1.0f, 64.0f);
        renderData.LeafTransmissionWrap = finiteOr(layer.TransmissionWrap, 0.5f, 0.0f, 1.0f);
        renderData.LeafTransmissionAmbient = finiteOr(layer.TransmissionAmbient, 0.35f, 0.0f, 4.0f);
        renderData.SnowBySlope = !layer.FollowsForest;

        // Octahedral impostor LOD (issue #433): store the per-layer params and
        // bake/re-bake the atlas from the layer mesh if needed.
        renderData.UseImpostor = layer.UseImpostor;
        renderData.ImpostorStartDistance = layer.ImpostorStartDistance;
        renderData.ImpostorTransitionBand = layer.ImpostorTransitionBand;
        finishStage(m_RebuildTimings.GeometryMaterialMs);
        UpdateImpostorAtlas(renderData, layer);
        finishStage(m_RebuildTimings.ImpostorMs);

        // Explicit representation metadata, not a flag a consumer has to
        // re-derive. A layer that asked for an authored mesh or an impostor
        // and got neither still draws as a flat card, so its instances are
        // MeshCard — but the VARIANT it authored is unavailable, and that is
        // counted rather than left to the one-off log line.
        const bool impostorRequested = layer.UseImpostor;
        const bool impostorAvailable = impostorRequested && renderData.Impostor.IsValid();

        // Judged against exactly what EnumerateLayerDraws will draw: the
        // mesh only while it has a band to cover, the impostor in place of
        // the flat card when there is one.
        UpdateAlphaCoverage(renderData, layer, meshDrawable && renderData.MeshViewDistance > 0.0f,
                            impostorAvailable);
        finishStage(m_RebuildTimings.AlphaCoverageMs);
        if (impostorAvailable)
        {
            // The renderer's instance from init (#1901), whose pipeline the
            // scene pipeline gate requests before a scene's first frame; a
            // renderer built without one (a tool) creates its own.
            if (!m_ImpostorDepthShader)
                m_ImpostorDepthShader = Renderer3D::GetFoliageImpostorDepthShader();
            if (!m_ImpostorDepthShader)
                m_ImpostorDepthShader = Shader::Create("assets/shaders/Foliage_Impostor_Depth.glsl");
            const f32 radius = FoliageImpostorBoundsRadius(renderData.Impostor.Radius);
            const glm::vec3& center = renderData.Impostor.Center;
            renderData.BoundsProfile.m_HalfExtentXZHeightScaled =
                std::max(renderData.BoundsProfile.m_HalfExtentXZHeightScaled, glm::length(glm::vec2(center.x, center.z)) + radius);
            renderData.BoundsProfile.m_MinY = std::min(renderData.BoundsProfile.m_MinY, center.y - radius);
            renderData.BoundsProfile.m_MaxY = std::max(renderData.BoundsProfile.m_MaxY, center.y + radius);
        }
        // The NEAR field names the representation, because that is what the
        // instance's bounds and its material assignment are derived from:
        // an authored-mesh plant still hands over to a card or an impostor
        // at distance, and reporting it as a card would hide the geometry
        // that actually costs and actually bounds (issue #1233).
        FoliageRepresentation representation = FoliageRepresentation::Unsupported;
        if (meshDrawable)
        {
            representation = FoliageRepresentation::AuthoredMesh;
        }
        else if (impostorAvailable)
        {
            representation = FoliageRepresentation::Impostor;
        }
        else if (renderData.VAO)
        {
            representation = FoliageRepresentation::MeshCard;
        }

        // Either authored variant asked for and not delivered counts, and
        // BuildMeshGeometry / UpdateImpostorAtlas have already said which,
        // loudly, in the log.
        const bool variantUnavailable = (impostorRequested && !impostorAvailable) ||
                                        (meshRequested && !meshDrawable);

        renderData.BoundsProfile.m_WindDisplacement = FoliageWindMaximumDisplacement(layer.WindStrength, renderData.WindWeights);
        // Derived from the AUTHORED response, not from whatever the field
        // happens to hold this frame: the profile is hashed into every
        // instance's identity, so a bound that moved with a passing actor
        // would retire and re-issue the whole layer's ids as it walked past.
        renderData.BoundsProfile.m_InteractionDisplacement =
            FoliageInteractionMaximumDisplacement(renderData.InteractionResponse);

        // Coverage-preserving density GROWS the surviving plants (issue
        // #1237), and a plant is culled by its bound. Uncompensated, the
        // bound describes the authored size while the vertex stages draw up
        // to MaxScale times it, so a grown plant is rejected by a box
        // smaller than the plant and pops in at the edge of the frustum.
        //
        // Inflated by the CAP rather than by the distance-dependent factor,
        // for two reasons that both matter more than the tightness lost: a
        // bound has to be CONSERVATIVE, and it is hashed into every
        // instance's identity — a bound that moved with the camera would
        // retire and re-issue the whole layer's ids every frame, exactly
        // the trap the interaction displacement above documents.
        //
        // Applied here, after every other term, so the registry, the CPU
        // per-layer AABB and the GPU cull's oloFoliageInstanceBounds all
        // read the same inflated profile with no shader change at all.
        if (renderData.Lod.Enabled)
        {
            renderData.BoundsProfile = WithFoliageDensityGrowth(renderData.BoundsProfile, renderData.Lod.MaxScale);
        }

        return { renderData.BoundsProfile, representation, variantUnavailable };
    }

    void FoliageRenderer::RetireRebuildRecords(TArray<FRebuildLoadRecord> records)
    {
        if (records.IsEmpty())
            return;
        // These records contain CPU snapshots/results only. Destruction of the
        // registry's node maps must not become a publication/cancellation stall.
        (void)Tasks::Launch("RetireFoliageGeneration", [records = std::move(records)]() {}, Tasks::ETaskPriority::BackgroundNormal);
    }

    void FoliageRenderer::CancelRebuild()
    {
        if (!m_Rebuild)
            return;
        auto old = std::move(*m_Rebuild);
        m_Rebuild.reset();
        old.Input->Cancelled.store(true, std::memory_order_relaxed);
        TArray<FRebuildLoadRecord> dropped;
        const auto cancelled = m_RebuildLoads.Cancel(old.Serial, dropped);
        if (!old.Launched || cancelled == EAssetLoadCancelResult::CancelledBeforeStart)
            old.Input->IdentityCopied.store(true, std::memory_order_release);
        else if (!old.Input->IdentityCopied.load(std::memory_order_acquire))
            m_CancelledIdentityReaders.Add(old.Input);
        RetireRebuildRecords(std::move(dropped));
        // Release GPU aliases and atlas claims here, on the owner thread.
        old.Staged.Reset();
        if (LowLevelTasks::FScheduler::Get().GetNumWorkers() > 0)
            (void)Tasks::Launch("RetireFoliageGenerationInput", [input = std::move(old.Input), ready = std::move(old.Ready)]() {}, Tasks::ETaskPriority::BackgroundNormal);
    }

    void FoliageRenderer::ShutdownRebuilds()
    {
        CancelRebuild();
        m_RebuildLoads.CancelUnstarted();
        TArray<Tasks::TTask<Ref<FFoliageGenerationPayload>>> tasks;
        m_RebuildLoads.CollectTasks(tasks);
        for (auto& task : tasks)
            task.Wait();
        TArray<FRebuildLoadRecord> dropped;
        m_RebuildLoads.Clear(dropped);
        RetireRebuildRecords(std::move(dropped));
    }

    void FoliageRenderer::FenceIdentityReaders()
    {
        for (const auto& input : m_CancelledIdentityReaders)
            while (!input->IdentityCopied.load(std::memory_order_acquire))
                std::this_thread::yield();
        m_CancelledIdentityReaders.Empty();
    }

    u64 FoliageRenderer::GetRebuildStagingCpuBytes() const
    {
        if (!m_Rebuild)
            return 0;
        const auto& input = *m_Rebuild->Input;
        u64 bytes = input.Heights.GetAllocatedSize() + input.Layers.GetAllocatedSize() + input.Specs.GetAllocatedSize();
        bytes += input.ForestRows.GetAllocatedSize() + input.Masks.Clearings.GetAllocatedSize();
        for (const auto& rows : input.ForestRows)
            bytes += rows.GetAllocatedSize();
        for (const auto& plane : input.Masks.Planes)
            bytes += plane.GetAllocatedSize();
        if (m_Rebuild->Ready)
            bytes += m_Rebuild->Ready->GetCpuBytes();
        bytes += m_Rebuild->Staged->m_Table.GetStagingBytes();
        return bytes;
    }

    FoliageRenderer::TerrainSource::TerrainSource(const TerrainData& terrain, const TerrainMaterial* material, glm::vec3 dimensions,
                                                  u64 exclusionRevision)
        : TerrainId(terrain.GetRuntimeId()), Material(material), Dimensions(dimensions), HeightRevision(terrain.GetHeightRevision()),
          ClearingRevision(terrain.GetClearingRevision()), SplatmapRevision(material ? material->GetSplatmapRevision() : 0u),
          ExclusionRevision(exclusionRevision), Forest(terrain.GetRecipe() ? terrain.GetRecipe()->Forest : std::nullopt)
    {
    }

    bool FoliageRenderer::TerrainSource::operator==(const TerrainSource& other) const
    {
        return TerrainId == other.TerrainId && Material == other.Material && Math::BitwiseEqual(Dimensions, other.Dimensions) &&
               HeightRevision == other.HeightRevision && ClearingRevision == other.ClearingRevision &&
               SplatmapRevision == other.SplatmapRevision && ExclusionRevision == other.ExclusionRevision && Forest == other.Forest;
    }

    void FoliageRenderer::SetExclusion(u32 channel, TArray<u8> weights)
    {
        if (channel >= 8 || (m_ExclusionWeights.IsEmpty() && weights.IsEmpty()))
            return;
        m_ExclusionChannel = channel;
        m_ExclusionWeights = std::move(weights);
        ++m_ExclusionRevision; // invalidate even a pending worker snapshot or retry backoff
    }

    bool FoliageRenderer::HasTerrainSourceChanges(const TerrainData& terrainData, const TerrainMaterial* material,
                                                  f32 worldSizeX, f32 worldSizeZ, f32 heightScale) const
    {
        return m_RequestedSource != TerrainSource(terrainData, material, { worldSizeX, worldSizeZ, heightScale }, m_ExclusionRevision);
    }

    void FoliageRenderer::RecordTerrainSources(const TerrainData& terrainData, const TerrainMaterial* material,
                                               f32 worldSizeX, f32 worldSizeZ, f32 heightScale)
    {
        m_RequestedSource = TerrainSource(terrainData, material, { worldSizeX, worldSizeZ, heightScale }, m_ExclusionRevision);
    }

    bool FoliageRenderer::DrawsCardFallback(const LayerRenderData& live, const FoliageLayer& layer)
    {
        if (!live.QuadVBO || layer.MeshPath.IsEmpty())
            return false;
        // A loaded mesh with no hand-over band (MeshViewDistance 0) never draws
        // itself; without an impostor the layer draws its card albedo.
        if (layer.UseAuthoredMesh)
            return live.MeshRequested && live.MeshGeometryPath == layer.MeshPath &&
                   (live.MeshParts.IsEmpty() || live.MeshViewDistance <= 0.0f) && !live.Impostor.IsValid();
        return layer.UseImpostor && !live.MeshRequested && !live.Impostor.IsValid() &&
               live.ImpostorAttemptedMeshPath == layer.MeshPath;
    }

    namespace
    {
        // Rebuilds or resyncs refused (each with its 60-frame backoff) because a
        // canopy texture readback failed, before one publishes white instead.
        constexpr u32 kCanopyReadbackRefusals = 5;
        // A CanopySyncedRevision no layer's ResidentTextureRevision ever holds
        // (revisions count up from 1, and an unrevisioned layer holds 0).
        constexpr u64 kUnsyncedCanopyRevision = std::numeric_limits<u64>::max();

        // The layer's atlas was baked from exactly its current inputs.
        bool IsImpostorUpToDate(const FoliageLayerRenderData& live, const FoliageLayer& layer)
        {
            return layer.UseImpostor && !layer.MeshPath.IsEmpty() && live.Impostor.IsValid() &&
                   live.ImpostorBakedMeshPath == layer.MeshPath &&
                   live.ImpostorBakedFrames == layer.ImpostorFramesPerAxis &&
                   live.ImpostorBakedResolution == layer.ImpostorAtlasResolution &&
                   live.ImpostorBakedHemi == layer.ImpostorHemiOctahedral &&
                   live.ImpostorBakedAlbedoPath == layer.AlbedoPath &&
                   Math::BitwiseEqual(live.ImpostorBakedBaseColor, layer.BaseColor) &&
                   Math::BitwiseEqual(live.ImpostorBakedAlphaCutoff, layer.AlphaCutoff);
        }

        // The texture mean of a layer's baked atlas: the mean its bake recorded from
        // the textures it drew. Only a streamed upload whose parts fell back to the
        // card albedo records none, and that atlas carries the card's colour.
        // With outReadbackFailed, a failed card readback sets it instead of yielding white.
        // An atlas whose mean is still pending was not baked from the card: that
        // counts as a failed readback too.
        // Every input is the atlas's own (its card path and cutoff): a stale atlas
        // that is still drawn (a deferred streamed re-bake) keeps the colour it was
        // baked with. For an up-to-date atlas they are the layer's. The atlas's
        // baked tint is the caller's (CanopyLayerTextureSource::OverrideTint).
        glm::vec4 BakedAtlasCanopyMean(const FoliageLayerRenderData& live, const FoliageLayer& layer,
                                       bool* outReadbackFailed = nullptr)
        {
            if (live.HasImpostorCanopyMean)
                return live.ImpostorCanopyMean;
            if (outReadbackFailed && live.ImpostorCanopyMeanRetriesLeft > 0)
            {
                // The pending measurement is this atlas's mean, and the caller waits
                // for it: reading a card (from disk, too) here would be discarded.
                *outReadbackFailed = true;
                return glm::vec4(1.0f);
            }
            const f32 cutoff = live.ImpostorBakedAlphaCutoff;
            if (live.LoadedAlbedoPath != live.ImpostorBakedAlbedoPath)
            {
                FoliageLayer baked = layer;
                baked.AlbedoPath = live.ImpostorBakedAlbedoPath;
                baked.AlphaCutoff = cutoff;
                return ForestCanopy::ResolveCardAlbedoMean(baked);
            }
            if (!live.AlbedoTexture)
                return glm::vec4(1.0f);
            if (!outReadbackFailed)
                return ForestCanopy::ComputeTextureMeanFromResident(*live.AlbedoTexture, cutoff);
            if (const auto mean = ForestCanopy::TryComputeTextureMeanFromResident(*live.AlbedoTexture, cutoff))
                return *mean;
            *outReadbackFailed = true;
            return glm::vec4(1.0f);
        }

        // A streamed re-bake waits (UpdateImpostorAtlas) while a part's albedo
        // still has the old cutoff. Staging moves RGBA8 and compressed parts to
        // the new cutoff itself; any other part waits for UpdateStreamingAlphaCutoffs.
        bool StreamedRebakeDeferred(const FoliageLayerRenderData& live, const FoliageLayer& layer)
        {
            const f32 cutoff = AlphaCoverageMips::SanitizeCutoff(layer.AlphaCutoff);
            return std::ranges::any_of(live.MeshParts, [cutoff](const auto& part)
                                       {
                                           if (!part.Albedo || Math::BitwiseEqual(part.Albedo->GetAlphaCoverageCutoff(), cutoff))
                                               return false;
                                           const auto format = part.Albedo->GetSpecification().Format;
                                           return format != ImageFormat::RGBA8 && !IsCompressedFormat(format); });
        }

        // An enabled layer whose source is an atlas with a still-pending mean waits
        // for that measurement, which its own retries bound. The shared refusal
        // limit must not publish the card in its place: once published, nothing would
        // measure the atlas again until the next rebuild. A layer whose card or mesh
        // readback failed beside a pending atlas it does not draw spends that limit.
        template<typename LayerSyncs>
        bool AwaitsPendingAtlasMean(const LayerSyncs& syncs)
        {
            return std::ranges::any_of(syncs, [](const auto& sync)
                                       { return sync.AwaitsAtlasMean; });
        }
    } // namespace

    std::optional<glm::vec4> FoliageRenderer::ResidentMeshPartsCanopyMean(const TArray<FoliageLayerDrawPart>& parts,
                                                                          f32 alphaCutoff, bool* outReadbackFailed)
    {
        if (outReadbackFailed)
            *outReadbackFailed = false;
        bool hasUntexturedPart = false;
        bool hasAnyTexturedPart = false;
        for (const bool checkBark : { false, true })
        {
            for (const auto& part : parts)
            {
                if (!part.Albedo)
                {
                    hasUntexturedPart = true;
                    continue;
                }
                hasAnyTexturedPart = true;
                if (part.IsBark != checkBark)
                    continue;
                if (!outReadbackFailed)
                {
                    const glm::vec4 mean = ForestCanopy::ComputeTextureMeanFromResident(*part.Albedo, alphaCutoff, part.GetSurface());
                    if (mean.a >= 0.5f)
                        return mean;
                    continue;
                }
                const auto mean = ForestCanopy::TryComputeTextureMeanFromResident(*part.Albedo, alphaCutoff, part.GetSurface());
                if (!mean)
                {
                    *outReadbackFailed = true;
                    return std::nullopt;
                }
                if (mean->a >= 0.5f)
                    return *mean;
            }
        }
        if (!hasAnyTexturedPart || hasUntexturedPart)
            return std::nullopt;
        return glm::vec4(0.0f);
    }

    std::optional<glm::vec4> FoliageRenderer::MeasureAtlasCanopyMean(const TArray<FoliageLayerDrawPart>& parts,
                                                                     const Texture2D* card, f32 alphaCutoff)
    {
        bool readbackFailed = false;
        if (const auto meshMean = ResidentMeshPartsCanopyMean(parts, alphaCutoff, &readbackFailed))
            return *meshMean;
        if (readbackFailed)
            return std::nullopt;
        if (!card)
            return glm::vec4(1.0f);
        return ForestCanopy::TryComputeTextureMeanFromResident(*card, alphaCutoff);
    }

    void FoliageRenderer::ResetImpostorCanopyMean(LayerRenderData& data)
    {
        data.HasImpostorCanopyMean = false;
        data.ImpostorCanopyMeanRetriesLeft = 0;
        data.PendingImpostorMeanParts.Reset();
        data.PendingImpostorMeanCard.Reset();
    }

    void FoliageRenderer::SettleImpostorCanopyMean(LayerRenderData& data)
    {
        if (data.ImpostorCanopyMeanRetriesLeft == 0)
            return;
        if (data.Impostor.IsValid())
        {
            if (const auto mean = MeasureAtlasCanopyMean(data.PendingImpostorMeanParts, data.PendingImpostorMeanCard.Raw(),
                                                         data.ImpostorBakedAlphaCutoff))
            {
                ResetImpostorCanopyMean(data);
                data.ImpostorCanopyMean = *mean;
                data.HasImpostorCanopyMean = true;
                data.ResidentTextureRevision = NextFoliageTextureRevision();
                if (!m_Canopy.IsEmpty())
                    m_CanopyNeedsResync = true;
                return;
            }
            OLO_CORE_ERROR("FoliageRenderer: the texture readback for an impostor atlas's canopy mean (mesh '{}') "
                           "failed before its textures were released; the canopy uses the card colour for that atlas",
                           data.ImpostorBakedMeshPath.ToView());
        }
        ResetImpostorCanopyMean(data);
    }

    bool FoliageRenderer::MeasurePendingImpostorCanopyMeans(bool consumeRetry)
    {
        bool measuredAll = true;
        for (auto& data : m_Layers)
        {
            if (data.ImpostorCanopyMeanRetriesLeft == 0)
                continue;
            if (!data.Impostor.IsValid())
            {
                ResetImpostorCanopyMean(data);
                continue;
            }
            if (const auto mean = MeasureAtlasCanopyMean(data.PendingImpostorMeanParts, data.PendingImpostorMeanCard.Raw(),
                                                         data.ImpostorBakedAlphaCutoff))
            {
                ResetImpostorCanopyMean(data);
                data.ImpostorCanopyMean = *mean;
                data.HasImpostorCanopyMean = true;
                // Whatever the canopy published meanwhile was not this mean. A new
                // revision makes a streamed layer re-choose its source (an evicted
                // mesh then publishes the atlas); other layers resync from what they draw.
                data.ResidentTextureRevision = NextFoliageTextureRevision();
                if (!m_Canopy.IsEmpty())
                    m_CanopyNeedsResync = true;
                continue;
            }
            if (!consumeRetry)
            {
                measuredAll = false;
                continue;
            }
            if (--data.ImpostorCanopyMeanRetriesLeft == 0)
            {
                OLO_CORE_ERROR("FoliageRenderer: the texture readback for an impostor atlas's canopy mean (mesh '{}') "
                               "failed on every retry; the canopy uses the card colour for that atlas",
                               data.ImpostorBakedMeshPath.ToView());
                ResetImpostorCanopyMean(data);
                continue;
            }
            measuredAll = false;
        }
        return measuredAll;
    }

    bool FoliageRenderer::BuildCanopyLayerTextureSources(const TArray<FoliageLayer>& layers,
                                                         TArray<CanopyLayerTextureSource>& outSources,
                                                         TArray<CanopyLayerSync>& outSyncs,
                                                         bool stagingFollows) const
    {
        // Every resident readback below reports failure here rather than yielding
        // white, which the canopy would cache and keep as the layer's colour.
        bool readbackFailed = false;
        // Set only when the chosen source is an atlas whose own mean is pending.
        bool awaitsAtlasMean = false;
        auto residentTextureMean = [&readbackFailed](const Texture2D& texture, f32 alphaCutoff) -> glm::vec4
        {
            if (const auto mean = ForestCanopy::TryComputeTextureMeanFromResident(texture, alphaCutoff))
                return *mean;
            readbackFailed = true;
            return glm::vec4(1.0f);
        };
        // Keep canopy and resident GPU draw textures on the exact same published
        // representation and texture revision:
        //  - Resident mesh parts (eager or streamed) never re-read the mesh OBJ/PNG
        //    from disk on interior clearings, AlphaCutoff edits, or card-albedo edits.
        //  - Pinned impostors retained across streaming mesh eviction (or on impostor-
        //    only layers) retain their baked texture revision instead of drifting to disk.
        //  - Unadmitted streamed meshes use the pinned card albedo rather than decoding
        //    optional mesh textures before RepresentationStreaming admits them.
        //  - A failed mesh load or impostor bake publishes the card mean, and a cached
        //    mean is retained only when it already is that card mean (the first bake
        //    runs after this choice; PublishRebuild requests the correcting resync).
        const auto isImpostorUpToDate = IsImpostorUpToDate;
        // PrepareLayerRenderData's sanitisation: a finite MeshViewDistance <= 0
        // gives a loaded mesh no band to draw in.
        auto meshBandHidden = [](const FoliageLayer& layer) -> bool
        {
            return std::isfinite(layer.MeshViewDistance) && layer.MeshViewDistance <= 0.0f;
        };
        auto resolveResidentCard = [&](const LayerRenderData& live, const FoliageLayer& layer) -> glm::vec4
        {
            if (live.AlbedoTexture)
                return residentTextureMean(*live.AlbedoTexture, layer.AlphaCutoff);
            return glm::vec4(1.0f);
        };
        auto resolveFromResidentMesh = [&](const LayerRenderData& live, const FoliageLayer& layer, bool sameAlbedo) -> glm::vec4
        {
            bool partFailed = false;
            if (const auto mean = ResidentMeshPartsCanopyMean(live.MeshParts, layer.AlphaCutoff, &partFailed))
                return *mean;
            if (partFailed)
            {
                readbackFailed = true;
                return glm::vec4(1.0f);
            }
            return sameAlbedo ? resolveResidentCard(live, layer) : ForestCanopy::ResolveCardAlbedoMean(layer);
        };
        // The layer draws its card in place of a failed mesh or impostor.
        // RetainCached keeps only a mean the canopy still holds: without one,
        // ForestCanopy resolves the layer's mesh from disk.
        auto useCardFallback = [&](const LayerRenderData& live, const FoliageLayer& layer, i32 index, bool active,
                                   CanopyLayerTextureSource& source, CanopyLayerSync& sync)
        {
            const bool sameAlbedo = (live.LoadedAlbedoPath == layer.AlbedoPath);
            const bool sameCutoff = Math::BitwiseEqual(live.AlphaCutoff, layer.AlphaCutoff);
            const bool cachedCard = live.CanopyUsesCardFallback && m_Canopy.HasCachedTextureMean(index);
            if (!active)
            {
                if (sameAlbedo && cachedCard)
                {
                    source.Mode = CanopyTextureSourceMode::RetainCached;
                    sync.CardFallback = true;
                }
                return;
            }
            sync.CardFallback = true;
            if (sameAlbedo && sameCutoff && cachedCard)
            {
                source.Mode = CanopyTextureSourceMode::RetainCached;
            }
            else if (sameAlbedo)
            {
                source.Mode = CanopyTextureSourceMode::UseOverride;
                source.OverrideMean = resolveResidentCard(live, layer);
            }
            else
            {
                source.Mode = CanopyTextureSourceMode::UseOverride;
                source.OverrideMean = ForestCanopy::ResolveCardAlbedoMean(layer);
            }
        };

        // The layer draws only a baked atlas (up to date, or a streamed one whose
        // cutoff re-bake is deferred): publish that atlas's mean,
        // never a cached one (a card mean from a bake that had failed, or a mesh mean
        // from before an edit) nor the PNG on disk.
        // RequestCanopyResyncForDrawnRepresentations compares against the same mean.
        // A disabled layer reads nothing: Prepare ignores its source, and a pending
        // atlas mean must not refuse an edit that does not draw that atlas.
        auto bakedAtlasMean = [&](const LayerRenderData& live, const FoliageLayer& layer) -> glm::vec4
        {
            if (!live.HasImpostorCanopyMean && live.ImpostorCanopyMeanRetriesLeft > 0)
                awaitsAtlasMean = true;
            return BakedAtlasCanopyMean(live, layer, &readbackFailed);
        };
        auto useBakedImpostor = [&](const LayerRenderData& live, const FoliageLayer& layer, bool active,
                                    CanopyLayerTextureSource& source)
        {
            if (!active)
                return;
            source.Mode = CanopyTextureSourceMode::UseOverride;
            source.OverrideMean = bakedAtlasMean(live, layer);
        };

        // RetainCached without a cached mean (after ClearInstances, or a layer the
        // canopy never prepared) would make Prepare decode the layer from disk while
        // the trees keep their resident textures. Derive the mean from what the
        // layer draws instead; std::nullopt leaves the disk read for a representation
        // that has nothing resident to read.
        auto retainedRepresentationMean = [&](const LayerRenderData& live, const FoliageLayer& layer,
                                              const CanopyLayerSync& sync) -> std::optional<glm::vec4>
        {
            const bool sameAlbedo = (live.LoadedAlbedoPath == layer.AlbedoPath);
            const bool sameCutoff = Math::BitwiseEqual(live.AlphaCutoff, layer.AlphaCutoff);
            const bool card = sync.CardFallback || layer.MeshPath.IsEmpty() ||
                              (!layer.UseAuthoredMesh && !layer.UseImpostor);
            if (!card && layer.UseAuthoredMesh && live.MeshRequested && live.MeshGeometryPath == layer.MeshPath &&
                !live.MeshParts.IsEmpty() && !meshBandHidden(layer))
            {
                const bool allPartsTextured = std::ranges::all_of(live.MeshParts, [](const auto& part)
                                                                  { return static_cast<bool>(part.Albedo); });
                if (sameCutoff && live.HasResidentCanopyMean && allPartsTextured)
                    return live.ResidentCanopyMean;
                return resolveFromResidentMesh(live, layer, sameAlbedo);
            }
            // The recorded means describe only a streamed mesh layer: its evicted
            // mesh or its pinned impostor. With neither recorded, an unadmitted mesh
            // draws its card, and an impostor baked at upload without a decoded mean
            // was baked from the card albedo (an untextured part).
            if (!card && m_StreamingEnabled && layer.UseAuthoredMesh)
            {
                if (live.HasResidentCanopyMean)
                    return live.ResidentCanopyMean;
                if (live.HasImpostorCanopyMean)
                    return live.ImpostorCanopyMean;
                return sameAlbedo ? resolveResidentCard(live, layer) : ForestCanopy::ResolveCardAlbedoMean(layer);
            }
            // An impostor-only layer, or an eager layer whose mesh failed or has no
            // band, draws an atlas that outlives its model.
            if (!card && isImpostorUpToDate(live, layer))
                return bakedAtlasMean(live, layer);
            if (card)
                return sameAlbedo ? resolveResidentCard(live, layer) : ForestCanopy::ResolveCardAlbedoMean(layer);
            return std::nullopt;
        };

        outSources.Empty();
        outSyncs.Empty();
        outSources.Reserve(layers.Num());
        outSyncs.Reserve(layers.Num());
        bool anyReadbackFailed = false;
        for (i32 i = 0; i < layers.Num(); ++i)
        {
            CanopyLayerTextureSource source{};
            CanopyLayerSync sync{};
            readbackFailed = false;
            awaitsAtlasMean = false;
            const auto& layer = layers[i];
            const bool hasLive = i < m_Layers.Num();
            const u64 liveRevision = hasLive ? m_Layers[i].ResidentTextureRevision : 0u;
            u64 targetSyncedRevision = liveRevision;

            const bool active = layer.Enabled && layer.Density > 0.0f;
            const bool meshRequested = layer.UseAuthoredMesh && !layer.MeshPath.IsEmpty();
            const bool impostorOnly = !meshRequested && layer.UseImpostor && !layer.MeshPath.IsEmpty();

            if (m_StreamingEnabled && meshRequested)
            {
                const bool hasResidentMesh = hasLive && m_Layers[i].QuadVBO && m_Layers[i].MeshRequested &&
                                             m_Layers[i].MeshGeometryPath == layer.MeshPath &&
                                             !m_Layers[i].MeshParts.IsEmpty();
                if (hasResidentMesh && meshBandHidden(layer))
                {
                    // A resident mesh with no band never draws itself: the layer draws
                    // its atlas, or else its card. Unlike the eager branch below, the
                    // atlas can be stale yet drawn: UpdateImpostorAtlas defers the
                    // re-bake of a cutoff edit until the streamed mip update fits its
                    // budget, so the canopy follows that atlas until its replacement
                    // publishes. Staging re-bakes or frees any other stale atlas, and
                    // publication resyncs from what it left.
                    const auto& live = m_Layers[i];
                    const bool upToDate = isImpostorUpToDate(live, layer);
                    // A stale atlas whose re-bake is not deferred is replaced by this
                    // rebuild: its own pending mean must not hold the replacement up.
                    // The card stands in, and publication resyncs from the new atlas.
                    // A resync stages and re-bakes nothing: the stale atlas stays drawn
                    // until a rebuild or RefreshStreamingRepresentations replaces it.
                    const bool replacedWhilePending = stagingFollows && !upToDate && !live.HasImpostorCanopyMean &&
                                                      live.ImpostorCanopyMeanRetriesLeft > 0 &&
                                                      !StreamedRebakeDeferred(live, layer);
                    if (layer.UseImpostor && live.Impostor.IsValid() && !replacedWhilePending)
                    {
                        useBakedImpostor(live, layer, active, source);
                        if (!upToDate)
                        {
                            // Staging may re-bake a stale atlas after this choice, and an
                            // eviction keeps the revision when the new atlas's mean equals
                            // the mesh's. Sync no revision, so the evicted layer re-chooses
                            // from the atlas staging left instead of retaining this mean.
                            targetSyncedRevision = kUnsyncedCanopyRevision;
                            // The drawn atlas keeps the tint it was baked with.
                            if (active && !Math::BitwiseEqual(live.ImpostorBakedBaseColor, layer.BaseColor))
                            {
                                source.UseOverrideTint = true;
                                source.OverrideTint = live.ImpostorBakedBaseColor;
                                sync.BakedTint = true;
                            }
                        }
                    }
                    else
                        useCardFallback(live, layer, i, active, source, sync);
                }
                else if (hasResidentMesh)
                {
                    const auto& live = m_Layers[i];
                    const bool sameAlbedo = (live.LoadedAlbedoPath == layer.AlbedoPath);
                    const bool sameCutoff = Math::BitwiseEqual(live.AlphaCutoff, layer.AlphaCutoff);
                    const bool allPartsTextured = std::ranges::all_of(live.MeshParts, [](const auto& part)
                                                                      { return static_cast<bool>(part.Albedo); });
                    // A synced revision is the mesh's mean only if the published layer drew
                    // its mesh: with no band it published its atlas's or card's mean.
                    const bool revisionSynced = (live.CanopySyncedRevision == live.ResidentTextureRevision) &&
                                                !live.CanopyUsesCardFallback && live.MeshViewDistance > 0.0f;
                    if (!active)
                    {
                        if (revisionSynced && (sameAlbedo || allPartsTextured))
                            source.Mode = CanopyTextureSourceMode::RetainCached;
                        else
                            targetSyncedRevision = live.CanopySyncedRevision;
                    }
                    else if (revisionSynced && sameCutoff && (sameAlbedo || allPartsTextured))
                    {
                        source.Mode = CanopyTextureSourceMode::RetainCached;
                    }
                    else if (sameCutoff && live.HasResidentCanopyMean && allPartsTextured)
                    {
                        // Reuse the CPU-computed mean from the admitted streaming payload
                        // instead of performing a synchronous GPU readback.
                        source.Mode = CanopyTextureSourceMode::UseOverride;
                        source.OverrideMean = live.ResidentCanopyMean;
                    }
                    else
                    {
                        source.Mode = CanopyTextureSourceMode::UseOverride;
                        source.OverrideMean = resolveFromResidentMesh(live, layer, sameAlbedo);
                    }
                }
                else if (hasLive && m_Layers[i].QuadVBO && isImpostorUpToDate(m_Layers[i], layer))
                {
                    const auto& live = m_Layers[i];
                    // A card mean (published while a hidden mesh band drew no current
                    // atlas) is not this atlas's, whatever the revision says.
                    const bool revisionSynced = (live.CanopySyncedRevision == live.ResidentTextureRevision) &&
                                                !live.CanopyUsesCardFallback;
                    if (active && live.ImpostorCanopyMeanRetriesLeft > 0)
                    {
                        // The atlas's own mean is still unmeasured: whatever the canopy
                        // holds is not it. useBakedImpostor reports it pending, and the
                        // caller waits for the measurement.
                        useBakedImpostor(live, layer, active, source);
                    }
                    else if (revisionSynced)
                    {
                        source.Mode = CanopyTextureSourceMode::RetainCached;
                    }
                    else if (!active)
                    {
                        targetSyncedRevision = live.CanopySyncedRevision;
                    }
                    else if (live.HasImpostorCanopyMean)
                    {
                        // The drawn atlas recorded its own mean; an evicted mesh's
                        // resident mean can be older than the atlas (a MeshPath edit).
                        useBakedImpostor(live, layer, active, source);
                    }
                    else if (live.HasResidentCanopyMean)
                    {
                        source.Mode = CanopyTextureSourceMode::UseOverride;
                        source.OverrideMean = live.ResidentCanopyMean;
                    }
                    else
                    {
                        // A new revision with no resident mean: the atlas was baked
                        // from the card, and the cached mean may be an evicted mesh's.
                        useBakedImpostor(live, layer, active, source);
                    }
                }
                else
                {
                    // Optional mesh detail is not admitted and no pinned impostor is retained:
                    // the layer publishes its pinned card. Never decode the unadmitted mesh
                    // texture from disk before RepresentationStreaming admits it.
                    const bool sameAlbedo = hasLive && m_Layers[i].QuadVBO &&
                                            (m_Layers[i].LoadedAlbedoPath == layer.AlbedoPath);
                    const bool sameCutoff = hasLive && Math::BitwiseEqual(m_Layers[i].AlphaCutoff, layer.AlphaCutoff);
                    const bool revisionSynced = hasLive &&
                                                (m_Layers[i].CanopySyncedRevision == m_Layers[i].ResidentTextureRevision) &&
                                                !m_Layers[i].HasResidentCanopyMean && !m_Layers[i].Impostor.IsValid();
                    // Marked as the card mean, so a later switch to eager loading that
                    // publishes the mesh resyncs instead of retaining it.
                    if (!active)
                    {
                        if (sameAlbedo && revisionSynced)
                        {
                            source.Mode = CanopyTextureSourceMode::RetainCached;
                            sync.CardFallback = m_Layers[i].CanopyUsesCardFallback;
                        }
                        else if (hasLive)
                        {
                            targetSyncedRevision = m_Layers[i].CanopySyncedRevision;
                        }
                    }
                    else if (sameAlbedo && sameCutoff && revisionSynced)
                    {
                        source.Mode = CanopyTextureSourceMode::RetainCached;
                        sync.CardFallback = m_Layers[i].CanopyUsesCardFallback;
                    }
                    else if (sameAlbedo)
                    {
                        source.Mode = CanopyTextureSourceMode::UseOverride;
                        source.OverrideMean = resolveResidentCard(m_Layers[i], layer);
                        sync.CardFallback = true;
                    }
                    else
                    {
                        source.Mode = CanopyTextureSourceMode::UseOverride;
                        source.OverrideMean = ForestCanopy::ResolveCardAlbedoMean(layer);
                        sync.CardFallback = true;
                    }
                }
            }
            else if (meshRequested)
            {
                if (hasLive && m_Layers[i].QuadVBO && m_Layers[i].MeshRequested &&
                    m_Layers[i].MeshGeometryPath == layer.MeshPath)
                {
                    const auto& live = m_Layers[i];
                    const bool sameAlbedo = (live.LoadedAlbedoPath == layer.AlbedoPath);
                    const bool sameCutoff = Math::BitwiseEqual(live.AlphaCutoff, layer.AlphaCutoff);
                    const bool impostorUpToDate = isImpostorUpToDate(live, layer);
                    if (!live.MeshParts.IsEmpty() && !meshBandHidden(layer))
                    {
                        const bool allPartsTextured = std::ranges::all_of(live.MeshParts, [](const auto& part)
                                                                          { return static_cast<bool>(part.Albedo); });
                        // A cached mean is the mesh's only if the published layer drew its
                        // mesh: with no band it published its atlas's or card's mean.
                        const bool cachedIsMesh = !live.CanopyUsesCardFallback && live.MeshViewDistance > 0.0f;
                        if (!active)
                        {
                            if ((sameAlbedo || allPartsTextured) && cachedIsMesh)
                                source.Mode = CanopyTextureSourceMode::RetainCached;
                        }
                        else if (sameCutoff && (sameAlbedo || allPartsTextured) && cachedIsMesh)
                        {
                            source.Mode = CanopyTextureSourceMode::RetainCached;
                        }
                        else
                        {
                            source.Mode = CanopyTextureSourceMode::UseOverride;
                            source.OverrideMean = resolveFromResidentMesh(live, layer, sameAlbedo);
                        }
                    }
                    else
                    {
                        // The eager mesh load failed for this exact MeshPath, or the loaded mesh
                        // has no band to draw in. The layer draws its baked impostor, or else its card.
                        if (impostorUpToDate)
                        {
                            useBakedImpostor(live, layer, active, source);
                        }
                        else
                        {
                            useCardFallback(live, layer, i, active, source, sync);
                        }
                    }
                }
            }
            else if (impostorOnly)
            {
                // A layer that drew its mesh keeps its atlas when it turns impostor-only.
                if (hasLive && m_Layers[i].QuadVBO)
                {
                    const auto& live = m_Layers[i];
                    if (isImpostorUpToDate(live, layer))
                    {
                        useBakedImpostor(live, layer, active, source);
                    }
                    else if (!live.MeshRequested && !live.Impostor.IsValid() &&
                             live.ImpostorAttemptedMeshPath == layer.MeshPath)
                    {
                        // Impostor bake previously failed or was refused for this exact MeshPath;
                        // the layer draws its card rather than the mesh.
                        useCardFallback(live, layer, i, active, source, sync);
                    }
                }
            }
            else
            {
                if (hasLive && m_Layers[i].QuadVBO && !m_Layers[i].MeshRequested && !m_Layers[i].UseImpostor &&
                    m_Layers[i].LoadedAlbedoPath == layer.AlbedoPath)
                {
                    const auto& live = m_Layers[i];
                    const bool sameCutoff = Math::BitwiseEqual(live.AlphaCutoff, layer.AlphaCutoff);
                    if (!active || sameCutoff)
                    {
                        source.Mode = CanopyTextureSourceMode::RetainCached;
                    }
                    else
                    {
                        source.Mode = CanopyTextureSourceMode::UseOverride;
                        source.OverrideMean = resolveResidentCard(live, layer);
                    }
                }
            }
            if (active && hasLive && m_Layers[i].QuadVBO && source.Mode == CanopyTextureSourceMode::RetainCached &&
                !m_Canopy.HasCachedTextureMean(i))
            {
                if (const auto mean = retainedRepresentationMean(m_Layers[i], layer, sync))
                {
                    source.Mode = CanopyTextureSourceMode::UseOverride;
                    source.OverrideMean = *mean;
                }
            }
            sync.Revision = targetSyncedRevision;
            sync.ReadbackFailed = readbackFailed;
            sync.AwaitsAtlasMean = awaitsAtlasMean;
            anyReadbackFailed = anyReadbackFailed || readbackFailed;
            outSyncs.Add(sync);
            outSources.Add(source);
        }
        if (anyReadbackFailed)
            OLO_CORE_WARN("FoliageRenderer: a resident texture readback for the forest canopy failed; "
                          "the canopy is not updated and retries after its backoff");
        return !anyReadbackFailed;
    }

    void FoliageRenderer::ForgetFailedReadbackMeans(ForestCanopy& canopy, const TArray<CanopyLayerSync>& layerSyncs)
    {
        for (i32 index = 0; index < layerSyncs.Num(); ++index)
        {
            if (layerSyncs[index].ReadbackFailed)
                canopy.ForgetCachedTextureMean(index);
        }
    }

    bool FoliageRenderer::AcceptCanopyReadbackFailure()
    {
        if (++m_CanopyReadbackRefusals <= kCanopyReadbackRefusals)
            return false;
        OLO_CORE_ERROR("FoliageRenderer: a canopy texture readback failed {} times in a row; the canopy publishes "
                       "white for that texture",
                       kCanopyReadbackRefusals);
        return true;
    }

    const TArray<FoliageLayer>& FoliageRenderer::WithKinds(const TArray<FoliageLayer>& authored)
    {
        if (!FoliageKinds::HasKinds(authored))
            return authored;
        if (m_AuthoredLayers != authored)
        {
            m_AuthoredLayers = authored;
            m_ExpandedLayers = FoliageKinds::Expand(authored);
        }
        return m_ExpandedLayers;
    }

    bool FoliageRenderer::SyncCanopyIfNeeded(const TArray<FoliageLayer>& authored, const TerrainData& terrainData,
                                             const TerrainMaterial* material, f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                                             const TerrainStreamer* streamer)
    {
        OLO_PROFILE_FUNCTION();

        if (!m_CanopyNeedsResync || IsRebuilding() || m_Canopy.IsEmpty())
            return false;
        if (m_CanopyResyncRetryFrames > 0)
        {
            --m_CanopyResyncRetryFrames;
            return false;
        }

        const TArray<FoliageLayer>& layers = WithKinds(authored);
        const glm::vec3 dimensions(worldSizeX, worldSizeZ, heightScale);
        // The resync regenerates placements from these inputs: it must be the
        // published trees' own. While RequestRebuild has refused (or not yet
        // published) newer layers, terrain, clearings or exclusion, the resync
        // waits; that rebuild publishes a canopy from its own inputs.
        if (m_PublishedLayers != layers ||
            m_RequestedSource != TerrainSource(terrainData, material, dimensions, m_ExclusionRevision))
            return false;
        // An atlas mean whose readback failed is measured before anything is
        // published. One still pending refuses the resync (as a failed readback)
        // only when an enabled layer draws that atlas.
        constexpr u32 kResyncRetryFrames = 60;
        (void)MeasurePendingImpostorCanopyMeans(/*consumeRetry=*/true);
        const auto& heights = terrainData.GetHeightData();
        auto masks = FoliagePlacement::SnapshotMasks(material, &terrainData);
        FoliagePlacement::ApplyExclusion(masks, m_ExclusionChannel, m_ExclusionWeights);
        if (!masks.Forest)
        {
            m_CanopyNeedsResync = false;
            return false;
        }

        RendererMemoryOwnerScope forestMemory("Foliage pinned representations", MemoryLifetime::Asset);
        TArray<CanopyLayerTextureSource> layerTextureSources;
        TArray<CanopyLayerSync> layerSyncs;
        // The sources come first: a refused retry generates no placements.
        // The refusal count resets only on a full measurement or a published
        // fallback: a failed upload after the limit retries the upload itself.
        const bool sourcesMeasured =
            BuildCanopyLayerTextureSources(layers, layerTextureSources, layerSyncs, /*stagingFollows=*/false);
        if (!sourcesMeasured && (AwaitsPendingAtlasMean(layerSyncs) || !AcceptCanopyReadbackFailure()))
        {
            m_CanopyResyncRetryFrames = kResyncRetryFrames;
            return false;
        }
        if (sourcesMeasured)
            m_CanopyReadbackRefusals = 0;

        ForestCanopy pending = m_Canopy;
        ForestPlacements forestRows;
        FoliageKinds::GenerateLayers(layers, heights, terrainData.GetResolution(), masks, worldSizeX, worldSizeZ, heightScale,
                                     forestRows);

        TArray<Ref<TerrainTile>> tiles;
        if (streamer)
            streamer->GetReadyTiles(tiles);
        // A failed upload keeps the resync pending; retry after a delay instead
        // of regenerating placements and baking the canopy every frame.
        try
        {
            const bool refused = std::exchange(m_RefuseCanopyUpload, false);
            if (std::exchange(m_ThrowCanopyUpload, false))
                throw std::runtime_error("injected forest canopy upload failure");
            const std::span<const CanopyLayerTextureSource> sourceSpan(
                layerTextureSources.GetData(), static_cast<sizet>(layerTextureSources.Num()));
            if (!pending.Prepare(terrainData, dimensions, layers, forestRows, tiles, refused, sourceSpan))
            {
                m_CanopyResyncRetryFrames = kResyncRetryFrames;
                return false;
            }
        }
        catch (const std::exception& error)
        {
            OLO_CORE_ERROR("Forest canopy resync failed: {}", error.what());
            m_CanopyResyncRetryFrames = kResyncRetryFrames;
            return false;
        }

        m_CanopyReadbackRefusals = 0;
        ForgetFailedReadbackMeans(pending, layerSyncs);
        const bool surfaceChanged = !m_Canopy.HasSameVisibleSurface(pending);
        m_Canopy = std::move(pending);
        for (i32 index = 0; index < layerSyncs.Num() && index < m_Layers.Num(); ++index)
        {
            m_Layers[index].CanopySyncedRevision = layerSyncs[index].Revision;
            m_Layers[index].CanopyUsesCardFallback = layerSyncs[index].CardFallback;
            m_Layers[index].CanopyUsesBakedTint = layerSyncs[index].BakedTint;
        }
        m_CanopyNeedsResync = false;
        m_CanopyResyncRetryFrames = 0;
        return surfaceChanged;
    }

    void FoliageRenderer::KeepPublishedMasks(FoliagePlacement::MaskSnapshot& masks)
    {
        m_PublishedMasks = std::move(masks);
        for (auto& plane : m_PublishedMasks.Planes)
            plane.Empty();
    }

    void FoliageRenderer::QueueHeightEdit(glm::uvec4 bounds, u64 revisionBefore, u64 revisionAfter)
    {
        if (bounds.x >= bounds.z || bounds.y >= bounds.w)
            return;
        if (!m_PendingHeightEdit)
            m_PendingHeightEdit = bounds;
        else
            m_PendingHeightEdit = glm::uvec4(std::min(m_PendingHeightEdit->x, bounds.x),
                                             std::min(m_PendingHeightEdit->y, bounds.y),
                                             std::max(m_PendingHeightEdit->z, bounds.z),
                                             std::max(m_PendingHeightEdit->w, bounds.w));
        if (revisionAfter > revisionBefore)
        {
            if (m_HeightEditRevisionBroken)
                return;
            if (!m_HeightEditRevisionChange)
                m_HeightEditRevisionChange = { revisionBefore, revisionAfter };
            else if (m_HeightEditRevisionChange->second == revisionBefore)
                m_HeightEditRevisionChange->second = revisionAfter;
            else
            {
                m_HeightEditRevisionChange.reset();
                m_HeightEditRevisionBroken = true;
            }
        }
    }

    void FoliageRenderer::RecordHeightEditSplatmapChange(u64 revisionBefore, u64 revisionAfter)
    {
        if (!m_HeightEditSplatmapChange)
            m_HeightEditSplatmapChange = { revisionBefore, revisionAfter };
        else if (m_HeightEditSplatmapChange->second == revisionBefore)
            m_HeightEditSplatmapChange->second = revisionAfter;
        else
            m_HeightEditSplatmapChange.reset();
    }

    bool FoliageRenderer::TryEditClearings(const TArray<FoliageLayer>& authored, const TerrainData& terrainData,
                                           const TerrainMaterial* material, f32 worldSizeX, f32 worldSizeZ, f32 heightScale)
    {
        OLO_PROFILE_FUNCTION();
        // A rebuild on its way was started for the ground as it was; the next request replaces it.
        if (ForestCanopy::IsForceFullRebuildForTesting() || m_Rebuild || !m_Table.GetSource())
            return false;
        const TArray<FoliageLayer>& layers = WithKinds(authored);
        const glm::vec3 dimensions(worldSizeX, worldSizeZ, heightScale);
        const TerrainSource now(terrainData, material, dimensions, m_ExclusionRevision);
        TerrainSource published = m_RequestedSource;
        if (published == now)
            return false;
        const bool hasHeightEdit = m_PendingHeightEdit.has_value() && m_PublishedResolution == terrainData.GetResolution() &&
                                   terrainData.GetResolution() >= 2u;
        published.ClearingRevision = now.ClearingRevision;
        published.ExclusionRevision = now.ExclusionRevision;
        bool splatmapChanged = false;
        if (hasHeightEdit)
        {
            // Strict rule: adopt the new height revision ONLY when every height change since
            // published is proven to lie inside m_PendingHeightEdit (either by exact revision
            // chaining from EditTerrainHeights, or by verifying untouched posts against m_PublishedHeights).
            bool heightsVerified = false;
            if (published.HeightRevision == now.HeightRevision)
            {
                heightsVerified = true;
            }
            else if (!m_HeightEditRevisionBroken && m_HeightEditRevisionChange &&
                     published.HeightRevision == m_HeightEditRevisionChange->first &&
                     now.HeightRevision == m_HeightEditRevisionChange->second)
            {
                heightsVerified = true;
            }
            else if (!m_HeightEditRevisionBroken && !m_HeightEditRevisionChange &&
                     m_PublishedHeights.Num() == terrainData.GetHeightData().Num())
            {
                const auto& heights = terrainData.GetHeightData();
                const u32 res = terrainData.GetResolution();
                const glm::uvec4& r = *m_PendingHeightEdit;
                const u32 rx0 = std::min(r.x, res);
                const u32 rz0 = std::min(r.y, res);
                const u32 rx1 = std::min(r.z, res);
                const u32 rz1 = std::min(r.w, res);
                heightsVerified = true;
                for (u32 z = 0; z < res && heightsVerified; ++z)
                {
                    const f32* cur = heights.GetData() + static_cast<sizet>(z) * res;
                    const f32* prev = m_PublishedHeights.GetData() + static_cast<sizet>(z) * res;
                    if (z < rz0 || z >= rz1)
                    {
                        if (std::memcmp(cur, prev, static_cast<sizet>(res) * sizeof(f32)) != 0)
                            heightsVerified = false;
                    }
                    else
                    {
                        if (rx0 > 0u && std::memcmp(cur, prev, static_cast<sizet>(rx0) * sizeof(f32)) != 0)
                            heightsVerified = false;
                        if (rx1 < res && std::memcmp(cur + rx1, prev + rx1, static_cast<sizet>(res - rx1) * sizeof(f32)) != 0)
                            heightsVerified = false;
                    }
                }
            }
            if (heightsVerified)
                published.HeightRevision = now.HeightRevision;
            if (m_HeightEditSplatmapChange && published.SplatmapRevision == m_HeightEditSplatmapChange->first &&
                now.SplatmapRevision == m_HeightEditSplatmapChange->second)
            {
                splatmapChanged = (published.SplatmapRevision != now.SplatmapRevision);
                published.SplatmapRevision = now.SplatmapRevision;
            }
        }
        if (!(published == now) || m_PublishedLayers != layers || m_Layers.Num() != layers.Num())
            return false;

        const auto started = std::chrono::steady_clock::now();
        const bool exclusionChanged = m_RequestedSource.ExclusionRevision != m_ExclusionRevision;
        auto masks = FoliagePlacement::BorrowMasks(material, &terrainData);
        if (!exclusionChanged && !m_PublishedMasks.Construction.IsEmpty())
            FoliagePlacement::ApplyExclusionView(masks, m_PublishedMasks.ConstructionChannel, m_PublishedMasks.Construction);
        else
            FoliagePlacement::ApplyExclusionView(masks, m_ExclusionChannel, m_ExclusionWeights);
        const auto afterSnapshot = std::chrono::steady_clock::now();
        const glm::vec2 extent(worldSizeX, worldSizeZ);
        std::optional<glm::vec4> extraRegion;
        if (hasHeightEdit)
        {
            const u32 last = terrainData.GetResolution() - 1u;
            const glm::uvec4& r = *m_PendingHeightEdit;
            // Expand by 2 posts on every side to cover the normal stencil and splatmap refresh margin.
            const u32 bx0 = r.x > 2u ? r.x - 2u : 0u;
            const u32 bz0 = r.y > 2u ? r.y - 2u : 0u;
            const u32 bx1 = std::min(last, r.z + 1u);
            const u32 bz1 = std::min(last, r.w + 1u);
            const glm::vec2 step = extent / static_cast<f32>(last);
            extraRegion = glm::vec4(static_cast<f32>(bx0) * step.x, static_cast<f32>(bz0) * step.y,
                                    static_cast<f32>(bx1) * step.x, static_cast<f32>(bz1) * step.y);
            // When the splatmap is coarser than the heightmap, expand extraRegion to cover the
            // full footprint of every refreshed splatmap texel (plus 1-texel filter margin).
            if (splatmapChanged && material && material->HasCPUSplatmaps() && material->GetSplatmapResolution() > 0u)
            {
                const glm::vec2 splatTexel = extent / static_cast<f32>(material->GetSplatmapResolution());
                extraRegion->x = std::max(0.0f, (std::floor(extraRegion->x / splatTexel.x) - 1.0f) * splatTexel.x);
                extraRegion->y = std::max(0.0f, (std::floor(extraRegion->y / splatTexel.y) - 1.0f) * splatTexel.y);
                extraRegion->z = std::min(extent.x, (std::ceil(extraRegion->z / splatTexel.x) + 1.0f) * splatTexel.x);
                extraRegion->w = std::min(extent.y, (std::ceil(extraRegion->w / splatTexel.y) + 1.0f) * splatTexel.y);
            }
        }
        const bool paintsCanopy = masks.Forest && !m_Canopy.IsEmpty();
        if (paintsCanopy && !m_Canopy.CanRepaint(terrainData, dimensions, hasHeightEdit, extraRegion))
            return false;
        const glm::vec2 square = FoliagePlacement::ClearingChange(extent).GetSquare();
        const i32 crownSquares = static_cast<i32>(std::ceil(ForestCanopy::CrownReach(layers) / std::min(square.x, square.y)));

        auto edit = FFoliageClearingEdit::Prepare({
            .Layers = layers,
            .Heights = terrainData.GetHeightData(),
            .Resolution = terrainData.GetResolution(),
            .Extent = extent,
            .HeightScale = heightScale,
            .Before = m_PublishedMasks,
            .After = masks,
            .Edge = m_PublishedEdge,
            .Table = *m_Table.GetSource(),
            .Registry = m_Canonical->Registry,
            .TreesAround = paintsCanopy ? 2 * crownSquares : -1,
            .ExtraChangedRegion = extraRegion,
            .OldHeights = hasHeightEdit && m_PublishedHeights.Num() == terrainData.GetHeightData().Num() ? &m_PublishedHeights : nullptr,
            .SplatmapChanged = splatmapChanged,
        });
        if (!edit)
            return false;
        const auto afterPrepare = std::chrono::steady_clock::now();

        const RendererMemoryOwnerScope memoryOwner("Foliage pinned representations", MemoryLifetime::Asset);
        FenceIdentityReaders();
        TArray<FoliageBoundsProfile> profiles;
        for (const auto& layer : m_Layers)
            profiles.Add(layer.BoundsProfile);
        Ref<FFoliageTreeTable> source = m_Table.GetSource();
        edit->Apply(layers, { profiles.GetData(), static_cast<sizet>(profiles.Num()) }, *source, m_Canonical->Registry);
        const auto afterApply = std::chrono::steady_clock::now();
        const bool clearingChanged = m_RequestedSource.ClearingRevision != terrainData.GetClearingRevision();
        bool canopyRepainted = false;
        if (paintsCanopy)
        {
            if (ForestCanopy::NeedsRepaintForEdit(layers, edit->GetTrees(), edit->GetChange(), extent,
                                                  !edit->GetChunks().IsEmpty(), clearingChanged))
            {
                m_Canopy.Repaint(terrainData, edit->GetTrees(), edit->GetChange(), crownSquares);
                canopyRepainted = true;
            }
            else
            {
                m_Canopy.SyncEditRevisions(terrainData);
            }
        }
        const auto afterCanopy = std::chrono::steady_clock::now();
        if (hasHeightEdit)
        {
            const auto& heights = terrainData.GetHeightData();
            const u32 res = terrainData.GetResolution();
            if (m_PublishedHeights.Num() == heights.Num() && res > 0u)
            {
                const glm::uvec4& r = *m_PendingHeightEdit;
                const u32 rx0 = std::min(r.x, res);
                const u32 rz0 = std::min(r.y, res);
                const u32 rx1 = std::min(r.z, res);
                const u32 rz1 = std::min(r.w, res);
                for (u32 z = rz0; z < rz1; ++z)
                    std::copy_n(heights.GetData() + static_cast<sizet>(z) * res + rx0, rx1 - rx0,
                                m_PublishedHeights.GetData() + static_cast<sizet>(z) * res + rx0);
            }
            m_PendingHeightEdit.reset();
        }
        m_HeightEditRevisionChange.reset();
        m_HeightEditRevisionBroken = false;
        m_HeightEditSplatmapChange.reset();
        m_PublishedMasks.Clearings = std::move(masks.Clearings);
        m_PublishedMasks.Resolution = masks.Resolution;
        m_PublishedMasks.ConstructionChannel = masks.ConstructionChannel;
        m_PublishedMasks.PlaneViews = {};
        m_PublishedMasks.ConstructionView = {};
        m_PublishedMasks.GroundView = {};
        if (exclusionChanged)
        {
            m_PublishedMasks.Construction.Reset();
            const auto src = masks.ConstructionSpan();
            if (!src.empty())
                m_PublishedMasks.Construction.Append(src.data(), static_cast<i32>(src.size()));
        }
        RecordTerrainSources(terrainData, material, worldSizeX, worldSizeZ, heightScale);
        // Invalidate only the ground-cover tiles overlapping the local edit so UpdateGroundCover
        // does not wipe and regenerate every grass/heath/flower tile around the camera.
        if (!m_Cover.empty() && m_CoverLayers == layers)
        {
            TerrainSource coverNow = m_CoverSource;
            coverNow.ClearingRevision = now.ClearingRevision;
            coverNow.ExclusionRevision = now.ExclusionRevision;
            if (hasHeightEdit)
            {
                coverNow.HeightRevision = now.HeightRevision;
                coverNow.SplatmapRevision = now.SplatmapRevision;
            }
            if (coverNow == now)
            {
                for (auto& [index, cover] : m_Cover)
                {
                    if (index >= layers.Num() || !(layers[index].CoverRadius > 0.0f) || !(layers[index].Density > 0.0f))
                        continue;
                    const f32 spacing = FoliagePlacement::SpacingForDensity(layers[index].Density);
                    const i32 cells = std::max(1, static_cast<i32>(std::lround(8.0f / spacing)));
                    const f32 tile = spacing * static_cast<f32>(cells);
                    const sizet erased = std::erase_if(cover.Tiles, [&](const auto& entry)
                                                       {
                        const glm::vec2 low(static_cast<f32>(entry.first.first) * tile,
                                            static_cast<f32>(entry.first.second) * tile);
                        return edit->GetChange().Touches(low, low + tile); });
                    if (erased > 0u)
                        cover.Shown = ~0u;
                }
                m_CoverSource = now;
            }
        }
        ++m_ClearingEdits;
        if (edit->GetChunks().IsEmpty())
        {
            if (ShouldInvalidateTemporalHistoriesForLocalEdit(/*chunksChanged=*/false, canopyRepainted))
                Renderer3D::InvalidateWorldTemporalHistories();
            const auto ms = [](auto a, auto b)
            { return std::chrono::duration<f64, std::milli>(b - a).count(); };
            m_RebuildLatencyMs = ms(started, afterCanopy);
            OLO_CORE_INFO("Foliage: local edit touched 0 chunks in {:.2f} ms (snapshot {:.2f}, prepare {:.2f}, canopy {:.2f})",
                          m_RebuildLatencyMs, ms(started, afterSnapshot), ms(afterSnapshot, afterPrepare), ms(afterApply, afterCanopy));
            return true;
        }

        const auto& registry = m_Canonical->Registry;
        for (const FoliageInstanceId id : registry.GetLastDelta().m_Added)
        {
            const FoliageInstanceRecord& record = *registry.Find(id);
            auto& layer = m_Layers[static_cast<i32>(record.m_LayerIndex)];
            layer.Bounds = layer.Bounds.Union(record.m_LocalBounds);
            const auto reach = glm::max(record.m_LocalBounds.Max - record.m_Position, record.m_Position - record.m_LocalBounds.Min);
            layer.PlantReach = std::max({ layer.PlantReach, reach.x, reach.y, reach.z });
        }
        if (edit->GetUpdated() > 0u)
        {
            for (const u32 chunkIndex : edit->GetChunks())
            {
                const u32 layerIdx = source->GetChunks()[static_cast<i32>(chunkIndex)].Layer();
                m_Layers[static_cast<i32>(layerIdx)].Bounds =
                    m_Layers[static_cast<i32>(layerIdx)].Bounds.Union(source->GetChunkBounds(chunkIndex));
            }
        }
        for (i32 i = 0; i < m_Layers.Num(); ++i)
        {
            auto& layer = m_Layers[i];
            const i32 growth = edit->GetGrowth()[i];
            layer.InstanceCount = static_cast<u32>(static_cast<i64>(layer.InstanceCount) + growth);
            // The streams of all plants name places in the chunks that changed; the next view without a cull
            // makes them again.
            if (layer.AllRefs && !m_Cover.contains(i))
            {
                layer.AllRefs.Reset();
                RebuildVertexArrays(layer);
            }
        }
        // A failure leaves no buffer, and the next view writes the whole table.
        if (m_Table.IsValid())
            (void)m_Table.WriteChunks({ edit->GetChunks().GetData(), static_cast<sizet>(edit->GetChunks().Num()) },
                                      edit->GetTileBoundsExpanded());
        const auto afterUpload = std::chrono::steady_clock::now();
        // No slot's refs outlive the plants they were taken from.
        for (auto& slot : m_CullSlots)
            slot.Active = false;
        m_MainViewCulled = false;
        if (edit->GetAdded() > 0)
            ResetCullSizing();

        // As after a rebuild that changes what is seen, but every plant stands where it stood, so there is
        // no earlier pose to move from: the frame is not a publication to StageGPUScene.
        m_PublishedRebuildSerial = m_NextRebuildSerial++;
        m_LastStagedPublication = m_PublishedRebuildSerial;
        m_WindHistory.Reset();
        m_ReflectionSplit.Valid = false;
        // Mark temporal histories invalid in m_TemporalHistoryRegistry (and request FSR2 history
        // reset) whenever visible foliage changed so TAA, FSR2, and ray-traced shadows do not ghost
        // removed or moved trees.
        if (ShouldInvalidateTemporalHistoriesForLocalEdit(/*chunksChanged=*/true, canopyRepainted))
            Renderer3D::InvalidateWorldTemporalHistories();
        const auto ms = [](auto a, auto b)
        { return std::chrono::duration<f64, std::milli>(b - a).count(); };
        m_RebuildLatencyMs = ms(started, std::chrono::steady_clock::now());
        OLO_CORE_INFO("Foliage: local edit removed {}, added {} and updated {} plants in {} chunks in {:.2f} ms (snapshot {:.2f}, prepare {:.2f}, apply {:.2f}, canopy {:.2f}, upload {:.2f})",
                      edit->GetRemoved(), edit->GetAdded(), edit->GetUpdated(), edit->GetChunks().Num(), m_RebuildLatencyMs,
                      ms(started, afterSnapshot), ms(afterSnapshot, afterPrepare), ms(afterPrepare, afterApply),
                      ms(afterApply, afterCanopy), ms(afterCanopy, afterUpload));
        return true;
    }

    const FFoliageResidentTable& FoliageRenderer::TableOf(i32 layer) const
    {
        const auto cover = m_Cover.find(layer);
        return cover == m_Cover.end() ? m_Table : cover->second.Table;
    }

    void FoliageRenderer::UpdateGroundCover(const TArray<FoliageLayer>& authored, const TerrainData& terrainData,
                                            const TerrainMaterial* material, f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                                            const SnowSurfaceMap* snow, const glm::vec3& cameraPosition)
    {
        const TArray<FoliageLayer>& layers = WithKinds(authored);
        const bool any = std::ranges::any_of(layers, [](const FoliageLayer& layer)
                                             { return layer.Enabled && layer.Density > 0.0f && layer.CoverRadius > 0.0f; });
        // Until a rebuild publishes, the layers on screen are the old ones.
        if ((!any && m_Cover.empty()) || layers.Num() != m_Layers.Num() || m_PublishedLayers != layers)
            return;
        OLO_PROFILE_FUNCTION();
        const TerrainSource source(terrainData, material, { worldSizeX, worldSizeZ, heightScale }, m_ExclusionRevision);
        if (m_CoverSource != source || m_CoverLayers != layers)
        {
            for (const auto& [index, cover] : m_Cover)
            {
                if (index >= m_Layers.Num() || !(layers[index].CoverRadius > 0.0f))
                    continue;
                m_Layers[index].InstanceCount = 0;
                m_Layers[index].AllRefs.Reset();
            }
            m_Cover.clear();
            m_CoverSource = source;
            m_CoverLayers = layers;
        }
        const glm::vec3 camera(glm::inverse(m_TerrainTransform) * glm::vec4(cameraPosition, 1.0f));
        const auto normalAt = [&](glm::vec2 at)
        {
            const glm::vec2 uv = glm::clamp(at / glm::vec2(worldSizeX, worldSizeZ), glm::vec2(0.0f), glm::vec2(1.0f));
            return TerrainData::SampleNormal(terrainData.GetHeightData(), terrainData.GetResolution(), uv.x, uv.y, worldSizeX, worldSizeZ,
                                             heightScale);
        };
        TArray<FoliagePlacement::Placement> placements;
        TArray<FoliagePlacement::Placement> shown;
        TArray<u32> refs;
        for (i32 index = 0; index < layers.Num(); ++index)
        {
            const auto& layer = layers[index];
            if (!layer.Enabled || layer.Density <= 0.0f || layer.CoverRadius <= 0.0f)
                continue;
            auto& data = m_Layers[index];
            auto& cover = m_Cover[index];
            const f32 spacing = FoliagePlacement::SpacingForDensity(layer.Density);
            const i32 cells = std::max(1, static_cast<i32>(std::lround(8.0f / spacing)));
            const f32 tile = spacing * static_cast<f32>(cells);
            const glm::vec2 centre(camera.x, camera.z);
            const auto distanceTo = [&](i32 x, i32 z)
            {
                const glm::vec2 low = glm::vec2(static_cast<f32>(x), static_cast<f32>(z)) * tile;
                return glm::distance(centre, glm::clamp(centre, low, low + tile));
            };
            // A tile stays a little longer than it is wanted, so a camera swaying on
            // an edge does not grow it again and again.
            bool changed = std::erase_if(cover.Tiles, [&](const auto& entry)
                                         { return distanceTo(entry.first.first, entry.first.second) > layer.CoverRadius + tile; }) > 0;
            const glm::ivec2 first(glm::floor((centre - layer.CoverRadius) / tile));
            const glm::ivec2 last(glm::floor((centre + layer.CoverRadius) / tile));
            for (i32 z = std::max(first.y, 0); z <= last.y; ++z)
            {
                for (i32 x = std::max(first.x, 0); x <= last.x; ++x)
                {
                    if (distanceTo(x, z) > layer.CoverRadius || cover.Tiles.contains({ x, z }))
                        continue;
                    const glm::uvec2 begin(static_cast<u32>(x * cells), static_cast<u32>(z * cells));
                    FoliagePlacement::GenerateCover(layer, static_cast<u32>(index), terrainData, material, m_ExclusionChannel, m_ExclusionWeights,
                                                    worldSizeX, worldSizeZ, heightScale, { begin, begin + static_cast<u32>(cells) }, placements);
                    auto& plants = cover.Tiles[{ x, z }];
                    plants.Reserve(placements.Num());
                    for (auto plant : placements)
                    {
                        auto& row = plant.m_Row;
                        const u32 hash = FoliagePlacement::HashCell(plant.m_CellX, plant.m_CellZ, static_cast<u32>(index) + 23u);
                        // No two tufts are the same green.
                        const f32 tone = static_cast<f32>(hash & 0xFFu) / 255.0f;
                        const f32 warmth = static_cast<f32>((hash >> 8u) & 0xFFu) / 255.0f;
                        const glm::vec3 tint = glm::vec3(row.ColorAlpha) * glm::mix(0.84f, 1.14f, tone) *
                                               glm::vec3(glm::mix(0.90f, 1.08f, warmth), 1.0f, glm::mix(1.04f, 0.92f, warmth));
                        row.ColorAlpha = glm::vec4(tint, 0.0f);
                        row.RotationHeight.w = FoliageWindPhase(hash);
                        plants.Add(plant);
                    }
                    changed = true;
                }
            }
            // Another map has another revision, so a replaced one is noticed too.
            const u64 snowRevision = snow ? snow->GetRevision() : 0u;
            // A mesh that streams in makes the plants, and so the squares' boxes, larger than their cards.
            if (!changed && cover.SnowRevision == snowRevision && data.InstanceCount == cover.Shown &&
                Math::BitwiseEqual(cover.Profile, data.BoundsProfile) && Math::BitwiseEqual(cover.Transform, m_TerrainTransform))
                continue;
            cover.Profile = data.BoundsProfile;
            cover.Transform = m_TerrainTransform;
            ++m_CoverRevision;
            cover.SnowRevision = snowRevision;
            shown.Reset();
            cover.Squares.Reset();
            glm::vec3 low(std::numeric_limits<f32>::max());
            glm::vec3 high(std::numeric_limits<f32>::lowest());
            f32 reach = 0.0f;
            for (const auto& [key, plants] : cover.Tiles)
            {
                const u32 firstRef = static_cast<u32>(shown.Num());
                glm::vec3 squareLow(std::numeric_limits<f32>::max());
                glm::vec3 squareHigh(std::numeric_limits<f32>::lowest());
                for (FoliagePlacement::Placement plant : plants)
                {
                    auto& row = plant.m_Row;
                    if (snow)
                    {
                        const glm::vec3 foot(m_TerrainTransform * glm::vec4(glm::vec3(row.PositionScale), 1.0f));
                        const f32 depth = snow->SampleDepth(foot);
                        // Even a little snow bends the blades down; they rise again when it has gone.
                        row.RotationHeight.y *= glm::mix(1.0f, 0.55f, glm::smoothstep(0.0f, 0.08f, depth));
                        // A tip or two above the snow reads as dirt, not as grass.
                        if (depth >= 0.6f * row.PositionScale.w * row.RotationHeight.y)
                            continue;
                        row.PositionScale.y -= depth;
                    }
                    const glm::vec3 root(row.PositionScale);
                    const auto box = FoliageInstanceBounds(root, row.PositionScale.w, row.RotationHeight.y, data.BoundsProfile);
                    squareLow = glm::min(squareLow, box.Min);
                    squareHigh = glm::max(squareHigh, box.Max);
                    const glm::vec3 fromRoot = glm::max(box.Max - root, root - box.Min);
                    reach = std::max({ reach, fromRoot.x, fromRoot.y, fromRoot.z });
                    shown.Add(plant);
                }
                if (const u32 count = static_cast<u32>(shown.Num()) - firstRef; count > 0)
                {
                    low = glm::min(low, squareLow);
                    high = glm::max(high, squareHigh);
                    cover.Squares.Add({ firstRef, count, BoundingBox(squareLow, squareHigh) });
                }
            }
            data.Bounds = shown.IsEmpty() ? BoundingBox(glm::vec3(0.0f), glm::vec3(0.0f)) : BoundingBox(low, high);
            data.PlantReach = reach;
            const RendererMemoryOwnerScope memoryOwner("Foliage pinned representations", MemoryLifetime::Asset);
            auto table = Ref<FFoliageTreeTable>::Create();
            table->AddCover(shown, spacing, FoliagePlacement::SeedForLayer(static_cast<u32>(index)), data.BoundsProfile, normalAt, refs);
            data.AllRefs.Reset();
            data.InstanceCount = 0;
            // What could not be made was logged; the layer then draws nothing until its ground changes.
            if (shown.IsEmpty())
                cover.Table.SetSource({});
            else if (table->Finish() && cover.Table.CreateWhole(table, Renderer3D::GetPhysicalFrameSerial()))
                data.AllRefs = FoliageGPUCuller::CreateRefStream(static_cast<u32>(refs.Num()), refs.GetData());
            if (data.AllRefs)
                data.InstanceCount = static_cast<u32>(shown.Num());
            RebuildVertexArrays(data);
            cover.Shown = data.InstanceCount;
        }
    }

    bool FoliageRenderer::RequestRebuild(const TArray<FoliageLayer>& authored, const TerrainData& terrainData,
                                         const TerrainMaterial* material, f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                                         const TerrainStreamer* streamer, bool synchronous)
    {
        const TArray<FoliageLayer>& layers = WithKinds(authored);
        m_PendingHeightEdit.reset();
        m_HeightEditRevisionChange.reset();
        m_HeightEditRevisionBroken = false;
        m_HeightEditSplatmapChange.reset();
        // Back off only the failed projection. A newer construction
        // transaction (including undo) must be tried on its first view.
        const glm::vec3 dimensions(worldSizeX, worldSizeZ, heightScale);
        if (m_CanopyRetryFrames > 0 && m_RetrySource == TerrainSource(terrainData, material, dimensions, m_ExclusionRevision) &&
            m_RetryLayers == layers)
        {
            --m_CanopyRetryFrames;
            return false;
        }
        m_CanopyRetryFrames = 0;
        m_PendingHeightEdit.reset();
        m_HeightEditRevisionChange.reset();
        m_HeightEditRevisionBroken = false;
        m_HeightEditSplatmapChange.reset();
        m_RetryLayers.Reset();
        const auto started = std::chrono::steady_clock::now();
        CancelRebuild();
        const auto& heights = terrainData.GetHeightData();
        auto masks = FoliagePlacement::SnapshotMasks(material, &terrainData);
        FoliagePlacement::ApplyExclusion(masks, m_ExclusionChannel, m_ExclusionWeights);
        const auto placementStart = std::chrono::steady_clock::now();
        ForestPlacements forestRows;
        FoliageKinds::ForestEdge forestEdge;
        ForestCanopy pending;
        TArray<CanopyLayerSync> layerSyncs;
        if (masks.Forest)
        {
            // Do not touch any published resource until the exact placement
            // that will feed the registry has a complete coverage map.
            RendererMemoryOwnerScope forestMemory("Foliage pinned representations", MemoryLifetime::Asset);
            m_RetrySource = TerrainSource(terrainData, material, dimensions, m_ExclusionRevision);
            TArray<CanopyLayerTextureSource> layerTextureSources;
            // A pending atlas mean is measured first; one still pending counts as a
            // failed readback. A failed readback refuses the rebuild like a failed
            // canopy upload: the published trees and canopy stay, and it retries.
            // The sources come first: a refused retry generates no placements.
            (void)MeasurePendingImpostorCanopyMeans(/*consumeRetry=*/true);
            const bool sourcesMeasured =
                BuildCanopyLayerTextureSources(layers, layerTextureSources, layerSyncs, /*stagingFollows=*/true);
            if (!sourcesMeasured && (AwaitsPendingAtlasMean(layerSyncs) || !AcceptCanopyReadbackFailure()))
            {
                m_RetryLayers = layers;
                m_CanopyRetryFrames = 60;
                m_RequestedSource = {};
                return false;
            }
            if (sourcesMeasured)
                m_CanopyReadbackRefusals = 0;
            pending = m_Canopy;
            // Placement is seeded by layer and cell. Join before publishing
            // the canopy or assigning identities in the original layer order.
            LaunchProgressChannel::Report({ "Placing trees", 0, 2 });
            const u32 resolution = terrainData.GetResolution();
            RunForestPreparation([&]()
                                 { FoliageKinds::GenerateLayers(layers, heights, resolution, masks, worldSizeX, worldSizeZ,
                                                                heightScale, forestRows, nullptr, &forestEdge); });
            LaunchProgressChannel::Report({ "Building canopy", 1, 2 });
            TArray<Ref<TerrainTile>> tiles;
            if (streamer)
                streamer->GetReadyTiles(tiles);
            try
            {
                const bool refused = std::exchange(m_RefuseCanopyUpload, false);
                if (std::exchange(m_ThrowCanopyUpload, false))
                    throw std::runtime_error("injected forest canopy upload failure");
                const std::span<const CanopyLayerTextureSource> sourceSpan(
                    layerTextureSources.GetData(), static_cast<sizet>(layerTextureSources.Num()));
                if (!pending.Prepare(terrainData, dimensions, layers, forestRows, tiles, refused, sourceSpan))
                {
                    m_RetryLayers = layers;
                    m_CanopyRetryFrames = 60;
                    m_RequestedSource = {};
                    return false;
                }
                ForgetFailedReadbackMeans(pending, layerSyncs);
            }
            catch (const std::exception& error)
            {
                m_RetryLayers = layers;
                m_CanopyRetryFrames = 60;
                m_RequestedSource = {};
                OLO_CORE_ERROR("Forest canopy upload failed: {}", error.what());
                return false;
            }
        }
        const bool sameTerrain = m_PublishedResolution == terrainData.GetResolution() &&
                                 Math::BitwiseEqual(m_PublishedTerrainSize, dimensions) &&
                                 m_PublishedHeights.Num() == heights.Num() &&
                                 (heights.IsEmpty() || std::memcmp(m_PublishedHeights.GetData(), heights.GetData(), static_cast<sizet>(heights.Num()) * sizeof(f32)) == 0);
        // A changed height field is already visible on the terrain. Commit its
        // roots in this frame; holding old Y coordinates would detach plants.
        // Cold generation has no complete previous canopy to retain.
        // Publish a committed corridor with its new roots and canopy in one
        // physical frame, even when it supersedes an in-flight layer edit.
        const bool clearingChanged = m_RequestedSource.ClearingRevision != terrainData.GetClearingRevision();
        const bool immediate = synchronous || LowLevelTasks::FScheduler::Get().GetNumWorkers() == 0 ||
                               GetTotalInstanceCount() == 0 || !sameTerrain || m_RequestedSource.TerrainId != terrainData.GetRuntimeId() || clearingChanged;
        if (immediate && !masks.Forest)
        {
            const f64 snapshotMs = std::chrono::duration<f64, std::milli>(
                                       std::chrono::steady_clock::now() - started)
                                       .count();
            GeneratePreparedInstances(layers, terrainData, material, worldSizeX, worldSizeZ, heightScale, masks,
                                      started, snapshotMs);
            return true;
        }
        // A forest needs fresh backing even for synchronous regeneration.
        // Checked transfers into staging keep a failed species upload from
        // changing an earlier species in the still-visible generation.
        const auto placementMs = masks.Forest ? std::chrono::duration<f64, std::milli>(
                                                    std::chrono::steady_clock::now() - placementStart)
                                                    .count()
                                              : 0.0;
        FRebuildState next;
        next.Started = started;
        next.Synchronous = immediate;
        next.ClearingChanged = clearingChanged;
        next.Serial = m_NextRebuildSerial++;
        next.Input = Ref<FFoliageGenerationInput>::Create();
        next.Input->Layers = layers;
        for (auto& layer : next.Input->Layers)
        {
            layer.AlbedoTexture.Reset();
            layer.NormalTexture.Reset();
            layer.RoughnessTexture.Reset();
            layer.ThicknessTexture.Reset();
        }
        next.Input->Heights = heights;
        next.Input->Masks = std::move(masks);
        next.Input->ForestRows = std::move(forestRows);
        next.Input->ForestRowsEdge = std::move(forestEdge);
        // Warm requests remember the source while the worker runs. An
        // immediate replacement records it only after successful publication.
        if (!immediate)
            RecordTerrainSources(terrainData, material, worldSizeX, worldSizeZ, heightScale);
        next.Input->Resolution = terrainData.GetResolution();
        next.Input->WorldSizeX = worldSizeX;
        next.Input->WorldSizeZ = worldSizeZ;
        next.Input->HeightScale = heightScale;
        next.Input->Previous = m_Canonical;
        next.Input->Specs.SetNum(layers.Num());
        next.Staged = Ref<FoliageRenderer>::Create();
        next.Staged->m_StreamingEnabled = m_StreamingEnabled;
        next.Staged->m_Canopy = std::move(pending);
        next.Staged->m_CasterDistance = next.Input->Masks.Forest ? next.Input->Masks.Forest->CasterDistance : 0.0f;
        next.Staged->m_ImpostorDepthShader = m_ImpostorDepthShader;
        next.Staged->m_Layers = m_Layers;
        next.BorrowedAtlasNodes.Init(AtlasAllocator::kInvalidNode, layers.Num());
        for (i32 index = 0; index < next.Staged->m_Layers.Num(); ++index)
        {
            auto& data = next.Staged->m_Layers[index];
            if (index < layers.Num())
                next.BorrowedAtlasNodes[index] = data.Impostor.BudgetNode;
            // Texture aliases may be shared, but an atlas budget claim has one
            // owner. Transfer unchanged claims only at coherent publication.
            data.Impostor.BudgetNode = AtlasAllocator::kInvalidNode;
            data.AllRefs.Reset();
            data.InstanceCount = 0;
            data.CulledArrays = {};
        }
        next.Staged->m_Layers.SetNum(layers.Num());
        for (i32 index = 0; index < layerSyncs.Num() && index < next.Staged->m_Layers.Num(); ++index)
        {
            next.Staged->m_Layers[index].CanopySyncedRevision = layerSyncs[index].Revision;
            next.Staged->m_Layers[index].CanopyUsesCardFallback = layerSyncs[index].CardFallback;
            next.Staged->m_Layers[index].CanopyUsesBakedTint = layerSyncs[index].BakedTint;
        }
        next.Staged->m_RebuildTimings.TerrainSnapshotMs = std::chrono::duration<f64, std::milli>(
                                                              std::chrono::steady_clock::now() - next.Started)
                                                              .count();
        next.Staged->m_RebuildTimings.TerrainSnapshotMs -= placementMs;
        next.Staged->m_RebuildTimings.PlacementMs = placementMs;
        const u64 requested = next.Serial;
        m_Rebuild.emplace(std::move(next));
        if (!immediate)
            return true;
        FenceIdentityReaders();
        while (m_Rebuild)
        {
            const auto& job = *m_Rebuild;
            LaunchProgressChannel::Report({ "Preparing forest layers", static_cast<u64>(job.ResourceLayer),
                                            static_cast<u64>(job.Input->Layers.Num()) });
            AdvanceRebuild();
        }
        if (m_PublishedRebuildSerial != requested)
            return false;
        RecordTerrainSources(terrainData, material, worldSizeX, worldSizeZ, heightScale);
        return true;
    }

    void FoliageRenderer::AdvanceRebuild()
    {
        for (i32 index = m_CancelledIdentityReaders.Num() - 1; index >= 0; --index)
            if (m_CancelledIdentityReaders[index]->IdentityCopied.load(std::memory_order_acquire))
                m_CancelledIdentityReaders.RemoveAtSwap(index);
        TArray<FRebuildLoadRecord> dropped;
        m_RebuildLoads.ReapAbandoned(dropped);
        RetireRebuildRecords(std::move(dropped));
        if (!m_Rebuild)
            return;
        auto& next = *m_Rebuild;
        RendererMemoryOwnerScope owner("Foliage rebuild staging", MemoryLifetime::Asset);
        try
        {
            if (next.ResourceLayer < next.Input->Layers.Num())
            {
                const i32 index = next.ResourceLayer++;
                const auto& layer = next.Input->Layers[index];
                auto& data = next.Staged->m_Layers[index];
                if (layer.Enabled && layer.Density > 0.0f)
                {
                    // Alpha mip generation mutates its texture. Give a changed
                    // cutoff private backing, keeping the old canopy untouched.
                    const auto privatize = [&layer, &next](Ref<Texture2D>& texture)
                    {
                        if (!texture || Math::BitwiseEqual(texture->GetAlphaCoverageCutoff(), AlphaCoverageMips::SanitizeCutoff(layer.AlphaCutoff)))
                            return;
                        // Only RGBA8 mip pixels (or a decoded compressed chain)
                        // are mutated by the cutoff setter. R/RG/float albedos
                        // can retain shared backing without blocking the edit.
                        const auto format = texture->GetSpecification().Format;
                        if (format != ImageFormat::RGBA8 && !IsCompressedFormat(format))
                            return;
                        const Texture2D* published = texture.Raw();
                        if (const auto known = next.PrivateAlbedos.find(published); known != next.PrivateAlbedos.end())
                        {
                            if (Math::BitwiseEqual(known->second->GetAlphaCoverageCutoff(), AlphaCoverageMips::SanitizeCutoff(layer.AlphaCutoff)))
                            {
                                texture = known->second;
                                return;
                            }
                        }
                        TArray64<u8> pixels;
                        if (!texture->GetData(pixels))
                            throw std::runtime_error("could not snapshot a foliage albedo for a cutoff edit");
                        auto specification = texture->GetSpecification();
                        // Compressed GetData decodes to RGBA8. Its BC backing
                        // cannot accept client pixels; retain the colour space.
                        if (IsCompressedFormat(specification.Format) ||
                            (specification.Format == ImageFormat::RGB8 && pixels.Num() == static_cast<u64>(specification.Width) * specification.Height * 4u))
                            specification.Format = ImageFormat::RGBA8;
                        auto replacement = Texture2D::Create(specification);
                        if (!replacement || !replacement->IsLoaded() || !replacement->GetRHIHandle().IsValid())
                            throw std::runtime_error("could not allocate a private foliage albedo");
                        if (pixels.Num() > std::numeric_limits<u32>::max() ||
                            !replacement->TryReplaceAlphaCoveragePixels(pixels.GetData(), static_cast<u32>(pixels.Num()), layer.AlphaCutoff))
                            throw std::runtime_error("could not upload private foliage albedo pixels and alpha mips");
                        texture = std::move(replacement);
                        next.PrivateAlbedos.insert_or_assign(published, texture);
                    };
                    const auto alphaStart = std::chrono::steady_clock::now();
                    // A cutoff edit replaces the part textures here, so the resident
                    // mean measured at the previous cutoff no longer describes them.
                    if (!Math::BitwiseEqual(data.AlphaCutoff, layer.AlphaCutoff))
                        data.HasResidentCanopyMean = false;
                    privatize(data.AlbedoTexture);
                    for (auto* parts : { &data.MeshParts, &data.MiddleParts })
                        for (auto& part : *parts)
                            privatize(part.Albedo);
                    next.Staged->m_RebuildTimings.AlphaCoverageMs += std::chrono::duration<f64, std::milli>(
                                                                         std::chrono::steady_clock::now() - alphaStart)
                                                                         .count();
                    next.Input->Specs[index] = next.Staged->PrepareLayerRenderData(data, layer);
                    if (next.Input->Specs[index].Representation == FoliageRepresentation::Unsupported)
                        throw std::runtime_error("no drawable foliage representation could be prepared; retaining the published generation");
                }
                else
                    data.AlphaCoverage.Reset();
                return; // one resource layer per frame; visibility stays whole
            }
            if (next.Synchronous && !next.Ready)
            {
                RunForestPreparation([&]()
                                     { next.Ready = PrepareFoliageGeneration(next.Input); });
                if (!next.Ready)
                    throw std::runtime_error("forest generation produced no replacement");
                next.Staged->m_Canonical = next.Ready->Canonical;
            }
            if (!next.Synchronous && !next.Launched)
            {
                // Coalesce rapid edits. An abandoned worker must drain before
                // another large registry working set is allocated.
                if (m_RebuildLoads.AbandonedRunningCount() != 0)
                    return;
                auto input = next.Input;
                m_RebuildLoads.Launch("PrepareFoliageGeneration", next.Serial, input, [input]() mutable -> Ref<FFoliageGenerationPayload>
                                      {
                                          try { return PrepareFoliageGeneration(input); }
                                          catch (const std::exception& error)
                                          {
                                              input->IdentityCopied.store(true, std::memory_order_release);
                                              OLO_CORE_ERROR("Foliage CPU generation failed: {}", error.what());
                                              return {};
                                          }
                                          catch (...)
                                          {
                                              input->IdentityCopied.store(true, std::memory_order_release);
                                              OLO_CORE_ERROR("Foliage CPU generation failed with an unknown exception");
                                              return {};
                                          } }, std::nullopt);
                next.Launched = true;
                return;
            }
            if (!next.Ready)
            {
                TArray<FRebuildLoadRecord> completed;
                m_RebuildLoads.ExtractCompleted(completed);
                if (completed.IsEmpty())
                    return;
                for (auto& record : completed)
                    if (record.Key == next.Serial)
                        next.Ready = record.Task.GetResult();
                RetireRebuildRecords(std::move(completed));
                if (!next.Ready)
                    throw std::runtime_error("foliage CPU preparation produced no replacement");
                next.Staged->m_Canonical = next.Ready->Canonical;
            }
            if (!next.Ready->Table)
                throw std::runtime_error("the plants could not be put into a tree table");
            // Fresh backing has no old draw reader. No in-place update waits, and an edit
            // that is not synchronous transfers at most 2 MiB a frame.
            const auto started = std::chrono::steady_clock::now();
            const auto& table = next.Ready->Table;
            auto& staged = next.Staged->m_Table;
            const bool empty = table->GetHeader().RowCount == 0;
            if (!empty)
            {
                // Only what the cameras that are looking now can see; the first view adds the rest.
                const u64 frame = Renderer3D::GetPhysicalFrameSerial();
                TArray<f32> reaches;
                LayerReaches(next.Staged->m_Layers, next.Ready->Layers, reaches);
                const auto eyes = m_Table.GetResidency().GetLiveEyes(frame);
                if (!staged.IsValid() &&
                    !staged.Create(table, { reaches.GetData(), static_cast<sizet>(reaches.Num()) },
                                   { eyes.GetData(), static_cast<sizet>(eyes.Num()) }, frame))
                    throw std::runtime_error("the tree table allocation failed");
                constexpr u64 kUploadBytesPerFrame = 2u * 1024u * 1024u;
                const bool refused = std::exchange(m_RefuseForestLayer, -1) >= 0;
                if (refused || !staged.Advance(kUploadBytesPerFrame))
                    throw std::runtime_error("the tree table transfer failed");
            }
            next.Staged->m_RebuildTimings.InstanceUploadMs += std::chrono::duration<f64, std::milli>(
                                                                  std::chrono::steady_clock::now() - started)
                                                                  .count();
            if (!empty && !staged.IsWritten())
                return;
            for (i32 index = 0; index < next.Ready->Layers.Num(); ++index)
            {
                auto& data = next.Staged->m_Layers[index];
                const auto& generated = next.Ready->Layers[index];
                data.InstanceCount = generated.InstanceCount;
                data.Bounds = generated.Bounds;
                data.PlantReach = generated.PlantReach;
                next.Staged->RebuildVertexArrays(data);
            }
            PublishRebuild();
        }
        catch (const std::exception& error)
        {
            OLO_CORE_ERROR("Foliage replacement failed: {}", error.what());
            m_RequestedSource = {};
            if (m_Rebuild && m_Rebuild->Input->Masks.Forest)
            {
                m_RetryLayers = m_Rebuild->Input->Layers;
                m_CanopyRetryFrames = 60;
            }
            CancelRebuild();
        }
    }

    void FoliageRenderer::RefreshStreamingRepresentations(const TArray<FoliageLayer>& authored)
    {
        const TArray<FoliageLayer>& layers = WithKinds(authored);
        FenceIdentityReaders();
        m_Canonical->Registry.BeginMetadataUpdate();
        for (i32 index = 0; index < layers.Num(); ++index)
        {
            const auto& layer = layers[index];
            if (!layer.Enabled || layer.Density <= 0.0f || index >= m_Layers.Num())
                continue;
            auto& data = m_Layers[index];
            const auto spec = PrepareLayerRenderData(data, layer);
            if (!m_Canonical->Registry.UpdateLayerMetadata(static_cast<u32>(index), layer, spec.Representation,
                                                           spec.VariantUnavailable, spec.BoundsProfile))
                continue;
            const auto& records = m_Canonical->Registry.GetRecords();
            bool first = true;
            data.PlantReach = 0;
            for (const auto& record : records)
            {
                if (record.m_LayerIndex != static_cast<u32>(index))
                    continue;
                data.Bounds = first ? record.m_LocalBounds : data.Bounds.Union(record.m_LocalBounds);
                first = false;
                const auto reach = glm::max(record.m_LocalBounds.Max - record.m_Position, record.m_Position - record.m_LocalBounds.Min);
                data.PlantReach = std::max({ data.PlantReach, reach.x, reach.y, reach.z });
            }
        }
        m_ReflectionSplit.Valid = false;
        m_WindHistory.Reset();
        // PrepareLayerRenderData retries a failed impostor bake.
        RequestCanopyResyncForDrawnRepresentations(layers);
    }

    void FoliageRenderer::RequestCanopyResyncForDrawnRepresentations(const TArray<FoliageLayer>& layers)
    {
        // A first bake that failed draws the card under a mesh-coloured canopy, and
        // a retried bake that succeeded draws the mesh under the card's colour:
        // resync those layers from what is drawn now. Streamed mesh layers follow
        // their own residency revisions instead, except a resident mesh with no band.
        // A layer that draws only its atlas (impostor-only, or an eager mesh that
        // failed or has no band) chose its canopy source before staging (re)baked
        // that atlas, e.g. reading the card PNG from disk while the bake drew the
        // resident card: resync when the published mean is not the one the bake
        // recorded. BuildCanopyLayerTextureSources then publishes the recorded mean.
        auto drawsOnlyAtlas = [this](const LayerRenderData& live, const FoliageLayer& layer) -> bool
        {
            if (!live.QuadVBO)
                return false;
            // A resident streamed mesh with no band draws its atlas even while the
            // re-bake of a cutoff edit is deferred: BuildCanopyLayerTextureSources
            // publishes that atlas's own mean, which publishedOtherMean compares.
            if (m_StreamingEnabled && layer.UseAuthoredMesh && layer.UseImpostor && live.Impostor.IsValid() &&
                live.MeshRequested && live.MeshGeometryPath == layer.MeshPath && !live.MeshParts.IsEmpty() &&
                live.MeshViewDistance <= 0.0f)
                return true;
            if (!IsImpostorUpToDate(live, layer))
                return false;
            if (layer.UseAuthoredMesh)
                return live.MeshRequested && live.MeshGeometryPath == layer.MeshPath &&
                       (live.MeshParts.IsEmpty() || live.MeshViewDistance <= 0.0f);
            return !live.MeshRequested;
        };
        auto publishedOtherMean = [this](i32 index, const LayerRenderData& live, const FoliageLayer& layer) -> bool
        {
            // An enabled layer with no cached mean published an unmeasured fallback
            // (a failed readback past the refusal limit), never this atlas's mean.
            const auto published = m_Canopy.GetCachedTextureMean(index);
            if (!published)
                return true;
            // Within one 8-bit step is rounding between a disk decode and a resident
            // readback of the same image. A larger gap costs one resync: the source
            // then publishes this same mean itself, so the check cannot repeat.
            constexpr f32 tolerance = 1.0f / 255.0f;
            // A failed readback is no colour: it cannot show the published mean is
            // wrong, and a resync on it could replace a measured mean with white.
            bool readbackFailed = false;
            const glm::vec4 atlasMean = BakedAtlasCanopyMean(live, layer, &readbackFailed);
            if (readbackFailed)
            {
                OLO_CORE_WARN("FoliageRenderer: a texture readback to check layer '{}''s canopy mean failed; "
                              "the canopy keeps its published mean",
                              layer.Name.ToView());
                return false;
            }
            const glm::vec4 delta = glm::abs(*published - atlasMean);
            return (published->a >= 0.5f) != (atlasMean.a >= 0.5f) ||
                   glm::any(glm::greaterThan(glm::vec3(delta), glm::vec3(tolerance)));
        };
        // An atlas whose mean is still pending keeps the resync pending, and
        // SyncCanopyIfNeeded measures it again before it publishes anything.
        const bool measuredAll = MeasurePendingImpostorCanopyMeans(/*consumeRetry=*/false);
        if (m_Canopy.IsEmpty())
            return;
        if (!measuredAll)
        {
            m_CanopyNeedsResync = true;
            return;
        }
        for (i32 index = 0; index < layers.Num() && index < m_Layers.Num(); ++index)
        {
            const auto& layer = layers[index];
            const auto& live = m_Layers[index];
            // A resident streamed mesh with no band draws its atlas or card, which
            // staging may have (re)baked after the source was chosen.
            const bool streamedMesh = m_StreamingEnabled && layer.UseAuthoredMesh && !layer.MeshPath.IsEmpty();
            const bool streamedHiddenBand = streamedMesh && live.MeshRequested &&
                                            live.MeshGeometryPath == layer.MeshPath && !live.MeshParts.IsEmpty() &&
                                            live.MeshViewDistance <= 0.0f;
            if ((streamedMesh && !streamedHiddenBand) || !layer.Enabled || !(layer.Density > 0.0f))
                continue;
            // A canopy tinted with a replaced atlas's baked tint, or a drawn stale
            // atlas whose canopy took the layer's tint, follows what is drawn now.
            const bool drawsBakedTint = streamedHiddenBand && layer.UseImpostor && live.Impostor.IsValid() &&
                                        !Math::BitwiseEqual(live.ImpostorBakedBaseColor, layer.BaseColor);
            if (DrawsCardFallback(live, layer) != live.CanopyUsesCardFallback ||
                drawsBakedTint != live.CanopyUsesBakedTint ||
                (drawsOnlyAtlas(live, layer) && publishedOtherMean(index, live, layer)))
            {
                m_CanopyNeedsResync = true;
                return;
            }
        }
    }

    void FoliageRenderer::ResetCullSizing()
    {
        for (auto& slot : m_CullSlots)
            slot.SizedFor.Reset();
    }

    void FoliageRenderer::RetireCulledViews()
    {
        // A demand in flight was measured on the plants that are gone.
        m_CullDemand.DiscardInFlight();
        for (auto& slot : m_CullSlots)
        {
            slot.Active = false;
            slot.Grow = 0;
        }
        ResetCullSizing();
        m_MainViewCulled = false;
    }

    u32 FoliageRenderer::GetCullSizingPlantCount(u32 layerIndex) const
    {
        const auto& source = m_Table.GetSource();
        if (!source || layerIndex >= source->GetHeader().LayerCount)
            return 0;
        u32 plants = 0;
        for (const FFoliageTreeTile& tile : source->GetTiles(layerIndex))
            plants += tile.Plants;
        return plants;
    }

    f32 FoliageRenderer::GetPlantSeed(const FoliageInstanceRecord& record) const
    {
        const auto& source = m_Table.GetSource();
        if (!source || record.m_LayerIndex >= source->GetHeader().LayerCount)
            return 0.0f;
        const auto& layer = source->GetLayers()[static_cast<i32>(record.m_LayerIndex)];
        return FoliageTreeTable::SeedOf(record, layer.ChunkSize / static_cast<f32>(FoliageTreeTable::kChunkCells), layer.Salt);
    }

    void FoliageRenderer::PublishRebuild()
    {
        auto next = std::move(*m_Rebuild);
        m_Rebuild.reset();
        const bool visibleChanged = next.ClearingChanged || m_PublishedLayers != next.Input->Layers ||
                                    !Math::BitwiseEqual(m_CasterDistance, next.Staged->m_CasterDistance) ||
                                    !m_Canopy.HasSameVisibleSurface(next.Staged->m_Canopy) ||
                                    m_Canonical->Registry.GetGeneration() != next.Ready->Canonical->Registry.GetGeneration();
        for (i32 index = 0; index < next.Staged->m_Layers.Num(); ++index)
        {
            auto& atlas = next.Staged->m_Layers[index].Impostor;
            if (atlas.IsValid() && atlas.BudgetNode == AtlasAllocator::kInvalidNode && index < m_Layers.Num())
            {
                atlas.BudgetNode = next.BorrowedAtlasNodes[index];
                m_Layers[index].Impostor.BudgetNode = AtlasAllocator::kInvalidNode;
            }
        }
        for (auto& layer : m_Layers)
            ImpostorBaker::Free(layer.Impostor);
        m_Layers = std::move(next.Staged->m_Layers);
        m_Canopy = std::move(next.Staged->m_Canopy);
        m_CanopyNeedsResync = false;
        m_CanopyResyncRetryFrames = 0;
        // A published canopy ends any run of readback refusals, including one whose
        // fallback was refused at upload and retried (that keeps the exhausted count).
        m_CanopyReadbackRefusals = 0;
        // The canopy was prepared before staging loaded meshes and baked impostors.
        RequestCanopyResyncForDrawnRepresentations(next.Input->Layers);
        m_CasterDistance = next.Staged->m_CasterDistance;
        // Keep the public registry object stable for callers holding its
        // reference across frames; move only the completed backing containers.
        std::swap(m_Canonical->Registry, next.Ready->Canonical->Registry);
        m_Canonical->Registry.SetTerrainTransform(m_TerrainTransform);
        m_Table = std::move(next.Staged->m_Table);
        m_ImpostorDepthShader = next.Staged->m_ImpostorDepthShader;
        // The view slots keep their buffers and lose what they were sized for, or a
        // camera cut after a density increase would be sized from the old plants (#1911). The
        // staged layers have no vertex arrays over them yet.
        RetireCulledViews();
        for (auto& layer : m_Layers)
            for (u32 slot = 0; slot < FoliageGPUCuller::kViewSlotCount; ++slot)
                RebuildCulledVertexArrays(layer, slot);
        if (visibleChanged)
        {
            m_WindHistory.Reset();
            // A rebuild can replace coverage or material as well as poses.
            // Break raster and upscaler history when new pixels can appear,
            // in every view that draws these plants (ADR 0026).
            Renderer3D::InvalidateWorldTemporalHistories();
        }
        m_ReflectionSplit.Valid = false;
        m_RebuildTimings = next.Staged->m_RebuildTimings;
        m_RebuildTimings.PlacementMs += next.Ready->PlacementMs;
        m_RebuildTimings.RegistryMs = next.Ready->RegistryMs;
        m_RebuildTimings.BoundsMs = next.Ready->BoundsMs;
        m_RebuildTimings.CullPreparationMs += next.Ready->CullPreparationMs;
        m_RebuildTimings.TotalMs = m_RebuildTimings.TerrainSnapshotMs + m_RebuildTimings.GeometryMaterialMs + m_RebuildTimings.ImpostorMs +
                                   m_RebuildTimings.AlphaCoverageMs + m_RebuildTimings.InstanceUploadMs +
                                   m_RebuildTimings.PlacementMs + m_RebuildTimings.RegistryMs + m_RebuildTimings.BoundsMs +
                                   m_RebuildTimings.CullPreparationMs;
        if (next.Synchronous)
        {
            m_PublishedHeights = std::move(next.Input->Heights);
            m_PublishedResolution = next.Input->Resolution;
            m_PublishedTerrainSize = { next.Input->WorldSizeX, next.Input->WorldSizeZ, next.Input->HeightScale };
        }
        if (m_PublishedLayers != next.Input->Layers)
            m_Cover.clear(); // an index may name another layer now
        m_PublishedLayers = next.Input->Layers;
        m_PublishedRebuildSerial = next.Serial;
        KeepPublishedMasks(next.Input->Masks);
        m_PublishedEdge = std::move(next.Ready->Edge);
        PreparePlantParent();
        m_RebuildLatencyMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - next.Started).count();
        // Drop the child's alias before scheduling retirement: otherwise a
        // fast retirement task could leave the child as the last CPU owner.
        next.Staged->m_Canonical = Ref<FFoliageCanonicalState>::Create();
        if (LowLevelTasks::FScheduler::Get().GetNumWorkers() > 0)
            (void)Tasks::Launch("RetirePublishedFoliageGeneration", [input = std::move(next.Input), ready = std::move(next.Ready)]() {}, Tasks::ETaskPriority::BackgroundNormal);
    }

    void FoliageRenderer::GenerateInstances(
        const TArray<FoliageLayer>& layers,
        const TerrainData& terrainData,
        const TerrainMaterial* material,
        f32 worldSizeX, f32 worldSizeZ, f32 heightScale)
    {
        (void)RequestRebuild(layers, terrainData, material, worldSizeX, worldSizeZ, heightScale, nullptr, true);
    }

    void FoliageRenderer::GeneratePreparedInstances(
        const TArray<FoliageLayer>& layers, const TerrainData& terrainData, const TerrainMaterial* material,
        f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
        const FoliagePlacement::MaskSnapshot& masks,
        std::chrono::steady_clock::time_point requestStarted,
        f64 terrainSnapshotMs)
    {
        OLO_PROFILE_FUNCTION();
        RendererMemoryOwnerScope foliageOwner("Foliage pinned representations", MemoryLifetime::Asset);

        m_RebuildTimings = {};
        m_RebuildTimings.TerrainSnapshotMs = terrainSnapshotMs;

        FenceIdentityReaders();

        // A shrinking layer list drops the trailing LayerRenderData entries
        // below — free their impostor VRAM budget claims first, or resize()
        // destroying them silently leaks the claims for the rest of the
        // process (issue #718; ImpostorAtlas has no destructor of its own).
        for (sizet i = layers.Num(); i < m_Layers.Num(); ++i)
            ImpostorBaker::Free(m_Layers[i].Impostor);
        m_Layers.SetNum(layers.Num(), EAllowShrinking::No);

        // What each layer draws decides its plants' bounds, so it comes first.
        TArray<FFoliageGenerationLayerSpec> specs;
        specs.SetNum(layers.Num());
        for (i32 index = 0; index < layers.Num(); ++index)
        {
            auto& renderData = m_Layers[index];
            if (layers[index].Enabled && layers[index].Density > 0.0f)
            {
                specs[index] = PrepareLayerRenderData(renderData, layers[index]);
                continue;
            }
            // Draws nothing, so the generation gives it no canonical instances:
            // re-enabling the layer issues FRESH ids rather than reviving
            // the old ones, which is the deterministic answer and never a
            // silent reuse. Nor does it draw any texture, so it has no coverage to
            // report — the inspector would otherwise keep judging the
            // textures it drew before it was switched off.
            renderData.AlphaCoverage.Reset();
            renderData.AlphaCoverageDirty = true;
        }

        // The worker's own preparation, on this thread: one generator, one identity pass and one
        // table builder whichever way a rebuild was asked for.
        auto input = Ref<FFoliageGenerationInput>::Create();
        input->Layers = layers;
        input->Heights = terrainData.GetHeightData();
        input->Masks = masks;
        input->Specs = std::move(specs);
        input->Previous = m_Canonical;
        input->Resolution = terrainData.GetResolution();
        input->WorldSizeX = worldSizeX;
        input->WorldSizeZ = worldSizeZ;
        input->HeightScale = heightScale;
        auto ready = PrepareFoliageGeneration(input);
        OLO_CORE_ASSERT(ready, "a generation that nobody cancels has a result");
        m_RebuildTimings.PlacementMs = ready->PlacementMs;
        m_RebuildTimings.RegistryMs = ready->RegistryMs;
        m_RebuildTimings.BoundsMs = ready->BoundsMs;
        m_RebuildTimings.CullPreparationMs = ready->CullPreparationMs;

        const auto uploadStart = std::chrono::steady_clock::now();
        for (i32 index = 0; index < m_Layers.Num(); ++index)
        {
            auto& data = m_Layers[index];
            data.InstanceCount = ready->Table ? ready->Layers[index].InstanceCount : 0u;
            data.Bounds = ready->Layers[index].Bounds;
            data.PlantReach = ready->Layers[index].PlantReach;
            if (data.AllRefs)
            {
                data.AllRefs.Reset();
                RebuildVertexArrays(data);
            }
        }
        // EnsureTreeTable below makes the buffer, and with the next view again should that fail.
        m_Table.SetSource(ready->Table && ready->Table->GetHeader().RowCount > 0 ? ready->Table : Ref<FFoliageTreeTable>{});
        RetireCulledViews();
        m_RebuildTimings.InstanceUploadMs = std::chrono::duration<f64, std::milli>(
                                                std::chrono::steady_clock::now() - uploadStart)
                                                .count();

        const f32 nextCasterDistance = masks.Forest ? masks.Forest->CasterDistance : 0.0f;
        const bool visibleChanged = m_PublishedLayers != layers ||
                                    m_RequestedSource.ClearingRevision != terrainData.GetClearingRevision() ||
                                    !m_Canopy.IsEmpty() ||
                                    !Math::BitwiseEqual(m_CasterDistance, nextCasterDistance) ||
                                    m_Canonical->Registry.GetGeneration() != ready->Canonical->Registry.GetGeneration();
        // Keep the public registry object stable for callers holding its reference; only
        // the containers move.
        std::swap(m_Canonical->Registry, ready->Canonical->Registry);
        m_Canonical->Registry.SetTerrainTransform(m_TerrainTransform);
        PreparePlantParent();
        m_RebuildTimings.TotalMs = std::chrono::duration<f64, std::milli>(
                                       std::chrono::steady_clock::now() - requestStarted)
                                       .count();
        m_RebuildLatencyMs = m_RebuildTimings.TotalMs;
        m_PublishedHeights = std::move(input->Heights);
        if (m_PublishedLayers != layers)
            m_Cover.clear(); // an index may name another layer now
        m_PublishedLayers = layers;
        KeepPublishedMasks(input->Masks);
        m_PublishedEdge = std::move(ready->Edge);
        m_PublishedResolution = input->Resolution;
        m_PublishedTerrainSize = glm::vec3(worldSizeX, worldSizeZ, heightScale);
        m_PublishedRebuildSerial = m_NextRebuildSerial++;
        m_Canopy = {};
        m_CanopyNeedsResync = false;
        m_CasterDistance = nextCasterDistance;
        m_ReflectionSplit.Valid = false;
        RecordTerrainSources(terrainData, material, worldSizeX, worldSizeZ, heightScale);
        if (visibleChanged)
        {
            m_WindHistory.Reset();
            Renderer3D::InvalidateWorldTemporalHistories();
        }
        if (LowLevelTasks::FScheduler::Get().GetNumWorkers() > 0)
            (void)Tasks::Launch("RetireSynchronousFoliageGeneration", [input = std::move(input), ready = std::move(ready)]() {}, Tasks::ETaskPriority::BackgroundNormal);
    }

    void FoliageRenderer::ClearInstances()
    {
        m_PlantParent.Reset();
        m_LastStagedFrame = ~0ull;
        const bool hadVisibleFoliage = GetTotalInstanceCount() != 0u || !m_Canopy.IsEmpty();
        m_Canopy = {};
        m_CanopyNeedsResync = false;
        m_CanopyResyncRetryFrames = 0;
        m_CasterDistance = 0.0f;
        m_CanopyRetryFrames = 0;
        m_PendingHeightEdit.reset();
        m_HeightEditRevisionChange.reset();
        m_HeightEditRevisionBroken = false;
        m_HeightEditSplatmapChange.reset();
        m_RetryLayers.Reset();
        m_CanopyReadbackRefusals = 0;
        // Nothing retries a pending atlas mean until the next rebuild: measure it
        // now, or drop it with the textures it holds.
        for (auto& layer : m_Layers)
            SettleImpostorCanopyMean(layer);
        if (hadVisibleFoliage)
            Renderer3D::InvalidateWorldTemporalHistories();
        CancelRebuild();
        FenceIdentityReaders();
        if (m_StreamingEnabled)
        {
            // Disabled and empty components bypass UpdateStreamingResidency.
            // Release their detail and reservations here; abandoned workers
            // keep their staging charge until their immutable payload is gone.
            m_StreamingLoads.ReapAbandoned();
            const bool hadDetail = !m_StreamingLayers.empty();
            for (auto& [index, state] : m_StreamingLayers)
                DropStreamingLayer(state);
            m_StreamingLayers.clear();
            for (auto& layer : m_Layers)
                EvictStreamingMesh(layer);
            if (hadDetail)
                m_WindHistory.Reset();
        }
        if (!m_Canonical->Registry.GetRecords().IsEmpty() || m_Canonical->Registry.GetCensus() != FoliageCensus{})
        {
            auto retired = Ref<FFoliageCanonicalState>::Create();
            retired->Registry.SeedRebuildIdentity(m_Canonical->Registry, false);
            std::swap(m_Canonical->Registry, retired->Registry);
            m_Canonical->Registry.SetTerrainTransform(m_TerrainTransform);
            if (LowLevelTasks::FScheduler::Get().GetNumWorkers() > 0)
                (void)Tasks::Launch("RetireClearedFoliageGeneration", [retired = std::move(retired)]() {}, Tasks::ETaskPriority::BackgroundNormal);
        }
        // The table and every view slot's refs name plants that are gone.
        m_Table.SetSource({});
        m_Cover.clear();
        RetireCulledViews();
        for (auto& layer : m_Layers)
        {
            layer.InstanceCount = 0;
            layer.AllRefs.Reset();
        }
        if (m_StreamingEnabled)
            RefreshStreamingStats();
    }

    void FoliageRenderer::PreparePlantParent()
    {
        if (GetTotalInstanceCount() == 0)
        {
            m_PlantParent.Reset();
            return;
        }
        if (!m_PlantParent)
            m_PlantParent = StorageBuffer::Create(sizeof(GPUScenePlantParent), ShaderBindingLayout::SSBO_INSTANCE_CULL_INPUT);
        if (!m_PlantParent)
            return;
        // Direct rendering outside Scene has no extraction. Seed a stationary
        // parent. Scene replaces it from the resolved record before replay.
        const auto relative = MakeModelRelative(m_TerrainTransform, Renderer3D::GetRenderOrigin());
        const GPUScenePlantParent parent{ relative, relative, glm::transpose(glm::inverse(relative)), {} };
        m_PlantParent->SetData(&parent, sizeof(parent));
        (void)EnsureTreeTable();
    }

    void FoliageRenderer::LayerReaches(const TArray<LayerRenderData>& layers, const TArray<FFoliageGeneratedLayer>& generated,
                                       TArray<f32>& out)
    {
        // No view draws a plant farther from the main eye than this, a shadow view included.
        out.Reset();
        for (i32 i = 0; i < layers.Num(); ++i)
        {
            const u32 plants = i < generated.Num() ? generated[i].InstanceCount : layers[i].InstanceCount;
            out.Add(plants > 0 ? std::max(layers[i].ViewDistance, 0.0f) : -1.0f);
        }
    }

    bool FoliageRenderer::RequireTreeTiles(const FoliageGPUCuller::ViewInputs& inputs)
    {
        LayerReaches(m_Layers, {}, m_LayerReaches);
        const FFoliageTileResidency::FEye eye{ inputs.DistanceOrigin, inputs.MinStretch };
        if (m_Table.Require(eye, { m_LayerReaches.GetData(), static_cast<sizet>(m_LayerReaches.Num()) }, Renderer3D::GetPhysicalFrameSerial()))
            return true;
        // It said why. EnsureTreeTable starts a new buffer with the next view.
        return false;
    }

    bool FoliageRenderer::EnsureTreeTable()
    {
        Ref<FFoliageTreeTable> source = m_Table.GetSource();
        if (!source || source->GetHeader().RowCount == 0)
            return false;
        // A transfer that failed is tried again: a temporary allocation failure must not
        // hide a whole generation.
        if (!m_Table.IsValid())
        {
            const u64 frame = Renderer3D::GetPhysicalFrameSerial();
            LayerReaches(m_Layers, {}, m_LayerReaches);
            const auto eyes = m_Table.GetResidency().GetLiveEyes(frame);
            if (!m_Table.Create(source, { m_LayerReaches.GetData(), static_cast<sizet>(m_LayerReaches.Num()) },
                                { eyes.GetData(), static_cast<sizet>(eyes.Num()) }, frame))
                return false;
            if (!m_Table.Advance(std::numeric_limits<u64>::max()))
            {
                m_Table.DropBuffer();
                return false;
            }
        }
        // A mesh going resident, or leaving, changes what a layer's plants occupy. That is one
        // 64-byte record; the plants and chunks do not depend on it.
        const auto layers = static_cast<u32>(std::min(m_Layers.Num(), source->GetLayers().Num()));
        for (u32 i = 0; i < layers; ++i)
        {
            const auto& layer = m_Layers[static_cast<i32>(i)];
            if (layer.InstanceCount == 0 || m_Cover.contains(static_cast<i32>(i)) || !source->SetProfile(i, layer.BoundsProfile))
                continue;
            ResetCullSizing();
            if (!m_Table.WriteLayer(i))
                return false; // the whole table is written again with the next view
        }
        return true;
    }

    void FoliageRenderer::StageGPUScene(u64 owner)
    {
        if (!m_PlantParent)
            PreparePlantParent();
        else
            (void)EnsureTreeTable(); // CullForView may be disabled. Preserve the staged parent.
        if (!m_PlantParent)
            return;
        // Later views must use the same local endpoints. A reset, a missing
        // physical frame or a new owner invalidates the prior generation.
        const u64 frame = Renderer3D::GetPhysicalFrameSerial();
        const u64 reset = Renderer3D::GetLastPoseHistoryResetFrame();
        if (m_LastStagedFrame != frame)
        {
            if (m_LastStagedPublication != m_PublishedRebuildSerial && m_LastStagedFrame + 1u == frame &&
                m_PoseResetGeneration == reset)
                m_FirstPublicationFrame = frame;
            m_LastStagedPublication = m_PublishedRebuildSerial;
            m_LastStagedFrame = frame;
            m_PoseResetGeneration = reset;
        }
        Renderer3D::ExtractGPUSceneFoliage(owner, m_TerrainTransform, m_PlantParent, m_FirstPublicationFrame == frame);
    }

    void FoliageRenderer::Render(
        [[maybe_unused]] const Frustum& frustum,
        [[maybe_unused]] const glm::vec3& cameraPos,
        const Ref<Shader>& shader)
    {
        OLO_PROFILE_FUNCTION();

        if (!shader)
        {
            return;
        }

        shader->Bind();
        m_VisibleInstances = 0;

        PreparePlantParent();
        EnsureUncompactedStreams();

        // The main view's position, made render-relative exactly as
        // CommandDispatch makes it for the camera UBO — the hand-over between a
        // plant's mesh and its card is measured from here in every pass.
        const glm::vec3 renderRelativeViewPos =
            MakePositionRelative(CommandDispatch::GetViewPosition(), Renderer3D::GetRenderOrigin());

        TArray<LayerDraw> draws;
        for (auto& layer : m_Layers)
        {
            if (layer.InstanceCount == 0)
                continue;

            const FFoliageResidentTable& table = TableOf(static_cast<i32>(&layer - m_Layers.GetData()));
            if (!m_PlantParent || !table.IsValid())
                continue;
            m_PlantParent->Bind();
            RenderCommand::BindStorageBuffer(19u, table.GetHandle());
            EnumerateLayerDraws(layer, draws);
            for (const auto& draw : draws)
            {
                // Upload per-draw foliage UBO
                ShaderBindingLayout::FoliageUBO foliageUBOData{};
                ApplyFoliageWind(foliageUBOData, layer.WindStrength, layer.WindSpeed, layer.WindWeights, m_Time, m_PrevTime);
                ApplyFoliageWindReach(foliageUBOData, m_TerrainTransform);
                foliageUBOData.ViewDistance = draw.ViewDistance;
                foliageUBOData.FadeStart = draw.FadeStart;
                foliageUBOData.AlphaCutoff = layer.AlphaCutoff;
                foliageUBOData.BaseColor = glm::vec4(layer.BaseColor, 0.0f);
                foliageUBOData.MeshParams = glm::vec4(draw.Level,
                                                      draw.HandoverStart, draw.HandoverEnd, draw.CardNormalLane);
                foliageUBOData.MeshViewPos = glm::vec4(renderRelativeViewPos, draw.FadeStart);
                foliageUBOData.PrevMeshViewPos.w = draw.ViewDistance;
                foliageUBOData.MiddleBand = glm::vec4(draw.MiddleStart, draw.MiddleEnd, 0.0f, 0.0f);
                // The #1237 lanes, from the draw the enumeration packed them on.
                foliageUBOData.LodTransition0 = draw.LodTransition0;
                foliageUBOData.LodTransition1 = draw.LodTransition1;
                // The interaction field (issue #1238). Read from the field
                // itself, exactly as the wind snapshot above is — the set is
                // global per frame, so only the layer's response is per draw.
                ApplyFoliageInteraction(foliageUBOData, layer.InteractionResponse);
                foliageUBOData.InteractionParams.w = ActiveScreenReach(layer);

                // The leaf material (issue #1234). Filled here so this path
                // stays coherent: a default-constructed FoliageUBO would upload
                // LeafSurface.x = 0 — a roughness of zero, i.e. a mirror leaf —
                // rather than the layer's authored value.
                //
                // NOT AT PARITY WITH THE COMMAND PATH, AND SAY SO. Render() has
                // no callers anywhere in the tree today — every foliage draw
                // goes through Renderer3D::DrawFoliageLayer and the command
                // bucket — and unlike that dispatch it binds neither the shadow
                // contract nor the global IBL trio. Reviving it means porting
                // those binds too, or a canopy here lights from whatever a
                // previous draw happened to leave on those slots.
                f32 leafMapFlags = 0.0f;
                if (layer.LeafNormalTexture)
                    leafMapFlags += 1.0f; // OLO_LEAF_MAP_NORMAL
                if (layer.LeafRoughnessTexture)
                    leafMapFlags += 2.0f; // OLO_LEAF_MAP_ROUGHNESS
                if (layer.LeafThicknessTexture)
                    leafMapFlags += 4.0f; // OLO_LEAF_MAP_THICKNESS
                foliageUBOData.LeafSurface = glm::vec4(layer.LeafRoughness, layer.LeafNormalStrength,
                                                       layer.LeafThickness, leafMapFlags);
                foliageUBOData.LeafTransmit =
                    glm::vec4(layer.LeafTransmissionColor * layer.LeafTransmissionStrength,
                              layer.LeafTransmissionStrength);
                foliageUBOData.LeafLobe =
                    glm::vec4(layer.LeafTransmissionDistortion, layer.LeafTransmissionPower,
                              layer.LeafTransmissionWrap, layer.LeafTransmissionAmbient);
                // This path never writes a G-Buffer, so no slot is interned for
                // it: the forward program carries the lobe in the two lanes
                // above and reads no slot. kFoliageLeafSlotNone says so.
                {
                    // The deferred pass's own ladder controls (issue #1336):
                    // .y IBL bound, .z IBL intensity, .w probe volume.
                    const glm::vec4 ladderControls = DeferredLightingPass::AmbientLadderControls();
                    foliageUBOData.LeafIds = glm::vec4(static_cast<f32>(kFoliageLeafSlotNone), ladderControls.x,
                                                       ladderControls.z, ladderControls.y);
                }

                // The leaf maps, through the SAME seam the albedo goes through
                // below — a direct Texture::Bind is invisible to the heap.
                if (layer.LeafNormalTexture)
                    HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_NORMAL,
                                                     layer.LeafNormalTexture->GetRHIHandle(),
                                                     RHI::HeapSlotLifetime::Persistent);
                if (layer.LeafRoughnessTexture)
                    HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_ROUGHNESS,
                                                     layer.LeafRoughnessTexture->GetRHIHandle(),
                                                     RHI::HeapSlotLifetime::Persistent);
                if (layer.LeafThicknessTexture)
                    HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_METALLIC,
                                                     layer.LeafThicknessTexture->GetRHIHandle(),
                                                     RHI::HeapSlotLifetime::Persistent);

                auto foliageUBO = Renderer3D::GetFoliageUBO();
                foliageUBO->SetData(&foliageUBOData, ShaderBindingLayout::FoliageUBO::GetSize());

                // Bind albedo texture. THROUGH THE SEAM, not Texture::Bind — a direct
                // bind is invisible to the heap, so a converted Foliage_Instance would
                // read an offset nobody staged (issue #691). Persistent: the
                // atlas is asset-owned and outlives the frame.
                if (draw.Albedo)
                {
                    HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_DIFFUSE,
                                                     draw.Albedo->GetRHIHandle(),
                                                     RHI::HeapSlotLifetime::Persistent);
                }

                draw.VAO->Bind();
                HeapBinding::FlushOffsets();
                RenderCommand::DrawIndexedInstancedRaw(draw.VAO->GetRHIHandle(), draw.IndexCount,
                                                       draw.BaseIndex, layer.InstanceCount);
            }
            m_VisibleInstances += layer.InstanceCount;
        }
    }

    BoundingBox FoliageRenderer::GetShadowBounds() const
    {
        BoundingBox bounds = NoBounds;
        for (const auto& layer : m_Layers)
        {
            if (layer.InstanceCount == 0 || !layer.CastShadows)
                continue;
            const auto world = layer.Bounds.Transform(m_TerrainTransform);
            bounds = bounds.Min.x >= std::numeric_limits<f32>::max() ? world : bounds.Union(world);
        }
        return bounds;
    }

    f32 FoliageRenderer::GetShadowPlantReach() const
    {
        f32 reach = 0.0f;
        for (const auto& layer : m_Layers)
        {
            if (layer.InstanceCount != 0 && layer.CastShadows)
                reach = std::max(reach, layer.PlantReach);
        }
        return reach * FoliageShadowInvalidation::StretchBound(m_TerrainTransform) + GetShadowMaximumDisplacement();
    }

    u64 FoliageRenderer::GetShadowRevision() const
    {
        // FNV-1a over everything that changes what the shadow draw or its cull
        // produces without the plants moving (#1580). A parameter missed here
        // leaves a stale shadow in the cached coarse levels until the rotation
        // reaches them, so this errs toward including.
        u64 h = 1469598103934665603ull;
        const auto mix = [&h](const void* bytes, sizet size)
        {
            const auto* p = static_cast<const u8*>(bytes);
            for (sizet i = 0; i < size; ++i)
                h = (h ^ p[i]) * 1099511628211ull;
        };
        const u64 generation = m_Canonical->Registry.GetGeneration();
        mix(&generation, sizeof(generation));
        mix(&m_CasterDistance, sizeof(m_CasterDistance));
        mix(&m_TerrainTransform, sizeof(m_TerrainTransform));
        for (i32 index = 0; index < m_Layers.Num(); ++index)
        {
            const auto& layer = m_Layers[index];
            const FoliageLod::Params lod = ActiveLod(layer);
            const glm::vec4 lod0 = FoliageLodTransition0(lod);
            const glm::vec4 lod1 = FoliageLodTransition1(lod);
            // The last two are what the shadow draw skips or picks its program by: a layer
            // whose plant table failed to allocate casts nothing, and one whose impostor is
            // not baked casts its card, until a later retry succeeds.
            const std::array<u8, 6> flags{ static_cast<u8>(layer.CastShadows), static_cast<u8>(layer.UseImpostor),
                                           static_cast<u8>(layer.MeshVBO != nullptr),
                                           static_cast<u8>(layer.CardUsesMeshBake),
                                           static_cast<u8>(m_PlantParent && TableOf(index).IsValid()),
                                           static_cast<u8>(layer.Impostor.IsValid()) };
            mix(flags.data(), flags.size());
            mix(&layer.InstanceCount, sizeof(layer.InstanceCount));
            mix(&layer.ViewDistance, sizeof(layer.ViewDistance));
            mix(&layer.FadeStartDistance, sizeof(layer.FadeStartDistance));
            mix(&layer.MeshViewDistance, sizeof(layer.MeshViewDistance));
            mix(&layer.MeshFadeStartDistance, sizeof(layer.MeshFadeStartDistance));
            mix(&layer.MiddleMeshDistance, sizeof(layer.MiddleMeshDistance));
            mix(&layer.MiddleMeshFadeStartDistance, sizeof(layer.MiddleMeshFadeStartDistance));
            mix(&layer.MiddleIndexCount, sizeof(layer.MiddleIndexCount));
            // Ground cover follows the camera and has no part in the registry's generation.
            if (layer.CastShadows && m_Cover.contains(index))
                mix(&m_CoverRevision, sizeof(m_CoverRevision));
            mix(&layer.ImpostorStartDistance, sizeof(layer.ImpostorStartDistance));
            mix(&layer.ImpostorTransitionBand, sizeof(layer.ImpostorTransitionBand));
            mix(&layer.AlphaCutoff, sizeof(layer.AlphaCutoff));
            mix(&layer.WindStrength, sizeof(layer.WindStrength));
            mix(&layer.WindSpeed, sizeof(layer.WindSpeed));
            mix(&layer.WindWeights, sizeof(layer.WindWeights));
            mix(&layer.InteractionResponse, sizeof(layer.InteractionResponse));
            mix(&lod0, sizeof(lod0));
            mix(&lod1, sizeof(lod1));
            // What the draws and the cull take, so a zoom and the lever count too.
            const f32 screenReach = ActiveScreenReach(layer);
            mix(&screenReach, sizeof(screenReach));
            const void* albedo = layer.AlbedoTexture.Raw();
            mix(&albedo, sizeof(albedo));
        }
        return h;
    }

    f32 FoliageRenderer::GetShadowMaximumDisplacement() const
    {
        // The same declared bounds CollectVsmInvalidations reads, in world
        // metres: the wind, plus the interaction push while any influence is
        // live (it is exactly zero otherwise).
        const f32 terrainScale = FoliageShadowInvalidation::StretchBound(m_TerrainTransform);
        const bool interacting = FoliageInteractionField::GetActiveCount() > 0u;
        f32 displacement = 0.0f;
        for (const auto& layer : m_Layers)
        {
            if (layer.InstanceCount == 0 || !layer.CastShadows)
                continue;
            f32 layerDisplacement = layer.BoundsProfile.m_WindDisplacement;
            if (interacting)
                layerDisplacement += layer.BoundsProfile.m_InteractionDisplacement;
            displacement = std::max(displacement, layerDisplacement * terrainScale);
        }
        return displacement;
    }

    void FoliageRenderer::CollectVsmInvalidations(const VsmInvalidationInputs& inputs, TArray<VsmInvalidation>& out) const
    {
        OLO_PROFILE_FUNCTION();
        namespace FSI = FoliageShadowInvalidation;
        out.Reset();
        const auto levelCount = static_cast<u32>(inputs.TexelWorldSizes.size());
        if (levelCount == 0u)
            return;
        const u32 allLevels = levelCount >= 32u ? ~0u : (1u << levelCount) - 1u;

        // Per layer: the levels its WIND can be resolved in, invalidated every
        // frame across its whole footprint. The union of what is left over is
        // the set the rotation walks.
        struct LayerPlan
        {
            BoundingBox World;
            u32 Wind = 0u;
            u32 EyeLevels = 0u;
        };
        TArray<LayerPlan> plans;
        u32 coarseUnion = 0u;
        f32 interactionBound = 0.0f;
        f32 plantReach = 0.0f;
        BoundingBox footprint = NoBounds;
        // Terrain-local lengths into world ones. Every authored terrain is
        // rigid; the stretch bound keeps a scaled or sheared one conservative.
        const f32 terrainScale = FoliageShadowInvalidation::StretchBound(m_TerrainTransform);
        for (const auto& layer : m_Layers)
        {
            if (layer.InstanceCount == 0 || !layer.CastShadows)
                continue;
            LayerPlan plan;
            plan.World = layer.Bounds.Transform(m_TerrainTransform);
            const f32 wind = layer.BoundsProfile.m_WindDisplacement * terrainScale;
            plan.Wind = FSI::LevelsFinerThan(inputs.TexelWorldSizes, wind);
            // A moved eye changes density fades, mesh/card hand-overs and card
            // facing within the layer's view distance, none of which the
            // displacement bound describes. Refresh the levels a receiver out
            // to twice that distance selects (shadows cast long at a low sun),
            // plus the next coarser one the marker also backs as a fallback.
            // ViewDistance is world metres already (the cull compares it with
            // the eye distance), so it takes no terrain scale.
            if (inputs.EyeMoved)
            {
                const i32 level = VirtualShadowMap::SelectClipLevel(2.0f * layer.ViewDistance,
                                                                    inputs.Clip0HalfExtent, inputs.ClipSelectionBias);
                plan.EyeLevels = FSI::LevelsUpTo(level + 1, levelCount);
            }
            coarseUnion |= allLevels & ~plan.Wind;
            interactionBound =
                std::max(interactionBound, wind + layer.BoundsProfile.m_InteractionDisplacement * terrainScale);
            plantReach = std::max(plantReach, layer.PlantReach * terrainScale);
            footprint = footprint.Min.x >= std::numeric_limits<f32>::max() ? plan.World : footprint.Union(plan.World);
            plans.Add(plan);
        }
        if (plans.IsEmpty())
        {
            m_PreviousInfluenceBoxes.Reset();
            return;
        }

        const u32 refresh = FSI::CoarseRefreshLevel(coarseUnion, inputs.Frame);
        // A shadow cull slot grew: the frames before it drew short, so every
        // level is redrawn once rather than keeping those pages.
        const u32 afterGrow = std::exchange(m_VsmRefreshAfterShadowGrow, false) ? allLevels : 0u;
        for (const LayerPlan& plan : plans)
        {
            const u32 mask = (plan.Wind | plan.EyeLevels | (refresh & ~plan.Wind) | afterGrow) & allLevels;
            if (mask != 0u)
                out.Add({ plan.World, mask });
        }

        // Around each live interaction influence: the levels wind PLUS the
        // interaction bound can be resolved in -- the only place the
        // interaction moves anything, since its contribution is exactly zero
        // outside the cylinder. Last frame's boxes once more, so an influence
        // that moved on or retired leaves no bend baked into a page.
        TArray<BoundingBox> influenceBoxes;
        const u32 interactionLevels = FSI::LevelsFinerThan(inputs.TexelWorldSizes, interactionBound);
        if (interactionLevels != 0u && FoliageInteractionField::GetActiveCount() > 0u)
        {
            const auto field = FoliageInteractionField::GetGPUData();
            const u32 count = std::min(static_cast<u32>(field.Params.x + 0.5f), kFoliageInteractionSlots);
            for (u32 i = 0; i < count; ++i)
            {
                const auto& slot = field.Slots[i];
                if (!(slot.Center.w > 0.0f))
                    continue;
                const BoundingBox box = FSI::InfluenceBounds(glm::vec3(slot.Center), glm::vec3(slot.PrevCenter),
                                                             slot.Center.w, slot.PrevCenter.w,
                                                             plantReach + interactionBound);
                const bool overlaps = box.Max.x >= footprint.Min.x && box.Min.x <= footprint.Max.x &&
                                      box.Max.y >= footprint.Min.y && box.Min.y <= footprint.Max.y &&
                                      box.Max.z >= footprint.Min.z && box.Min.z <= footprint.Max.z;
                if (overlaps)
                    influenceBoxes.Add(box);
            }
        }
        for (const BoundingBox& box : influenceBoxes)
            out.Add({ box, interactionLevels });
        for (const BoundingBox& box : m_PreviousInfluenceBoxes)
            out.Add({ box, interactionLevels != 0u ? interactionLevels : allLevels });
        m_PreviousInfluenceBoxes = std::move(influenceBoxes);
    }

    namespace
    {
        // How far the eye the cull measures from is from the one the vertex stages measure from, in
        // metres. Zero unless the culling camera is frozen (#726).
        [[nodiscard]] f32 CullEyeOffset()
        {
            return Renderer3D::IsCullingCameraFrozen()
                       ? glm::distance(Renderer3D::GetCullViewPosition(), CommandDispatch::GetViewPosition())
                       : 0.0f;
        }
    } // namespace

    FoliageGPUCuller::ViewInputs FoliageRenderer::MakeVsmClipCullInputs(const glm::mat4& worldViewProjection,
                                                                        const glm::vec3& mainViewWorldPosition,
                                                                        u32 clipLevel, const glm::ivec2& pageOffset,
                                                                        RHI::ResourceHandle dirtyPagePyramid) const
    {
        FoliageGPUCuller::ViewInputs inputs = MakeCullInputs(worldViewProjection, mainViewWorldPosition);
        inputs.VsmClipLevel = static_cast<i32>(clipLevel);
        inputs.VsmPageOffset = pageOffset;
        // The matrix MakeCullInputs built the frustum from: terrain-local ->
        // the level's clip space, in the same render-relative frame.
        inputs.VsmLocalToClip =
            MakeObjectLocalViewProjection(worldViewProjection, m_TerrainTransform, Renderer3D::GetRenderOrigin());
        inputs.VsmHPB = dirtyPagePyramid;
        return inputs;
    }

    void FoliageRenderer::RenderShadows(const Ref<Shader>& depthShader, f32 time, u32 shadowViewIndex,
                                        const Ref<Shader>& impostorDepthOverride,
                                        const std::function<void()>& afterProgramBind,
                                        const FoliageShadowInvalidation::CardCutover& cardCutover) const
    {
        OLO_PROFILE_FUNCTION();

        if (!depthShader)
        {
            return;
        }

        // This view's cull slot, filled by DispatchShadowViewCulling before the
        // region's parallel recording began. Nothing here writes it.
        const u32 shadowSlot = (shadowViewIndex < FoliageGPUCuller::kMaxShadowViews)
                                   ? FoliageGPUCuller::ShadowSlot(shadowViewIndex)
                                   : static_cast<u32>(FoliageGPUCuller::ViewSlot::Main);
        const bool shadowCulled = shadowViewIndex < FoliageGPUCuller::kMaxShadowViews;

        depthShader->Bind();

        // The SAME draw list the beauty pass walks (issue #1233, fourth
        // criterion): a shadow cast from a quad while the lit plant is a pine
        // passes every CPU test and reads downstream as a completely different
        // bug. EnumerateLayerDraws is the one place that decides.
        // See Render(): the MAIN view, not the shadow camera.
        const glm::vec3 renderRelativeViewPos =
            MakePositionRelative(CommandDispatch::GetViewPosition(), Renderer3D::GetRenderOrigin());

        // The cull measures a layer's range from the CULLING eye, the depth stages from the drawn
        // one. With culling frozen (#726) they are apart: by this much longer, no plant the cull
        // kept is dropped here. An uncompacted view then keeps a few too many.
        const f32 eyeOffset = CullEyeOffset();

        const CullViewSlot& shadowView = m_CullSlots[shadowSlot];
        const bool shadowViewCulled = shadowCulled && shadowView.Active && shadowView.Resources.DrawArgs;
        TArray<LayerDraw> draws;
        for (i32 layerIndex = 0; layerIndex < m_Layers.Num(); ++layerIndex)
        {
            const auto& layer = m_Layers[layerIndex];
            // A layer authored out of the shadow maps (FoliageLayer::CastShadows,
            // #1533) still receives; it only skips this pass.
            if (layer.InstanceCount == 0 || !layer.CastShadows)
                continue;

            const FFoliageResidentTable& table = TableOf(layerIndex);
            if (!m_PlantParent || !table.IsValid())
                continue;
            m_PlantParent->Bind();
            RenderCommand::BindStorageBuffer(19u, table.GetHandle());
            EnumerateLayerDraws(layer, draws);
            const f32 maxPlantHeight =
                std::max(layer.PlantReach, 0.0f) * FoliageShadowInvalidation::StretchBound(m_TerrainTransform);
            const bool hasImpostor = layer.UseImpostor && layer.Impostor.IsValid();
            const FoliageShadowInvalidation::CascadeShadowDetail detail =
                LayerCastsCards(layer, cardCutover)
                    ? FoliageShadowInvalidation::CascadeShadowDetail::CardsOnly
                    : FoliageShadowInvalidation::SelectCascadeShadowDetail(
                          cardCutover.CascadeTexelWorldSize, maxPlantHeight, !layer.MiddleParts.IsEmpty(), hasImpostor);
            const bool cardsOnly = detail == FoliageShadowInvalidation::CascadeShadowDetail::CardsOnly;
            const bool middleOnly = detail == FoliageShadowInvalidation::CascadeShadowDetail::MiddleOnly;
            const auto& arrays = layer.CulledArrays[shadowSlot];
            u32 partIndex = shadowViewCulled && layerIndex < shadowView.FirstPart.Num() ? shadowView.FirstPart[layerIndex] : 0u;
            for (const auto& draw : draws)
            {
                const u32 part = partIndex++;
                if (cardsOnly && draw.IsAuthoredMesh)
                    continue;
                if (middleOnly && draw.IsAuthoredMesh && draw.Level < FoliageLod::kMiddleLevel)
                    continue;
                const bool impostor = !draw.IsAuthoredMesh && hasImpostor;
                const auto& program = impostor ? (impostorDepthOverride ? impostorDepthOverride : m_ImpostorDepthShader) : depthShader;
                if (!program || !program->IsReady())
                    continue;
                program->Bind();
                if (afterProgramBind)
                    afterProgramBind();

                // Upload per-draw foliage UBO for depth pass
                ShaderBindingLayout::FoliageUBO foliageUBOData{};
                ApplyFoliageWind(foliageUBOData, layer.WindStrength, layer.WindSpeed, layer.WindWeights, m_Time, m_PrevTime);
                ApplyFoliageWindReach(foliageUBOData, m_TerrainTransform);
                foliageUBOData.AlphaCutoff = layer.AlphaCutoff;
                // A zero band gives every plant no mesh coverage
                // (foliageMeshCoverageLod), so a cards-only view's card owns
                // the near plants its mesh would have drawn. In middle-only
                // mode the middle mesh owns the entire mesh band as kNearLevel
                // with a zero middle band.
                const f32 drawLevel = (middleOnly && draw.IsAuthoredMesh) ? FoliageLod::kNearLevel : draw.Level;
                foliageUBOData.MeshParams = glm::vec4(drawLevel, cardsOnly ? 0.0f : draw.HandoverStart,
                                                      cardsOnly ? 0.0f : draw.HandoverEnd, draw.CardNormalLane);
                // The MAIN view's position, not this pass's camera — that one is
                // the light. Without it the shadow pass would pick the mesh where
                // the lit frame drew the card and the plant's shadow would be a
                // different shape than the plant (issue #1233, fourth criterion).
                // The w lanes are the layer's OWN far fade, whatever range casts
                // here: a solid fade shrinks the plant by it, and its shadow with
                // it (issue #2204).
                foliageUBOData.MeshViewPos = glm::vec4(renderRelativeViewPos, draw.FadeStart + eyeOffset);
                foliageUBOData.PrevMeshViewPos.w = draw.ViewDistance + eyeOffset;
                foliageUBOData.MiddleBand =
                    middleOnly ? glm::vec4(0.0f) : glm::vec4(draw.MiddleStart, draw.MiddleEnd, 0.0f, 0.0f);
                // The #1237 lanes, from the draw the enumeration packed them on.
                foliageUBOData.LodTransition0 = draw.LodTransition0;
                foliageUBOData.LodTransition1 = draw.LodTransition1;
                // The SAME influence set the lit pass reads (issue #1238).
                // Without it a plant bends and its shadow does not, which reads
                // as a detached shadow rather than as a missing feature.
                ApplyFoliageInteraction(foliageUBOData, layer.InteractionResponse);
                foliageUBOData.InteractionParams.w = ActiveScreenReach(layer);
                // The range the cull gives this view, for the uncompacted fallback too: past it a plant is
                // not drawn, so it casts nothing.
                const bool shorter = m_CasterDistance > 0.0f && m_CasterDistance < draw.ViewDistance;
                foliageUBOData.ViewDistance = (shorter ? m_CasterDistance : draw.ViewDistance) + eyeOffset;
                if (impostor)
                {
                    foliageUBOData.FadeStart = (shorter ? std::min(draw.FadeStart, 0.8f * m_CasterDistance) : draw.FadeStart) + eyeOffset;
                    foliageUBOData.ImpostorParams0 = glm::vec4(layer.Impostor.FramesPerAxis, layer.Impostor.Hemi ? 1.0f : 0.0f, layer.ImpostorStartDistance, layer.ImpostorTransitionBand);
                    foliageUBOData.ImpostorParams1 = glm::vec4(1.0f, layer.Impostor.Radius, 0.5f, 0.0f);
                    foliageUBOData.ImpostorAnchor = glm::vec4(layer.Impostor.Center, layer.SnowBySlope ? 1.0f : 0.0f);
                    HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_DIFFUSE, layer.Impostor.Albedo->GetRHIHandle(), RHI::HeapSlotLifetime::Persistent);
                    HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_SPECULAR, layer.Impostor.NormalDepth->GetRHIHandle(), RHI::HeapSlotLifetime::Persistent);
                }

                auto foliageUBO = Renderer3D::GetFoliageUBO();
                foliageUBO->SetData(&foliageUBOData, ShaderBindingLayout::FoliageUBO::GetSize());
                foliageUBO->Bind();

                // Bind albedo for alpha test in shadow pass (see the seam note above).
                if (!impostor)
                {
                    const auto albedo = draw.Albedo ? draw.Albedo : Renderer3D::GetWhiteTexture();
                    if (!albedo || !albedo->IsLoaded())
                        continue;
                    HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_DIFFUSE,
                                                     albedo->GetRHIHandle(),
                                                     RHI::HeapSlotLifetime::Persistent);
                }

                // The view's own plants when this cascade culled, every one
                // otherwise. Both are correct frames; only the second costs the
                // vertex work of every plant on the island.
                const Ref<VertexArray>& culledVAO = draw.IsAuthoredMesh ? arrays.Mesh : arrays.Card;
                // Ground cover is in no cull: its place in FirstPart is the next layer's draw.
                const bool indirect = shadowViewCulled && culledVAO && part < shadowView.Resources.PartCount && !m_Cover.contains(layerIndex);
                if (!indirect && !layer.AllRefs)
                    continue; // DispatchShadowViewCulling makes these before the region records; it logged why it could not

                const Ref<VertexArray>& boundVAO = indirect ? culledVAO : draw.VAO;
                // BindVertexArrayRaw, not VertexArray::Bind(): the latter is a
                // deliberate NO-OP on Vulkan (geometry reaches the shader by
                // device address, and the VAO-shaped state lives in the draw
                // path's tracker), so an indirect draw after it would take
                // whatever array was bound last. That showed up as
                // "'Foliage_Depth' STORAGE binding 63 has no published occupant"
                // -- the instance stream missing from a draw whose own array
                // carries one. The non-indirect call below passes the handle
                // explicitly and never had the problem; binding both the same
                // way is what keeps that from being a difference to remember.
                RenderCommand::BindVertexArrayRaw(boundVAO->GetRHIHandle());
                HeapBinding::FlushOffsets();
                if (indirect)
                {
                    RenderCommand::DrawBoundElementsIndirect(shadowView.Resources.DrawArgs->GetRHIHandle(),
                                                             RHI::PrimitiveTopology::TriangleList,
                                                             FoliageGPUCuller::DrawArgsOffset(part));
                }
                else
                {
                    RenderCommand::DrawIndexedInstancedRaw(boundVAO->GetRHIHandle(), draw.IndexCount,
                                                           draw.BaseIndex, layer.InstanceCount);
                }
            }
        }
    }

    f32 FoliageRenderer::LayerShadowMeshReach(const LayerRenderData& layer) const
    {
        // Already world metres: the hand-over band is compared with the
        // distance from the transformed pivot to the eye (lodDist in
        // FoliageInstanceVertexStage.glsl), so the terrain's scale is not
        // applied again.
        TArray<LayerDraw> draws;
        EnumerateLayerDraws(layer, draws);
        for (const auto& draw : draws)
        {
            if (draw.IsAuthoredMesh)
                return FoliageLod::MeshRegionReach(draw.HandoverStart, draw.HandoverEnd, layer.Lod.TransitionSpread,
                                                   layer.Lod.Hysteresis);
        }
        return 0.0f;
    }

    u32 FoliageRenderer::LayerFirstCardLevel(const LayerRenderData& layer, const FoliageShadowInvalidation::CardCutover& cutover) const
    {
        if (cutover.OverrideLevel >= 0)
            return static_cast<u32>(std::min<i32>(cutover.OverrideLevel, static_cast<i32>(VSM::kClipLevels)));
        const f32 reach = LayerShadowMeshReach(layer);
        const i32 levelAtReach =
            reach > 0.0f ? VirtualShadowMap::SelectClipLevel(reach, cutover.Clip0HalfExtent, cutover.ClipSelectionBias) : -1;
        return FoliageShadowInvalidation::FirstCardLevel(levelAtReach, VSM::kClipLevels);
    }

    bool FoliageRenderer::LayerCastsCards(const LayerRenderData& layer, const FoliageShadowInvalidation::CardCutover& cutover) const
    {
        if (cutover.Level < 0)
            return false;
        // The frame's cached level when UpdateVsmCardCutover ran for this
        // layer list; derived on the spot otherwise (a test driving one view).
        const auto index = static_cast<i32>(&layer - m_Layers.GetData());
        const u32 first = (index >= 0 && index < m_LayerFirstCardLevels.Num()) ? m_LayerFirstCardLevels[index]
                                                                               : LayerFirstCardLevel(layer, cutover);
        return static_cast<u32>(cutover.Level) >= first;
    }

    f32 FoliageRenderer::GetLayerShadowMeshReach(u32 layerIndex) const
    {
        return layerIndex < static_cast<u32>(m_Layers.Num()) ? LayerShadowMeshReach(m_Layers[static_cast<i32>(layerIndex)]) : 0.0f;
    }

    u32 FoliageRenderer::GetLayerFirstCardLevel(u32 layerIndex, const FoliageShadowInvalidation::CardCutover& cutover) const
    {
        return layerIndex < static_cast<u32>(m_Layers.Num()) ? LayerFirstCardLevel(m_Layers[static_cast<i32>(layerIndex)], cutover)
                                                             : VSM::kClipLevels;
    }

    u64 FoliageRenderer::UpdateVsmCardCutover(const FoliageShadowInvalidation::CardCutover& cutover)
    {
        OLO_PROFILE_FUNCTION();
        m_LayerFirstCardLevels.SetNum(m_Layers.Num());
        u64 key = 0xcbf29ce484222325ull;
        for (i32 i = 0; i < m_Layers.Num(); ++i)
        {
            const auto& layer = m_Layers[i];
            m_LayerFirstCardLevels[i] = LayerFirstCardLevel(layer, cutover);
            if (layer.InstanceCount == 0 || !layer.CastShadows)
                continue;
            key = (key ^ m_LayerFirstCardLevels[i]) * 0x100000001b3ull;
        }
        return key;
    }

    u32 FoliageRenderer::GetTotalInstanceCount() const
    {
        u32 total = 0;
        for (const auto& layer : m_Layers)
        {
            total += layer.InstanceCount;
        }
        return total;
    }

    std::span<const FoliageAlphaCoverage::Entry> FoliageRenderer::GetAlphaCoverage(u32 layerIndex) const
    {
        if (layerIndex >= static_cast<u32>(m_Layers.Num()))
            return {};
        const auto& coverage = m_Layers[static_cast<i32>(layerIndex)].AlphaCoverage;
        return { coverage.GetData(), static_cast<sizet>(coverage.Num()) };
    }

    void FoliageRenderer::UpdateAlphaCoverage(LayerRenderData& data, const FoliageLayer& layer, bool meshDrawn,
                                              bool impostorDrawn)
    {
        namespace AC = FoliageAlphaCoverage;

        if (data.AlphaCoverageMeshDrawn != meshDrawn || data.AlphaCoverageImpostorDrawn != impostorDrawn)
            data.AlphaCoverageDirty = true;

        // Re-measured only when a texture, a surface or the set of drawn
        // representations moved. A cutoff change does not get here: the
        // histograms already answer every cutoff.
        if (data.AlphaCoverageDirty)
        {
            OLO_PROFILE_SCOPE("FoliageRenderer::UpdateAlphaCoverage - measure");
            data.AlphaCoverageDirty = false;
            data.AlphaCoverageMeshDrawn = meshDrawn;
            data.AlphaCoverageImpostorDrawn = impostorDrawn;
            data.AlphaCoverage.Reset();

            // Each texture's alpha, decoded ONCE per pass from the file it was
            // loaded from: a plant's parts often share one atlas, and a part
            // with no texture of its own draws the layer albedo. One that
            // loaded on the GPU but will not decode on the CPU (a cooked
            // block-compressed container) is recorded as NOT measured and said
            // so — never read as "fine".
            std::unordered_map<std::string, AC::AlphaPlane> decoded;
            const auto planeFor = [&decoded, &layer](std::string_view texturePath) -> const AC::AlphaPlane*
            {
                auto [it, inserted] = decoded.try_emplace(std::string(texturePath));
                if (inserted)
                {
                    std::string error;
                    const std::filesystem::path path = Texture2D::ResolveStoredSourcePath(texturePath);
                    if (path.empty())
                        error = "its source path does not resolve";
                    if (path.empty() || !AC::DecodeAlpha(path, it->second, error))
                    {
                        OLO_CORE_INFO("FoliageRenderer: layer '{}' - alpha coverage of '{}' was not measured ({}), "
                                      "so the AlphaCutoff plausibility check cannot vouch for it.",
                                      layer.Name.ToView(), texturePath, error);
                    }
                }
                return it->second.IsEmpty() ? nullptr : &it->second;
            };

            // A texture that did not load at all is not measured: Texture2D
            // already logged the failure, and the bake and the shadow pass
            // treat it as white, which passes everywhere.
            const auto drawable = [](const Ref<Texture2D>& texture)
            { return texture && texture->IsLoaded(); };
            const Ref<Texture2D>& albedo = data.AlbedoTexture;
            const std::string meshName = std::filesystem::path(layer.MeshPath.ToStdString()).filename().string();

            // The flat card — unless the impostor rides the card draw in its
            // place, in which case the layer albedo is never drawn flat.
            if (drawable(albedo) && !impostorDrawn)
            {
                AC::Entry entry;
                entry.Kind = AC::Role::Card;
                entry.Texture = layer.AlbedoPath;
                entry.Surface = "the card";
                if (const AC::AlphaPlane* plane = planeFor(albedo->GetPath()))
                {
                    entry.Coverage = AC::MeasureSheet(*plane);
                    entry.Measured = true;
                }
                data.AlphaCoverage.Add(std::move(entry));
            }

            // One part of a mesh, over its own surface samples.
            const auto measurePart = [&](AC::Role kind, i32 index, std::string_view texturePath,
                                         const TArray<TArray<glm::vec2>>& surfaces, const AC::Histogram* preparedCoverage = nullptr)
            {
                if (texturePath.empty())
                    return; // white: passes everywhere
                AC::Entry entry;
                entry.Kind = kind;
                entry.Texture = FString(texturePath);
                entry.Surface = FString(std::format("part {} of '{}'", index, meshName));
                const bool hasSurface = index < surfaces.Num() && !surfaces[index].IsEmpty();
                // Live adoption of old eager geometry may have no prepared
                // histogram. Leave that diagnostic explicitly unmeasured;
                // optional source files never bypass bounded preparation here.
                const bool mayDecode = !m_StreamingEnabled || (albedo && texturePath == albedo->GetPath());
                const AC::AlphaPlane* plane = (preparedCoverage && !preparedCoverage->IsEmpty()) || !hasSurface || !mayDecode ? nullptr : planeFor(texturePath);
                if (preparedCoverage && !preparedCoverage->IsEmpty())
                {
                    entry.Coverage = *preparedCoverage;
                    entry.Measured = true;
                }
                else if (plane && index < surfaces.Num() && !surfaces[index].IsEmpty())
                {
                    const auto& uvs = surfaces[index];
                    entry.Coverage = AC::MeasureAtUVs(*plane, { uvs.GetData(), static_cast<sizet>(uvs.Num()) });
                    entry.Measured = true;
                }
                data.AlphaCoverage.Add(std::move(entry));
            };

            // The near mesh, with the texture EnumerateLayerDraws binds for
            // each part: its own, else the layer albedo.
            if (meshDrawn)
            {
                for (i32 i = 0; i < data.MeshParts.Num(); ++i)
                {
                    const auto& part = data.MeshParts[i];
                    const Ref<Texture2D>& drawn = part.Albedo ? part.Albedo : albedo;
                    const std::string_view sourcePath = !part.AlbedoSourcePath.IsEmpty() ? part.AlbedoSourcePath.ToView() : (drawable(drawn) ? drawn->GetPath() : std::string_view{});
                    measurePart(AC::Role::AuthoredMesh, i, sourcePath,
                                data.MeshPartSurfaceUVs, &part.SampledAlphaCoverage);
                }
            }

            // The impostor bake, with the textures it was baked with. Only when
            // the near mesh is NOT drawn: the bake draws exactly the near mesh's
            // parts and textures, so with both drawn these entries would repeat
            // the ones above number for number.
            if (impostorDrawn && !meshDrawn)
            {
                for (i32 i = 0; i < data.ImpostorPartTextures.Num(); ++i)
                    measurePart(AC::Role::ImpostorBake, i, data.ImpostorPartTextures[i].ToView(),
                                data.ImpostorPartSurfaceUVs, i < data.ImpostorPartCoverage.Num() ? &data.ImpostorPartCoverage[i] : nullptr);
            }
        }

        // Judged on every regeneration at the CURRENT cutoff. The latch is
        // what keeps a slider dragged through an implausible range to one
        // line; it re-arms once the entry is plausible again, so dragging back
        // in warns again, and a re-measure starts every entry fresh.
        for (auto& entry : data.AlphaCoverage)
        {
            const std::string warning = AC::Describe(entry, layer.Name.ToView(), layer.AlphaCutoff);
            if (warning.empty())
            {
                entry.Warned = false;
                continue;
            }
            if (entry.Warned)
                continue;
            entry.Warned = true;
            OLO_CORE_WARN("{}", warning);
        }
    }

    void FoliageRenderer::UpdateImpostorAtlas(LayerRenderData& data, const FoliageLayer& layer, bool callerAssignsCanopyMean)
    {
        OLO_PROFILE_FUNCTION();

        if (!layer.UseImpostor || layer.MeshPath.IsEmpty())
        {
            // Impostor turned off (or no mesh) — drop any stale atlas. Free
            // its VRAM budget claim (issue #718) before discarding it.
            ImpostorBaker::Free(data.Impostor);
            data.Impostor = ImpostorAtlas{};
            ResetImpostorCanopyMean(data);
            data.ImpostorAttemptedMeshPath.Empty();
            if (data.MeshParts.IsEmpty())
                data.HasResidentCanopyMean = false;
            data.ImpostorBakedMeshPath.Empty();
            data.ImpostorBakedFrames = 0;
            data.ImpostorBakedResolution = 0;
            if (!data.ImpostorPartTextures.IsEmpty())
            {
                data.ImpostorPartTextures.Reset();
                data.ImpostorPartSurfaceUVs.Reset();
                data.ImpostorPartCoverage.Reset();
                data.AlphaCoverageDirty = true;
            }
            return;
        }

        const bool upToDate = data.Impostor.IsValid() && data.ImpostorBakedMeshPath == layer.MeshPath && data.ImpostorBakedFrames == layer.ImpostorFramesPerAxis && data.ImpostorBakedResolution == layer.ImpostorAtlasResolution && data.ImpostorBakedHemi == layer.ImpostorHemiOctahedral && data.ImpostorBakedAlbedoPath == layer.AlbedoPath && Math::BitwiseEqual(data.ImpostorBakedBaseColor, layer.BaseColor) && Math::BitwiseEqual(data.ImpostorBakedAlphaCutoff, layer.AlphaCutoff);
        const bool streamingGeometry = m_StreamingEnabled && layer.UseAuthoredMesh;
        if (streamingGeometry)
        {
            // CPU preparation is not GPU residency. Bake only this layer's
            // admitted geometry, including during later material/layout edits;
            // a sibling's ready payload for the same path cannot supply it.
            if (!data.MeshVBO || !data.MeshIBO || data.MeshParts.IsEmpty() || data.MeshGeometryPath != layer.MeshPath)
            {
                // A pinned atlas belongs to its exact authored inputs. Optional
                // detail may be absent, but a different mesh/material must use
                // the complete card fallback until new geometry is admitted.
                if (!upToDate)
                {
                    // A freed atlas that was drawn leaves the card: the canopy may still
                    // carry that atlas's mean (a deferred re-bake published it), and
                    // nothing else notices an evicted layer's change of representation.
                    if (data.Impostor.IsValid())
                    {
                        data.ResidentTextureRevision = NextFoliageTextureRevision();
                        if (!m_Canopy.IsEmpty())
                            m_CanopyNeedsResync = true;
                    }
                    ImpostorBaker::Free(data.Impostor);
                    data.Impostor = {};
                    ResetImpostorCanopyMean(data);
                    data.ImpostorAttemptedMeshPath.Empty();
                    data.HasResidentCanopyMean = false;
                    data.ImpostorBakedMeshPath.Empty();
                    data.ImpostorPartTextures.Reset();
                    data.ImpostorPartSurfaceUVs.Reset();
                    data.ImpostorPartCoverage.Reset();
                    data.AlphaCoverageDirty = true;
                }
                return;
            }
            const f32 cutoff = AlphaCoverageMips::SanitizeCutoff(layer.AlphaCutoff);
            for (const auto& part : data.MeshParts)
                if (part.Albedo && !Math::BitwiseEqual(part.Albedo->GetAlphaCoverageCutoff(), cutoff))
                    return; // the admitted material mip update must finish before recording a new bake
        }

        // Re-bake only when anything the atlas is baked FROM changed: mesh, grid,
        // atlas resolution, layout, AND the material inputs (albedo texture path,
        // tint, alpha cutoff) — the bake bakes those in, so a tint/cutoff change
        // with the same mesh must still re-bake or the atlas goes stale.
        if (upToDate)
            return;

        data.ImpostorAttemptedMeshPath = layer.MeshPath;
        // Every path below either bakes and records a new mean or frees the atlas.
        ResetImpostorCanopyMean(data);

        // Reuse the copy the authored-mesh path already imported for this exact
        // path (issue #1233) rather than parsing the file a second time — the
        // bake and the near geometry are framed from the SAME source, which is
        // also what keeps the impostor card and the mesh the same tree.
        Ref<Model> owned;
        PlantGeometry plant;
        if (streamingGeometry)
        {
            plant.Parts = data.MeshParts;
            plant.PartSurfaceUVs = data.MeshPartSurfaceUVs;
            plant.Box = data.MeshBounds;
            plant.CrownRadius = data.MeshCrownRadius;
        }
        else if (!data.MeshModel || data.MeshGeometryPath != layer.MeshPath)
        {
            const std::filesystem::path meshFile = ResolveContentPath(layer.MeshPath.ToView());
            if (meshFile.empty())
            {
                OLO_CORE_WARN("FoliageRenderer: impostor layer '{}' mesh '{}' does not resolve — impostor disabled "
                              "for this layer",
                              layer.Name.ToView(), layer.MeshPath.ToView());
                ImpostorBaker::Free(data.Impostor);
                data.Impostor = ImpostorAtlas{};
                if (!data.ImpostorPartTextures.IsEmpty())
                {
                    data.ImpostorPartTextures.Reset();
                    data.ImpostorPartSurfaceUVs.Reset();
                    data.ImpostorPartCoverage.Reset();
                    data.AlphaCoverageDirty = true;
                }
                return;
            }
            owned = Ref<Model>::Create(meshFile.generic_string());
        }
        // The coverage diagnostic re-measures only when what is baked changes.
        // A bake that fails, or bakes nothing, leaves nothing to judge.
        const auto dropBakedParts = [&data]()
        {
            if (data.ImpostorPartTextures.IsEmpty())
                return;
            data.ImpostorPartTextures.Reset();
            data.ImpostorPartSurfaceUVs.Reset();
            data.ImpostorPartCoverage.Reset();
            data.AlphaCoverageDirty = true;
        };
        const Model* model = owned ? owned.Raw() : data.MeshModel.Raw();
        const std::filesystem::path meshDir =
            streamingGeometry ? std::filesystem::path{} : ResolveContentPath(layer.MeshPath.ToView()).parent_path();
        const char* failure = streamingGeometry ? nullptr : (!model || model->GetMeshCount() == 0 ? "it failed to load" : ExtractPlantGeometry(*model, plant, meshDir));
        if (failure)
        {
            OLO_CORE_WARN("FoliageRenderer: impostor layer '{}' mesh '{}': {} — impostor disabled for this layer",
                          layer.Name.ToView(), layer.MeshPath.ToView(), failure);
            ImpostorBaker::Free(data.Impostor);
            data.Impostor = ImpostorAtlas{};
            dropBakedParts();
            return;
        }

        // Bake the plant the near mesh draws: every part, each with its OWN
        // material albedo and the layer albedo only where the mesh has none —
        // the rule EnumerateLayerDraws applies — tinted by BaseColor. Through a
        // private, uninstanced vertex array: the layer's MeshVAO carries the
        // instance stream, and an impostor-only layer never builds one. A
        // texture that failed to load bakes as white rather than as whatever
        // the failed texture object samples to.
        TArray<ImpostorBakePart> parts;
        parts.Reserve(plant.Parts.Num());
        for (const auto& part : plant.Parts)
        {
            const Ref<Texture2D>& albedo = part.Albedo ? part.Albedo : data.AlbedoTexture;
            parts.Add(ImpostorBakePart{ part.BaseIndex, part.IndexCount,
                                        albedo && albedo->IsLoaded() ? albedo : Ref<Texture2D>{} });
        }

        Ref<VertexBuffer> bakeVBO = data.MeshVBO;
        Ref<IndexBuffer> bakeIBO = data.MeshIBO;
        if (!streamingGeometry)
        {
            const auto& vertices = plant.Source->GetVertices();
            bakeVBO = VertexBuffer::Create(vertices.GetData(), static_cast<u32>(vertices.Num() * sizeof(Vertex)));
            bakeIBO = IndexBuffer::Create(plant.Indices.GetData(), static_cast<u32>(plant.Indices.Num()));
        }
        bakeVBO->SetLayout(Vertex::GetLayout());
        Ref<VertexArray> bakeVAO = VertexArray::Create();
        bakeVAO->AddVertexBuffer(bakeVBO);
        bakeVAO->SetIndexBuffer(bakeIBO);

        // Free the OUTGOING atlas's budget claim first — Bake() below reserves
        // a fresh one, and freeing after would either double-count briefly or,
        // worse, free the NEW claim if the assignment races the wrong way.
        ImpostorBaker::Free(data.Impostor);
        data.Impostor = ImpostorBaker::Bake(
            bakeVAO, plant.Box, std::span<const ImpostorBakePart>(parts.GetData(), static_cast<sizet>(parts.Num())),
            layer.BaseColor, layer.ImpostorFramesPerAxis, layer.ImpostorAtlasResolution,
            layer.ImpostorHemiOctahedral, layer.AlphaCutoff);

        if (!data.Impostor.IsValid())
        {
            dropBakedParts();
            return;
        }
        data.Impostor.HalfWidth = plant.CrownRadius;

        // What the atlas was baked from, for the alpha-coverage diagnostic.
        // Replaced — and the entries re-measured — only when the parts or
        // their textures changed. A cutoff or tint re-bake bakes the same
        // parts, and re-measuring would re-arm every warning latch, so a
        // slider dragged across an implausible range would warn on every
        // step. Kept and compared by texture PATH: an impostor-only layer
        // re-imports its model per bake, so its Texture2D objects are new each
        // time — and they are released with `parts` when this returns.
        TArray<FString> textures;
        textures.Reserve(parts.Num());
        for (i32 i = 0; i < parts.Num(); ++i)
            textures.Add(!plant.Parts[i].AlbedoSourcePath.IsEmpty() ? plant.Parts[i].AlbedoSourcePath : (parts[i].Albedo ? FString(parts[i].Albedo->GetPath()) : FString{}));
        const bool sameParts = data.ImpostorBakedMeshPath == layer.MeshPath &&
                               data.ImpostorPartTextures == textures &&
                               data.ImpostorPartSurfaceUVs.Num() == plant.PartSurfaceUVs.Num();
        if (!sameParts)
        {
            data.ImpostorPartTextures = std::move(textures);
            data.ImpostorPartSurfaceUVs = std::move(plant.PartSurfaceUVs);
            data.AlphaCoverageDirty = true;
        }
        data.ImpostorPartCoverage.Reset();
        for (const auto& part : plant.Parts)
            data.ImpostorPartCoverage.Add(part.SampledAlphaCoverage);

        // The mean must describe this atlas, which outlives the model it was baked
        // from: a streamed mesh is evicted, and an impostor-only layer releases its
        // model when this returns, while ClearInstances drops the canopy's cached
        // means but keeps the atlas. UploadStreamingMesh assigns it from the pixels
        // it decoded; every other bake measures the textures it just drew, while
        // they are still resident, so a later rebuild never re-reads the PNG on disk.
        // A readback that fails records no mean: the bake keeps the textures it
        // drew, and MeasurePendingImpostorCanopyMeans measures them again.
        ResetImpostorCanopyMean(data);
        if (!callerAssignsCanopyMean)
        {
            if (const auto mean = MeasureAtlasCanopyMean(plant.Parts, data.AlbedoTexture.Raw(), layer.AlphaCutoff))
            {
                data.ImpostorCanopyMean = *mean;
                data.HasImpostorCanopyMean = true;
            }
            else
            {
                OLO_CORE_WARN("FoliageRenderer: impostor layer '{}': a texture readback for the atlas's canopy mean "
                              "failed; retrying from the baked textures",
                              layer.Name.ToView());
                data.PendingImpostorMeanParts = plant.Parts;
                data.PendingImpostorMeanCard = data.AlbedoTexture;
                data.ImpostorCanopyMeanRetriesLeft = kImpostorCanopyMeanRetries;
            }
        }
        data.ImpostorBakedMeshPath = layer.MeshPath;
        data.ImpostorBakedAlbedoPath = layer.AlbedoPath;
        data.ImpostorBakedBaseColor = layer.BaseColor;
        data.ImpostorBakedAlphaCutoff = layer.AlphaCutoff;
        data.ImpostorBakedFrames = layer.ImpostorFramesPerAxis;
        data.ImpostorBakedResolution = layer.ImpostorAtlasResolution;
        data.ImpostorBakedHemi = layer.ImpostorHemiOctahedral;
    }

    TArray<FoliageLayerDrawInfo> FoliageRenderer::GetActiveLayerDrawInfo(const glm::mat4* viewProjection) const
    {
        TArray<FoliageLayerDrawInfo> result;
        result.Reserve(m_Layers.Num());
        // The squares' boxes are in terrain space, so the view is brought there.
        const Frustum view = viewProjection ? Frustum(*viewProjection * m_TerrainTransform) : Frustum();
        // Not a std::pair: a TArray needs a trivially relocatable element, which a pair is not on Linux.
        struct Run
        {
            u32 First = 0;
            u32 Count = 0;
        };
        TArray<Run> runs;

        TArray<LayerDraw> draws;
        for (u32 layerIndex = 0; layerIndex < static_cast<u32>(m_Layers.Num()); ++layerIndex)
        {
            const auto& layer = m_Layers[layerIndex];
            if (layer.InstanceCount == 0)
            {
                continue;
            }

            // Same enumeration as Render / RenderShadows — see EnumerateLayerDraws.
            // Draw i of this list is command FirstPart[layer] + i of the main view,
            // because DescribeView built the commands from this same call.
            EnumerateLayerDraws(layer, draws);
            constexpr u32 kMain = static_cast<u32>(FoliageGPUCuller::ViewSlot::Main);
            const CullViewSlot& mainView = m_CullSlots[kMain];
            const auto& arrays = layer.CulledArrays[kMain];
            // One draw per unbroken run of ground-cover squares in view. Ground cover is in no GPU cull.
            const auto cover = m_Cover.find(static_cast<i32>(layerIndex));
            const bool culled = cover == m_Cover.end() && mainView.Active && mainView.Resources.DrawArgs &&
                                layerIndex < static_cast<u32>(mainView.FirstPart.Num());
            const bool bySquare = viewProjection && cover != m_Cover.end() && cover->second.Shown == layer.InstanceCount;
            runs.Reset();
            if (bySquare)
            {
                for (const auto& square : cover->second.Squares)
                {
                    if (!view.IsBoundingBoxVisible(square.Bounds))
                        continue;
                    if (!runs.IsEmpty() && runs.Last().First + runs.Last().Count == square.First)
                        runs.Last().Count += square.Count;
                    else
                        runs.Add({ square.First, square.Count });
                }
            }
            u32 partIndex = culled ? mainView.FirstPart[static_cast<i32>(layerIndex)] : 0u;
            for (const auto& draw : draws)
            {
                const u32 part = partIndex++;

                FoliageLayerDrawInfo info;
                info.LayerIndex = layerIndex;
                if (m_PlantParent)
                    info.PlantParent = m_PlantParent->GetRHIHandle();
                info.PlantTable = TableOf(static_cast<i32>(layerIndex)).GetHandle();
                info.VertexArrayID = draw.VAO->GetRHIHandle();
                info.BaseIndex = draw.BaseIndex;
                info.IndexCount = draw.IndexCount;
                info.InstanceCount = layer.InstanceCount;

                // The view's own plants, when this frame's main-view cull
                // produced them. The vertex array is the slot's own — a draw
                // whose indirect command counts visible plants but whose
                // array still streams ALL of them would draw the first N
                // generated plants rather than the N visible ones, which looks
                // almost right and is entirely wrong.
                const Ref<VertexArray>& culledVAO = draw.IsAuthoredMesh ? arrays.Mesh : arrays.Card;
                if (culled && culledVAO && part < mainView.Resources.PartCount)
                {
                    info.VertexArrayID = culledVAO->GetRHIHandle();
                    info.IndirectBufferID = mainView.Resources.DrawArgs->GetRHIHandle();
                    info.IndirectOffsetBytes = FoliageGPUCuller::DrawArgsOffset(part);
                }
                else if (!layer.AllRefs)
                    continue; // nothing says which plants to draw; CullForView logged why
                info.AlbedoTextureID = draw.Albedo ? draw.Albedo->GetRHIHandle() : RHI::NullResource;
                info.IsAuthoredMesh = draw.IsAuthoredMesh;
                info.Level = draw.Level;
                info.MiddleHandoverStartDistance = draw.MiddleStart;
                info.MiddleHandoverEndDistance = draw.MiddleEnd;
                info.MeshHandoverStartDistance = draw.HandoverStart;
                info.MeshHandoverEndDistance = draw.HandoverEnd;
                info.CardNormalLane = draw.CardNormalLane;
                info.ScreenReach = ActiveScreenReach(layer);
                info.ViewDistance = draw.ViewDistance;
                info.FadeStartDistance = draw.FadeStart;
                info.LodTransition0 = draw.LodTransition0;
                info.LodTransition1 = draw.LodTransition1;
                info.WindStrength = layer.WindStrength;
                info.WindSpeed = layer.WindSpeed;
                info.WindWeights = layer.WindWeights;
                info.InteractionResponse = layer.InteractionResponse;
                info.BaseColor = layer.BaseColor;
                info.AlphaCutoff = layer.AlphaCutoff;
                info.Bounds = layer.Bounds;

                // The leaf material (issue #1234), identical on every draw the
                // layer emits — see FoliageLayerDrawInfo for why that is the
                // point rather than a convenience.
                info.LeafNormalTextureID =
                    layer.LeafNormalTexture ? layer.LeafNormalTexture->GetRHIHandle() : RHI::NullResource;
                info.LeafRoughnessTextureID =
                    layer.LeafRoughnessTexture ? layer.LeafRoughnessTexture->GetRHIHandle() : RHI::NullResource;
                info.LeafThicknessTextureID =
                    layer.LeafThicknessTexture ? layer.LeafThicknessTexture->GetRHIHandle() : RHI::NullResource;
                info.LeafRoughness = layer.LeafRoughness;
                info.LeafNormalStrength = layer.LeafNormalStrength;
                info.LeafThickness = layer.LeafThickness;
                info.LeafTransmissionStrength = layer.LeafTransmissionStrength;
                info.LeafTransmissionColor = layer.LeafTransmissionColor;
                info.LeafTransmissionDistortion = layer.LeafTransmissionDistortion;
                info.LeafTransmissionPower = layer.LeafTransmissionPower;
                info.LeafTransmissionWrap = layer.LeafTransmissionWrap;
                info.LeafTransmissionAmbient = layer.LeafTransmissionAmbient;
                info.SnowBySlope = layer.SnowBySlope;

                // Octahedral impostor (issue #433) — only when the atlas baked OK,
                // and only for the CARD draw: the impostor IS the far-field card,
                // so routing the near mesh through it would replace the geometry
                // this task exists to draw.
                if (!draw.IsAuthoredMesh && layer.UseImpostor && layer.Impostor.IsValid())
                {
                    info.UseImpostor = true;
                    info.ImpostorAlbedoAtlasID = layer.Impostor.Albedo->GetRHIHandle();
                    info.ImpostorNormalDepthAtlasID = layer.Impostor.NormalDepth->GetRHIHandle();
                    info.ImpostorFramesPerAxis = layer.Impostor.FramesPerAxis;
                    info.ImpostorHemi = layer.Impostor.Hemi;
                    info.ImpostorStartDistance = layer.ImpostorStartDistance;
                    info.ImpostorTransitionBand = layer.ImpostorTransitionBand;
                    info.ImpostorRadius = layer.Impostor.Radius;
                    // One picture a pixel relies on a temporal resolve to average the choice. A layer with a
                    // solid fade is one that runs without (#2204), so it keeps all three blended.
                    const bool farLevels = !Levers::FoliageNoFarLevels();
                    info.ImpostorFarLevel = farLevels && !layer.Lod.SolidFade;
                    info.ImpostorHalfWidth = farLevels ? std::clamp(layer.Impostor.HalfWidth / std::max(layer.Impostor.Radius, 1e-4f), 0.0f, 1.0f) : 0.0f;
                    info.ImpostorCenter = layer.Impostor.Center;
                }

                if (!bySquare)
                {
                    result.Add(info);
                    continue;
                }
                for (const auto& [first, count] : runs)
                {
                    info.FirstInstance = first;
                    info.InstanceCount = count;
                    result.Add(info);
                }
            }
        }

        return result;
    }

    // ── GPU patch + instance culling (issue #1235) ────────────────────────────

    // The lever, not a private static: OLO_FOLIAGE_CPU_CULL is registered in
    // Core/DebugLevers.inl, which gets it an environment variable, a line in the
    // startup log and a LIVE setter through olo_debug_levers_set -- so the
    // dense-scene A/B can be measured inside one editor session instead of two.
    // Phrased as CPU-cull-on rather than GPU-cull-off because the shipped path
    // is the culled one and a lever should name the thing it turns ON.
    void FoliageRenderer::SetGPUCullingEnabled(bool enabled)
    {
        Levers::SetFoliageCpuCull(!enabled);
    }

    bool FoliageRenderer::IsGPUCullingEnabled()
    {
        return !Levers::FoliageCpuCull();
    }

    void FoliageRenderer::SetDebugCullCapacity(u32 entries)
    {
        m_Culler.SetDebugOutputCapacity(entries);
    }
    bool FoliageRenderer::IsCullViewActive(u32 slot) const
    {
        return slot < FoliageGPUCuller::kViewSlotCount && m_CullSlots[slot].Active;
    }

    bool FoliageRenderer::ReadbackCull(FoliageGPUCuller::ViewSlot slot, FoliageGPUCuller::Readback& out) const
    {
        const auto index = static_cast<u32>(slot);
        return IsCullViewActive(index) && m_Culler.ReadbackResult(m_CullSlots[index].Resources, out);
    }

    FoliageGPUCuller::ViewInputs FoliageRenderer::MakeCullInputs(const glm::mat4& worldViewProjection,
                                                                 const glm::vec3& mainViewWorldPosition) const
    {
        // Terrain-LOCAL, through the frame's render origin: the instance rows and
        // the group bounds are terrain-local (SetTerrainTransform's comment), and
        // evaluating there keeps the subtraction on small operands far from the
        // world origin (#429). The origin is the one the frame is actually
        // rendering with, not a recomputed guess, so the cull cannot disagree
        // with the draw about where things are.
        const glm::vec3 origin = Renderer3D::GetRenderOrigin();

        FoliageGPUCuller::ViewInputs inputs;
        inputs.ViewFrustum = Frustum(MakeObjectLocalViewProjection(worldViewProjection, m_TerrainTransform, origin));
        inputs.DistanceOrigin = MakeObjectLocalCameraPos(mainViewWorldPosition, m_TerrainTransform, origin);
        // The levels hand over, and a layer ends, by WORLD distance. ||M^-1|| is what the inverse
        // stretches at most, so its reciprocal is what M stretches at least; the norm is
        // bounded as in QueueRayTracing, exact for a rotation.
        inputs.ToWorld = glm::mat3(m_TerrainTransform);
        const glm::mat3 inverse = glm::inverse(inputs.ToWorld);
        f32 maxColumn = 0.0f;
        f32 maxRow = 0.0f;
        for (i32 axis = 0; axis < 3; ++axis)
        {
            maxColumn = std::max(maxColumn, std::abs(inverse[axis][0]) + std::abs(inverse[axis][1]) + std::abs(inverse[axis][2]));
            maxRow = std::max(maxRow, std::abs(inverse[0][axis]) + std::abs(inverse[1][axis]) + std::abs(inverse[2][axis]));
        }
        const f32 stretch = 1.0f / std::sqrt(maxColumn * maxRow);
        // Slightly below, so rounding never makes a distance too long.
        inputs.MinStretch = std::isfinite(stretch) ? 0.9999f * stretch : 0.0f;
        return inputs;
    }

    void FoliageRenderer::DispatchMainViewCulling(const glm::mat4& worldViewProjection,
                                                  const glm::vec3& viewWorldPosition, f32 pixelScale)
    {
        OLO_PROFILE_FUNCTION();
        m_PixelScale = pixelScale;
        // Its own GPU bracket (#1391). This dispatch runs at scene submission,
        // outside every render-graph pass, so without one its cost is in the
        // frame's total and in no pass at all. Top-level, because no pass is
        // open here; skipped rather than nested if one somehow is.
        auto& gpuTimers = GPUPassTimerPool::GetInstance();
        const bool timed = !gpuTimers.IsPassOpen() && !RenderCommand::IsRecordingParallelItem();
        if (timed)
            gpuTimers.BeginPass("FoliageCull");
        else if (!m_WarnedCullBracketSkipped)
        {
            // Never silent: without the bracket the cull is back in no pass at
            // all, and a baseline reading 'FoliageCull' would read it as free.
            OLO_CORE_WARN("FoliageRenderer: the main-view cull was dispatched inside another GPU timer bracket (or "
                          "a parallel recording item), so its time is not in 'FoliageCull'. Further frames not "
                          "logged.");
            m_WarnedCullBracketSkipped = true;
        }
        // The previous frame's culls not yet captured (no shadow pass ran, so
        // nothing called CaptureCullDemand after them): capture them now,
        // before this frame's cull adds to the same running maxima.
        if (m_CullDemandUncaptured)
            CaptureCullDemand();
        m_MainViewCulled = CullForView(static_cast<u32>(FoliageGPUCuller::ViewSlot::Main),
                                       MakeCullInputs(worldViewProjection, viewWorldPosition));
        if (timed)
            gpuTimers.EndPass();
    }

    void FoliageRenderer::ResetShadowViewCulling()
    {
        for (u32 i = 0; i < FoliageGPUCuller::kMaxShadowViews; ++i)
            m_CullSlots[FoliageGPUCuller::ShadowSlot(i)].Active = false;
    }

    void FoliageRenderer::CaptureCullDemand()
    {
        OLO_PROFILE_FUNCTION();
        if (RenderCommand::IsRecordingParallelItem())
            return; // a copy and a fence from a parallel item are hard errors on Vulkan
        std::array<RHI::ResourceHandle, FoliageGPUCuller::kViewSlotCount> states{};
        for (u32 slot = 0; slot < FoliageGPUCuller::kViewSlotCount; ++slot)
        {
            const auto& state = m_CullSlots[slot].Resources.State;
            states[slot] = state ? state->GetRHIHandle() : RHI::NullResource;
        }
        // A skipped capture (ring full) loses nothing: the demands stay in the
        // State buffers until their slot grows.
        if (m_CullDemand.Capture(states))
            m_CullDemandUncaptured = false;
    }

    void FoliageRenderer::PollCullDemand()
    {
        if (!m_CullDemand.Poll(m_CullDemandRetired))
            return;
        for (i32 slot = 0; slot < std::min(m_CullDemandRetired.Num(), static_cast<i32>(FoliageGPUCuller::kViewSlotCount)); ++slot)
        {
            auto& view = m_CullSlots[static_cast<sizet>(slot)];
            // Compared with the slot's CURRENT capacity (RaisePendingGrow).
            // Every raise of a shadow slot's pending grow is counted: the
            // cached cascades' static foliage redraws on each (#2091), also
            // on one in another slot while an earlier grow still waits.
            if (RaisePendingGrow(view.Grow, m_CullDemandRetired[slot], view.Resources.Capacity) &&
                slot != static_cast<i32>(FoliageGPUCuller::ViewSlot::Main))
            {
                ++m_ShadowSlotOverflows;
            }
        }
    }

    u32 FoliageRenderer::GetCullStreamCapacity(u32 slot) const
    {
        return slot < FoliageGPUCuller::kViewSlotCount ? m_CullSlots[slot].Resources.Capacity : 0u;
    }

    bool FoliageRenderer::DispatchShadowViewCulling(u32 shadowViewIndex, const FoliageGPUCuller::ViewInputs& cullInputs)
    {
        OLO_PROFILE_FUNCTION();

        if (shadowViewIndex >= FoliageGPUCuller::kMaxShadowViews)
        {
            ++m_ShadowViewsPastCullSlots;
            // Bounded and named, not silent. The view still renders -- it just
            // draws every generated instance, which is what the pass did before
            // this feature existed.
            if (!m_WarnedShadowViewOverflow)
            {
                OLO_CORE_WARN("FoliageRenderer: shadow view {} is past the {} that get their own GPU cull — it "
                              "draws every generated instance instead. Further views not logged.",
                              shadowViewIndex, FoliageGPUCuller::kMaxShadowViews);
                m_WarnedShadowViewOverflow = true;
            }
            EnsureUncompactedStreams();
            return false;
        }
        return CullForView(FoliageGPUCuller::ShadowSlot(shadowViewIndex), cullInputs);
    }

    bool FoliageRenderer::CullForView(u32 slotIndex, const FoliageGPUCuller::ViewInputs& inputs)
    {
        OLO_PROFILE_FUNCTION();

        // Cleared FIRST and unconditionally. A slot that is not re-culled this
        // frame must not keep claiming last frame's plants -- that is the
        // latched-flag failure TerrainGPUQuadtree::HasDispatched documents, and
        // here it would draw the plants that were visible from a camera position
        // the viewer has already left.
        CullViewSlot& slot = m_CullSlots[slotIndex];
        slot.Active = false;

        // Which of the views sharing this slot this is (#1911): the caller's
        // stable id when it gives one, else the cull's position within the
        // frame, counted before any early-out so a view keeps its place
        // whatever earlier views did.
        const u64 frameSerial = Renderer3D::GetPhysicalFrameSerial();
        if (m_SlotCullOrdinalFrame[slotIndex] != frameSerial)
        {
            m_SlotCullOrdinalFrame[slotIndex] = frameSerial;
            m_SlotCullOrdinal[slotIndex] = 0;
        }
        const u32 cullOrdinal = m_SlotCullOrdinal[slotIndex]++;
        const u32 sizingSlot = std::min(inputs.SizingViewId != FoliageGPUCuller::kNoSizingViewId ? inputs.SizingViewId : cullOrdinal,
                                        FoliageGPUCuller::kMaxSizingViewsPerSlot - 1u);

        // Per-slot buffers are allocated here,
        // outside the rebuild's scope. They are part of the pinned floor (PinnedGpuBytes counts
        // them there), so they are booked to its owner: the main view's would
        // otherwise be unattributed and the shadow views' booked as
        // ShadowPass's own (#1391).
        const RendererMemoryOwnerScope memoryOwner("Foliage pinned representations", MemoryLifetime::Asset);
        if (!EnsureTreeTable() || !RequireTreeTiles(inputs))
            return false;

        if (!IsGPUCullingEnabled())
        {
            EnsureUncompactedStreams();
            return false;
        }

        m_Culler.EnsureInitialised();
        if (!m_Culler.IsAvailable())
        {
            if (!m_WarnedCullUnavailable)
            {
                OLO_CORE_ERROR("FoliageRenderer: GPU culling is unavailable — every generated instance is "
                               "submitted instead. The frame is correct and slower, not empty.");
                m_WarnedCullUnavailable = true;
            }
            EnsureUncompactedStreams();
            return false;
        }

        // Overflows the GPU has already reported mark their slots to grow
        // before this cull uses them (#1581). A poll, never a wait.
        PollCullDemand();

        TArray<FoliageGPUCuller::LayerView> layers;
        TArray<FoliageGPUCuller::Part> parts;
        DescribeView(slotIndex, inputs, layers, parts, slot.FirstPart);
        if (parts.IsEmpty())
            return false;
        const FFoliageTreeTable& table = *m_Table.GetSource();
        const std::span<const FoliageGPUCuller::LayerView> layerSpan(layers.GetData(), static_cast<sizet>(layers.Num()));
        const u32 most = FoliageGPUCuller::MostRefs(table.GetHeader().RowCount);

        // SIZED FROM THIS VIEW (#1581, #1911). Every cull compares its view with the one this slot
        // was last estimated for at the same ordinal and, when it moved (a camera
        // cut, a turn, a step, a new slot, a mesh going resident), counts
        // what the new view can need and grows the slot BEFORE culling
        // if that no longer fits. A slot whose view still overflowed it
        // grows from the demand that came back.
        u32 wanted = 0;
        u32 estimate = 0;
        bool estimated = false;
        const FoliageGPUCuller::SizingView sizingView = FoliageGPUCuller::MakeSizingView(inputs, layerSpan);
        const auto sizingIndex = static_cast<i32>(sizingSlot);
        if (slot.SizedFor.Num() <= sizingIndex)
            slot.SizedFor.SetNum(sizingIndex + 1);
        if (!slot.Resources.Stream ||
            (m_DebugPreemptiveCullSizing && FoliageGPUCuller::SizingViewMoved(slot.SizedFor[sizingIndex], sizingView)))
        {
            const auto estimateStart = std::chrono::steady_clock::now();
            estimate = FoliageGPUCuller::EstimateRefs(table, inputs, layerSpan);
            m_CullSizingEstimateMicroseconds += static_cast<u64>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - estimateStart).count());
            estimated = true;
            if (!slot.Resources.Stream)
                wanted = FoliageGPUCuller::StreamCapacityFor(estimate, most);
            else
            {
                wanted = FoliageGPUCuller::PreemptiveCapacityFor(estimate, slot.Resources.Capacity, most);
                if (wanted != 0u)
                {
                    ++m_CullStreamPreemptiveGrows;
                    // Grow-only and geometric, so a handful per session; a
                    // reallocation is worth one line. Not an overflow: no
                    // plant was dropped.
                    OLO_CORE_INFO("FoliageRenderer: cull slot {} view {} can need {} plant refs and holds {}; growing it to {} "
                                  "before the cull.",
                                  slotIndex, sizingSlot, estimate, slot.Resources.Capacity, wanted);
                }
            }
        }
        const bool overflowGrow = slot.Grow != 0u;
        if (overflowGrow)
        {
            wanted = std::max(wanted, FoliageGPUCuller::StreamCapacityFor(slot.Grow, most));
            // Loud, once per grow: an overflow is a frame that drew short.
            OLO_CORE_INFO("FoliageRenderer: cull slot {} overflowed (wanted {} plant refs, held {}); growing it to {}. That "
                          "frame's dropped plants were counted in FoliageCullDropped.",
                          slotIndex, slot.Grow, slot.Resources.Capacity, std::max(wanted, slot.Resources.Capacity));
            slot.Grow = 0;
            ++m_CullStreamGrows;
            // A shadow slot is shared by every shadow view and learns of an
            // overflow only through the fenced readback, so the frames before
            // this grow drew it short -- and a virtual shadow map's coarse
            // levels keep such pages. Redraw every level once.
            // (The cached cascades' static layers redrew when the
            // overflow was read back: m_ShadowSlotOverflows, #2091.)
            if (slotIndex != static_cast<u32>(FoliageGPUCuller::ViewSlot::Main))
                m_VsmRefreshAfterShadowGrow = true;
        }
        const auto capacityStart = std::chrono::steady_clock::now();
        const auto stateBefore = slot.Resources.State ? slot.Resources.State->GetRHIHandle() : RHI::ResourceHandle{};
        const bool recreated = m_Culler.EnsureViewCapacity(slot.Resources, wanted, table, static_cast<u32>(parts.Num()));
        // The view is recorded as sized only once the slot really holds its
        // estimate: a grow that failed to allocate leaves the record as it
        // was, so the next cull tries again rather than trusting it.
        if (estimated)
            slot.SizedFor[sizingIndex] = slot.Resources.Capacity >= std::min(estimate, most) ? sizingView : FoliageGPUCuller::SizingView{};
        const auto stateAfter = slot.Resources.State ? slot.Resources.State->GetRHIHandle() : RHI::ResourceHandle{};
        // A shadow slot's State buffer replaced by anything but an overflow
        // grow (counted when it was read back) takes with it a demand
        // an earlier cull may have written and no readback has captured
        // yet: a preemptive grow (#1911) for the next view culled into the
        // slot, after a cached cascade's static layer overflowed it. So it
        // counts as an overflow too, and the static foliage redraws (#2091).
        if (!overflowGrow && slotIndex != static_cast<u32>(FoliageGPUCuller::ViewSlot::Main) &&
            stateBefore.IsValid() && stateBefore != stateAfter)
        {
            ++m_ShadowSlotOverflows;
        }
        for (auto& layer : m_Layers)
        {
            const auto& arrays = layer.CulledArrays[slotIndex];
            if (layer.InstanceCount > 0 && (recreated || !arrays.Card || (layer.MeshVBO && !arrays.Mesh)))
                RebuildCulledVertexArrays(layer, slotIndex);
        }
        if (recreated || stateBefore != stateAfter)
            m_RebuildTimings.CullPreparationMs += std::chrono::duration<f64, std::milli>(
                                                      std::chrono::steady_clock::now() - capacityStart)
                                                      .count();

        m_CullDemandUncaptured = true;
        slot.Active = m_Culler.Cull(m_Table, slot.Resources, { parts.GetData(), static_cast<sizet>(parts.Num()) }, layerSpan, inputs,
                                    slotIndex == static_cast<u32>(FoliageGPUCuller::ViewSlot::Main));
        if (!slot.Active)
        {
            // An allocation this cull needs failed and said so. Draw every plant meanwhile.
            EnsureUncompactedStreams();
        }
        return slot.Active;
    }

    void FoliageRenderer::DescribeView(u32 slotIndex, const FoliageGPUCuller::ViewInputs& inputs,
                                       TArray<FoliageGPUCuller::LayerView>& layers, TArray<FoliageGPUCuller::Part>& parts,
                                       TArray<u32>& firstPart) const
    {
        const bool mainView = slotIndex == static_cast<u32>(FoliageGPUCuller::ViewSlot::Main);
        const auto tableLayers = static_cast<i32>(m_Table.GetSource()->GetHeader().LayerCount);
        layers.Reset();
        layers.SetNum(tableLayers);
        parts.Reset();
        firstPart.Init(0u, m_Layers.Num());
        // The vertex stages pick a plant's level from the drawn eye, so a frozen cull has to list it
        // for every level that eye can give it.
        const f32 eyeOffset = CullEyeOffset();
        TArray<LayerDraw> draws;
        for (i32 i = 0; i < std::min(tableLayers, m_Layers.Num()); ++i)
        {
            const auto& layer = m_Layers[i];
            firstPart[i] = static_cast<u32>(parts.Num());
            // A layer authored out of the shadow maps takes no part in a shadow view, and ground cover,
            // which draws its squares directly, in none.
            if (layer.InstanceCount == 0 || m_Cover.contains(i) || (!mainView && !layer.CastShadows))
                continue;
            EnumerateLayerDraws(layer, draws);
            if (draws.IsEmpty())
                continue;

            auto& view = layers[i];
            view.MaxDistance = std::max(layer.ViewDistance, 0.0f);
            if (!mainView && m_CasterDistance > 0.0f)
                view.MaxDistance = std::min(view.MaxDistance, m_CasterDistance);
            const FoliageLod::Params lod = ActiveLod(layer);
            view.Transition0 = FoliageLodTransition0(lod);
            view.Transition1 = FoliageLodTransition1(lod);
            view.ScreenReach = ActiveScreenReach(layer);

            // Every draw of a layer carries the same bands. A cards-only view (#1580) gives every
            // plant to the picture.
            const LayerDraw& bands = draws[0];
            const auto reach = [&layer](f32 start, f32 end)
            { return FoliageLod::MeshRegionReach(start, end, layer.Lod.TransitionSpread, layer.Lod.Hysteresis); };
            const auto from = [&layer](f32 start, f32 end)
            { return FoliageLod::MeshRegionStart(start, end, layer.Lod.TransitionSpread, layer.Lod.Hysteresis); };
            const f32 maxPlantHeight =
                std::max(layer.PlantReach, 0.0f) * FoliageShadowInvalidation::StretchBound(m_TerrainTransform);
            const FoliageShadowInvalidation::CascadeShadowDetail detail =
                LayerCastsCards(layer, inputs.CardCutover)
                    ? FoliageShadowInvalidation::CascadeShadowDetail::CardsOnly
                    : FoliageShadowInvalidation::SelectCascadeShadowDetail(
                          inputs.CardCutover.CascadeTexelWorldSize, maxPlantHeight, !layer.MiddleParts.IsEmpty(),
                          layer.UseImpostor && layer.Impostor.IsValid());
            if (bands.HandoverEnd > 0.0f && detail != FoliageShadowInvalidation::CascadeShadowDetail::CardsOnly)
            {
                view.PictureFrom = from(bands.HandoverStart, bands.HandoverEnd);
                if (detail == FoliageShadowInvalidation::CascadeShadowDetail::MiddleOnly)
                {
                    view.NearTo = -1.0f;
                    view.MiddleFrom = 0.0f;
                    view.MiddleTo = reach(bands.HandoverStart, bands.HandoverEnd);
                }
                else
                {
                    view.NearTo = reach(bands.HandoverStart, bands.HandoverEnd);
                    if (bands.MiddleEnd > 0.0f)
                    {
                        view.MiddleTo = view.NearTo;
                        view.MiddleFrom = from(bands.MiddleStart, bands.MiddleEnd);
                        view.NearTo = reach(bands.MiddleStart, bands.MiddleEnd);
                    }
                }
                view.WidenBands(eyeOffset);
            }
            for (const LayerDraw& draw : draws)
            {
                parts.Add({ draw.IndexCount, draw.BaseIndex, static_cast<u32>(i),
                            !draw.IsAuthoredMesh                    ? FoliageGPUCuller::Level::Picture
                            : draw.Level < FoliageLod::kMiddleLevel ? FoliageGPUCuller::Level::Near
                                                                    : FoliageGPUCuller::Level::Middle });
            }
        }
    }
} // namespace OloEngine
