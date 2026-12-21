#include "OloEnginePCH.h"

#include "Kestrel/Weather/KestrelMicroclimate.h"

#include "Kestrel/Weather/KestrelGeoReference.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Terrain/TerrainFrame.h"
#include "OloEngine/Terrain/TerrainHeightSampling.h"

namespace Kestrel::Weather
{
    using namespace OloEngine;

    struct MicroclimateGrid
    {
        static constexpr u32 kPosts = 65;
        glm::vec2 Origin;
        glm::vec2 ToU;
        glm::vec2 ToV;
        std::array<TerrainClimate, kPosts * kPosts> Samples;
        u64 Fingerprint = 0;
    };

    namespace
    {
        constexpr u32 kSteps = MicroclimateGrid::kPosts - 1;
        constexpr f32 kAspectRadiusMetres = 120.0f;
        constexpr f32 kReliefRadiusMetres = 450.0f;

        u64 Fingerprint(const MicroclimateGrid& grid)
        {
            CanonicalHasher hash;
            for (const auto& vector : { grid.Origin, grid.ToU, grid.ToV })
            {
                hash.WriteF32(vector.x);
                hash.WriteF32(vector.y);
            }
            for (const auto& sample : grid.Samples)
            {
                hash.WriteF32(sample.Local.Downslope.x);
                hash.WriteF32(sample.Local.Downslope.y);
                hash.WriteF32(sample.Local.ColdPool);
                hash.WriteF32(sample.Local.RidgeExposure);
                hash.WriteF32(sample.GroundAbsoluteY);
            }
            return hash.Finish();
        }

        TerrainClimate Interpolate(const TerrainClimate& a, const TerrainClimate& b, f32 t)
        {
            return {
                {
                    a.Local.Downslope + (b.Local.Downslope - a.Local.Downslope) * t,
                    a.Local.ColdPool + (b.Local.ColdPool - a.Local.ColdPool) * t,
                    a.Local.RidgeExposure + (b.Local.RidgeExposure - a.Local.RidgeExposure) * t,
                },
                a.GroundAbsoluteY + (b.GroundAbsoluteY - a.GroundAbsoluteY) * t,
            };
        }

        glm::vec2 ProjectXZ(const MicroclimateGrid& grid, glm::vec2 offsetXZ)
        {
            return { glm::dot(offsetXZ, grid.ToU), glm::dot(offsetXZ, grid.ToV) };
        }

        TerrainClimate SampleGrid(const MicroclimateGrid& grid, glm::vec2 uv)
        {
            const glm::vec2 point = uv * static_cast<f32>(kSteps);
            const auto x = std::min(static_cast<u32>(point.x), kSteps - 1);
            const auto z = std::min(static_cast<u32>(point.y), kSteps - 1);
            const auto index = z * MicroclimateGrid::kPosts + x;
            const glm::vec2 fraction = point - glm::vec2{ static_cast<f32>(x), static_cast<f32>(z) };
            const auto north = Interpolate(grid.Samples[index], grid.Samples[index + 1], fraction.x);
            const auto south = Interpolate(grid.Samples[index + MicroclimateGrid::kPosts],
                                           grid.Samples[index + MicroclimateGrid::kPosts + 1], fraction.x);
            return Interpolate(north, south, fraction.y);
        }

        bool ClipGridAxis(f32 origin, f32 direction, f32& enter, f32& leave)
        {
            if (std::abs(direction) <= 1.0e-12f)
                return origin >= 0.0f && origin <= 1.0f;
            const f32 atZero = -origin / direction;
            const f32 atOne = (1.0f - origin) / direction;
            enter = std::max(enter, std::min(atZero, atOne));
            leave = std::min(leave, std::max(atZero, atOne));
            return enter <= leave;
        }

        bool IsValid(const TerrainClimate& sample)
        {
            const auto& local = sample.Local;
            return Math::IsFinite(local.Downslope) && glm::dot(local.Downslope, local.Downslope) <= 1.001f &&
                   local.ColdPool >= 0.0f && local.ColdPool <= 1.0f &&
                   local.RidgeExposure >= 0.0f && local.RidgeExposure <= 1.0f &&
                   std::isfinite(sample.GroundAbsoluteY);
        }

