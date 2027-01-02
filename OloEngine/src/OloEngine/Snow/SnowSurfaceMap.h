#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"

#include <glm/glm.hpp>

#include <array>
#include <optional>
#include <span>

namespace OloEngine
{
    class Texture2D;

    // The snow on a game's ground, as the renderer draws it (issue #2165).
    //
    // A game that simulates snow fills one coarse grid of states (how deep, how
    // powdery, how skied) and lists its groomed runs. The terrain and foliage
    // shaders read both (include/SnowSurfaceMap.glsl) and add everything finer
    // than a cell themselves. Presentation only: nothing here is read back.
    //
    // Publish it with Scene::SetSnowSurface and switch the look on with
    // SnowSettings::Surface.Enabled. CPU calls belong to the game thread; only
    // Upload touches the GPU, so a headless scene may fill and publish one too.
    class SnowSurfaceMap : public RefCounted
    {
      public:
        // The shader's depth decoding is the square of an 8-bit value, so thin
        // snow, where the edge is, has millimetre steps.
        static constexpr f32 kMaxDepthMetres = 4.0f;
        static constexpr u32 kDefaultRunResolution = 2048;
        // Cells or run texels along one side. The state texture is two cells wide per
        // column, and 16384 texels is the widest texture every target class has.
        static constexpr u32 kMaxSide = 8192;
        // Cells past the map's edge over which its snow gives way to SetOutside's.
        // GLSL twin: OLO_SNOW_OUTSIDE_BLEND_CELLS.
        static constexpr f32 kOutsideBlendCells = 3.0f;

        // Everything but the depth is a share of the surface in [0, 1].
        struct State
        {
            f32 DepthMetres = 0.0f;
            f32 Powder = 0.0f;  // loose new snow
            f32 Wet = 0.0f;     // melting, no sparkle, grey
            f32 Ice = 0.0f;     // refrozen or scraped down to a crust
            f32 Groomed = 0.0f; // combed by a machine; drawn inside runs only
            f32 Worn = 0.0f;    // skied out: tracks, chop, scraped patches
            f32 Wind = 0.0f;    // drifted and packed by wind
            f32 Canopy = 0.0f;  // snow lying in the trees that stand here
        };

        struct Cell
        {
            u8 Depth = 0;
            u8 Powder = 0;
            u8 Wet = 0;
            u8 Ice = 0;
            u8 Groomed = 0;
            u8 Worn = 0;
            u8 Wind = 0;
            u8 Canopy = 0;
            auto operator==(const Cell&) const -> bool = default;
        };

        // A run's centre line, with half its width at each point.
        struct Run
        {
            TArray<glm::vec2> Points;
            TArray<f32> HalfWidths;
            // False for a run no machine works: Groomed cells do not comb it.
            bool Combed = true;
            // A lift's track: trodden firm by many skis in the same place, whatever its cells say.
            bool Trodden = false;
        };

        // What the run map holds at a point. Lateral is the signed distance from
        // the centre line, Edge the distance inside the run's edge (negative outside).
        // Seed is in (0, 1] and differs from run to run, negative when not Combed, and 2 more
        // for a Trodden track.
        struct RunSample
        {
            f32 Lateral = 0.0f;
            f32 HalfWidth = 0.0f;
            f32 Edge = -kRunFar;
            f32 Seed = 0.0f;
        };
        static constexpr f32 kRunFar = 64.0f;

        [[nodiscard]] static Cell Encode(const State& state);
        [[nodiscard]] static State Decode(const Cell& cell);

        // Every position here is world XZ in the scene's own frame, what a
        // TransformComponent holds, so a floating-origin rebase calls Configure
        // again. `origin` and the two edges span the map: uv
        // (0, 0) is at `origin`, (1, 0) at origin + edgeU, (0, 1) at origin + edgeV.
        // False, changing nothing, for an empty grid, one with a side over kMaxSide, or a
        // degenerate or non-finite frame.
        [[nodiscard]] bool Configure(u32 columns, u32 rows, glm::vec2 origin, glm::vec2 edgeU, glm::vec2 edgeV);

        // The state the picture should reach, one cell per grid cell, row-major.
        // False when the count is not Columns * Rows.
        [[nodiscard]] bool SetTarget(std::span<const Cell> cells);
        // Show the target at once: a loaded game, a jump in time.
        void Settle();
        // Move the picture toward the target. A simulation that steps once per
        // game hour would otherwise pop.
        void Advance(f32 seconds);
        // Moves with every change of the shown snow, and no two maps ever share a value
        // but 0, which is a map that holds nothing yet. Its place (Configure) does not count:
        // a rebase moves the ground with the snow on it.
        [[nodiscard]] u64 GetRevision() const
        {
            return m_Revision;
        }
        [[nodiscard]] bool IsSettled() const
        {
            return m_Settled;
        }

        // Replace the runs. `resolution` texels span the map's longer side, kMaxSide at most;
        // a larger one is an error and leaves the map without runs.
        void SetRuns(std::span<const Run> runs, u32 resolution = kDefaultRunResolution);

