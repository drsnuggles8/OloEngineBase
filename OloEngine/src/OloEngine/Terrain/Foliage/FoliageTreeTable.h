#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Terrain/Foliage/FoliageInstanceRegistry.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"

#include <glm/glm.hpp>
#include <cstddef>
#include <functional>
#include <span>

namespace OloEngine
{
    // Every plant of a foliage system in one GPU table (issue #2092): 16 bytes a plant,
    // plus 64 bytes for each chunk of up to 64 of them. It replaces the 48-byte instance row,
    // the 64-byte GPU Scene plant record and the per-layer group table, 116 bytes a plant.
    //
    // A CHUNK is a square of 8 by 8 generator cells of one layer. The generator puts at most
    // one plant in a cell, so a chunk never holds more than 64, which is one compute
    // work group, and a plant never changes its chunk: cutting a trail empties places in
    // chunks and moves nothing. Positions are 16-bit fractions of the chunk's square and
    // of its height range, so the step is chunk size / 65535: 1.3 mm for a forest at 90 trees
    // a hectare (84 m chunks), less for anything denser.
    //
    // A TILE is a square of chunks, up to 32 by 32 of them over a layer. The plants of a tile are
    // consecutive rows, and it is the unit that is streamed (FoliageResidentTable.h) and the
    // one the CPU counts a view's plants by.
    //
    // A PLANT REF is `chunk << 6 | slot`. The cull writes refs, the vertex stages read the
    // plant through one, and nothing copies a plant.
    //
    // GLSL twin: OloEditor/assets/shaders/include/FoliageTreeTable.glsl. FoliageTreeTableTest
    // holds the encoder to its error bounds; FoliageTreeTableShaderTest decodes the
    // same words on the GPU and compares.
    //
    // The four structs below are the GPU's. In the CPU table FirstRow and FirstMoved count from
    // the start of the table; FFoliageResidentTable writes where they are on the GPU.
    struct FFoliageTreeTableHeader
    {
        u32 LayerCount = 0;
        u32 ChunkCount = 0;
        u32 RowCount = 0;
        u32 MovedCount = 0;
        // Word offsets of the four sections, counted from the end of this header. GPU only.
        u32 LayerOffset = 0;
        u32 ChunkOffset = 0;
        u32 RowOffset = 0;
        u32 MovedOffset = 0;
        u32 PlantCount = 0; // rows with a plant: a clearing edit leaves rows empty
        u32 Pad0[7]{};
    };
    static_assert(sizeof(FFoliageTreeTableHeader) == 64);

    struct FFoliageLayerRecord
    {
        u32 FirstChunk = 0;
        u32 ChunkCount = 0;
        u32 FirstRow = 0;
        u32 PlantCount = 0;
        // Decoding. A row's scale, height and tint are fractions of these.
        f32 ChunkSize = 1.0f; // metres along one side
        f32 TintScale = 1.0f;
        f32 ScaleMin = 1.0f;
        f32 ScaleRange = 0.0f;
        f32 HeightMin = 1.0f;
        f32 HeightRange = 0.0f;
        u32 Salt = 0; // makes two layers' plants draw different random numbers
        // The FoliageBoundsProfile, the only part that changes without a rebuild: a mesh
        // going resident changes what a plant occupies, and rewrites this record alone.
        f32 HalfExtentXZ = 0.5f;
        f32 HalfExtentXZHeightScaled = 0.0f;
        f32 MinY = 0.0f;
        f32 MaxY = 1.0f;
        f32 Displacement = 0.0f; // wind plus interaction

        void SetProfile(const FoliageBoundsProfile& profile);
    };
    static_assert(sizeof(FFoliageLayerRecord) == 64);

