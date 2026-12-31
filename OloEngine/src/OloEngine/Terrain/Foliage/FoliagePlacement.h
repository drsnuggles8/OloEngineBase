#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Terrain/Foliage/FoliageLayer.h"
#include "OloEngine/Terrain/Foliage/Forest.h"

#include "OloEngine/Containers/Array.h"
#include <array>
#include <optional>

namespace OloEngine
{
    class TerrainMaterial;
    class TerrainData;
} // namespace OloEngine

// The placement half of foliage generation, split out of FoliageRenderer
// (issue #1230).
//
// This is pure CPU: heightfield sampling, slope and splatmap gating, the
// species habitat rules and clump field of #1254, and the deterministic
// jitter/scale/rotation hash. It creates no GL objects, so the identity
// contract it feeds can be pinned by a headless test that runs the REAL
// generator rather than a stand-in.
//
// FoliageRenderer::GenerateInstances is the only production caller; it takes
// these placements, uploads their rows to the instance VBO and hands the same
// placements to FoliageInstanceRegistry so a plant's id is keyed on its grid
// cell rather than its row in that buffer.
namespace OloEngine::FoliagePlacement
{
    // Immutable CPU mask snapshot. No TerrainMaterial or GPU-backed texture is
    // retained by a generation worker.
    struct MaskSnapshot
    {
        std::array<TArray<u8>, 2> Planes;
        u32 Resolution = 0;
        // What a running game built on, kept apart from the painted planes so a
        // tree it removed can still be told from a place no tree grows
        // (GenerateLayer's keepCleared). Empty = nothing built.
        TArray<u8> Construction;
        u32 ConstructionChannel = 0;
        std::optional<ForestMask> Forest;
        // TerrainData::GetForestGround, for a mask that follows the terrain.
        TArray<f32> Ground;
        u32 GroundResolution = 0;
        TArray<ForestCorridor> Clearings;
        // Terrain-local XZ of the corner of the heights: zero for the terrain itself, a tile's own
        // corner for a tile around it. The forest, its clearings and the clumps are read there, so
        // they go on across the border. The plants' positions count from the corner.
        glm::vec2 Origin{ 0.0f };
        // Takes the place of Ground when it is filled, for a map of a tile.
        ForestBroadField Broad;
        // Non-owning views used by synchronous game-thread local edits (BorrowMasks) to avoid
        // copying full splatmap planes and forest ground. Empty = read the owning arrays above.
        std::array<std::span<const u8>, 2> PlaneViews{};
        std::span<const u8> ConstructionView{};
        std::span<const f32> GroundView{};

        [[nodiscard]] std::span<const u8> PlaneSpan(u32 plane) const
        {
            return !PlaneViews[plane].empty()
                       ? PlaneViews[plane]
                       : std::span<const u8>(Planes[plane].GetData(), static_cast<sizet>(Planes[plane].Num()));
        }
        [[nodiscard]] std::span<const u8> ConstructionSpan() const
        {
            return !ConstructionView.empty()
                       ? ConstructionView
                       : std::span<const u8>(Construction.GetData(), static_cast<sizet>(Construction.Num()));
        }
        [[nodiscard]] std::span<const f32> GroundSpan() const
        {
            return !GroundView.empty()
                       ? GroundView
                       : std::span<const f32>(Ground.GetData(), static_cast<sizet>(Ground.Num()));
        }
    };

    [[nodiscard]] MaskSnapshot SnapshotMasks(const TerrainMaterial* material, const TerrainData* terrain = nullptr);
    // Zero-copy view for synchronous game-thread edits. Borrows `material` and `terrain` buffers
    // and must not outlive them or cross to a worker thread.
    [[nodiscard]] MaskSnapshot BorrowMasks(const TerrainMaterial* material, const TerrainData* terrain = nullptr);
    // Add a runtime exclusion field to the snapshot. A layer that reads `channel` as its
    // exclusion channel sees the larger of the painted and the runtime weight. The
    // terrain material can be shared with another scene, so it is never written.
    void ApplyExclusion(MaskSnapshot& masks, u32 channel, const TArray<u8>& weights);
    void ApplyExclusionView(MaskSnapshot& masks, u32 channel, const TArray<u8>& weights);
    struct Placement
    {
        // The generator grid cell this plant came from. Together with the
        // layer and the placement signature this IS the plant's identity —
        // see FoliageInstanceRegistry.
        u32 m_CellX = 0;
        u32 m_CellZ = 0;
        FoliageInstanceData m_Row;
        // The tree would grow here but for a construction clearing or the runtime
        // exclusion. Only GenerateLayer(keepCleared) emits these; nothing draws them.
        bool m_Cleared = false;
    };

