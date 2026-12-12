#include "OloEnginePCH.h"
#include "OloEngine/Terrain/TerrainStreamer.h"
#include "OloEngine/Terrain/TerrainMaterial.h"
#include "OloEngine/Threading/SharedLock.h"
#include "OloEngine/Threading/UniqueLock.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <limits>
#include <string_view>

namespace OloEngine
{
    struct TerrainTileAge
    {
        TileCoord first;
        u64 second;
    };

    TerrainStreamer::~TerrainStreamer()
    {
        OLO_PROFILE_FUNCTION();

        UnloadAll();
    }

    void TerrainStreamer::Initialize(const TerrainStreamerConfig& config)
    {
        OLO_PROFILE_FUNCTION();

        m_Config = config;
        OLO_CORE_INFO("TerrainStreamer: Initialized (tileSize={}, loadRadius={}, budget={})",
                      m_Config.TileWorldSize, m_Config.LoadRadius, m_Config.MaxLoadedTiles);
    }

    void TerrainStreamer::Update(const glm::vec3& cameraPos, u64 frameNumber)
    {
        OLO_PROFILE_FUNCTION();

        if (!std::isfinite(m_Config.TileWorldSize) || !(m_Config.TileWorldSize > 0.0f))
        {
            return;
        }

        m_CurrentFrame = frameNumber;

        // A small but invertible parent scale can put the local-space camera
        // beyond the addressable grid. Check the whole window before narrowing.
        const f64 tileX = std::floor(static_cast<f64>(cameraPos.x) / m_Config.TileWorldSize);
        const f64 tileZ = std::floor(static_cast<f64>(cameraPos.z) / m_Config.TileWorldSize);
        const f64 minTile = static_cast<f64>(std::numeric_limits<i32>::min()) + m_Config.LoadRadius;
        const f64 maxTile = static_cast<f64>(std::numeric_limits<i32>::max()) - m_Config.LoadRadius;
        if (!(tileX >= minTile && tileX <= maxTile && tileZ >= minTile && tileZ <= maxTile) ||
            m_Config.LoadRadius >= static_cast<u32>(std::numeric_limits<i32>::max()))
            return;
        const auto cameraTileX = static_cast<i32>(tileX);
        const auto cameraTileZ = static_cast<i32>(tileZ);
        const auto radius = static_cast<i32>(m_Config.LoadRadius);

        // Mark all tiles in the load radius as needed. One exclusive lock spans the
        // whole scan; the loop body is fast and the per-iteration lock the previous
        // implementation took had no concurrency benefit.
        {
            TUniqueLock<FSharedMutex> lock(m_TileMutex);
            for (i32 dz = -radius; dz <= radius; ++dz)
            {
                for (i32 dx = -radius; dx <= radius; ++dx)
                {
                    i32 gx = cameraTileX + dx;
                    i32 gz = cameraTileZ + dz;
                    TileCoord coord{ gx, gz };

                    auto it = m_Tiles.find(coord);
                    if (it != m_Tiles.end())
                    {
                        // Tile exists — update LRU timestamp
                        it->second->LastUsedFrame = frameNumber;
                    }
                    else
                    {
                        // Need to load this tile
                        RequestTileLoad(gx, gz);
                    }
                }
            }
        }

        // Process completed async loads (GPU upload on main thread). Takes its own
        // exclusive lock when committing the new tile; must run with the scan lock
        // released so we don't recursively acquire FSharedMutex.
        ProcessCompletedLoads();

        // Evict tiles over budget
        EvictOverBudget();
    }