    struct FFoliageChunkRecord
    {
        u32 Cell = 0;       // x | z << 16, in chunks
        u32 FirstRow = 0;   // in the table's rows; kNotResident on the GPU while they are not there
        u32 LayerCount = 0; // layer | plants << 16
        u32 FirstMoved = 0; // in the table's moved poses
        f32 YMin = 0.0f;
        f32 YRange = 0.0f;
        f32 MaxScale = 0.0f;
        f32 MaxHeightScale = 0.0f; // the largest height * scale
        u32 Survived[2]{};         // bit per slot: this plant existed in the previous publication
        u32 Moved[2]{};            // bit per slot: and stood, or was sized, differently
        // Where the plants' roots are inside the square, as 8-bit fractions rounded
        // outwards: x min | z min << 8 | x max << 16 | z max << 24.
        u32 RootBox = 0xffff0000u;
        // Ground cover only: the ground's normal at the corners of the square, 16 bits each, x then
        // z (FFoliageTreeTable::AddCover). All zero is no normal, which no real one packs to.
        u32 GroundNormals[2]{};
        u32 Pad0 = 0;

        [[nodiscard]] u32 Layer() const
        {
            return LayerCount & 0xffffu;
        }
        [[nodiscard]] u32 Count() const
        {
            return LayerCount >> 16u;
        }
    };
    static_assert(sizeof(FFoliageChunkRecord) == 64);

    struct FFoliageTreeRow
    {
        u32 PlanXZ = 0;    // x | z << 16, fractions of the chunk's square
        u32 HeightYaw = 0; // y fraction of the chunk's height range | turn << 16
        u32 Shape = 0;     // scale | height << 16, fractions of the layer's ranges
        u32 TintPhase = 0; // r | g << 8 | b << 16 of the layer's TintScale | wind phase << 24
    };
    static_assert(sizeof(FFoliageTreeRow) == 16);

    // Where a surviving plant was in the publication before this one, for the one frame that
    // turns the difference into motion (#2118). Only plants that moved have one.
    struct FFoliageMovedPose
    {
        glm::vec4 PositionScale{};
        glm::vec4 RotationHeight{}; // xy, zw unused
    };
    static_assert(sizeof(FFoliageMovedPose) == 32);

    // A plant as the shaders see it.
    struct FFoliageDecodedTree
    {
        glm::vec3 Position{};
        f32 Scale = 1.0f;
        f32 Rotation = 0.0f;
        f32 Height = 1.0f;
        glm::vec3 Tint{ 1.0f };
        f32 WindPhase = 0.0f;
        f32 Seed = 0.0f;          // the plant's own draw in [0, 1) for hand-overs and thinning
        glm::vec3 GroundNormal{}; // under a tuft of ground cover; zero for any other plant
    };

    namespace FoliageTreeTable
    {
        inline constexpr u32 kChunkCells = 8;
        inline constexpr u32 kChunkPlants = kChunkCells * kChunkCells;
        inline constexpr u32 kRefSlotBits = 6;
        // FFoliageChunkRecord::FirstRow of a chunk whose plants are not on the GPU.
        inline constexpr u32 kNotResident = ~0u;
        // Tiles across a layer, at most.
        inline constexpr u32 kMaxTilesAcross = 32;
        // The scan kernel keeps one counter per layer in shared memory.
        inline constexpr u32 kMaxLayers = 64;

        [[nodiscard]] constexpr u32 MakeRef(u32 chunk, u32 slot)
        {
            return chunk << kRefSlotBits | slot;
        }

        // The plant's integer hash, from bits the shaders have exactly: the packed position in
        // its chunk, the chunk's cell and the layer's salt. Two stages that ask for the same
        // plant's draw get the same number, which a float position would not guarantee.
        [[nodiscard]] u32 Hash(u32 planXZ, u32 chunkCell, u32 salt);
        [[nodiscard]] f32 SeedFromHash(u32 hash);
        // The seed of a registry record, for a caller that has no table (tests, tools).
        [[nodiscard]] f32 SeedOf(const FoliageInstanceRecord& record, f32 spacing, u32 salt);

