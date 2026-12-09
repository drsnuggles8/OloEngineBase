#include "OloEnginePCH.h"

#include "Kestrel/Construction/KestrelConstructionGround.h"

#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/ContentPath.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainFrame.h"
#include "OloEngine/Terrain/TerrainGenerator.h"

#include <array>
#include <cmath>
#include <fstream>
#include <mutex>
#include <optional>
#include <span>
#include <utility>

namespace Kestrel::Construction
{
    using namespace OloEngine;

    namespace
    {
        struct FootprintKey
        {
            glm::mat4 Model;
            glm::vec2 Point;
            glm::vec2 Size;
            glm::vec3 TerrainDimensions;

            bool Matches(const FootprintKey& other) const
            {
                return Math::BitwiseEqual(Model, other.Model) && Math::BitwiseEqual(Point, other.Point) &&
                       Math::BitwiseEqual(Size, other.Size) && Math::BitwiseEqual(TerrainDimensions, other.TerrainDimensions);
            }
        };

        struct CachedSample
        {
            FootprintKey Key;
            GroundSample Result;
            GameCommandVerdict Verdict;
        };
    } // namespace

    // Scene copies may share the cache. Every lookup keys it on the current
    // source, and the mutex protects replacement and lazy fingerprinting.
    struct GroundCache
    {
        std::mutex Mutex;
        Ref<TerrainData> Data;
        u64 Revision = 0;
        bool FromRender = false;
        std::optional<u64> Fingerprint;
        std::optional<CachedSample> LastSample;
    };

    std::shared_ptr<GroundCache> CreateGroundCache()
    {
        return std::make_shared<GroundCache>();
    }

    namespace
    {
        using Verdict = GameCommandVerdict;
        constexpr f32 kMinimumUp = 0.9510565f; // 18 degrees.

        std::optional<u64> CpuSourceKey(const TerrainComponent& terrain)
        {
            CanonicalHasher key;
            if (!terrain.m_HeightmapPath.empty())
            {
                const auto path = ResolveContentPath(terrain.m_HeightmapPath);
                std::ifstream input(path, std::ios::binary);
                if (!input)
                    return std::nullopt;
                // This path is for CPU-only parcels. Hash the encoded file to
                // catch replacements while skipping redundant image decoding.
                Hash::XXH64Stream contents;
                std::array<char, 64 * 1024> block;
                while (input)
                {
                    input.read(block.data(), static_cast<std::streamsize>(block.size()));
                    if (const auto count = input.gcount(); count > 0)
                        contents.Update(block.data(), static_cast<sizet>(count));
                }
                if (!input.eof() || input.bad())
                    return std::nullopt;
                key.WriteString(path.generic_string());
                key.WriteU64(contents.Digest());
                return key.Finish();
            }
            key.WriteBool(terrain.m_ProceduralEnabled);
            if (terrain.m_ProceduralEnabled)
            {
                const auto& shape = terrain.m_HeightShaping;
                key.WriteU32(terrain.m_ProceduralResolution);
                key.WriteI32(terrain.m_ProceduralSeed);
                key.WriteU32(terrain.m_ProceduralOctaves);
                key.WriteI32(terrain.m_ProceduralErosionIterations);
                key.WriteU32(shape.TerraceSteps);
                for (f32 value : { terrain.m_ProceduralFrequency, terrain.m_ProceduralLacunarity, terrain.m_ProceduralPersistence, shape.RidgeBlend, shape.WarpStrength,
                                   shape.WarpFrequency, shape.TerraceSharpness, shape.HeightExponent, shape.IslandFalloff,
                                   shape.IslandFalloffRadius })
                    key.WriteF32(value);
            }
            return key.Finish();
        }

        const TerrainData* GetHeightfield(const TerrainComponent& terrain, GroundCache& cache)
        {
            if (terrain.m_StreamingEnabled)
                return nullptr;
            if (const auto& render = terrain.m_TerrainData; render && render->GetResolution() >= 2)
            {
                if (!cache.FromRender || cache.Data.Raw() != render.Raw() || cache.Revision != render->GetHeightRevision())
                {
                    // Read back pending height edits before recording the revision.
                    render->SyncFromGPU();
                    if (!render->HasCurrentCPUHeights())
                        return nullptr;
                    cache.Data = render;
                    cache.Revision = render->GetHeightRevision();
                    cache.FromRender = true;
                    cache.Fingerprint.reset();
                    cache.LastSample.reset();
                }
                return render->HasCurrentCPUHeights() ? cache.Data.Raw() : nullptr;
            }
            const auto key = CpuSourceKey(terrain);
            if (!key)
                return nullptr;
            if (!cache.FromRender && cache.Data && cache.Revision == *key)
                return cache.Data.Raw();

            TArray<f32> scratch;
            std::span<const f32> heights;
            u32 resolution = 0;
            if (!Scene::CpuTerrainHeights(terrain, scratch, heights, resolution) || resolution < 2 ||
                heights.size() != static_cast<sizet>(resolution) * resolution)
                return nullptr;
            // A file replacement during decoding invalidates this lookup.
            if (!terrain.m_HeightmapPath.empty() && CpuSourceKey(terrain) != key)
                return nullptr;
            cache.Data = TerrainData::FromCPUHeights(resolution, std::move(scratch));
            cache.Revision = *key;
            cache.FromRender = false;
            cache.Fingerprint.reset();
            cache.LastSample.reset();
            return cache.Data.Raw();
        }

