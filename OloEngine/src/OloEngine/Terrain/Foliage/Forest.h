#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>
#include <span>

namespace OloEngine
{
    // All coordinates are terrain-local XZ metres, including on the horizon.
    // The mask is authored. The corridor list is a replaceable projection of
    // committed construction state and never goes into a terrain asset or save.

    // A tile's heights, for what a forest takes from the shape of the ground.
    // Without heights the ground counts as flat.
    struct ForestGround
    {
        std::span<const f32> Heights; // Resolution^2 samples in [0, 1]
        u32 Resolution = 0;
        glm::vec2 Origin{}; // terrain-local XZ of the tile's corner, metres
        glm::vec3 Size{};   // X extent, Z extent, height scale, metres

        // Metres. A point outside the tile takes the height at its edge.
        [[nodiscard]] f32 HeightAt(glm::vec2 point) const;
        // Metres a metre along the unit vector `axis`, over `reach` metres to each
        // side. At the tile's edge the side that is left counts alone, so two
        // tiles agree along the line they share.
        [[nodiscard]] f32 SlopeAlong(glm::vec2 point, glm::vec2 axis, f32 reach) const;
        // Metres the point stands above the ground `reach` metres to both sides
        // along `axis`. Fades out towards the tile's edge, where a side is unknown.
        [[nodiscard]] f32 RiseAcross(glm::vec2 point, glm::vec2 axis, f32 reach) const;
    };

    // The forest at one place, before a species' own limits.
    struct ForestStand
    {
        f32 Field = 1.0f; // how wooded the place is
        f32 Open = 1.0f;  // 0 inside a painted opening, only used when FollowsTerrain
        bool FollowsTerrain = false;

        // The share of a species' trees that stand here. `habitat` is its own
        // suitability in [0, 1]. A forest that follows the terrain breaks into
        // groups where habitat runs out; any other thins evenly.
        [[nodiscard]] f32 Share(f32 habitat) const;
    };

    struct ForestMask;

    // The part of a forest that follows the terrain and changes slowly, sampled ahead on a grid
    // over one square of ground. For a map, which asks at millions of places: the field costs far
    // more than everything else about a tree. The play area's own trees ask the mask itself.
    struct ForestBroadField
    {
        TArray<f32> Values; // Posts^2
        u32 Posts = 0;
        glm::vec2 Origin{};
        glm::vec2 Size{};

        // Empty for a mask that does not follow the terrain.
        [[nodiscard]] static ForestBroadField Sample(const ForestMask& mask, const ForestGround& ground, u32 posts);
        [[nodiscard]] bool IsEmpty() const
        {
            return Values.IsEmpty();
        }
        [[nodiscard]] f32 At(glm::vec2 point) const;
    };

    struct ForestMask
    {
        u32 Seed = 0;
        f32 PatchMetres = 0.0f;
        f32 CasterDistance = 0.0f;
        TArray<glm::vec3> Openings; // centre XZ, radius in metres
        // Edges run down the slope in tongues and gaps, ribs carry more trees than
        // gullies, and an opening gets an uneven outline outside its circle.
        // Needs PatchMetres. False keeps the round patches.
        bool FollowsTerrain = false;

        [[nodiscard]] bool IsValid() const;
        [[nodiscard]] ForestStand At(glm::vec2 point, const ForestGround& ground = {}) const;
        // The same from a field sampled ahead. `Field` leaves out the ragged edge where the forest is
        // closed or open whatever it adds.
        [[nodiscard]] ForestStand At(glm::vec2 point, const ForestBroadField& broad) const;
        // The share for a species that likes the place without limit.
        [[nodiscard]] f32 Weight(glm::vec2 point, const ForestGround& ground = {}) const;
        [[nodiscard]] bool operator==(const ForestMask& other) const;

      private:
        void ApplyOpenings(glm::vec2 point, ForestStand& stand) const;
    };

    struct ForestCorridor
    {
        glm::vec2 From{};
        glm::vec2 To{};
        f32 Width = 0.0f;

        [[nodiscard]] bool IsValid() const;
        [[nodiscard]] bool Contains(glm::vec2 point) const;
    };

    // Whether the corridor's round-ended strip can touch the square of this half
    // size. Conservative: it compares bounding boxes.
    [[nodiscard]] bool MayReach(const ForestCorridor& corridor, glm::vec2 centre, f32 halfSize);
    [[nodiscard]] bool IsForestCleared(std::span<const ForestCorridor> corridors, glm::vec2 point);
} // namespace OloEngine