        void SerializeGrid(FArchive& archive, MicroclimateGrid& grid)
        {
            archive << grid.Origin.x << grid.Origin.y << grid.ToU.x << grid.ToU.y << grid.ToV.x << grid.ToV.y;
            for (auto& sample : grid.Samples)
            {
                auto& local = sample.Local;
                archive << local.Downslope.x << local.Downslope.y << local.ColdPool << local.RidgeExposure << sample.GroundAbsoluteY;
                if (archive.IsLoading() && (archive.IsError() || !IsValid(sample)))
                {
                    archive.SetError();
                    return;
                }
            }
            if (archive.IsLoading() && (!Math::IsFinite(grid.Origin) || !Math::IsFinite(grid.ToU) || !Math::IsFinite(grid.ToV)))
                archive.SetError();
        }
    } // namespace

    std::shared_ptr<const MicroclimateGrid> BakeMicroclimate(const Scene& scene, const GeoReference::Frame& geo)
    {
        const auto terrainView = scene.GetAllEntitiesWith<TerrainComponent>();
        if (!terrainView.contains(geo.Terrain))
            return {};
        const auto& terrain = terrainView.get<TerrainComponent>(geo.Terrain);
        const TerrainFrame frame{ scene.ComputeWorldTransform(geo.Terrain) };
        const glm::mat4 inverse = glm::inverse(frame.Model);
        if (!frame.SupportsVerticalHeight() || !Math::IsFinite(inverse) ||
            !(terrain.m_WorldSizeX > 0.0f && terrain.m_WorldSizeZ > 0.0f) ||
            !std::isfinite(terrain.m_WorldSizeX) || !std::isfinite(terrain.m_WorldSizeZ) || !std::isfinite(terrain.m_HeightScale))
            return {};

        TArray<f32> scratch;
        std::span<const f32> heights;
        u32 resolution = 0;
        if (!geo.Reference.AuthoredOrigin ||
            !Scene::CpuTerrainHeights(terrain, scratch, heights, resolution, Scene::TerrainHeightSource::Authored) || resolution < 2)
            return {};

        auto grid = std::make_shared<MicroclimateGrid>();
        const auto& absoluteOrigin = geo.AbsoluteOrigin;
        grid->Origin = { absoluteOrigin.x, absoluteOrigin.z };
        grid->ToU = glm::vec2{ inverse[0].x, inverse[2].x } / terrain.m_WorldSizeX;
        grid->ToV = glm::vec2{ inverse[0].z, inverse[2].z } / terrain.m_WorldSizeZ;
        const auto sampleHeight = [&](glm::vec2 uv)
        {
            uv = glm::clamp(uv, glm::vec2(0.0f), glm::vec2(1.0f));
            const f32 h = SampleTerrainHeight(heights, resolution, uv.x, uv.y);
            return absoluteOrigin.y + frame.Model[0].y * (uv.x * terrain.m_WorldSizeX) +
                   frame.Model[1].y * (terrain.m_HeightScale * h) + frame.Model[2].y * (uv.y * terrain.m_WorldSizeZ);
        };
        const glm::vec2 aspectX = ProjectXZ(*grid, { kAspectRadiusMetres, 0.0f });
        const glm::vec2 aspectZ = ProjectXZ(*grid, { 0.0f, kAspectRadiusMetres });
        const glm::vec2 reliefX = ProjectXZ(*grid, { kReliefRadiusMetres, 0.0f });
        const glm::vec2 reliefZ = ProjectXZ(*grid, { 0.0f, kReliefRadiusMetres });
        if (!Math::IsFinite(grid->ToU) || !Math::IsFinite(grid->ToV) ||
            !Math::IsFinite(aspectX) || !Math::IsFinite(aspectZ) || !Math::IsFinite(reliefX) || !Math::IsFinite(reliefZ))
            return {};
        for (u32 z = 0; z <= kSteps; ++z)
        {
            for (u32 x = 0; x <= kSteps; ++x)
            {
                const glm::vec2 uv = glm::vec2{ static_cast<f32>(x), static_cast<f32>(z) } / static_cast<f32>(kSteps);
                const f32 height = sampleHeight(uv);
                glm::vec2 slope{ sampleHeight(uv - aspectX) - sampleHeight(uv + aspectX),
                                 sampleHeight(uv - aspectZ) - sampleHeight(uv + aspectZ) };
                slope /= 2.0f * kAspectRadiusMetres;
                slope /= std::max(1.0f, glm::length(slope));
                const f32 surrounding = 0.25f * (sampleHeight(uv + reliefX) + sampleHeight(uv - reliefX) +
                                                 sampleHeight(uv + reliefZ) + sampleHeight(uv - reliefZ));
                const f32 relief = (surrounding - height) / 160.0f;
                auto& cell = grid->Samples[z * MicroclimateGrid::kPosts + x];
                cell = { { slope, std::clamp(relief, 0.0f, 1.0f), std::clamp(-relief, 0.0f, 1.0f) }, height };
                if (!IsValid(cell))
                    return {};
            }
        }
        grid->Fingerprint = Fingerprint(*grid);
        return grid;
    }

