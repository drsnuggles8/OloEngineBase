#include "OloEnginePCH.h"

#include "Kestrel/Presentation/OverlayPlacement.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Kestrel::Overlays
{
    using namespace OloEngine;

    bool FindParcelTerrain(const Scene& scene, ParcelTerrain& out, std::string& reason)
    {
        const auto* site = Construction::Find(scene);
        if (!site)
        {
            reason = "The world has no construction site.";
            return false;
        }
        const auto entity = scene.TryGetEntityWithUUID(UUID(site->Parcel));
        if (!entity || !entity->HasComponent<TerrainComponent>())
        {
            reason = "The construction parcel has no terrain.";
            return false;
        }
        const auto& terrain = entity->GetComponent<TerrainComponent>();
        const glm::mat4 inverse = glm::inverse(scene.GetWorldTransform(static_cast<entt::entity>(*entity)));
        if (!Math::IsFinite(inverse) || !std::isfinite(terrain.m_WorldSizeX) || !std::isfinite(terrain.m_WorldSizeZ) ||
            !(terrain.m_WorldSizeX > 0.0f) || !(terrain.m_WorldSizeZ > 0.0f))
        {
            reason = "The parcel terrain has an invalid transform or size.";
            return false;
        }
        out = { *entity, inverse, { terrain.m_WorldSizeX, terrain.m_WorldSizeZ } };
        return true;
    }

    glm::uvec2 FieldSize(const ParcelTerrain& parcel, u32 longerCells)
    {
        const f32 longer = std::max(parcel.Extent.x, parcel.Extent.y);
        const auto along = [&](f32 extent)
        { return std::max(1u, static_cast<u32>(std::lround(static_cast<f32>(longerCells) * extent / longer))); };
        return { along(parcel.Extent.x), along(parcel.Extent.y) };
    }

    std::optional<PlanPlacement> PlanPlacement::Create(const Scene& scene, const ParcelTerrain& parcel, const TerrainOverlayField& field,
                                                       std::string& reason)
    {
        PlanPlacement placement(scene, parcel);
        placement.m_CellsPerMetre = glm::vec2(static_cast<f32>(field.Width), static_cast<f32>(field.Height)) / parcel.Extent;
        // A shape is placed in plan view: its world XZ is the terrain surface point
        // straight above or below it. A surface point (x, h(x, z), z) in local metres
        // lands at world XZ = A (x, z) + b h + t; for a level terrain b is zero and this
        // is exact at once, for a tilted one the height is solved for by iteration.
        const glm::mat4 localToWorld = glm::inverse(parcel.WorldToLocal);
        placement.m_A = glm::mat2(glm::vec2(localToWorld[0].x, localToWorld[0].z), glm::vec2(localToWorld[2].x, localToWorld[2].z));
        placement.m_B = glm::vec2(localToWorld[1].x, localToWorld[1].z);
        placement.m_T = glm::vec2(localToWorld[3].x, localToWorld[3].z);
        placement.m_Determinant = glm::determinant(placement.m_A);
        if (!std::isfinite(placement.m_Determinant) || std::abs(placement.m_Determinant) < 1e-12f)
        {
            reason = "The parcel terrain's transform folds its ground plane, so runs cannot be placed on it.";
            return std::nullopt;
        }
        placement.m_InverseA = glm::inverse(placement.m_A);
        const auto& surface = placement.m_Terrain.GetComponent<TerrainComponent>();
        placement.m_Heights = surface.m_TerrainData;
        placement.m_HeightScale = surface.m_HeightScale;
        placement.m_Step = 0.5f * std::max(parcel.Extent.x, parcel.Extent.y) / static_cast<f32>(std::max(field.Width, field.Height));
        return placement;
    }

    f32 PlanPlacement::HeightAt(glm::vec2 local) const
    {
        if (!m_Heights)
            return 0.0f;
        const glm::vec2 uv = glm::clamp(local / m_Extent, glm::vec2(0.0f), glm::vec2(1.0f));
        return m_Heights->GetHeightAt(uv.x, uv.y) * m_HeightScale;
    }

    glm::vec2 PlanPlacement::PlanOf(glm::vec2 local) const
    {
        return m_A * local + m_B * HeightAt(local) + m_T;
    }

    // Near a point, a local step d moves the surface's world XZ by J d,
    // J = A + b (grad h)^T: the tilt and the height field's slope together.
    glm::mat2 PlanPlacement::PlanJacobian(glm::vec2 local) const
    {
        const glm::vec2 gradient((HeightAt(local + glm::vec2(m_Step, 0.0f)) - HeightAt(local - glm::vec2(m_Step, 0.0f))) / (2.0f * m_Step),
                                 (HeightAt(local + glm::vec2(0.0f, m_Step)) - HeightAt(local - glm::vec2(0.0f, m_Step))) / (2.0f * m_Step));
        return m_A + glm::outerProduct(m_B, gradient);
    }

    // Newton's method on the plan map from a seed, each step halved until it gets
    // closer (down to 2^-30 of it: near a cliff the map almost folds and a full step
    // overshoots far).
    std::pair<glm::vec2, f32> PlanPlacement::Newton(glm::vec2 local, glm::vec2 target) const
    {
        f32 residual = glm::length(PlanOf(local) - target);
        for (i32 i = 0; i < 64 && !(residual < 1e-3f); ++i)
        {
            const glm::mat2 jacobian = PlanJacobian(local);
            if (!(std::abs(glm::determinant(jacobian)) > 1e-12f))
                break; // the surface folds in plan here
            const glm::vec2 delta = glm::inverse(jacobian) * (PlanOf(local) - target);
            f32 scale = 1.0f;
            glm::vec2 next = local - delta;
            f32 nextResidual = glm::length(PlanOf(next) - target);
            while (!(nextResidual < residual) && scale > 0x1p-30f)
            {
                scale *= 0.5f;
                next = local - scale * delta;
                nextResidual = glm::length(PlanOf(next) - target);
            }
            if (!(nextResidual < residual))
                break;
            local = next;
            residual = nextResidual;
        }
        return { local, residual };
    }

    // The terrain's transform is in the scene's rebased frame, so the point moves
    // into it first. The local point whose surface lies at the plan position is found
    // by Newton's method from the level guess; where that stalls, from where a
    // fixed-point iteration gets to, then from the closest point of a coarse grid over
    // the parcel. Only a residual still over a centimetre is an overhang: no surface
    // point lies there without the surface folding over itself in plan.
    glm::vec2 PlanPlacement::CellOf(glm::vec2 absoluteMetres)
    {
        const glm::vec3 rebased = m_Scene->AbsoluteToRebased(glm::vec3(absoluteMetres.x, 0.0f, absoluteMetres.y));
        const glm::vec2 target(rebased.x, rebased.z);
        const glm::vec2 level = m_InverseA * (target - m_T);
        auto [local, residual] = Newton(level, target);
        if (!(residual < 0.01f))
        {
            glm::vec2 fixedPoint = level;
            for (i32 i = 0; i < 64; ++i)
                fixedPoint = m_InverseA * (target - m_T - m_B * HeightAt(fixedPoint));
            if (const auto [found, error] = Newton(fixedPoint, target); error < residual)
            {
                local = found;
                residual = error;
            }
        }
        if (!(residual < 0.01f))
        {
            constexpr i32 kGrid = 64;
            glm::vec2 seed = local;
            f32 seedError = residual;
            for (i32 z = 0; z <= kGrid; ++z)
            {
                for (i32 x = 0; x <= kGrid; ++x)
                {
                    const glm::vec2 candidate = m_Extent * glm::vec2(static_cast<f32>(x), static_cast<f32>(z)) / static_cast<f32>(kGrid);
                    if (const f32 error = glm::length(PlanOf(candidate) - target); error < seedError)
                    {
                        seed = candidate;
                        seedError = error;
                    }
                }
            }
            if (const auto [found, error] = Newton(seed, target); error < residual)
            {
                local = found;
                residual = error;
            }
        }
        if (!(residual < 0.01f))
            m_Unplaced = true;
        return local * m_CellsPerMetre;
    }

    // Each strip is measured through J at its middle, so a scaled, rotated or tilted
    // terrain, sloped or not, paints the true width.
    bool PlanPlacement::Paint(TerrainOverlayField& field, glm::vec2 fromCell, glm::vec2 toCell, f32 fromHalfWidth, f32 toHalfWidth, u8 classIndex)
    {
        const glm::mat2 jacobian = PlanJacobian((fromCell + toCell) * 0.5f / m_CellsPerMetre);
        // The surface folds over itself in plan here (the tilt and the slope
        // turn it past vertical): its width has no plan measure.
        if (!(glm::determinant(jacobian) * m_Determinant > 0.0f))
        {
            m_Unplaced = true;
            return true;
        }
        const glm::mat2 metresPerCell(glm::vec2(1.0f / m_CellsPerMetre.x, 0.0f), glm::vec2(0.0f, 1.0f / m_CellsPerMetre.y));
        // A strip off the field is painted as nothing and succeeds; a strip
        // that cannot be measured (a degenerate metric) is a refusal.
        return PaintStrip(field, fromCell, toCell, fromHalfWidth, toHalfWidth, classIndex, jacobian * metresPerCell);
    }
} // namespace Kestrel::Overlays
