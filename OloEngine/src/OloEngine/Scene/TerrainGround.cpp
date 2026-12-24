#include "OloEnginePCH.h"
#include "OloEngine/Scene/TerrainGround.h"

#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainFrame.h"
#include "OloEngine/Terrain/TerrainStreamer.h"

#include <glm/glm.hpp>

#include <cmath>
#include <limits>

namespace OloEngine
{
    TerrainGroundSampler::TerrainGroundSampler(const Scene& scene)
    {
        const auto add = [this](const Ref<TerrainData>& data, const TerrainFrame& frame, f32 sizeX, f32 sizeZ, f32 heightScale)
        {
            if (const auto surface = Surface(data.Raw(), frame.Model, frame.SupportsVerticalHeight(), sizeX, sizeZ, heightScale))
                m_Terrains.Add(*surface);
        };
        const auto terrains = scene.GetAllEntitiesWith<TerrainComponent>();
        for (const auto entity : terrains)
        {
            const auto& terrain = terrains.get<TerrainComponent>(entity);
            const TerrainFrame frame{ scene.ComputeWorldTransform(entity) };
            if (!terrain.m_StreamingEnabled)
            {
                add(terrain.m_TerrainData, frame, terrain.m_WorldSizeX, terrain.m_WorldSizeZ, terrain.m_HeightScale);
            }
            else if (terrain.m_Streamer)
            {
                TArray<Ref<TerrainTile>> ready;
                terrain.m_Streamer->GetReadyTiles(ready);
                for (const auto& tile : ready)
                {
                    m_ResidentTiles.Add(tile->GetTerrainData());
                    add(tile->GetTerrainData(), TerrainFrame{ frame.TileModel(tile->WorldOrigin) },
                        tile->WorldSizeX, tile->WorldSizeZ, tile->HeightScale);
                }
            }
        }
    }

    std::optional<TerrainGroundSampler::Terrain> TerrainGroundSampler::Surface(const TerrainData* data, const glm::mat4& model, bool vertical, f32 sizeX, f32 sizeZ, f32 heightScale)
    {
        if (!data || data->GetResolution() < 2u || !(sizeX > 0.0f) || !(sizeZ > 0.0f) || !vertical)
            return std::nullopt;
        return Terrain{ data, model, glm::inverse(model), sizeX, sizeZ, heightScale };
    }

    bool TerrainGroundSampler::Covers(const Terrain& terrain, f32 x, f32 z, glm::vec2& uv)
    {
        const glm::vec4 local = terrain.InverseWorld * glm::vec4(x, 0.0f, z, 1.0f);
        const f32 nx = local.x / terrain.SizeX;
        const f32 nz = local.z / terrain.SizeZ;
        if (!std::isfinite(nx) || !std::isfinite(nz) || nx < 0.0f || nx > 1.0f || nz < 0.0f || nz > 1.0f)
            return false;
        uv = { nx, nz };
        return true;
    }

    std::optional<f32> TerrainGroundSampler::HeightOn(const Terrain& terrain, glm::vec2 uv)
    {
        const f32 height = terrain.Data->GetHeightAt(uv.x, uv.y) * terrain.HeightScale;
        const f32 worldY = (terrain.World * glm::vec4(uv.x * terrain.SizeX, height, uv.y * terrain.SizeZ, 1.0f)).y;
        return std::isfinite(worldY) ? std::optional(worldY) : std::nullopt;
    }

    const TerrainGroundSampler::Terrain* TerrainGroundSampler::FindSurface(f32 x, f32 z, glm::vec2& uv) const
    {
        if (!std::isfinite(x) || !std::isfinite(z))
            return nullptr;
        for (const Terrain& terrain : m_Terrains)
        {
            if (Covers(terrain, x, z, uv))
                return &terrain;
        }
        return nullptr;
    }

    std::optional<f32> TerrainGroundSampler::HeightAt(f32 x, f32 z) const
    {
        glm::vec2 uv;
        const auto* terrain = FindSurface(x, z, uv);
        return terrain ? HeightOn(*terrain, uv) : std::nullopt;
    }

    std::optional<f32> TerrainGroundSampler::HeightOnce(const Scene& scene, f32 x, f32 z)
    {
        if (!std::isfinite(x) || !std::isfinite(z))
            return std::nullopt;
        glm::vec2 uv;
        const auto terrains = scene.GetAllEntitiesWith<TerrainComponent>();
        for (const auto entity : terrains)
        {
            const auto& terrain = terrains.get<TerrainComponent>(entity);
            const TerrainFrame frame{ scene.ComputeWorldTransform(entity) };
            if (!terrain.m_StreamingEnabled)
            {
                const auto surface = Surface(terrain.m_TerrainData.Raw(), frame.Model, frame.SupportsVerticalHeight(),
                                             terrain.m_WorldSizeX, terrain.m_WorldSizeZ, terrain.m_HeightScale);
                if (surface && Covers(*surface, x, z, uv))
                    return HeightOn(*surface, uv);
                continue;
            }
            const f32 size = terrain.m_Streamer ? terrain.m_Streamer->GetConfig().TileWorldSize : 0.0f;
            const auto local = size > 0.0f ? frame.ToLocal({ x, 0.0f, z }) : std::nullopt;
            if (!local)
                continue;
            const f64 gridX = std::floor(static_cast<f64>(local->x) / size), gridZ = std::floor(static_cast<f64>(local->z) / size);
            constexpr f64 most = std::numeric_limits<i32>::max();
            if (!(std::abs(gridX) < most) || !(std::abs(gridZ) < most))
                continue;
            const auto tile = terrain.m_Streamer->GetTile(static_cast<i32>(gridX), static_cast<i32>(gridZ));
            if (!tile || tile->GetState() != TerrainTile::State::Ready)
                continue;
            const TerrainFrame tileFrame{ frame.TileModel(tile->WorldOrigin) };
            const auto surface = Surface(tile->GetTerrainData().Raw(), tileFrame.Model, tileFrame.SupportsVerticalHeight(), tile->WorldSizeX, tile->WorldSizeZ, tile->HeightScale);
            if (surface && Covers(*surface, x, z, uv))
                return HeightOn(*surface, uv);
        }
        return std::nullopt;
    }

    std::optional<f32> TerrainGroundSampler::SlopeDegreesAt(f32 x, f32 z) const
    {
        glm::vec2 uv;
        if (const auto* terrain = FindSurface(x, z, uv))
        {
            const glm::vec3 local = terrain->Data->GetNormalAt(uv.x, uv.y, terrain->SizeX, terrain->SizeZ, terrain->HeightScale);
            const glm::vec3 normal = glm::transpose(glm::mat3(terrain->InverseWorld)) * local;
            const f32 slope = glm::degrees(std::atan2(std::hypot(normal.x, normal.z), std::abs(normal.y)));
            if (std::isfinite(slope))
                return slope;
        }
        return std::nullopt;
    }

    std::optional<f32> SampleTerrainGroundHeight(const Scene& scene, f32 x, f32 z)
    {
        return TerrainGroundSampler::HeightOnce(scene, x, z);
    }
} // namespace OloEngine
