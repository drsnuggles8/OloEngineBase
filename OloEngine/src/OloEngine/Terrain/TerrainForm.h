#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Terrain/TerrainLayer.h"

#include <glm/glm.hpp>
#include <array>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace OloEngine
{
    class TerrainMaterial;

    // A recipe's `Terrain.Form.Ground`: what open ground looks like past a hundred metres
    // (include/TerrainOpenGround.glsl, TerrainOpenGround.h).
    struct TerrainGroundSource
    {
        std::filesystem::path Cover;  // dry turf, heath, stones, cattle tracks: 8-bit RGBA
        std::filesystem::path Fields; // the tile: turf tone, shrubs, stones, patches
        std::filesystem::path Slopes; // the tile's slopes: cushions x and z, stones x and z
        // The material layers alone up to Near metres from the eye, open ground alone beyond Far.
        f32 NearMetres = 40.0f;
        f32 FarMetres = 120.0f;
        // The layer that is this ground close by. A terrain without it keeps its layers at
        // every distance: the two would not match.
        std::string TurfLayer;
    };

    // A recipe's `Terrain.Form`: what a mountain LOOKS like beyond the ground it is
    // played on (issue #2173). Drawn only. Nothing here is a height, and nothing
    // here is read by a simulation, a collision shape or a save.
    struct TerrainFormSource
    {
        std::filesystem::path Relief; // the slope a finer survey adds, 16-bit grey + alpha
        std::filesystem::path Shares; // rock, scree, open sky, snow drift: 8-bit RGBA
        // The relief is absent within Near metres of the eye, where the lit slope
        // would visibly part from the ground, and whole beyond Far.
        f32 NearMetres = 60.0f;
        f32 FarMetres = 320.0f;
        // The material layers the shares go to, by name. An empty one leaves that
        // share to the height and slope rules.
        std::string RockLayer;
        std::string ScreeLayer;
        std::optional<TerrainGroundSource> Ground;
    };

    // Indices of the two layers above in a terrain's own layer list, -1 for none.
    struct TerrainFormLayers
    {
        i32 Rock = -1;
        i32 Scree = -1;
        i32 Turf = -1;

        // Logs a name the terrain has no layer for: that share is then not drawn.
        [[nodiscard]] static TerrainFormLayers Resolve(const TerrainFormSource& source, const TerrainMaterial& material);
    };

    // The maps of one terrain tile, on the CPU for the material weights and on the
    // GPU for the light.
    class TerrainForm : public RefCounted
    {
      public:
        // Slopes are stored in [-kSlopeRange, kSlopeRange]. Python twin: SLOPE_RANGE in
        // tools/kestrel-terrain/build_form.py.
        static constexpr f32 kSlopeRange = 4.0f;
        // A graded place loses its relief: whole below the first height change, none above the second.
        static constexpr f32 kUntouchedMetres = 0.02f;
        static constexpr f32 kGradedMetres = 0.30f;

        // No GPU needed. `relief` may be empty: a horizon tile's own heights carry its
        // slope. So may `cover`. Null, with a logged reason, when a named file does not load.
        [[nodiscard]] static Ref<TerrainForm> Load(const std::filesystem::path& relief, const std::filesystem::path& shares,
                                                   const std::filesystem::path& cover = {});

        // Give up the relief, the rock and whatever grew or lay there wherever `heights` differ from `surveyed`,
        // the field the maps were made for, and take them back where they agree
        // again (an undo). Both are normalised fields of `resolution` posts a side;
        // `bounds` is the changed post rectangle, half open. Updates the GPU copy if
        // there is one.
        void Follow(std::span<const f32> heights, std::span<const f32> surveyed, u32 resolution, f32 heightScale, glm::uvec4 bounds);

        // Rock and scree at a tile position in [0, 1], grading applied.
        [[nodiscard]] glm::vec2 SharesAt(f32 x, f32 z) const;
        // Where wind and gravity leave snow: 0 blown bare, 0.5 as much as fell, 1 filled.
        // Levelled ground has 0.5. The shader reads it as the alpha of the shares map.
        [[nodiscard]] f32 DriftAt(f32 x, f32 z) const;
        // The slope the relief adds there, metres per metre along x and z, grading applied.
        [[nodiscard]] glm::vec2 ReliefAt(f32 x, f32 z) const;

        // Dry turf, heath, stones and cattle tracks at a tile position, grading applied.
        // Zero without a cover.
        [[nodiscard]] glm::vec4 CoverAt(f32 x, f32 z) const;

        // Render thread. True once every map that exists is uploaded.
        [[nodiscard]] bool UploadToGPU();
        [[nodiscard]] Ref<Texture2D> GetReliefMap() const
        {
            return m_ReliefMap;
        }
        // Rock, scree, open sky, snow drift.
        [[nodiscard]] Ref<Texture2D> GetSharesMap() const
        {
            return m_SharesMap;
        }
        [[nodiscard]] Ref<Texture2D> GetCoverMap() const
        {
            return m_CoverMap;
        }

        // Put the shares into weights the height and slope rules produced: the two
        // named layers get exactly their share, the others keep their proportions in
        // what is left. The sum stays 1.
        static void Apply(glm::vec2 shares, const TerrainFormLayers& layers, std::array<f32, MAX_TERRAIN_LAYERS>& weights);

        // 1 on untouched ground, 0 on graded ground.
        [[nodiscard]] static f32 Kept(f32 heightChangeMetres);

      private:
        [[nodiscard]] f32 KeptAt(u32 x, u32 z, u32 side) const;
        // A texel as the light sees it: what grading took is gone.
        [[nodiscard]] glm::u8vec4 SharesTexel(u32 x, u32 z) const;
        [[nodiscard]] glm::u8vec4 CoverTexel(u32 x, u32 z) const;

        u32 m_ReliefSide = 0;
        u32 m_SharesSide = 0;
        u32 m_CoverSide = 0;
        TArray<u16> m_Relief; // two per texel, as stored
        TArray<u8> m_Shares;  // four per texel
        TArray<u8> m_Cover;   // four per texel
        // What Follow left of the relief, per relief texel (per share texel without
        // one), 255 = all. Empty while nothing was ever graded.
        TArray<u8> m_Kept;
        Ref<Texture2D> m_ReliefMap;
        Ref<Texture2D> m_SharesMap;
        Ref<Texture2D> m_CoverMap;
    };
} // namespace OloEngine