        // Ground outside the map, a horizon say: snow depth by world height, eight samples evenly spaced from lowestY to highestY, and the
        // powder, wetness and canopy load it has everywhere.
        // A machine combs the run under `worldXZ` on its way `heading`: ahead of it that run is not
        // combed yet, whatever the cells say, which are far longer than a machine. `heading` has length 1.
        void SetCombFront(glm::vec2 worldXZ, glm::vec2 heading);
        void ClearCombFront()
        {
            m_CombFront = glm::vec4(0.0f);
        }
        // The place, the heading as an angle from +Z to +X, the run's seed; no seed: nothing is combed now.
        [[nodiscard]] const glm::vec4& GetCombFront() const
        {
            return m_CombFront;
        }
        void SetOutside(f32 lowestY, f32 highestY, const std::array<f32, 8>& depthMetres, const State& typical);

        // The CPU twins of the shader's reads, for tests and tools.
        [[nodiscard]] std::optional<glm::vec2> ToMap(glm::vec2 worldXZ) const;
        [[nodiscard]] State SampleState(glm::vec2 worldXZ) const;
        [[nodiscard]] RunSample SampleRun(glm::vec2 worldXZ) const;
        [[nodiscard]] f32 SampleOutside(f32 worldY) const;
        // The depth drawn on the ground at a point, on the map or beyond it. The map's own
        // cells are exact up to its edge; past it the edge cells fade into SampleOutside.
        [[nodiscard]] f32 SampleDepth(glm::vec3 world) const;
        // Share of the ground covered by `depth` metres of snow where the ground's
        // roughness noise is `noise` in [0, 1]. GLSL twin: oloSnowCoverage.
        [[nodiscard]] static f32 Coverage(f32 depthMetres, f32 halfCoverDepth, f32 noise);

        // Render thread. Creates or refreshes the textures; does nothing when
        // nothing changed. False when a texture could not be created.
        bool Upload();
        [[nodiscard]] RHI::ResourceHandle GetStateHandle() const;
        [[nodiscard]] RHI::ResourceHandle GetRunHandle() const;

        [[nodiscard]] u32 GetColumns() const
        {
            return m_Columns;
        }
        [[nodiscard]] u32 GetRows() const
        {
            return m_Rows;
        }
        [[nodiscard]] u32 GetRunColumns() const
        {
            return m_RunColumns;
        }
        // xyz: the row of the affine map from (x, z, 1) to u (or v)
        [[nodiscard]] glm::vec3 GetWorldToU() const
        {
            return m_WorldToU;
        }
        [[nodiscard]] glm::vec3 GetWorldToV() const
        {
            return m_WorldToV;
        }
        [[nodiscard]] glm::vec2 GetOutsideRange() const
        {
            return m_OutsideRange;
        }
        // Powder, wetness, canopy
        [[nodiscard]] glm::vec3 GetOutsideTypical() const
        {
            return m_OutsideTypical;
        }
        [[nodiscard]] const std::array<f32, 8>& GetOutsideDepth() const
        {
            return m_OutsideDepth;
        }
        [[nodiscard]] std::span<const Cell> GetPresented() const
        {
            return { m_Presented.GetData(), static_cast<sizet>(m_Presented.Num()) };
        }

      private:
        // `uv` may lie outside [0, 1]: the edge cells go on there.
        [[nodiscard]] State SampleCells(glm::vec2 uv) const;

        u32 m_Columns = 0;
        u32 m_Rows = 0;
        glm::vec2 m_Origin{ 0.0f };
        glm::vec2 m_EdgeU{ 1.0f, 0.0f };
        glm::vec2 m_EdgeV{ 0.0f, 1.0f };
        glm::vec3 m_WorldToU{ 0.0f };
        glm::vec3 m_WorldToV{ 0.0f };
        glm::vec4 m_CombFront{ 0.0f };
        glm::vec2 m_OutsideRange{ 0.0f, 1.0f };
        std::array<f32, 8> m_OutsideDepth{};
        glm::vec3 m_OutsideTypical{ 0.0f };

        TArray<Cell> m_Target;
        TArray<Cell> m_Presented;
        bool m_Settled = true;
        bool m_StateDirty = true;
        u64 m_Revision = 0;
        f32 m_SinceStep = 0.0f;

        u32 m_RunColumns = 0;
        u32 m_RunRows = 0;
        TArray<glm::vec4> m_Runs; // lateral, half width, edge, seed
        bool m_RunsDirty = true;

        Ref<Texture2D> m_StateTexture;
        Ref<Texture2D> m_RunTexture;
    };

    template<>
    struct TIsTriviallyRelocatable<SnowSurfaceMap::Run>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(SnowSurfaceMap::Run::Points)>::Value &&
                                      TIsTriviallyRelocatable<decltype(SnowSurfaceMap::Run::HalfWidths)>::Value;
    };
} // namespace OloEngine
