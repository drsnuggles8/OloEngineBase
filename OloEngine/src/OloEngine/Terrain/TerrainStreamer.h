#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/MountainShadeMap.h"
#include "OloEngine/Terrain/TerrainTile.h"
#include "OloEngine/Task/Task.h"
#include "OloEngine/Threading/SharedMutex.h"

#include <glm/glm.hpp>
#include <optional>
#include "OloEngine/Containers/String.h"
#include <unordered_map>
#include "OloEngine/Containers/Array.h"

namespace OloEngine
{
    class Frustum;
    class TerrainMaterial;
    struct TerrainLayerRule;

    // Key for the tile grid (hash-friendly pair of ints)
    struct TileCoord
    {
        i32 X = 0;
        i32 Z = 0;

        bool operator==(const TileCoord& other) const
        {
            return X == other.X && Z == other.Z;
        }
    };

    struct TileCoordHash
    {
        sizet operator()(const TileCoord& c) const
        {
            sizet h1 = std::hash<i32>{}(c.X);
            sizet h2 = std::hash<i32>{}(c.Z);
            return h1 ^ (h2 * 0x9E3779B97F4A7C15ULL + 0x9E3779B9ULL + (h1 << 6) + (h1 >> 2));
        }
    };

    // Configuration for the terrain streamer
    struct TerrainStreamerConfig
    {
        // World-space size of each tile (shared for all tiles)
        f32 TileWorldSize = 256.0f;
        f32 HeightScale = 64.0f;

        // Tile heightmap resolution (quads per side + 1 for border)
        u32 TileResolution = 513;

        // How many tiles to keep loaded around the camera (radius in tiles)
        u32 LoadRadius = 3;

        // Total tile budget (LRU eviction when exceeded)
        u32 MaxLoadedTiles = 25;

        // Tessellation settings passed to each tile
        bool TessellationEnabled = true;
        f32 TargetTriangleSize = 8.0f;
        f32 MorphRegion = 0.3f;

        // Base directory for tile files (e.g., "assets/terrain/tiles/")
        FString TileDirectory;

        // Pattern for tile filenames, %d/%d replaced by GridX/GridZ
        // e.g., "tile_%d_%d.raw"
        FString TileFilePattern = "tile_%d_%d.raw";

        // Empty for a malformed pattern. Optional decimal field widths
        // and zero padding are supported, e.g. tile_%03d_%03d.png.
        // Only the two coordinate slots
        // are substitutions. Never interpret a scene string as printf code.
        [[nodiscard]] FString TilePath(i32 x, i32 z) const;

        // Camera-centred streaming only. Visit concentric square rings,
        // stopping at the first of the radius and the resident tile budget.
        [[nodiscard]] std::optional<TileCoord> WindowOffset(u32 ordinal) const;
    };

    // Manages a grid of terrain tiles, streaming them in/out based on camera proximity.
    // Uses an LRU cache with configurable tile budget and async loading via the Task system.
    struct TerrainPendingLoad
    {
        TileCoord Coord;
        Tasks::TTask<bool> Task;
        Ref<TerrainTile> Tile;
    };

    // Task and Ref own external objects; TileCoord contains only integer coordinates.
    template<>
    struct TIsTriviallyRelocatable<TerrainPendingLoad>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(TerrainPendingLoad::Coord)>::Value &&
                                      TIsTriviallyRelocatable<decltype(TerrainPendingLoad::Task)>::Value &&
                                      TIsTriviallyRelocatable<decltype(TerrainPendingLoad::Tile)>::Value;
    };

    class TerrainStreamer : public RefCounted
    {
      public:
        TerrainStreamer() = default;
        ~TerrainStreamer() override;

        void Initialize(const TerrainStreamerConfig& config);

        // Finite recipe extent. The central field remains on the entity
        // for gameplay, collision, picking and the adaptive material cache.
        void InitializeHorizon(const Ref<TerrainData>& centre, glm::vec2 extent, f32 heightScale);
        [[nodiscard]] bool MatchesHorizon(const Ref<TerrainData>& centre, glm::vec2 extent, f32 heightScale) const;

        // Call each frame with the camera position. Determines which tiles are needed,
        // queues loads for missing tiles, and evicts tiles over the budget.
        void Update(const glm::vec3& cameraPos, u64 frameNumber);

        // Process completed async loads on the main thread (GPU upload)
        void ProcessCompletedLoads();

        // Get all ready tiles for rendering
        void GetReadyTiles(TArray<Ref<TerrainTile>>& outTiles) const;

        // Set shared material for all tiles
        void SetMaterial(const Ref<TerrainMaterial>& material);
        void PrepareHorizonWeights(const TArray<TerrainLayerRule>& source, const TerrainFormLayers& formLayers = {});

        // The heights of the recipe's terrain and its horizon as one ground whose ridges
        // cast on each other (issue #2173), in the world of `terrainTransform`. Made again
        // only when a height, a tile or the transform changed. Empty for a camera-centred
        // stream, and, with a logged reason, for a terrain that is not square or is turned.
        [[nodiscard]] const MountainGround& GetMountainGround(const glm::mat4& terrainTransform);

        // Stitch edges between loaded neighboring tiles
        void StitchLoadedTiles();

        [[nodiscard]] const TerrainStreamerConfig& GetConfig() const
        {
            return m_Config;
        }
        [[nodiscard]] u32 GetLoadedTileCount() const;
        [[nodiscard]] u32 GetLoadingTileCount() const;

        // Get the tile at a given grid coordinate (may be null if not loaded)
        [[nodiscard]] Ref<TerrainTile> GetTile(i32 gridX, i32 gridZ) const;

        // Force-unload all tiles
        void UnloadAll();

      private:
        // Request async load for a tile
        void RequestTileLoad(i32 gridX, i32 gridZ);

        // Evict least-recently-used tiles until under budget
        void EvictOverBudget();

        TerrainStreamerConfig m_Config;
        Ref<TerrainData> m_Centre;
        glm::vec2 m_HorizonExtent{ 0.0f };
        u64 m_CentreRevision = 0;
        MountainGround m_MountainGround;
        glm::mat4 m_MountainTransform{ 0.0f };
        u64 m_MountainRevision = 0;
        u32 m_MountainTiles = 0;
        Ref<TerrainMaterial> m_SharedMaterial;

        // All known tiles, keyed by grid coordinate
        std::unordered_map<TileCoord, Ref<TerrainTile>, TileCoordHash> m_Tiles;

        // Track in-flight async load tasks
        using PendingLoad = TerrainPendingLoad;
        TArray<PendingLoad> m_PendingLoads;

        // Protects m_Tiles and m_SharedMaterial during async load completion.
        // GetReadyTiles, GetTile and GetLoadedTileCount take shared locks.
        // Publication, border changes, material changes and eviction take
        // exclusive locks. A Ref extends lifetime, not the lock. Inspect
        // mutable rendering resources only on the game thread.
        mutable FSharedMutex m_TileMutex;

        // Current frame number for LRU tracking of newly requested tiles
        u64 m_CurrentFrame = 0;
    };
} // namespace OloEngine