        // The box the drawn plants of a chunk stay inside, from its roots, its largest plant and the
        // layer's profile. Twin of oloTreeChunkBounds.
        [[nodiscard]] BoundingBox PlantBounds(const glm::vec3& rootMin, const glm::vec3& rootMax, f32 maxScale,
                                              f32 maxHeightScale, const FFoliageLayerRecord& layer);

        struct FChunkSpan
        {
            u32 CellX = 0;
            u32 CellZ = 0;
            u32 First = 0;
            u32 Count = 0;
        };
        // How many chunks one side of a tile has in a layer that is `chunksAcross` chunks wide.
        [[nodiscard]] u32 TileEdge(u32 chunksAcross);
        // Which row each plant gets when a layer's plants are put into chunks: `rowOf` is
        // parallel to `plants`, and `chunks` says which rows are a chunk, tile after tile. Rows
        // count from 0.
        void OrderIntoChunks(const TArray<FoliagePlacement::Placement>& plants, TArray<u32>& rowOf, TArray<FChunkSpan>& chunks);
    } // namespace FoliageTreeTable

    // The chunks of one layer in one square, with what all their plants stay inside.
    struct FFoliageTreeTile
    {
        u32 Layer = 0;
        u32 FirstChunk = 0;
        u32 ChunkCount = 0;
        u32 FirstRow = 0;
        u32 RowCount = 0;
        u32 FirstMoved = 0;
        u32 MovedCount = 0;
        u32 Plants = 0;
        glm::vec3 RootMin{};
        glm::vec3 RootMax{};
        f32 MaxScale = 0.0f;
        f32 MaxHeightScale = 0.0f;
    };

    class FFoliageTreeTable final : public RefCounted
    {
      public:
        // Every enabled layer in the renderer's order; a layer without plants still gets its
        // record, so a layer index is the same everywhere.
        //
        // `records` are the layer's plants in the registry, parallel to `plants`, with
        // m_BufferIndex = OrderIntoChunks' row.
        void AddLayer(std::span<const FoliageInstanceRecord> records, const TArray<FoliagePlacement::Placement>& plants,
                      const TArray<FoliageTreeTable::FChunkSpan>& chunks, f32 spacing, u32 salt,
                      const FoliageBoundsProfile& profile);
        void AddEmptyLayer();
        // A layer of ground cover (FoliageLayer::CoverRadius), which has no registry records: the wind phase
        // is in the row's RotationHeight.w, and no plant counts as a survivor. `groundNormal`
        // gives the terrain's normal at a terrain-local XZ; a tuft is lit by it. `refs` gets
        // each plant's ref, parallel to `plants`.
        using FGroundNormal = std::function<glm::vec3(glm::vec2)>;
        void AddCover(const TArray<FoliagePlacement::Placement>& plants, f32 spacing, u32 salt, const FoliageBoundsProfile& profile,
                      const FGroundNormal& groundNormal, TArray<u32>& refs);
        // Closes the table. False (and logged) when it cannot be addressed: more than
        // kMaxLayers layers, or past the limits of a chunk cell or a buffer.
        [[nodiscard]] bool Finish();

        [[nodiscard]] const FFoliageTreeTableHeader& GetHeader() const
        {
            return m_Header;
        }
        [[nodiscard]] const TArray<FFoliageLayerRecord>& GetLayers() const
        {
            return m_Layers;
        }
        [[nodiscard]] const TArray<FFoliageChunkRecord>& GetChunks() const
        {
            return m_Chunks;
        }
        [[nodiscard]] const TArray<FFoliageTreeRow>& GetRows() const
        {
            return m_Rows;
        }
        [[nodiscard]] const TArray<FFoliageMovedPose>& GetMovedPoses() const
        {
            return m_Moved;
        }
        // With every plant on the GPU.
        [[nodiscard]] u64 GetGpuBytes() const;
        [[nodiscard]] u64 GetCpuBytes() const;
        // Of GetGpuBytes, what is not plant rows.
        [[nodiscard]] u64 GetChunkBytes() const;