    // The placement hash: an integer avalanche of (cell x, cell z, seed).
    // Every input bit is mixed through two multiply-xorshift rounds AFTER the
    // seed is folded in, so seed, seed + 3 and seed + 7 give independent
    // streams. Every per-cell draw (jitter, scale, height, rotation, the
    // suitability threshold) comes from here.
    //
    // It replaced a float-bit hash that XORed the seed in BEFORE its single
    // multiply-and-shift (#1254; the old one was deleted in #1502). That one
    // put the two jitter draws a near-constant offset apart: over an 80x80
    // grid their difference took 32 distinct values, so every plant sat on one
    // of 32 diagonals inside its cell.
    [[nodiscard]] u32 HashCell(u32 cellX, u32 cellZ, u32 seed);

    // HashCell as a float in [0, 1). 24 bits of mantissa, taken from the TOP
    // of the hash word.
    [[nodiscard]] f32 HashCellUnit(u32 cellX, u32 cellZ, u32 seed);

    // The per-layer generator seed. Derived from the layer's PHYSICAL index,
    // which is why reordering layers moves their plants (and therefore retires
    // their ids — see FoliageInstanceRegistry's placement signature).
    [[nodiscard]] constexpr u32 SeedForLayer(u32 layerIndex)
    {
        return layerIndex * 17u + 31u;
    }

    // Which clump field a layer reads (issue #1254). A negative group means
    // "my own", derived from the layer seed; a shared non-negative group makes
    // two species clump TOGETHER, which is what moves a habitat boundary as one
    // thing instead of as N independent noises that average back to uniform.
    [[nodiscard]] constexpr u32 SeedForClumpGroup(i32 clumpGroup, u32 layerSeed)
    {
        return clumpGroup < 0 ? (layerSeed ^ 0x9E3779B9u)
                              : (static_cast<u32>(clumpGroup) * 0x85EBCA77u + 0x01234567u);
    }

    // Grid spacing in world units. Callers must have checked density > 0.
    [[nodiscard]] f32 SpacingForDensity(f32 density);

    // The clump field: smooth two-octave value noise over the world, in
    // [0, 1]. `scale` is roughly one patch across, in world units.
    //
    // Two octaves rather than one because a single value-noise lattice reads as
    // a GRID of patches at landscape scale — the repeated distribution
    // acceptance criterion 2 rules out. The second octave is at an irrational
    // frequency ratio so the two lattices never line up.
    [[nodiscard]] f32 ClumpField(f32 worldX, f32 worldZ, f32 scale, u32 seed);

    // The topographic moisture PROXY, in [0, 1]. Low, flat ground is wet; high,
    // steep ground is dry. `normalizedHeight` is the raw heightfield value in
    // [0, 1] and `upDot` is the surface normal's y.
    //
    // Deliberately not a hydrology simulation — the issue's scope boundary
    // excludes one, and an author needs a repeatable number they can band on,
    // not a flow accumulation they cannot predict.
    [[nodiscard]] f32 MoistureAt(f32 normalizedHeight, f32 upDot);

    // How far a plant sinks so its downhill side is not in the air. Returns a
    // value <= 0, in world units. See FoliageLayer::SlopeSinkFactor.
    [[nodiscard]] f32 GroundSinkFor(f32 slopeSinkFactor, f32 upDot, f32 scale);

    // The multiplier an exclusion splatmap channel applies, in [0, 1]: 1 where
    // nothing is painted, 0 where the painted weight has reached `threshold`.
    // See FoliageLayer::ExclusionSplatmapChannel.
    [[nodiscard]] f32 ExclusionWeight(f32 paintedWeight, f32 threshold);

