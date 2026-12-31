#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/TextureCompression.h"
#include "OloEngine/Terrain/Foliage/Forest.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"

#include <glm/glm.hpp>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>

namespace OloEngine
{
    class TerrainData;
    class TerrainTile;
    using ForestPlacements = TArray<TArray<FoliagePlacement::Placement>>;

    // Premultiplied linear colour and fractional cover, filtered together.
    // The centre comes from the actual surviving trees. Beyond the playable
    // area there are no individual instances or culling slots.
    struct ForestImage
    {
        u32 Size = 0;
        TArray<u8> Pixels;

        [[nodiscard]] static ForestImage FromTrees(u32 size, glm::vec2 extent,
                                                   const TArray<FoliageLayer>& layers,
                                                   const ForestPlacements& trees,
                                                   std::span<const ForestCorridor> clearings);
        // Brings a FromTrees image up to date after `change` (ForestCanopy::Repaint, without a GPU).
        [[nodiscard]] bool Repaint(glm::vec2 extent, const TArray<FoliageLayer>& layers, const ForestPlacements& trees,
                                   std::span<const ForestCorridor> clearings, const FoliagePlacement::ClearingChange& change,
                                   i32 squares);
        [[nodiscard]] static ForestImage FromHabitat(u32 size, const TerrainData& tile,
                                                     glm::vec2 origin, glm::vec3 dimensions,
                                                     const TArray<FoliageLayer>& layers,
                                                     const ForestMask& mask,
                                                     std::span<const ForestCorridor> clearings);
    };

    // The play area and the tiles around it as the forest's maps see them: squares of one size,
    // named by their place in the grid, the play area (0, 0). One generator and one mask place
    // the trees of all of them, so the forest goes on across every line between two squares.
    // Borrows what it is given. No GPU.
    class ForestLand
    {
      public:
        ForestLand(const TerrainData& terrain, glm::vec3 dimensions, const TArray<FoliageLayer>& layers,
                   const ForestPlacements& trees, const TArray<Ref<TerrainTile>>& tiles);

        // Texels a side of a square's map.
        [[nodiscard]] static u32 MapSize(glm::ivec2 square);
        // Whether the map shows single crowns. Farther out it holds the mean of the same rule.
        [[nodiscard]] static bool ShowsCrowns(glm::ivec2 square);
        [[nodiscard]] glm::ivec2 SquareOf(const TerrainTile& tile) const;
        // Changes when the ground a tile's map is painted from does: its own heights, or which tiles
        // lie around it when their crowns reach in. Not when the heights of those change: that
        // moves a crown or two on the line, and a grade there would paint five maps instead of one.
        [[nodiscard]] u64 StampOf(const TerrainTile& tile) const;
        // The trees outside a square whose crowns can reach into it, in the square's own metres.
        // Without them the crowns end on the line, and it shows as a pale seam.
        [[nodiscard]] ForestPlacements TreesBeyond(glm::ivec2 square) const;
        // The map of a square. `crownColors` is parallel to the layers; without it the layers'
        // textures are read from disk.
        [[nodiscard]] ForestImage Bake(glm::ivec2 square, const TArray<glm::vec4>& crownColors = {}) const;
        // The maps of several tiles, packed as BC7 with their mips. They are made side by side, so
        // one tile's slowest part does not hold up the next. Each takes about 40 MiB while it is made.
        [[nodiscard]] TArray<CompressedTextureImage> Pack(std::span<const glm::ivec2> squares, const TArray<glm::vec4>& crownColors) const;

      private:
        [[nodiscard]] FoliagePlacement::MaskSnapshot MasksOf(glm::ivec2 square, const TerrainData& ground) const;
        // The trees a square's ground has in a window, all in the square's own metres.
        [[nodiscard]] ForestPlacements Place(const TerrainData& ground, const FoliagePlacement::MaskSnapshot& masks, glm::vec2 low,
                                             glm::vec2 high) const;