        std::optional<Entity> FindTerrain(const Scene& scene, const KestrelConstructionComponent& site)
        {
            if (const auto entity = scene.TryGetEntityWithUUID(UUID(site.Parcel)); entity && entity->HasComponent<TerrainComponent>())
                return entity;
            return std::nullopt;
        }

        void HashMapping(CanonicalHasher& hash, const TerrainFrame& frame, TerrainComponent const& terrain)
        {
            for (int column = 0; column < 4; ++column)
            {
                for (int row = 0; row < 4; ++row)
                    hash.WriteF32(frame.Model[column][row]);
            }
            hash.WriteF32(terrain.m_WorldSizeX);
            hash.WriteF32(terrain.m_WorldSizeZ);
            hash.WriteF32(terrain.m_HeightScale);
        }

        u64 HashHeightfield(const TerrainData& data, GroundCache& cache)
        {
            if (!cache.Fingerprint)
            {
                CanonicalHasher hash;
                hash.WriteU32(data.GetResolution());
                for (f32 height : data.GetHeightData())
                    hash.WriteF32(height);
                cache.Fingerprint = hash.Finish();
            }
            return *cache.Fingerprint;
        }
    } // namespace

    namespace
    {
        bool IsBuildableCell(const std::array<f32, 4>& heights, glm::vec2 gradientScale, const glm::mat3& normalMatrix)
        {
            for (f32 sample : heights)
            {
                if (!std::isfinite(sample))
                    return false;
            }
            const auto& [h00, h10, h01, h11] = heights;
            const std::array<f32, 2> slopesX = { (h10 - h00) * gradientScale.x, (h11 - h01) * gradientScale.x };
            const std::array<f32, 2> slopesZ = { (h01 - h00) * gradientScale.y, (h11 - h10) * gradientScale.y };
            // Bilinear height gradients are affine within a cell. Check their
            // four corner values to bound the maximum slope throughout it.
            for (f32 dx : slopesX)
            {
                for (f32 dz : slopesZ)
                {
                    const glm::vec3 normal = normalMatrix * glm::vec3(-dx, 1.0f, -dz);
                    const f32 up = std::abs(glm::normalize(normal).y);
                    if (!std::isfinite(up) || up < kMinimumUp)
                        return false;
                }
            }
            return true;
        }

