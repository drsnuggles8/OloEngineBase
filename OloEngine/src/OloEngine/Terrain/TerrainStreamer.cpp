#include "OloEnginePCH.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Terrain/TerrainStreamer.h"
#include "OloEngine/Terrain/TerrainMaterial.h"
#include "OloEngine/Terrain/TerrainGenerator.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Threading/SharedLock.h"
#include "OloEngine/Threading/UniqueLock.h"

#include <algorithm>
#include <charconv>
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

        UnloadAll();
        m_Centre = nullptr;
        m_Config = config;
        if (m_Config.TilePath(0, 0).IsEmpty())
        {
            OLO_CORE_ERROR("TerrainStreamer: invalid tile pattern '{}', expected two signed decimal slots such as tile_%03d_%03d.png",
                           m_Config.TileFilePattern.ToView());
            m_Config.MaxLoadedTiles = 0;
            return;
        }
        OLO_CORE_INFO("TerrainStreamer: Initialized (tileSize={}, loadRadius={}, budget={})",
                      m_Config.TileWorldSize, m_Config.LoadRadius, m_Config.MaxLoadedTiles);
    }

    bool TerrainStreamer::MatchesHorizon(const Ref<TerrainData>& centre, glm::vec2 extent, f32 heightScale) const
    {
        return m_Centre && m_Centre.Raw() == centre.Raw() && Math::BitwiseEqual(m_HorizonExtent, extent) &&
               Math::BitwiseEqual(m_Config.HeightScale, heightScale);
    }

    void TerrainStreamer::InitializeHorizon(const Ref<TerrainData>& centre, glm::vec2 extent, f32 heightScale)
    {
        UnloadAll();
        m_Centre = nullptr;
        if (!centre || !centre->GetRecipe() || centre->GetRecipe()->Radius <= 0 || !std::isfinite(extent.x) || extent.x <= 0.0f ||
            !std::isfinite(extent.y) || extent.y <= 0.0f ||
            !std::isfinite(heightScale) || heightScale <= 0.0f)
            return;
        m_Centre = centre;
        m_MountainGround = {};
        m_MountainTiles = 0;
        m_MountainTransform = glm::mat4(0.0f);
        m_CentreRevision = centre->GetHeightRevision();
        const auto& recipe = *centre->GetRecipe();
        const i32 radius = recipe.Radius;
        m_HorizonExtent = extent;
        m_Config.TileWorldSize = extent.x;
        m_Config.TileResolution = recipe.TileResolution;
        m_Config.HeightScale = heightScale;
        m_Config.LoadRadius = static_cast<u32>(radius);
        m_Config.MaxLoadedTiles = static_cast<u32>((2 * radius + 1) * (2 * radius + 1) - 1);
        m_Config.TileDirectory = recipe.HorizonDirectory.generic_string();
        m_Config.TileFilePattern = "tile_%d_%d.png";
        m_Config.TessellationEnabled = false;
        // The entire horizon fits. Anchor it to the field, never to the eye:
        // an oblique view can see the opposite rim from outside the box.
        for (i32 z = -radius; z <= radius; ++z)
            for (i32 x = -radius; x <= radius; ++x)
                if (x != 0 || z != 0)
                    RequestTileLoad(x, z);
    }

    std::optional<TileCoord> TerrainStreamerConfig::WindowOffset(u32 ordinal) const
    {
        if (ordinal >= MaxLoadedTiles)
            return std::nullopt;
        if (!ordinal)
            return TileCoord{};
        // The inner (2r-1)^2 requests precede ring r. Each edge owns
        // its starting corner and leaves the end corner to the next edge.
        const auto radius = (static_cast<u32>(std::sqrt(static_cast<f64>(ordinal))) + 1u) / 2u;
        if (radius > LoadRadius)
            return std::nullopt;
        const u32 width = 2 * radius;
        const u32 along = ordinal - (width - 1) * (width - 1);
        const auto r = static_cast<i32>(radius);
        const auto offset = static_cast<i32>(along % width) - r;
        switch (along / width)
        {
            case 0:
                return TileCoord{ offset, -r };
            case 1:
                return TileCoord{ r, offset };
            case 2:
                return TileCoord{ -offset, r };
            default:
                return TileCoord{ -r, -offset };
        }
    }

    void TerrainStreamer::Update(const glm::vec3& cameraPos, u64 frameNumber)
    {
        OLO_PROFILE_FUNCTION();

        if (m_Centre)
        {
            // This finite set has no lower-resolution parent to fill a
            // hole. Overlap decoding with the central mesh build, then
            // join once before publishing the first view. A poll alone can
            // leave background tasks queued behind the next frame's work.
            // No camera movement ever queues more horizon reads.
            for (const auto& pending : m_PendingLoads)
                pending.Task.Wait();
            if (m_CentreRevision != m_Centre->GetHeightRevision() && m_Centre->HasCurrentCPUHeights())
            {
                TUniqueLock<FSharedMutex> lock(m_TileMutex);
                for (auto& [coord, tile] : m_Tiles)
                    if (tile->MatchCentreBorder(*m_Centre))
                        tile->BuildHorizonResources();
                m_CentreRevision = m_Centre->GetHeightRevision();
            }
            ProcessCompletedLoads();
            return;
        }

        if (m_Config.MaxLoadedTiles == 0 || !std::isfinite(m_Config.TileWorldSize) || !(m_Config.TileWorldSize > 0.0f))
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
        // Asking for more tiles than can remain resident reloads the
        // evicted tiles every frame, even under a stationary camera.
        {
            TUniqueLock<FSharedMutex> lock(m_TileMutex);
            for (u32 ordinal = 0; const auto offset = m_Config.WindowOffset(ordinal); ++ordinal)
            {
                const TileCoord coord{ cameraTileX + offset->X, cameraTileZ + offset->Z };
                if (auto it = m_Tiles.find(coord); it != m_Tiles.end())
                    it->second->LastUsedFrame = frameNumber;
                else
                    RequestTileLoad(coord.X, coord.Z);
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
                    if (m_Centre)
                    {
                        (void)tile->MatchCentreBorder(*m_Centre);
                        tile->BuildHorizonResources();
                    }
                    else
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

    // Share the centre's layers, but never its splatmap or VT address.
    // Each tile owns only two small weight maps. Extend rules that
    // touch an endpoint to the signed horizon's full height range.
    void TerrainStreamer::PrepareHorizonWeights(const TArray<TerrainLayerRule>& source, const TerrainFormLayers& formLayers)
    {
        TUniqueLock<FSharedMutex> lock(m_TileMutex);
        TArray<TerrainLayerRule> rules;
        sizet completed = 0;
        for (auto& [coord, tile] : m_Tiles)
        {
            ++completed;
            if (tile->GetMaterial())
                continue;
            LaunchProgressChannel::Report({ "Preparing terrain", completed - 1, m_Tiles.size() });
            if (rules.IsEmpty())
            {
                rules = source;
                for (auto& rule : rules)
                {
                    if (rule.MinHeight <= 0.0f)
                        rule.MinHeight = -1.0f;
                    if (rule.MaxHeight >= 1.0f)
                        rule.MaxHeight = 3.0f;
                }
            }
            auto weights = Ref<TerrainMaterial>::Create();
            TerrainGenerator::GenerateSplatmap(*weights, *tile->GetTerrainData(), rules, tile->TileResolution,
                                               tile->WorldSizeX, tile->WorldSizeZ, tile->HeightScale, formLayers);
            tile->SetMaterial(weights);
        }
    }

    const MountainGround& TerrainStreamer::GetMountainGround(const glm::mat4& terrainTransform)
    {
        OLO_PROFILE_FUNCTION();

        // Heights still on their way back from the GPU: the old ground stays.
        if (!m_Centre || !m_Centre->HasCurrentCPUHeights())
            return m_MountainGround;
        const u32 tiles = GetLoadedTileCount();
        const bool moved = !Math::BitwiseEqual(terrainTransform, m_MountainTransform);
        const bool graded = m_Centre->GetHeightRevision() != m_MountainRevision;
        if (!moved && !graded && tiles == m_MountainTiles)
            return m_MountainGround;

        const glm::vec3 scale{ glm::length(glm::vec3(terrainTransform[0])), glm::length(glm::vec3(terrainTransform[1])),
                               glm::length(glm::vec3(terrainTransform[2])) };
        const auto along = [&terrainTransform, &scale](i32 axis)
        { return scale[axis] > 0.0f && terrainTransform[axis][axis] > 0.9999f * scale[axis]; };
        const glm::vec2 extent{ m_HorizonExtent.x * scale.x, m_HorizonExtent.y * scale.z };
        // A grade moves a few metres of ground, which changes no shade ten kilometres away:
        // the wide field keeps the heights it was made with.
        const bool rebuildWide = moved || tiles != m_MountainTiles;
        m_MountainTransform = terrainTransform;
        m_MountainRevision = m_Centre->GetHeightRevision();
        m_MountainTiles = tiles;
        if (!along(0) || !along(1) || !along(2) || std::abs(extent.x - extent.y) > 0.001f * extent.x)
        {
            OLO_CORE_ERROR("TerrainStreamer: the mountains cast no shade: the terrain is turned, mirrored or not square");
            m_MountainGround = {};
            return m_MountainGround;
        }

        const f32 metres = m_Config.HeightScale * scale.y;
        const f32 base = terrainTransform[3].y;
        const auto toWorld = [metres, base](f32 height)
        { return height * metres + base; };

        MountainGround ground;
        ground.Centre = glm::vec2(terrainTransform[3].x, terrainTransform[3].z) + 0.5f * extent;
        ground.Near = Ref<MountainHeights>::Create();
        ground.Near->Posts = m_Centre->GetResolution();
        ground.Near->ExtentMetres = extent.x;
        const auto& heights = m_Centre->GetHeightData();
        ground.Near->Metres.SetNum(heights.Num());
        for (i32 i = 0; i < heights.Num(); ++i)
            ground.Near->Metres[i] = toWorld(heights[i]);

        if (!rebuildWide)
            ground.Wide = m_MountainGround.Wide;
        else if (tiles != 0)
        {
            const i32 radius = static_cast<i32>(m_Config.LoadRadius);
            const u32 across = static_cast<u32>(2 * radius + 1);
            // At most 2049 posts: a tile finer than that gives every second or fourth of its own.
            u32 perTile = m_Config.TileResolution - 1;
            while (perTile > 1 && perTile * across > 2048)
                perTile /= 2;
            ground.Wide = Ref<MountainHeights>::Create();
            ground.Wide->Posts = perTile * across + 1;
            ground.Wide->ExtentMetres = extent.x * static_cast<f32>(across);
            const u32 posts = ground.Wide->Posts;
            ground.Wide->Metres.SetNum(static_cast<i32>(posts * posts));
            TSharedLock<FSharedMutex> lock(m_TileMutex);
            for (i32 tileZ = -radius; tileZ <= radius; ++tileZ)
            {
                for (i32 tileX = -radius; tileX <= radius; ++tileX)
                {
                    const TerrainData* data = m_Centre.Raw();
                    if (tileX != 0 || tileZ != 0)
                    {
                        const auto found = m_Tiles.find({ tileX, tileZ });
                        data = found != m_Tiles.end() ? found->second->GetTerrainData().Raw() : nullptr;
                    }
                    const u32 firstX = static_cast<u32>(tileX + radius) * perTile;
                    const u32 firstZ = static_cast<u32>(tileZ + radius) * perTile;
                    for (u32 z = 0; z <= perTile; ++z)
                    {
                        for (u32 x = 0; x <= perTile; ++x)
                        {
                            const f32 height = data ? data->GetHeightAt(static_cast<f32>(x) / static_cast<f32>(perTile), static_cast<f32>(z) / static_cast<f32>(perTile))
                                                    : 0.0f;
                            // A missing tile casts nothing.
                            ground.Wide->Metres[static_cast<i32>((firstZ + z) * posts + firstX + x)] = toWorld(height);
                        }
                    }
                }
            }
        }
        m_MountainGround = ground;
        return m_MountainGround;
    }

    void TerrainStreamer::StitchLoadedTiles()
    {
        OLO_PROFILE_FUNCTION();

        // The horizon already shares exact posts and a dense fan with
        // the centre. Averaging those posts would move the shared edge.
        if (m_Centre)
            return;
        TUniqueLock<FSharedMutex> lock(m_TileMutex);
        for (auto& [coord, tile] : m_Tiles)
        {
            if (tile->GetState() != TerrainTile::State::Ready)
            {
                continue;
            }

            // Stitch +X neighbor
            if (auto itPX = coord.X < std::numeric_limits<i32>::max() ? m_Tiles.find({ coord.X + 1, coord.Z }) : m_Tiles.end();
                itPX != m_Tiles.end() && itPX->second->GetState() == TerrainTile::State::Ready)
            {
                tile->StitchEdge(*itPX->second, 0);
            }

            // Stitch +Z neighbor
            auto itPZ = coord.Z < std::numeric_limits<i32>::max() ? m_Tiles.find({ coord.X, coord.Z + 1 }) : m_Tiles.end();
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
        auto remaining = TileFilePattern.ToView();
        FString result = TileDirectory + "/";
        for (const i32 coord : { x, z })
        {
            const auto start = remaining.find('%');
            if (start == std::string_view::npos)
                return {};
            result += FString(remaining.substr(0, start));
            remaining.remove_prefix(start + 1);
            const bool zeroPad = remaining.starts_with('0');
            const auto digits = remaining.find_first_not_of("0123456789");
            if (digits == std::string_view::npos || (remaining[digits] != 'd' && remaining[digits] != 'i'))
                return {};
            u32 width = 0;
            if (digits > 0)
            {
                const auto parsed = std::from_chars(remaining.data(), remaining.data() + digits, width);
                if (parsed.ec != std::errc{} || width > 255)
                    return {};
            }
            result += FString(zeroPad ? std::format("{:0{}}", coord, width) : std::format("{:{}}", coord, width));
            remaining.remove_prefix(digits + 1);
        }
        return remaining.contains('%') ? FString{} : result + FString(remaining);
    }

    void TerrainStreamer::RequestTileLoad(i32 gridX, i32 gridZ)
    {
        OLO_PROFILE_FUNCTION();

        // Check if already pending
        TileCoord coord{ gridX, gridZ };
        for (auto& pending : m_PendingLoads)
        {
            if (pending.Coord == coord)
            {
                pending.Tile->LastUsedFrame = m_CurrentFrame;
                return;
            }
        }

        const FString tilePath = m_Config.TilePath(gridX, gridZ);
        if (tilePath.IsEmpty())
            return;
        auto tile = Ref<TerrainTile>::Create();
        tile->GridX = gridX;
        tile->GridZ = gridZ;
        tile->TileResolution = m_Config.TileResolution;
        tile->WorldSizeX = m_Config.TileWorldSize;
        tile->WorldSizeZ = m_Centre ? m_HorizonExtent.y : m_Config.TileWorldSize;
        tile->HeightScale = m_Config.HeightScale;
        tile->WorldOrigin = glm::vec3(
            static_cast<f32>(gridX) * m_Config.TileWorldSize,
            0.0f,
            static_cast<f32>(gridZ) * tile->WorldSizeZ);
        tile->LastUsedFrame = m_CurrentFrame;
        tile->SetState(TerrainTile::State::Loading);

        const bool horizon = static_cast<bool>(m_Centre);
        const std::string formPath = horizon && m_Centre->GetRecipe() && m_Centre->GetRecipe()->HorizonForm
                                         ? (m_Centre->GetRecipe()->HorizonDirectory / TerrainRecipe::FormName(gridX, gridZ)).string()
                                         : std::string{};
        const std::string coverPath = !formPath.empty() && m_Centre->GetRecipe()->Form && m_Centre->GetRecipe()->Form->Ground
                                          ? (m_Centre->GetRecipe()->HorizonDirectory / TerrainRecipe::CoverName(gridX, gridZ)).string()
                                          : std::string{};

        // Async load: CPU heightmap parsing happens on background thread
        // GPU upload deferred to ProcessCompletedLoads on the main thread
        auto loadTask = Tasks::Launch("TerrainTileLoad", [tile, tilePath, horizon, formPath, coverPath]() mutable -> bool
                                      {
                if (horizon)
                {
                    const bool loaded = tile->LoadHorizon(tilePath.ToStdString(), tile->TileResolution);
                    // Without its shares the mountain is still there, by the height and slope rules.
                    if (loaded && !formPath.empty() && !tile->LoadHorizonForm(formPath, coverPath))
                        OLO_CORE_ERROR("TerrainStreamer: Tile[{},{}] is drawn without its form", tile->GridX, tile->GridZ);
                    tile->SetState(loaded ? TerrainTile::State::Loaded : TerrainTile::State::Unloaded);
                    return loaded;
                }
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