        const TerrainData& m_Terrain;
        glm::vec3 m_Dimensions;
        const TArray<FoliageLayer>& m_Layers;
        const ForestPlacements& m_Trees;
        const TArray<Ref<TerrainTile>>& m_Tiles;
        ForestMask m_Mask;
        f32 m_Reach = 0.0f;     // metres, the longest crown
        ForestPlacements m_Rim; // the play area's trees within that of its border
    };

    // Per-layer texture revision source passed from FoliageRenderer to
    // ForestCanopy::Prepare so the canopy and resident draw textures never
    // drift across asset revisions:
    //   ResolveFromDisk: parse/decode the layer's asset from disk (default).
    //   RetainCached:    keep the cached texture mean without reading disk
    //                    (including across temporary disable/re-enable).
    //   UseOverride:     use OverrideMean computed from resident GPU textures
    //                    (e.g. an AlphaCutoff edit without reloading from disk).
    enum class CanopyTextureSourceMode : u8
    {
        ResolveFromDisk = 0,
        RetainCached = 1,
        UseOverride = 2,
    };

    struct CanopyLayerTextureSource
    {
        CanopyTextureSourceMode Mode = CanopyTextureSourceMode::ResolveFromDisk;
        glm::vec4 OverrideMean{ 1.0f, 1.0f, 1.0f, 1.0f };
        // Tints the mean in place of the layer's BaseColor: an atlas still drawn
        // after a tint edit carries the tint it was baked with.
        bool UseOverrideTint = false;
        glm::vec3 OverrideTint{ 1.0f };
    };

    template<>
    struct TIsTriviallyRelocatable<CanopyLayerTextureSource>
    {
        static constexpr bool Value = true;
    };