        Verdict CheckCells(const TerrainData& data, const TerrainFrame& frame, const TerrainComponent& terrain,
                           glm::vec2 point, glm::vec3 size, GroundSample& result)
        {
            const glm::mat4 inverse = glm::inverse(frame.Model);
            if (!Math::IsFinite(inverse))
                return Verdict::Refuse("The construction parcel has an invalid transform.");
            const glm::mat3 normalMatrix = glm::transpose(glm::mat3(inverse));
            const glm::vec2 extent{ terrain.m_WorldSizeX, terrain.m_WorldSizeZ };
            const glm::vec2 half = glm::vec2(size.x, size.z) * 0.5f;
            const glm::vec2 low = point - half;
            const glm::vec2 high = point + half;
            if (glm::any(glm::lessThanEqual(high, low)))
                return Verdict::Refuse("The construction footprint has invalid dimensions.");
            const std::array<glm::vec2, 4> corners{ low, glm::vec2{ low.x, high.y }, glm::vec2{ high.x, low.y }, high };
            glm::vec2 lowUv(1.0f), highUv(0.0f);
            for (const glm::vec2 corner : corners)
            {
                const glm::vec4 local = inverse * glm::vec4(corner.x, 0.0f, corner.y, 1.0f);
                const glm::vec2 uv = glm::vec2(local.x, local.z) / extent;
                if (!Math::IsFinite(uv) || glm::any(glm::lessThan(uv, glm::vec2(0.0f))) || glm::any(glm::greaterThan(uv, glm::vec2(1.0f))))
                    return Verdict::Refuse("The footprint leaves the construction parcel.");
                lowUv = glm::min(lowUv, uv);
                highUv = glm::max(highUv, uv);
            }

            const u32 resolution = data.GetResolution();
            const auto lastCell = glm::ivec2(resolution - 2);
            const auto cellsAcross = static_cast<f32>(resolution - 1);
            const auto first = glm::clamp(glm::ivec2(glm::floor(lowUv * cellsAcross)), glm::ivec2(0), lastCell);
            const auto last = glm::clamp(glm::ivec2(glm::floor(highUv * cellsAcross)), glm::ivec2(0), lastCell);
            const glm::vec2 pitch = extent / cellsAcross;
            const glm::vec2 stepX = glm::vec2(frame.Model[0].x, frame.Model[0].z) * pitch.x;
            const glm::vec2 stepZ = glm::vec2(frame.Model[2].x, frame.Model[2].z) * pitch.y;
            const glm::vec2 worldOrigin{ frame.Model[3].x, frame.Model[3].z };
            const glm::vec2 cellLow = glm::min(glm::vec2(0.0f), stepX) + glm::min(glm::vec2(0.0f), stepZ);
            const glm::vec2 cellHigh = glm::max(glm::vec2(0.0f), stepX) + glm::max(glm::vec2(0.0f), stepZ);
            const glm::vec2 gradientScale = terrain.m_HeightScale / pitch;
            const auto& heights = data.GetHeightData();
            CanonicalHasher signature;
            HashMapping(signature, frame, terrain);
            signature.WriteU32(resolution);
            for (i32 z = first.y; z <= last.y; ++z)
            {
                for (i32 x = first.x; x <= last.x; ++x)
                {
                    // The local bounds test the cell's axes. Finish the overlap
                    // test on the footprint's world axes for rotated parcels.
                    const glm::vec2 cell = worldOrigin + static_cast<f32>(x) * stepX + static_cast<f32>(z) * stepZ;
                    if (glm::any(glm::lessThanEqual(cell + cellHigh, low)) || glm::any(glm::greaterThanEqual(cell + cellLow, high)))
                        continue;
                    const auto i = static_cast<i32>(static_cast<u32>(z) * resolution + static_cast<u32>(x));
                    const auto stride = static_cast<i32>(resolution);
                    const std::array<f32, 4> samples{ heights[i], heights[i + 1], heights[i + stride], heights[i + stride + 1] };
                    if (!IsBuildableCell(samples, gradientScale, normalMatrix))
                        return Verdict::Refuse("The construction footprint is too steep or has invalid ground.");
                    signature.WriteI32(x);
                    signature.WriteI32(z);
                    for (f32 sample : samples)
                        signature.WriteF32(sample);
                }
            }

            const glm::vec4 local = inverse * glm::vec4(point.x, 0.0f, point.y, 1.0f);
            const f32 terrainY = data.GetHeightAt(local.x / extent.x, local.z / extent.y) * terrain.m_HeightScale;
            result.Height = (frame.Model * glm::vec4(local.x, terrainY, local.z, 1.0f)).y;
            result.Signature = signature.Finish();
            if (!std::isfinite(result.Height))
                return Verdict::Refuse("The construction footprint has invalid ground.");
            return Verdict::Accept();
        }
    } // namespace

    GameCommandVerdict SampleParcel(const Scene& scene, const KestrelConstructionComponent& site,
                                    glm::vec2 point, glm::vec3 size, GroundSample& result)
    {
        const auto entity = FindTerrain(scene, site);
        if (!entity)
            return Verdict::Refuse("The construction parcel has no terrain.");
        const auto& terrain = entity->GetComponent<TerrainComponent>();
        const TerrainFrame frame{ scene.ComputeWorldTransform(*entity) };
        if (!Math::IsFinite(frame.Model) || !frame.SupportsVerticalHeight() || !std::isfinite(terrain.m_WorldSizeX) ||
            !std::isfinite(terrain.m_WorldSizeZ) || !std::isfinite(terrain.m_HeightScale) || terrain.m_WorldSizeX <= 0.0f || terrain.m_WorldSizeZ <= 0.0f)
            return Verdict::Refuse("The construction parcel needs a vertical height field with valid dimensions.");

        std::scoped_lock lock(site.Ground->Mutex);
        const TerrainData* data = GetHeightfield(terrain, *site.Ground);
        if (!data || static_cast<sizet>(data->GetHeightData().Num()) != static_cast<sizet>(data->GetResolution()) * data->GetResolution())
            return Verdict::Refuse("The terrain surface is unavailable.");
        const FootprintKey key{ frame.Model, point, { size.x, size.z }, { terrain.m_WorldSizeX, terrain.m_WorldSizeZ, terrain.m_HeightScale } };
        auto& cached = site.Ground->LastSample;
        if (!cached || !cached->Key.Matches(key))
        {
            GroundSample sample;
            auto verdict = CheckCells(*data, frame, terrain, point, size, sample);
            cached = CachedSample{ key, sample, std::move(verdict) };
        }
        result = cached->Result;
        return cached->Verdict;
    }

    void DigestParcel(const Scene& scene, const KestrelConstructionComponent& site, CanonicalHasher& hasher)
    {
        const auto entity = FindTerrain(scene, site);
        hasher.WriteBool(entity.has_value());
        if (!entity)
            return;
        const auto& terrain = entity->GetComponent<TerrainComponent>();
        HashMapping(hasher, TerrainFrame{ scene.ComputeWorldTransform(*entity) }, terrain);
        std::scoped_lock lock(site.Ground->Mutex);
        const TerrainData* data = GetHeightfield(terrain, *site.Ground);
        hasher.WriteBool(data != nullptr);
        if (data)
            hasher.WriteU64(HashHeightfield(*data, *site.Ground));
    }
} // namespace Kestrel::Construction