    void TerrainStreamer::ProcessCompletedLoads()
    {
        OLO_PROFILE_FUNCTION();

        i32 pendingIndex = 0;
        while (pendingIndex < m_PendingLoads.Num())
        {
            auto* it = &m_PendingLoads[pendingIndex];
            if (it->Task.IsCompleted())
            {
                if (auto& tile = it->Tile; tile->GetState() == TerrainTile::State::Loaded)
                {
                    // Build GPU resources on main thread
                    tile->BuildGPUResources(
                        m_Config.TessellationEnabled,
                        m_Config.TargetTriangleSize,
                        m_Config.MorphRegion);

                    if (m_SharedMaterial)
                    {
                        tile->SetMaterial(m_SharedMaterial);
                    }

                    {
                        TUniqueLock<FSharedMutex> lock(m_TileMutex);
                        m_Tiles[it->Coord] = tile;
                    }

                    OLO_CORE_TRACE("TerrainStreamer: Tile[{},{}] ready", it->Coord.X, it->Coord.Z);
                }
                else
                {
                    OLO_CORE_WARN("TerrainStreamer: Tile[{},{}] failed to load", it->Coord.X, it->Coord.Z);
                }

                m_PendingLoads.RemoveAt(pendingIndex, 1, EAllowShrinking::No);
            }
            else
            {
                ++pendingIndex;
            }
        }
    }

    void TerrainStreamer::GetReadyTiles(TArray<Ref<TerrainTile>>& outTiles) const
    {
        TSharedLock<FSharedMutex> lock(m_TileMutex);
        outTiles.Reset();
        outTiles.Reserve(m_Tiles.size());
        for (auto& [coord, tile] : m_Tiles)
        {
            if (tile->GetState() == TerrainTile::State::Ready)
            {
                outTiles.Add(tile);
            }
        }
    }

    void TerrainStreamer::SetMaterial(const Ref<TerrainMaterial>& material)
    {
        TUniqueLock<FSharedMutex> lock(m_TileMutex);
        m_SharedMaterial = material;
        for (auto& [coord, tile] : m_Tiles)
        {
            tile->SetMaterial(material);
        }
    }

    void TerrainStreamer::StitchLoadedTiles()
    {
        OLO_PROFILE_FUNCTION();

        // StitchEdge mutates the tile's GPU mesh, but the read-side aliasing here is
        // safe: tile pointers are stable for the lifetime of the entry in m_Tiles, and
        // the only writers (ProcessCompletedLoads / EvictOverBudget / UnloadAll) take
        // an exclusive lock that excludes this scan.
        TSharedLock<FSharedMutex> lock(m_TileMutex);
        for (auto& [coord, tile] : m_Tiles)
        {
            if (tile->GetState() != TerrainTile::State::Ready)
            {
                continue;
            }

            // Stitch +X neighbor
            if (auto itPX = m_Tiles.find({ coord.X + 1, coord.Z }); itPX != m_Tiles.end() && itPX->second->GetState() == TerrainTile::State::Ready)
            {
                tile->StitchEdge(*itPX->second, 0);
            }

            // Stitch +Z neighbor
            auto itPZ = m_Tiles.find({ coord.X, coord.Z + 1 });
            if (itPZ != m_Tiles.end() && itPZ->second->GetState() == TerrainTile::State::Ready)
            {
                tile->StitchEdge(*itPZ->second, 2);
            }
        }
    }

    u32 TerrainStreamer::GetLoadedTileCount() const
    {
        TSharedLock<FSharedMutex> lock(m_TileMutex);
        u32 count = 0;
        for (auto& [coord, tile] : m_Tiles)
        {
            if (tile->GetState() == TerrainTile::State::Ready)
            {
                ++count;
            }
        }
        return count;
    }

    u32 TerrainStreamer::GetLoadingTileCount() const
    {
        return static_cast<u32>(m_PendingLoads.Num());
    }

    Ref<TerrainTile> TerrainStreamer::GetTile(i32 gridX, i32 gridZ) const
    {
        TSharedLock<FSharedMutex> lock(m_TileMutex);
        if (auto it = m_Tiles.find({ gridX, gridZ }); it != m_Tiles.end())
        {
            return it->second;
        }
        return nullptr;
    }

    void TerrainStreamer::UnloadAll()
    {
        OLO_PROFILE_FUNCTION();

        // Wait for all pending loads to finish
        for (const auto& pending : m_PendingLoads)
        {
            pending.Task.Wait();
        }
        m_PendingLoads.Reset();

        TUniqueLock<FSharedMutex> lock(m_TileMutex);
        for (auto& [coord, tile] : m_Tiles)
        {
            tile->Unload();
        }
        m_Tiles.clear();
    }

