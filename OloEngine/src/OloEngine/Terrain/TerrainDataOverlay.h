#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"

#include <glm/glm.hpp>

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace OloEngine
{
    class Entity;
    class Scene;
    class Texture2D;

    // A terrain data overlay: a class field over a terrain's surface (slope bands,
    // run grades, snow depth, danger), drawn on the whole terrain with a legend.
    // Guide: docs/guides/terrain-data-overlay.md.
    //
    // The game computes the field from its own authoritative state; this layer only
    // turns it into an image and projects that image onto the terrain. Every class
    // carries a pattern as well as a colour, so the information never depends on
    // colour alone (accessibility), and class boundaries are outlined. The image holds
    // the colours and says which pattern each texel has; the decal shader draws the
    // marks at the screen's own scale (include/DecalPattern.glsl), so they are as fine
    // and even on a 10 km mountain as on a garden.

    enum class TerrainOverlayPattern : u8
    {
        Solid,
        Diagonal,
        AntiDiagonal,
        CrossHatch,
        Dots,
        Horizontal,
        Vertical,
        Count
    };

    // A texel's pattern travels in the low bits of its alpha, where the shader reads it.
    inline constexpr u8 kTerrainOverlayPatternMask = 7;
    static_assert(static_cast<u8>(TerrainOverlayPattern::Count) <= kTerrainOverlayPatternMask + 1);

    // The pattern in words, for a legend: "solid", "diagonal stripes", ...
    [[nodiscard]] std::string_view DescribePattern(TerrainOverlayPattern pattern);

    struct TerrainOverlayClass
    {
        FString Label;
        glm::vec3 Color{ 1.0f };
        TerrainOverlayPattern Pattern = TerrainOverlayPattern::Solid;
    };

    template<>
    struct TIsTriviallyRelocatable<TerrainOverlayClass>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(TerrainOverlayClass::Label)> &&
                                      TIsTriviallyRelocatable_V<decltype(TerrainOverlayClass::Color)> &&
                                      TIsTriviallyRelocatable_V<decltype(TerrainOverlayClass::Pattern)>;
    };

    struct TerrainOverlayLegend
    {
        FString Title;
        TArray<TerrainOverlayClass> Classes;
    };

    // The name of the entity a shown overlay is drawn by, a child of its terrain.
    inline constexpr std::string_view kTerrainOverlayEntityName = "Terrain Data Overlay";
    // A cell holding this leaves the terrain uncovered there.
    inline constexpr u8 kTerrainOverlayNoData = 255;
    // Classes 0..kTerrainOverlayMaxClasses-1 index the legend.
    inline constexpr u32 kTerrainOverlayMaxClasses = 64;

    // One class index per cell over the terrain's [0, 1] x [0, 1] UV square,
    // row-major, row 0 along the terrain's local z = 0 edge, column 0 along x = 0.
    struct TerrainOverlayField
    {
        u32 Width = 0;
        u32 Height = 0;
        TArray<u8> Classes;

        // Width x Height cells, every one kTerrainOverlayNoData.
        [[nodiscard]] static TerrainOverlayField Empty(u32 width, u32 height);

        [[nodiscard]] bool IsValid() const;
        [[nodiscard]] u8 At(u32 x, u32 y) const
        {
            return Classes[static_cast<i32>(y * Width + x)];
        }
    };

    // Bands a scalar field: a value <= upperBounds[i] (the first such i) is class i,
    // a value above every bound is class upperBounds.size(), and a non-finite value
    // is kTerrainOverlayNoData. upperBounds must be finite and ascending; returns an
    // invalid (empty) field otherwise, or when values does not hold width x height.
    [[nodiscard]] TerrainOverlayField ClassifyScalarField(u32 width, u32 height, std::span<const f32> values,
                                                          std::span<const f32> upperBounds);

    // Resample a row-major scalar grid to newWidth x newHeight, bilinearly, with
    // samples at cell centres (edges clamp). Classify the result instead of a coarse
    // field so band boundaries follow the data rather than its grid. A non-finite
    // sample makes every value it has weight in non-finite (no data). Returns
    // an empty array when values does not hold width x height or a size is zero.
    [[nodiscard]] TArray<f32> ResampleScalarField(std::span<const f32> values, u32 width, u32 height, u32 newWidth, u32 newHeight);

    // Paint a strip of class `classIndex` between two points given in cell
    // coordinates (cell (0, 0) spans [0, 1) x [0, 1)), with a half width at each end,
    // interpolated along it: a run's corridor between two samples. Cells whose centre
    // lies within the strip take the class; a later strip paints over an earlier one.
    // Widths and distances are measured after `cellToMetric` maps a cell offset into
    // the units the widths are in (world metres, say), so a field whose cells are not
    // square in the world, or a scaled or rotated terrain, still paints the true width
    // in every direction. The identity measures in cells. False, painting nothing, for
    // an invalid field, non-finite or negative input, or a singular metric; true
    // otherwise (also when the strip lies off the field).
    bool PaintStrip(TerrainOverlayField& field, glm::vec2 from, glm::vec2 to, f32 fromHalfWidth, f32 toHalfWidth, u8 classIndex,
                    const glm::mat2& cellToMetric = glm::mat2(1.0f));

    struct TerrainOverlayBakeSettings
    {
        // The square image's side in texels. It spans the whole terrain,
        // so one texel covers the terrain's width / Resolution.
        u32 Resolution = 2048;
        // Bake only a square window of that image: its first texel and its side (0: the whole
        // image). The window holds the texels the whole image has there, except that its edge
        // ends a class as the whole image's edge does: a class it cuts is outlined along the
        // cut. CropTerrainOverlay's window cuts none.
        glm::uvec2 WindowOrigin{ 0u };
        u32 WindowSide = 0;
        // Coverage of a class's colour, to the nearest 8/255 (the pattern takes the low bits).
        f32 Opacity = 0.5f;
        // Class boundaries are drawn this many texels wide in OutlineColor; 0 draws none.
        u32 OutlineWidth = 2;
        glm::vec3 OutlineColor{ 0.04f };
        f32 OutlineOpacity = 0.9f;
    };

    // Non-premultiplied sRGB RGBA8, row 0 at v = 0, ready for an sRGB texture. The low
    // three bits of a covered texel's alpha are its class's TerrainOverlayPattern.
    struct TerrainOverlayImage
    {
        u32 Width = 0;
        u32 Height = 0;
        TArray<u8> Rgba;
    };

    // High-resolution sparse fields need to preserve thin features. Explicit
    // bake settings always take precedence over this default.
    [[nodiscard]] TerrainOverlayBakeSettings DefaultTerrainOverlayBakeSettings(const TerrainOverlayField& field);
    [[nodiscard]] TerrainOverlayImage BakeTerrainOverlay(const TerrainOverlayField& field, const TerrainOverlayLegend& legend);

    // The part of a terrain an image covers, in the terrain's [0, 1] x [0, 1] UV square.
    struct TerrainOverlayRegion
    {
        glm::vec2 Min{ 0.0f };
        glm::vec2 Max{ 1.0f };
    };

    // What of a field needs an image: the settings that bake the window around its covered
    // cells, texel for texel what the whole field's default bake draws there, and where that
    // window lies on the terrain. A game that maps a few runs on a mountain then pays
    // for the runs, not the mountain. The whole image when most of it is covered.
    struct TerrainOverlayCrop
    {
        TerrainOverlayRegion Region;
        TerrainOverlayBakeSettings Settings;
    };
    [[nodiscard]] TerrainOverlayCrop CropTerrainOverlay(const TerrainOverlayField& field);

    // The field as an image: each texel takes the class of the cell under its centre
    // (nearest), coloured from the legend, with that class's pattern in its alpha and
    // the boundary outline. A class index the legend does not have is drawn like
    // kTerrainOverlayNoData (transparent). Returns an empty image for an invalid
    // field or settings.
    [[nodiscard]] TerrainOverlayImage BakeTerrainOverlay(const TerrainOverlayField& field, const TerrainOverlayLegend& legend,
                                                         const TerrainOverlayBakeSettings& settings);

    struct TerrainOverlayPresentation
    {
        // Receivers whose normal is further from vertical than this cosine (the
        // decal's NormalAngleThreshold) are not covered: walls, not steep slopes.
        f32 NormalThreshold = 0.2f;
        // Extra projection depth above and below the terrain's height range, metres.
        f32 HeightMargin = 100.0f;
        // Multiplies the image's colour. Raise it if the scene's exposure darkens the overlay.
        f32 Brightness = 1.0f;
        // The spacing of the pattern marks, in pixels of a 1080-line frame. It grows with the
        // frame's height, so a pattern looks the same at every resolution. 0 draws no marks.
        f32 PatternPeriod = 9.0f;
        // Where the image lies: the whole terrain, or a crop's region.
        TerrainOverlayRegion Region;
    };

    // Upload `image` as an overlay texture (sRGB, mipmapped). Not a scene change, so
    // any thread that may create textures can call it. Null, with `reason`, when the
    // image is malformed, the process has no graphics device or the upload failed (TrySetData).
    [[nodiscard]] Ref<Texture2D> CreateTerrainOverlayTexture(const TerrainOverlayImage& image, std::string& reason);

    // Whether PlaceTerrainOverlay would accept `terrain` and `presentation`: a
    // TerrainComponent with a finite, positive size, finite settings and a region inside it. False, with
    // `reason`, when it would not. A script request checks this before it queues.
    [[nodiscard]] bool CanPlaceTerrainOverlay(Entity terrain, const TerrainOverlayPresentation& presentation, std::string& reason);

    // Project `texture` over `presentation.Region` of `terrain` (an entity with a TerrainComponent),
    // the whole of it by default, replacing the overlay it shows. The overlay is a runtime-owned, transparent
    // projected decal parented to the terrain: it follows the terrain's transform,
    // draws on every render path the decal pass serves, and a save never contains it.
    // A structural scene change: call it outside every registry iteration. A script
    // goes through Scene::ScriptSetTerrainOverlay instead, which defers it to a drain.
    bool PlaceTerrainOverlay(Scene& scene, Entity terrain, const Ref<Texture2D>& texture,
                             const TerrainOverlayPresentation& presentation = {});

    // CreateTerrainOverlayTexture, then PlaceTerrainOverlay. Needs a renderer;
    // returns false, and logs why, when it cannot show the image.
    bool ShowTerrainOverlay(Scene& scene, Entity terrain, const TerrainOverlayImage& image,
                            const TerrainOverlayPresentation& presentation = {});

    // Remove the overlay `terrain` shows, if any (a structural change, like Place).
    void HideTerrainOverlay(Scene& scene, Entity terrain);

    [[nodiscard]] bool IsTerrainOverlayShown(const Scene& scene, Entity terrain);

    // The terrain `entity` is the overlay of, or nothing for any other entity.
    [[nodiscard]] std::optional<Entity> TerrainOfOverlay(Scene& scene, Entity entity);

    // Keeps every shown overlay's projection box over its terrain's surface: when the
    // terrain's known height range leaves the box (heights that arrive after a placement
    // made before the terrain had data, SetHeights, an erosion pass once mirrored), the box
    // grows about its centre to cover it plus the default margin. It never shrinks, and an
    // unknown range (heights only on the GPU) leaves it as it is.
    // Overlays a picture leaves out (ScenePresentationOverride::HiddenEntities) stay as they are.
    // The scene calls it before submitting decals, on every update path.
    void RefreshTerrainOverlays(Scene& scene);
} // namespace OloEngine
