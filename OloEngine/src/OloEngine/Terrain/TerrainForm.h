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

    // A recipe's `Terrain.Form`: what a mountain LOOKS like beyond the ground it is
    // played on (issue #2173). Drawn only. Nothing here is a height, and nothing
    // here is read by a simulation, a collision shape or a save.
    struct TerrainFormSource
    {
        std::filesystem::path Relief; // the slope a finer survey adds, 16-bit grey + alpha
        std::filesystem::path Shares; // rock, scree, open sky: 8-bit RGB
        // The relief is absent within Near metres of the eye, where the lit slope
        // would visibly part from the ground, and whole beyond Far.
        f32 NearMetres = 60.0f;
        f32 FarMetres = 320.0f;
        // The material layers the shares go to, by name. An empty one leaves that
        // share to the height and slope rules.
        std::string RockLayer;
        std::string ScreeLayer;
    };

    // Indices of the two layers above in a terrain's own layer list, -1 for none.
    struct TerrainFormLayers
    {
        i32 Rock = -1;
        i32 Scree = -1;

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
        // slope. Null, with a logged reason, when a named file does not load.
        [[nodiscard]] static Ref<TerrainForm> Load(const std::filesystem::path& relief, const std::filesystem::path& shares);

        // Give up the relief, rock and scree wherever `heights` differ from `surveyed`,
        // the field the maps were made for, and take them back where they agree
        // again (an undo). Both are normalised fields of `resolution` posts a side;
        // `bounds` is the changed post rectangle, half open. Updates the GPU copy if
        // there is one.
        void Follow(std::span<const f32> heights, std::span<const f32> surveyed, u32 resolution, f32 heightScale, glm::uvec4 bounds);

        // Rock and scree at a tile position in [0, 1], grading applied.
        [[nodiscard]] glm::vec2 SharesAt(f32 x, f32 z) const;
        // The slope the relief adds there, metres per metre along x and z, grading applied.
        [[nodiscard]] glm::vec2 ReliefAt(f32 x, f32 z) const;

        // Render thread. True once both maps that exist are uploaded.
        [[nodiscard]] bool UploadToGPU();
        [[nodiscard]] Ref<Texture2D> GetReliefMap() const
        {
            return m_ReliefMap;
        }
        [[nodiscard]] Ref<Texture2D> GetOpenSkyMap() const
        {
            return m_OpenSkyMap;
        }

        // Put the shares into weights the height and slope rules produced: the two
        // named layers get exactly their share, the others keep their proportions in
        // what is left. The sum stays 1.
        static void Apply(glm::vec2 shares, const TerrainFormLayers& layers, std::array<f32, MAX_TERRAIN_LAYERS>& weights);

        // 1 on untouched ground, 0 on graded ground.
        [[nodiscard]] static f32 Kept(f32 heightChangeMetres);

      private:
        [[nodiscard]] f32 KeptAt(u32 x, u32 z, u32 side) const;

        u32 m_ReliefSide = 0;
        u32 m_SharesSide = 0;
        TArray<u16> m_Relief; // two per texel, as stored
        TArray<u8> m_Shares;  // three per texel
        // What Follow left of the relief, per relief texel (per share texel without
        // one), 255 = all. Empty while nothing was ever graded.
        TArray<u8> m_Kept;
        Ref<Texture2D> m_ReliefMap;
        Ref<Texture2D> m_OpenSkyMap;
    };
} // namespace OloEngine
