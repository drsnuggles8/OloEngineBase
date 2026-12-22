#pragma once

// Where a map overlay's shapes land on the construction parcel's terrain. Runs and
// lifts are stored in plan view, in absolute centimetres; an overlay field covers
// the terrain's own UV square. This maps one onto the other for any transform the
// parcel terrain may have (moved, rebased, scaled, turned, tilted) and paints strips
// whose widths are measured in plan. Reads only.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <glm/glm.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::Overlays
{
    // The parcel terrain: its entity and its local frame, so world centimetres
    // can be placed in the field.
    struct ParcelTerrain
    {
        OloEngine::Entity Terrain;
        glm::mat4 WorldToLocal{ 1.0f };
        glm::vec2 Extent{ 0.0f };
    };

    // Why a picture with an Unplaced shape is refused.
    inline constexpr std::string_view kOverhang =
        "The parcel terrain is tilted too steeply for its slopes: its surface overhangs in plan, so runs cannot be placed on it.";

    [[nodiscard]] bool FindParcelTerrain(const OloEngine::Scene& scene, ParcelTerrain& out, std::string& reason);

    // The size of a field of square cells in the terrain's local metres, `longerCells`
    // along its longer side, so a width means the same across and along the parcel.
    [[nodiscard]] glm::uvec2 FieldSize(const ParcelTerrain& parcel, u32 longerCells);

    class PlanPlacement
    {
      public:
        // Empty, with `reason`, when the terrain's transform folds its ground plane.
        // `scene` and `parcel` must outlive the placement.
        [[nodiscard]] static std::optional<PlanPlacement> Create(const OloEngine::Scene& scene, const ParcelTerrain& parcel,
                                                                 const OloEngine::TerrainOverlayField& field, std::string& reason);

        // The cell coordinates of the terrain surface point straight above or below
        // `absoluteMetres` (world X and Z). Sets Unplaced when no surface point lies there.
        [[nodiscard]] glm::vec2 CellOf(glm::vec2 absoluteMetres);

        // Paints a strip between two cells, its half widths in metres measured in plan.
        // False when the terrain's scale is too small to measure them. Where the
        // surface folds over itself in plan nothing is painted and Unplaced is set.
        [[nodiscard]] bool Paint(OloEngine::TerrainOverlayField& field, glm::vec2 fromCell, glm::vec2 toCell, f32 fromHalfWidth,
                                 f32 toHalfWidth, u8 classIndex);

        // Whether some shape had no place on the terrain: the picture would lie.
        [[nodiscard]] bool Unplaced() const
        {
            return m_Unplaced;
        }

      private:
        PlanPlacement(const OloEngine::Scene& scene, const ParcelTerrain& parcel)
            : m_Scene(&scene), m_Extent(parcel.Extent), m_Terrain(parcel.Terrain)
        {
        }

        [[nodiscard]] f32 HeightAt(glm::vec2 local) const;
        [[nodiscard]] glm::vec2 PlanOf(glm::vec2 local) const;
        [[nodiscard]] glm::mat2 PlanJacobian(glm::vec2 local) const;
        // The point found from a seed and its plan residual in metres.
        [[nodiscard]] std::pair<glm::vec2, f32> Newton(glm::vec2 local, glm::vec2 target) const;

        const OloEngine::Scene* m_Scene;
        glm::vec2 m_Extent;
        OloEngine::Entity m_Terrain;
        OloEngine::Ref<OloEngine::TerrainData> m_Heights;
        f32 m_HeightScale = 0.0f;
        glm::vec2 m_CellsPerMetre{ 1.0f };
        // The plan map of a surface point (x, h, z): A (x, z) + b h + t.
        glm::mat2 m_A{ 1.0f };
        glm::mat2 m_InverseA{ 1.0f };
        glm::vec2 m_B{ 0.0f };
        glm::vec2 m_T{ 0.0f };
        f32 m_Determinant = 1.0f;
        f32 m_Step = 1.0f;
        bool m_Unplaced = false;
    };
} // namespace Kestrel::Overlays