    // The layer's habitat suitability at one sample, in [0, 1] — the product of
    // the slope, altitude and moisture gates, each feathered. 1 means "fully
    // suitable", 0 means "this species does not grow here".
    //
    // Does NOT include the splatmap mask or the clump field: those need data
    // this signature does not carry. GenerateLayer multiplies all four.
    [[nodiscard]] f32 HabitatSuitability(const FoliageLayer& layer, f32 altitude,
                                         f32 normalizedHeight, f32 upDot);

    // Appends every plant this layer places. `out` is cleared first.
    //
    // Takes the RAW height field rather than a TerrainData on purpose. Every
    // TerrainData height query calls SyncFromGPU(), so going through it would
    // both need a GL context (defeating the headless seam) and pay a
    // staleness check twice per grid cell. The caller reads the mirror once —
    // TerrainData::GetHeightData() — and passes it here.
    //
    // `heights` is row-major, resolution x resolution, values in [0, 1]; it is
    // sampled through TerrainData::SampleHeight / SampleNormal, so the
    // sampling convention stays shared with every other CPU consumer.
    void GenerateLayer(const FoliageLayer& layer, u32 layerIndex,
                       const TArray<f32>& heights, u32 resolution,
                       const TerrainMaterial* material,
                       f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                       TArray<Placement>& out);

    void GenerateLayer(const FoliageLayer& layer, u32 layerIndex,
                       const TArray<f32>& heights, u32 resolution,
                       const MaskSnapshot& masks,
                       f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                       TArray<Placement>& out, bool keepCleared = false);

    // Cells [Begin, End) of the layer's own grid, which starts at the terrain's corner.
    struct CellWindow
    {
        glm::uvec2 Begin{ 0u };
        glm::uvec2 End{ 0u };
    };

    // Appends the plants of some cells, each exactly as GenerateLayer places it.
    void GenerateCells(const FoliageLayer& layer, u32 layerIndex,
                       const TArray<f32>& heights, u32 resolution,
                       const MaskSnapshot& masks,
                       f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                       const TArray<CellWindow>& cells,
                       TArray<Placement>& out, bool keepCleared = false);

    // The plants of one window of a ground-cover layer (FoliageLayer::CoverRadius),
    // exactly those the whole layer would have there. Reads the terrain's own
    // masks in place, so it costs what the window holds. `exclusion` holds one
    // byte per splatmap texel for `exclusionChannel`, or is empty. `out` is cleared.
    void GenerateCover(const FoliageLayer& layer, u32 layerIndex, const TerrainData& terrain, const TerrainMaterial* material,
                       u32 exclusionChannel, const TArray<u8>& exclusion,
                       f32 worldSizeX, f32 worldSizeZ, f32 heightScale, const CellWindow& window,
                       TArray<Placement>& out);

    // Where a construction edit can have removed a plant or given one back: a map of
    // kSize x kSize squares over the terrain.
    class ClearingChange
    {
      public:
        static constexpr i32 kSize = 256;

        explicit ClearingChange(glm::vec2 extent);
        [[nodiscard]] bool IsEmpty() const
        {
            return !m_Any;
        }
        // The size of one square in metres.
        [[nodiscard]] glm::vec2 GetSquare() const
        {
            return m_Square;
        }
        // Whether a rectangle, in terrain metres and grown by `squares` squares, touches a mark.
        [[nodiscard]] bool Touches(glm::vec2 low, glm::vec2 high, i32 squares = 0) const;
        void Mark(glm::vec2 low, glm::vec2 high);
        void MarkAll();
        // The marks, each grown by `squares` squares, as rectangles that do not overlap:
        // first square, then one past the last.
        [[nodiscard]] TArray<glm::ivec4> Rectangles(i32 squares) const;

      private:
        [[nodiscard]] glm::ivec2 SquareOf(glm::vec2 point) const;

        glm::vec2 m_Square{ 1.0f };
        TArray<u8> m_Marks;
        bool m_Any = false;
    };
    // What differs between two snapshots of one terrain in what is built on it. The painted
    // planes and the forest have to be the same in both.
    [[nodiscard]] ClearingChange CompareClearings(const MaskSnapshot& before, const MaskSnapshot& after, glm::vec2 extent);
} // namespace OloEngine::FoliagePlacement
