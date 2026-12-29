#include "OloEnginePCH.h"
#include "Forest.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Task/ParallelFor.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/TerrainHeightSampling.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace OloEngine
{
    namespace
    {
        // The field at which the first trees stand and at which the forest is
        // closed. They keep the number of trees of the round patches on Slice
        // Valley, so the look changes and the cost does not.
        constexpr f32 kOpenField = 0.37f;
        constexpr f32 kClosedField = 0.48f;
        // How far a place without habitat raises both. At this much, about as many
        // trees stand at each habitat as in a forest that thins evenly.
        constexpr f32 kHabitatShift = 0.25f;

        constexpr f32 kSlopeReach = 60.0f; // metres to each side, for the fall line
        constexpr f32 kRibReach = 70.0f;   // metres to each side, across it
        constexpr f32 kRibHeight = 7.0f;   // a rib this high counts whole

        constexpr f32 kRagged = 0.22f;

        // Without the ragged edge.
        f32 BroadField(glm::vec2 point, f32 patch, u32 seed, const ForestGround& ground)
        {
            const glm::vec2 slope{ ground.SlopeAlong(point, { 1.0f, 0.0f }, kSlopeReach),
                                   ground.SlopeAlong(point, { 0.0f, 1.0f }, kSlopeReach) };
            const f32 grade = glm::length(slope);
            const glm::vec2 fall = grade > 1e-6f ? slope / grade : glm::vec2(0.0f);
            // Flat ground has no fall line to follow.
            const f32 steep = glm::smoothstep(0.12f, 0.45f, grade);

            // The patches, averaged along the fall line: a slope has its trees and
            // its gaps in strips from top to bottom.
            constexpr std::array<f32, 5> kTaps{ 0.6f, 1.0f, 1.2f, 1.0f, 0.6f };
            f32 field = 0.0f;
            // 4.4 is their sum.
            for (i32 tap = 0; tap < static_cast<i32>(kTaps.size()); ++tap)
            {
                const glm::vec2 at = point + fall * (static_cast<f32>(tap - 2) * 0.42f * patch * steep);
                field += kTaps[static_cast<sizet>(tap)] / 4.4f * FoliagePlacement::ClumpField(at.x, at.y, patch, seed);
            }

            // Snow slides down the gullies and leaves the ribs their trees.
            const f32 rib = ground.RiseAcross(point, { -fall.y, fall.x }, kRibReach);
            return field + 0.10f * steep * std::clamp(rib / kRibHeight, -1.0f, 1.0f);
        }

        // A ragged edge: groups of trees down to a few metres. Within half of kRagged to both sides.
        f32 RaggedEdge(glm::vec2 point, f32 patch, u32 seed)
        {
            const f32 coarse = FoliagePlacement::ClumpField(point.x, point.y, patch / 5.3f, seed ^ 0x3C6EF372u);
            const f32 fine = FoliagePlacement::ClumpField(point.x, point.y, patch / 28.0f, seed ^ 0x1B873593u);
            return kRagged * (0.65f * coarse + 0.35f * fine - 0.5f);
        }
    } // namespace

    f32 ForestGround::HeightAt(glm::vec2 point) const
    {
        if (Heights.empty() || !(Size.x > 0.0f) || !(Size.y > 0.0f))
            return 0.0f;
        const glm::vec2 uv = glm::clamp((point - Origin) / glm::vec2(Size), 0.0f, 1.0f);
        return SampleTerrainHeight(Heights, Resolution, uv.x, uv.y) * Size.z;
    }

    f32 ForestGround::SlopeAlong(glm::vec2 point, glm::vec2 axis, f32 reach) const
    {
        if (Heights.empty())
            return 0.0f;
        const glm::vec2 corner = Origin + glm::vec2(Size);
        const glm::vec2 low = glm::clamp(point - axis * reach, Origin, corner);
        const glm::vec2 high = glm::clamp(point + axis * reach, Origin, corner);
        const f32 length = glm::dot(high - low, axis);
        return length > 1e-3f ? (HeightAt(high) - HeightAt(low)) / length : 0.0f;
    }

    f32 ForestGround::RiseAcross(glm::vec2 point, glm::vec2 axis, f32 reach) const
    {
        if (Heights.empty())
            return 0.0f;
        const glm::vec2 inside = glm::min(point - Origin, Origin + glm::vec2(Size) - point);
        const f32 known = std::clamp(std::min(inside.x, inside.y) / reach, 0.0f, 1.0f);
        return known * (HeightAt(point) - 0.5f * (HeightAt(point + axis * reach) + HeightAt(point - axis * reach)));
    }

    f32 ForestStand::Share(f32 habitat) const
    {
        if (!FollowsTerrain)
            return habitat * Field;
        if (!(habitat > 0.0f))
            return 0.0f;
        const f32 shift = (1.0f - std::min(habitat, 1.0f)) * kHabitatShift;
        // The last factor closes the feather: nothing stands where nothing can grow.
        return glm::smoothstep(kOpenField + shift, kClosedField + shift, Field) * Open * glm::smoothstep(0.0f, 0.15f, habitat);
    }

    bool ForestMask::IsValid() const
    {
        if (!std::isfinite(PatchMetres) || PatchMetres < 0.0f || (PatchMetres > 0.0f && PatchMetres < 1.0f) ||
            !std::isfinite(CasterDistance) || CasterDistance < 0.0f || Openings.Num() > 128 ||
            (FollowsTerrain && PatchMetres < 1.0f))
        {
            return false;
        }
        for (const auto& disk : Openings)
        {
            if (!Math::IsFinite(disk) || !(disk.z > 0.0f))
                return false;
        }
        return true;
    }

    ForestStand ForestMask::At(glm::vec2 point, const ForestGround& ground) const
    {
        ForestStand stand{ .FollowsTerrain = FollowsTerrain };
        if (FollowsTerrain)
        {
            stand.Field = BroadField(point, PatchMetres, Seed, ground) + RaggedEdge(point, PatchMetres, Seed);
        }
        else if (PatchMetres > 0.0f)
        {
            const f32 noise = FoliagePlacement::ClumpField(point.x, point.y, PatchMetres, Seed);
            stand.Field = glm::smoothstep(0.26f, 0.54f, noise);
        }
        ApplyOpenings(point, stand);
        return stand;
    }

    ForestStand ForestMask::At(glm::vec2 point, const ForestBroadField& broad) const
    {
        if (!FollowsTerrain || broad.IsEmpty())
            return At(point);
        ForestStand stand{ .Field = broad.At(point), .FollowsTerrain = true };
        if (stand.Field > kOpenField - 0.5f * kRagged && stand.Field < kClosedField + kHabitatShift + 0.5f * kRagged)
            stand.Field += RaggedEdge(point, PatchMetres, Seed);
        ApplyOpenings(point, stand);
        return stand;
    }

    void ForestMask::ApplyOpenings(glm::vec2 point, ForestStand& stand) const
    {
        for (const auto& brush : Openings)
        {
            f32 distance = glm::distance(point, glm::vec2(brush));
            // Only shorter, so the painted circle is always clear.
            if (FollowsTerrain && distance < brush.z * 1.5f)
                distance *= 1.0f - 0.3f * FoliagePlacement::ClumpField(point.x, point.y, 45.0f, Seed ^ 0x77u);
            // The round patches thin as one number; a group is cut, not thinned.
            (FollowsTerrain ? stand.Open : stand.Field) *= glm::smoothstep(brush.z * 0.8f, brush.z, distance);
        }
    }

    ForestBroadField ForestBroadField::Sample(const ForestMask& mask, const ForestGround& ground, u32 posts)
    {
        ForestBroadField out;
        if (!mask.FollowsTerrain || posts < 2u)
            return out;
        out.Posts = posts;
        out.Origin = ground.Origin;
        out.Size = glm::vec2(ground.Size);
        out.Values.SetNumUninitialized(static_cast<i32>(posts * posts));
        const glm::vec2 step = out.Size / static_cast<f32>(posts - 1u);
        ParallelFor("ForestBroadField", static_cast<i32>(posts), 8, [&](i32 z)
                    {
            for (u32 x = 0; x < posts; ++x)
                out.Values[z * static_cast<i32>(posts) + static_cast<i32>(x)] =
                    BroadField(out.Origin + glm::vec2(x, z) * step, mask.PatchMetres, mask.Seed, ground); });
        return out;
    }

    f32 ForestBroadField::At(glm::vec2 point) const
    {
        const glm::vec2 uv = (point - Origin) / glm::max(Size, glm::vec2(1.0e-3f));
        return SampleTerrainHeight({ Values.GetData(), static_cast<sizet>(Values.Num()) }, Posts, uv.x, uv.y);
    }

    f32 ForestMask::Weight(glm::vec2 point, const ForestGround& ground) const
    {
        return At(point, ground).Share(1.0f);
    }

    bool ForestMask::operator==(const ForestMask& other) const
    {
        if (Seed != other.Seed || FollowsTerrain != other.FollowsTerrain ||
            !Math::BitwiseEqual(PatchMetres, other.PatchMetres) ||
            !Math::BitwiseEqual(CasterDistance, other.CasterDistance) ||
            Openings.Num() != other.Openings.Num())
        {
            return false;
        }
        for (i32 i = 0, count = Openings.Num(); i < count; ++i)
        {
            if (!Math::BitwiseEqual(Openings[i], other.Openings[i]))
                return false;
        }
        return true;
    }

    bool ForestCorridor::IsValid() const
    {
        return std::isfinite(From.x) && std::isfinite(From.y) && std::isfinite(To.x) && std::isfinite(To.y) &&
               std::isfinite(Width) && Width > 0.0f;
    }

    bool ForestCorridor::Contains(glm::vec2 point) const
    {
        // Double intermediates keep the projection finite for all finite float
        // endpoints. A segment of zero length paints a round end cap.
        const glm::dvec2 axis = glm::dvec2(To) - glm::dvec2(From);
        const glm::dvec2 delta = glm::dvec2(point) - glm::dvec2(From);
        const f64 length2 = glm::dot(axis, axis);
        const f64 t = length2 > 0.0 ? std::clamp(glm::dot(delta, axis) / length2, 0.0, 1.0) : 0.0;
        const auto offset = delta - t * axis;
        return glm::dot(offset, offset) <= 0.25 * Width * Width;
    }

    bool MayReach(const ForestCorridor& corridor, glm::vec2 centre, f32 halfSize)
    {
        const f64 reach = 0.5 * corridor.Width + halfSize;
        const glm::dvec2 lo = glm::dvec2(glm::min(corridor.From, corridor.To)) - reach;
        const glm::dvec2 hi = glm::dvec2(glm::max(corridor.From, corridor.To)) + reach;
        return centre.x >= lo.x && centre.x <= hi.x && centre.y >= lo.y && centre.y <= hi.y;
    }

    bool IsForestCleared(std::span<const ForestCorridor> corridors, glm::vec2 point)
    {
        return std::ranges::any_of(corridors, [point](const auto& segment)
                                   { return segment.Contains(point); });
    }
} // namespace OloEngine