    FString TerrainStreamerConfig::TilePath(i32 x, i32 z) const
    {
        const auto pattern = TileFilePattern.ToView();
        const auto first = pattern.find('%');
        if (first == std::string_view::npos || !pattern.substr(first).starts_with("%d"))
            return {};
        const auto second = pattern.find('%', first + 2);
        if (second == std::string_view::npos || !pattern.substr(second).starts_with("%d") ||
            pattern.find('%', second + 2) != std::string_view::npos)
            return {};
        return FString(std::format("{}/{}{}{}{}{}", TileDirectory.ToView(), pattern.substr(0, first), x,
                                   pattern.substr(first + 2, second - first - 2), z, pattern.substr(second + 2)));
    }

    void TerrainStreamer::RequestTileLoad(i32 gridX, i32 gridZ)
    {
        OLO_PROFILE_FUNCTION();

        // Check if already pending
        TileCoord coord{ gridX, gridZ };
        for (const auto& pending : m_PendingLoads)
        {
            if (pending.Coord == coord)
            {
                return;
            }
        }

        auto tile = Ref<TerrainTile>::Create();
        tile->GridX = gridX;
        tile->GridZ = gridZ;
        tile->TileResolution = m_Config.TileResolution;
        tile->WorldSizeX = m_Config.TileWorldSize;
        tile->WorldSizeZ = m_Config.TileWorldSize;
        tile->HeightScale = m_Config.HeightScale;
        tile->WorldOrigin = glm::vec3(
            static_cast<f32>(gridX) * m_Config.TileWorldSize,
            0.0f,
            static_cast<f32>(gridZ) * m_Config.TileWorldSize);
        tile->LastUsedFrame = m_CurrentFrame;
        tile->SetState(TerrainTile::State::Loading);

        const FString tilePath = m_Config.TilePath(gridX, gridZ);
        if (tilePath.IsEmpty())
            return;

        // Async load: CPU heightmap parsing happens on background thread
        // GPU upload deferred to ProcessCompletedLoads on the main thread
        auto loadTask = Tasks::Launch("TerrainTileLoad", [tile, tilePath]() mutable -> bool
                                      {
                if (std::filesystem::exists(tilePath.ToStdString()))
                {
                    if (tile->LoadFromFile(tilePath.ToStdString()))
                    {
                        tile->SetState(TerrainTile::State::Loaded);
                        return true;
                    }
                }
                else
                {
                    // No file on disk — create a flat tile
                    tile->CreateFlat(tile->TileResolution, 0.0f);
                    tile->SetState(TerrainTile::State::Loaded);
                    return true;
                }
                tile->SetState(TerrainTile::State::Unloaded);
                return false; }, Tasks::ETaskPriority::BackgroundNormal);

        m_PendingLoads.Add({ coord, std::move(loadTask), tile });
    }

    void TerrainStreamer::EvictOverBudget()
    {
        OLO_PROFILE_FUNCTION();

        TUniqueLock<FSharedMutex> lock(m_TileMutex);

        if (m_Tiles.size() <= m_Config.MaxLoadedTiles)
        {
            return;
        }

        // Collect tiles sorted by LRU timestamp
        TArray<TerrainTileAge> sortedTiles;
        sortedTiles.Reserve(m_Tiles.size());
        for (auto& [coord, tile] : m_Tiles)
        {
            sortedTiles.Add({ coord, tile->LastUsedFrame });
        }

        std::ranges::sort(std::span(sortedTiles.GetData(), static_cast<sizet>(sortedTiles.Num())),
                          [](const auto& a, const auto& b)
                          { return a.second < b.second; });

        // Evict oldest tiles until under budget
        sizet toEvict = m_Tiles.size() - m_Config.MaxLoadedTiles;
        for (sizet i = 0; i < toEvict && i < sortedTiles.Num(); ++i)
        {
            auto it = m_Tiles.find(sortedTiles[i].first);
            if (it != m_Tiles.end())
            {
                it->second->Unload();
                m_Tiles.erase(it);
                OLO_CORE_TRACE("TerrainStreamer: Evicted tile[{},{}]",
                               sortedTiles[i].first.X, sortedTiles[i].first.Z);
            }
        }
    }
} // namespace OloEngine