    class ForestCanopy
    {
      public:
        // Called on a staging copy. The renderer publishes it only after
        // every changed texture and its matching instances are ready.
        [[nodiscard]] bool Prepare(const TerrainData& terrain, glm::vec3 dimensions,
                                   const TArray<FoliageLayer>& layers, const ForestPlacements& trees,
                                   const TArray<Ref<TerrainTile>>& tiles, bool refuseUpload,
                                   std::span<const CanopyLayerTextureSource> layerTextureSources = {});
        // The published map after a construction edit (#2092): every texel the edit can have changed,
        // painted again exactly as Prepare paints it, in the texture the terrain already has.
        //
        // CanRepaint says whether that covers the edit: not when a changed clearing or height edit
        // reaches the horizon or the crown-reach border shared with neighbouring maps, or when
        // anything else changed.
        [[nodiscard]] bool CanRepaint(const TerrainData& terrain, glm::vec3 dimensions, bool allowHeightEdit = false,
                                      std::optional<glm::vec4> heightEditRegion = std::nullopt) const;
        // Corridors present in one list and not the other (symmetric difference).
        [[nodiscard]] static TArray<ForestCorridor> ChangedClearings(std::span<const ForestCorridor> before,
                                                                     std::span<const ForestCorridor> after);
        // Whether any corridor extends outside the central terrain [0, dimensions.xy].
        [[nodiscard]] static bool ClearingReachesHorizon(std::span<const ForestCorridor> clearings, glm::vec3 dimensions);
        // Whether any corridor comes within `crownReach` of the central terrain's border (so its
        // rim trees can affect an adjacent horizon tile's canopy map).
        [[nodiscard]] static bool ClearingReachesBorder(std::span<const ForestCorridor> clearings, glm::vec3 dimensions, f32 crownReach);
        // Whether any corridor can affect the surrounding tile at `square`, including its crown-reach border.
        [[nodiscard]] static bool ClearingReachesTile(std::span<const ForestCorridor> clearings, glm::ivec2 square,
                                                      glm::vec3 dimensions, f32 crownReach);
        // The farthest a crown of these layers paints from its tree, in metres.
        // A tree this close to the border, in the play area, can also stand in the map of the tile
        // beyond it. An edit inside the play area leaves that sliver of crown.
        [[nodiscard]] static f32 CrownReach(const TArray<FoliageLayer>& layers);
        // Whether a local edit can change any pixel of the central canopy map.
        // False when zero trees changed and either clearings are unchanged or no forest
        // crown (interior or beyond-border) lies near the edited clearing.
        [[nodiscard]] static bool NeedsRepaintForEdit(const TArray<FoliageLayer>& layers, const ForestPlacements& trees,
                                                      const FoliagePlacement::ClearingChange& change, glm::vec2 extent,
                                                      bool chunksChanged, bool clearingsChanged);
        // Advances stored height and clearing revisions when NeedsRepaintForEdit is false,
        // avoiding an unnecessary 4096x4096 mip regeneration.
        void SyncEditRevisions(const TerrainData& terrain);
        // `squares` is CrownReach in squares of `change`, rounded up. `trees` holds, in the
        // generator's order, every tree within twice that of a mark.
        void Repaint(const TerrainData& terrain, const ForestPlacements& trees, const FoliagePlacement::ClearingChange& change,
                     i32 squares);
        // Computes the linear mean opaque albedo (rgb) and visibility flag (a = 1 or 0)
        // from a resident GPU Texture2D's mip 0 at `alphaCutoff`, converting native
        // readback formats (RGB8, RG8, R8, RGBA8, float, decoded compressed) cleanly.
        // A failed or unusable readback logs a warning and yields opaque white.
        //
        // `surface` weighs the texels by how much of the plant they are on (#2093): UVs spread evenly
        // over its surface (FoliageAlphaCoverage::SampleSurfaceUVs). Without it every texel counts
        // alike, and in an atlas the bark of one stem is as much of the forest as all its needles.
        [[nodiscard]] static glm::vec4 ComputeTextureMeanFromResident(const Texture2D& texture, f32 alphaCutoff,
                                                                      std::span<const glm::vec2> surface = {});
        // As ComputeTextureMeanFromResident, but std::nullopt when the readback fails,
        // so a caller that records the mean never records a failure as white.
        [[nodiscard]] static std::optional<glm::vec4> TryComputeTextureMeanFromResident(const Texture2D& texture, f32 alphaCutoff,
                                                                                        std::span<const glm::vec2> surface = {});
        // Test hook: the next `count` resident readbacks of a texture whose file name
        // is `textureFileName` fail as a GPU readback can. Count 0 disarms it.
        static void FailResidentReadbacksForTesting(std::string_view textureFileName, u32 count);
        [[nodiscard]] static u32 GetPendingFailedResidentReadbacksForTesting();
        // Test-only lever (#2233): forces the pre-#2233 full rebuild path as an A/B control.
        static void SetForceFullRebuildForTesting(bool force);
        [[nodiscard]] static bool IsForceFullRebuildForTesting();
        // Computes the linear mean opaque albedo (rgb) and visibility flag (a = 1 or 0)
        // directly from tightly packed RGBA8 sRGB texels at `alphaCutoff`.
        [[nodiscard]] static glm::vec4 ComputeTextureMeanFromRgba(const u8* rgbaPixels, u64 pixelCount, f32 alphaCutoff);
        // The same over the texels `surface` names, see ComputeTextureMeanFromResident.
        [[nodiscard]] static glm::vec4 ComputeSurfaceMeanFromRgba(const u8* rgbaPixels, u32 width, u32 height, f32 alphaCutoff,
                                                                  std::span<const glm::vec2> surface);
        // Shared bark/trunk material classifier used across disk, eager, and streaming paths.
        [[nodiscard]] static bool IsBarkMaterial(std::string_view materialName, std::string_view texturePath);
        // Resolves only the layer's card AlbedoPath (or untextured white), without opening
        // or decoding an authored mesh's textures from disk.
        [[nodiscard]] static glm::vec4 ResolveCardAlbedoMean(const FoliageLayer& layer);
        [[nodiscard]] Ref<Texture2D> Find(const TerrainData* tile) const;
        [[nodiscard]] bool IsEmpty() const noexcept
        {
            return m_Maps.empty();
        }
        [[nodiscard]] sizet GetCachedMapCount() const noexcept
        {
            return m_Maps.size();
        }
        // Whether Prepare holds a texture mean for this layer that
        // CanopyTextureSourceMode::RetainCached would keep; without one it
        // resolves the layer from disk.
        [[nodiscard]] bool HasCachedTextureMean(i32 layerIndex) const noexcept
        {
            return layerIndex >= 0 && layerIndex < m_ResolvedTextureMeans.Num() &&
                   layerIndex < m_ResolvedTextureValid.Num() && m_ResolvedTextureValid[layerIndex] != 0u;
        }
        // Drops this layer's cached mean, so RetainCached cannot keep it: a fallback
        // published for a failed readback is not a measured colour.
        void ForgetCachedTextureMean(i32 layerIndex) noexcept
        {
            if (layerIndex >= 0 && layerIndex < m_ResolvedTextureValid.Num())
                m_ResolvedTextureValid[layerIndex] = 0u;
        }
        // The texture mean Prepare published for this layer, if it holds one.
        [[nodiscard]] std::optional<glm::vec4> GetCachedTextureMean(i32 layerIndex) const noexcept
        {
            if (!HasCachedTextureMean(layerIndex))
                return std::nullopt;
            return m_ResolvedTextureMeans[layerIndex];
        }
        [[nodiscard]] bool HasSameVisibleSurface(const ForestCanopy& other) const;
        // What the terrain blends the map in by, TerrainUBO::MacroParams: y and z are the distances of
        // TreesLeft, and the map covers what the trees leave open (oloTerrainApplyMacroMap), or all
        // of it everywhere on the horizon.
        //
        // The distances are fitted to the ground cover the layers still draw (#2093), so a layer that thins earlier, or stops
        // at a height on the screen, needs nothing set here. `pixelScale` is
        // Renderer3D::GetCullPixelScale of the view.
        [[nodiscard]] glm::vec4 Parameters(bool horizon, f32 pixelScale) const;
        // The share of the ground the trees of all layers cover at `dist`, of what they cover up close.
        [[nodiscard]] static f32 DrawnCover(const TArray<FoliageLayer>& layers, f32 pixelScale, f32 dist);
        // The share of the trees' cover the terrain takes to be left at `dist`, from a view's two distances.
        // Twin of `trees` in oloTerrainApplyMacroMap (TerrainLayerSampling.glsl).
        [[nodiscard]] static f32 TreesLeft(glm::vec2 handover, f32 dist);
        // The two distances for which TreesLeft comes closest to DrawnCover. Rock drawn farther has no say, or the
        // forest would be bald in between.
        [[nodiscard]] static glm::vec2 FitHandover(const TArray<FoliageLayer>& layers, f32 pixelScale);

      private:
        std::unordered_map<u64, Ref<Texture2D>> m_Maps;
        std::unordered_map<u64, u64> m_TileStamps; // ForestLand::StampOf, for each tile's map
        ForestPlacements m_Beyond;                 // ForestLand::TreesBeyond of the play area, for Repaint
        TArray<FoliageLayer> m_Layers;
        TArray<glm::vec4> m_ResolvedTextureMeans;
        TArray<u8> m_ResolvedTextureValid;
        TArray<glm::vec4> m_ResolvedCrownColors;
        ForestMask m_Mask;
        glm::vec3 m_Dimensions{};
        u64 m_CentreId = 0;
        u64 m_HeightRevision = 0;
        u64 m_ClearingRevision = 0;
        TArray<ForestCorridor> m_Clearings;
        f32 m_Start = 0.0f; // the hand-over of a view without a pixel scale
        f32 m_End = 0.0f;
        // The last view's, because a frame asks once for every terrain tile.
        mutable f32 m_HandoverPixelScale = -1.0f;
        mutable glm::vec2 m_Handover{ 0.0f };
    };
} // namespace OloEngine