    TerrainClimate SampleTerrainUV(const MicroclimateGrid& grid, glm::vec2 uv)
    {
        return SampleGrid(grid, uv);
    }

    glm::vec2 DirectionToUV(const MicroclimateGrid& grid, glm::vec2 worldXZ)
    {
        return ProjectXZ(grid, worldXZ);
    }

    std::optional<glm::vec2> TerrainUV(const MicroclimateGrid& grid, glm::vec2 absoluteXZ, glm::vec2 offset)
    {
        const glm::vec2 uv = ProjectXZ(grid, absoluteXZ - grid.Origin + offset);
        if (!Math::IsFinite(uv) || glm::any(glm::lessThan(uv, glm::vec2(0.0f))) || glm::any(glm::greaterThan(uv, glm::vec2(1.0f))))
            return std::nullopt;
        return uv;
    }

    std::optional<TerrainClimate> SampleMicroclimate(const MicroclimateGrid& grid, glm::vec2 absoluteXZ)
    {
        if (const auto uv = TerrainUV(grid, absoluteXZ))
            return SampleGrid(grid, *uv);
        return std::nullopt;
    }

    std::optional<glm::vec3> ViewGround(const MicroclimateGrid& grid, glm::vec3 absoluteEye, glm::vec3 forward)
    {
        if (!Math::IsFinite(absoluteEye) || !Math::IsFinite(forward) || forward.y >= -0.001f)
            return std::nullopt;
        // A center ray over the coarse grid is enough for the presentation
        // sample. Bisect the first interval that crosses the surface.
        constexpr f32 stepMetres = 160.0f;
        constexpr f32 maxMetres = 30'000.0f;
        const glm::vec2 uvOrigin = ProjectXZ(grid, glm::vec2{ absoluteEye.x, absoluteEye.z } - grid.Origin);
        const glm::vec2 uvDirection = ProjectXZ(grid, { forward.x, forward.z });
        f32 enter = 0.0f;
        f32 leave = maxMetres;
        if (!Math::IsFinite(uvOrigin) || !Math::IsFinite(uvDirection) ||
            !ClipGridAxis(uvOrigin.x, uvDirection.x, enter, leave) || !ClipGridAxis(uvOrigin.y, uvDirection.y, enter, leave))
            return std::nullopt;
        const auto groundAt = [&](f32 distance)
        {
            const glm::vec2 uv = glm::clamp(uvOrigin + uvDirection * distance, glm::vec2(0.0f), glm::vec2(1.0f));
            return SampleGrid(grid, uv).GroundAbsoluteY;
        };
        const auto aboveGround = [&](f32 distance)
        {
            return absoluteEye.y + forward.y * distance > groundAt(distance);
        };
        f32 low = enter;
        f32 high = enter;
        while (aboveGround(high))
        {
            if (high >= leave)
                return std::nullopt;
            low = high;
            high = std::min(high + stepMetres, leave);
        }
        for (u32 iteration = 0; iteration < 8; ++iteration)
        {
            const f32 mid = (low + high) * 0.5f;
            if (aboveGround(mid))
                low = mid;
            else
                high = mid;
        }
        const glm::vec3 hit = absoluteEye + forward * high;
        return glm::vec3{ hit.x, groundAt(high), hit.z };
    }

    u64 MicroclimateFingerprint(const MicroclimateGrid& grid)
    {
        return grid.Fingerprint;
    }

    void SerializeMicroclimate(FArchive& archive, std::shared_ptr<const MicroclimateGrid>& grid)
    {
        bool present = static_cast<bool>(grid);
        archive << present;
        if (archive.IsError())
            return;
        if (archive.IsLoading())
        {
            grid.reset();
            if (present)
            {
                auto loaded = std::make_shared<MicroclimateGrid>();
                SerializeGrid(archive, *loaded);
                if (archive.IsError())
                    return;
                loaded->Fingerprint = Fingerprint(*loaded);
                grid = std::move(loaded);
            }
        }
        else if (present)
        {
            auto copy = std::make_unique<MicroclimateGrid>(*grid);
            SerializeGrid(archive, *copy);
        }
    }
} // namespace Kestrel::Weather