        // Changes a layer's bounds. True when they differed, and the record then has to be uploaded.
        bool SetProfile(u32 layer, const FoliageBoundsProfile& profile);

        [[nodiscard]] FFoliageDecodedTree Decode(u32 ref) const;
        // The chunk's box as the cull tests it.
        [[nodiscard]] BoundingBox GetChunkBounds(u32 chunk) const;
        // ── A clearing edit (#2092) ───────────────────────────────────────
        //
        // A chunk keeps its square and its rows whatever is cut in it or grows back, so an edit
        // rewrites the chunks it touches and moves nothing else.
        struct FSlot
        {
            // The slot the plant has now, or below 0 for one that comes back.
            i32 From = -1;
            const FoliageInstanceRecord* Record = nullptr; // of one that comes back
            glm::vec3 Tint{ 1.0f };
        };
        // The rows a chunk was given when the table was built.
        [[nodiscard]] u32 GetChunkCapacity(u32 chunk) const;
        // Whether a plant that comes back fits the ranges the chunk and its layer were built with. One
        // that was there at the last build always does.
        [[nodiscard]] bool CanHold(u32 chunk, const FoliagePlacement::Placement& plant, bool allowHeightChange = false) const;
        // Returns true if the chunk's owning tile expanded its vertical bounds (requiring residency recount).
        bool RewriteChunk(u32 chunk, std::span<const FSlot> slots);
        // The tile a chunk is in.
        [[nodiscard]] u32 GetTileOf(u32 chunk) const;

        // The refs of a layer's plants, for a draw that was not culled.
        void AppendRefs(u32 layer, TArray<u32>& out) const;
        // A ref's row within its layer, which is what the registry's m_BufferIndex names.
        [[nodiscard]] u32 GetLayerRow(u32 ref) const;

        // Every layer's tiles, layer after layer.
        [[nodiscard]] const TArray<FFoliageTreeTile>& GetTiles() const
        {
            return m_Tiles;
        }
        [[nodiscard]] std::span<const FFoliageTreeTile> GetTiles(u32 layer) const
        {
            const glm::uvec2 range = m_LayerTiles[static_cast<i32>(layer)];
            return { m_Tiles.GetData() + range.x, range.y };
        }
        // The box every plant of a tile stays inside.
        [[nodiscard]] BoundingBox GetTileBounds(const FFoliageTreeTile& tile) const;

      private:
        struct FTree
        {
            glm::vec3 Position{};
            f32 Scale = 1.0f;
            f32 Rotation = 0.0f;
            f32 Height = 1.0f;
            f32 WindPhase = 0.0f;
            glm::vec3 Tint{ 1.0f };
            const FoliageInstanceRecord* Record = nullptr; // null: a plant that was not there before
        };
        [[nodiscard]] static FTree TreeOf(const FoliageInstanceRecord& record, const glm::vec3& tint);
        [[nodiscard]] static FFoliageTreeRow EncodeRow(const FTree& tree, const FFoliageLayerRecord& layer, const FFoliageChunkRecord& chunk);
        // `treeAt(i)` is plant i, and `rowOf[i]` its row within the layer.
        template<typename TreeAt>
        void AddPlants(u32 count, const TreeAt& treeAt, const TArray<u32>& rowOf, const TArray<FoliageTreeTable::FChunkSpan>& chunks,
                       f32 spacing, u32 salt, const FoliageBoundsProfile& profile);

        FFoliageTreeTableHeader m_Header;
        TArray<FFoliageLayerRecord> m_Layers;
        TArray<FFoliageChunkRecord> m_Chunks;
        TArray<FFoliageTreeRow> m_Rows;
        TArray<FFoliageMovedPose> m_Moved;
        TArray<FFoliageTreeTile> m_Tiles;
        TArray<glm::uvec2> m_LayerTiles; // first tile, tiles
        bool m_CellOutOfRange = false;
    };
} // namespace OloEngine
