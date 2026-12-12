#include "OloEnginePCH.h"

#include "Kestrel/Construction/KestrelConstructionGround.h"

#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/ContentPath.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/TerrainFrame.h"
#include "OloEngine/Terrain/TerrainHeightSampling.h"

#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <mutex>
#include <numbers>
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

    // Scene copies may share these decoded inputs. The pinned fingerprint belongs
    // to the world, and the cache follows the current authored terrain source.
    struct GroundCache
    {
        std::mutex Mutex;
        TArray<f32> Heights;
        u64 SourceKey = 0;
        u64 HeightFingerprint = 0;
        u32 Resolution = 0;
        std::optional<CachedSample> LastSample;
        std::chrono::steady_clock::time_point NextPreviewCheck{};
        bool PreviewSourceAvailable = false;
    };

    std::shared_ptr<GroundCache> CreateGroundCache()
    {
        return std::make_shared<GroundCache>();
    }

    namespace
    {
        using Verdict = GameCommandVerdict;
        constexpr f32 kMinimumUp = 0.9510565f; // 18 degrees.

        bool NeedsBakedTerrain(const TerrainComponent& terrain)
        {
            if (!terrain.m_HeightmapPath.empty() || !terrain.m_ProceduralEnabled)
                return false;
            const auto& shape = terrain.m_HeightShaping;
            const bool usesExponent = !Math::BitwiseEqual(shape.HeightExponent, 1.0f) && shape.HeightExponent > 1e-4f;
            return usesExponent || shape.IslandFalloff > 1e-6f || terrain.m_ProceduralErosionIterations > 0;
        }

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

        bool ReadHeightfield(const TerrainComponent& terrain, GroundCache& cache)
        {
            if (terrain.m_StreamingEnabled)
                return false;
            const auto key = CpuSourceKey(terrain);
            if (!key)
                return false;
            if (cache.Resolution && cache.SourceKey == *key)
                return true;

            TArray<f32> scratch;
            std::span<const f32> heights;
            u32 resolution = 0;
            if (!Scene::CpuTerrainHeights(terrain, scratch, heights, resolution, Scene::TerrainHeightSource::Authored) || resolution < 2 ||
                heights.size() != static_cast<sizet>(resolution) * resolution)
                return false;
            // A file replacement during decoding invalidates this lookup.
            if (!terrain.m_HeightmapPath.empty() && CpuSourceKey(terrain) != key)
                return false;
            CanonicalHasher hash;
            hash.WriteU32(resolution);
            for (const f32 height : heights)
            {
                if (!std::isfinite(height))
                    return false;
                hash.WriteF32(height);
            }
            cache.Heights = std::move(scratch);
            cache.SourceKey = *key;
            cache.HeightFingerprint = hash.Finish();
            cache.Resolution = resolution;
            cache.LastSample.reset();
            return true;
        }

        bool ReadForPlacement(const TerrainComponent& terrain, GroundCache& cache, TerrainRead read)
        {
            if (read == TerrainRead::VerifySource)
                return ReadHeightfield(terrain, cache);
            const auto now = std::chrono::steady_clock::now();
            if (now >= cache.NextPreviewCheck)
            {
                cache.PreviewSourceAvailable = ReadHeightfield(terrain, cache);
                cache.NextPreviewCheck = now + std::chrono::milliseconds(250);
            }
            return cache.PreviewSourceAvailable;
        }

        std::optional<Entity> FindTerrain(const Scene& scene, const KestrelConstructionComponent& site)
        {
            if (const auto entity = scene.TryGetEntityWithUUID(UUID(site.Parcel)); entity && entity->HasComponent<TerrainComponent>())
                return entity;
            return std::nullopt;
        }

        struct SinCos
        {
            f64 Sin;
            f64 Cos;
        };

        SinCos AuthoredSinCos(f64 angle)
        {
            // IEEE remainder reduces the angle to one turn. Reducing again to
            // [-pi/4, pi/4] keeps both series below f32 rounding error.
            constexpr f64 halfPi = std::numbers::pi_v<f64> / 2.0;
            const f64 wrapped = std::remainder(angle, 4.0 * halfPi);
            const auto quadrant = static_cast<i32>(std::floor(wrapped / halfPi + 0.5));
            const f64 x = wrapped - static_cast<f64>(quadrant) * halfPi;
            const f64 x2 = x * x;
            const f64 sin = x * (1.0 + x2 * (-1.0 / 6.0 + x2 * (1.0 / 120.0 + x2 * (-1.0 / 5040.0 + x2 * (1.0 / 362880.0 - x2 / 39916800.0)))));
            const f64 cos = 1.0 + x2 * (-1.0 / 2.0 + x2 * (1.0 / 24.0 + x2 * (-1.0 / 720.0 + x2 * (1.0 / 40320.0 - x2 / 3628800.0))));
            switch ((quadrant + 4) % 4)
            {
                case 1:
                    return { cos, -sin };
                case 2:
                    return { -sin, -cos };
                case 3:
                    return { -cos, sin };
                default:
                    return { sin, cos };
            }
        }

        std::optional<TerrainFrame> AuthoredFrame(const Scene& scene, Entity entity, const KestrelConstructionComponent& site,
                                                  ParcelRootPosition* rootAtStart = nullptr)
        {
            TerrainFrame frame;
            // The authored Euler vector survives YAML and checkpoint loads. An
            // editor gizmo's cached quaternion can round-trip to different bits.
            const auto hopLimit = scene.GetAllEntitiesWith<TransformComponent>().size();
            for (sizet hop = 0; entity && hop < hopLimit; ++hop)
            {
                Entity parent = entity.GetParent();
                if (parent && !parent.HasComponent<TransformComponent>())
                    parent = {};
                if (parent && entity.HasComponent<BoneAttachmentComponent>() && entity.GetComponent<BoneAttachmentComponent>().m_Enabled)
                    return std::nullopt;
                const auto& transform = entity.GetComponent<TransformComponent>();
                const glm::vec3 euler = transform.GetRotationEuler();
                if (!Math::IsFinite(euler))
                    return std::nullopt;
                const auto [sx, cx] = AuthoredSinCos(0.5 * euler.x);
                const auto [sy, cy] = AuthoredSinCos(0.5 * euler.y);
                const auto [sz, cz] = AuthoredSinCos(0.5 * euler.z);
                const glm::quat rotation(static_cast<f32>(cx * cy * cz + sx * sy * sz),
                                         static_cast<f32>(sx * cy * cz - cx * sy * sz),
                                         static_cast<f32>(cx * sy * cz + sx * cy * sz),
                                         static_cast<f32>(cx * cy * sz - sx * sy * cz));
                glm::vec3 translation = transform.Translation;
                if (!parent)
                {
                    // Track the same f32 shifts as the renderer. When the live
                    // translation matches, use the original authored precision.
                    const bool unchanged = site.TerrainFingerprint && Math::BitwiseEqual(translation, site.TerrainRoot.Rebased);
                    translation = unchanged ? site.TerrainRoot.Authored : scene.RebasedToAbsolute(translation);
                    if (rootAtStart)
                        *rootAtStart = { translation, transform.Translation };
                }
                const auto local = glm::translate(glm::mat4(1.0f), translation) * glm::mat4_cast(rotation);
                frame.Model = glm::scale(local, transform.Scale) * frame.Model;
                entity = parent;
            }
            if (entity) // cyclic hierarchy
                return std::nullopt;
            return frame;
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

        bool ValidMapping(const TerrainFrame& frame, const TerrainComponent& terrain)
        {
            const glm::dvec3 up(frame.Model[1]);
            constexpr f64 tolerance = 1.0e-6;
            return Math::IsFinite(frame.Model) && std::abs(up.y) > 0.0 &&
                   up.x * up.x + up.z * up.z <= tolerance * tolerance * up.y * up.y &&
                   std::isfinite(terrain.m_WorldSizeX) && std::isfinite(terrain.m_WorldSizeZ) &&
                   std::isfinite(terrain.m_HeightScale) && terrain.m_WorldSizeX > 0.0f && terrain.m_WorldSizeZ > 0.0f;
        }

        u64 TerrainFingerprint(const TerrainFrame& frame, const TerrainComponent& terrain, const GroundCache& cache)
        {
            CanonicalHasher hash;
            HashMapping(hash, frame, terrain);
            hash.WriteU64(cache.HeightFingerprint);
            return hash.Finish();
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
                    const glm::dvec3 normal(normalMatrix * glm::vec3(-dx, 1.0f, -dz));
                    const f64 squaredLength = glm::dot(normal, normal);
                    if (!std::isfinite(squaredLength) || squaredLength <= 0.0 ||
                        normal.y * normal.y < static_cast<f64>(kMinimumUp) * kMinimumUp * squaredLength)
                        return false;
                }
            }
            return true;
        }

        Verdict CheckCells(const GroundCache& data, const TerrainFrame& frame, const TerrainComponent& terrain,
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

            const u32 resolution = data.Resolution;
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
            const auto& heights = data.Heights;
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
            const f32 terrainY = SampleTerrainHeight({ heights.GetData(), static_cast<sizet>(heights.Num()) }, resolution,
                                                     local.x / extent.x, local.z / extent.y) *
                                 terrain.m_HeightScale;
            result.Height = (frame.Model * glm::vec4(local.x, terrainY, local.z, 1.0f)).y;
            result.Signature = signature.Finish();
            if (!std::isfinite(result.Height))
                return Verdict::Refuse("The construction footprint has invalid ground.");
            return Verdict::Accept();
        }
    } // namespace

    GameCommandVerdict SampleParcel(const Scene& scene, const KestrelConstructionComponent& site,
                                    glm::vec2 point, glm::vec3 size, GroundSample& result, TerrainRead read)
    {
        const auto entity = FindTerrain(scene, site);
        if (!entity)
            return Verdict::Refuse("The construction parcel has no terrain.");
        const auto& terrain = entity->GetComponent<TerrainComponent>();
        const auto frame = AuthoredFrame(scene, *entity, site);
        if (!frame || !ValidMapping(*frame, terrain))
            return Verdict::Refuse("The construction parcel needs a vertical height field with valid dimensions.");
        if (NeedsBakedTerrain(terrain))
            return Verdict::Refuse("Bake the procedural construction terrain to a heightmap before placing buildings.");

        auto& ground = *site.Ground;
        std::scoped_lock lock(ground.Mutex);
        if (!ReadForPlacement(terrain, ground, read))
            return Verdict::Refuse("The terrain surface is unavailable.");
        if (!site.TerrainFingerprint || *site.TerrainFingerprint != TerrainFingerprint(*frame, terrain, ground))
            return Verdict::Refuse("The construction terrain differs from the terrain pinned when this world started.");
        const FootprintKey key{ frame->Model, point, { size.x, size.z }, { terrain.m_WorldSizeX, terrain.m_WorldSizeZ, terrain.m_HeightScale } };
        auto& cached = ground.LastSample;
        if (!cached || !cached->Key.Matches(key))
        {
            GroundSample sample;
            auto verdict = CheckCells(ground, *frame, terrain, point, size, sample);
            cached = CachedSample{ key, sample, std::move(verdict) };
        }
        result = cached->Result;
        return cached->Verdict;
    }

    u64 ReadHeightFingerprint(const Scene& scene, const KestrelConstructionComponent& site)
    {
        const auto entity = FindTerrain(scene, site);
        if (!site.Ground || !entity)
            return 0;
        const auto& terrain = entity->GetComponent<TerrainComponent>();
        std::scoped_lock lock(site.Ground->Mutex);
        if (NeedsBakedTerrain(terrain) || !ReadForPlacement(terrain, *site.Ground, TerrainRead::Preview))
            return 0;
        return site.Ground->HeightFingerprint;
    }

    bool ReadParcelGradients(const Scene& scene, const KestrelConstructionComponent& site, TArray<f32>& percent, u32& cells,
                             std::string& reason)
    {
        cells = 0;
        percent.Reset();
        const auto entity = FindTerrain(scene, site);
        if (!entity)
        {
            reason = "The construction parcel has no terrain.";
            return false;
        }
        const auto& terrain = entity->GetComponent<TerrainComponent>();
        const auto frame = AuthoredFrame(scene, *entity, site);
        if (NeedsBakedTerrain(terrain) || !frame || !ValidMapping(*frame, terrain))
        {
            reason = "The parcel terrain has no usable height field.";
            return false;
        }
        // Gradients are measured in the world, as placement measures them: the local
        // surface normal through the frame's normal matrix, so a scaled or rotated
        // terrain reports its world slope.
        const glm::mat4 inverse = glm::inverse(frame->Model);
        if (!Math::IsFinite(inverse))
        {
            reason = "The construction parcel has an invalid transform.";
            return false;
        }
        const glm::mat3 normalMatrix = glm::transpose(glm::mat3(inverse));
        // Finite, so the overlay bands it as steeper than any grade rather than as no data.
        constexpr f32 kVerticalGradientPercent = 1.0e6f;
        if (!site.Ground)
        {
            reason = "The construction site has not read its ground yet.";
            return false;
        }
        auto& ground = *site.Ground;
        std::scoped_lock lock(ground.Mutex);
        if (!ReadForPlacement(terrain, ground, TerrainRead::Preview))
        {
            reason = "The terrain surface is unavailable.";
            return false;
        }
        const u32 resolution = ground.Resolution;
        cells = resolution - 1;
        const auto across = static_cast<f32>(cells);
        // Metres of height per unit of the normalised field, over metres per cell.
        const f32 riseX = terrain.m_HeightScale / (terrain.m_WorldSizeX / across);
        const f32 riseZ = terrain.m_HeightScale / (terrain.m_WorldSizeZ / across);
        const auto& heights = ground.Heights;
        percent.SetNumUninitialized(static_cast<i32>(cells * cells));
        for (u32 z = 0; z < cells; ++z)
        {
            for (u32 x = 0; x < cells; ++x)
            {
                const auto i = static_cast<i32>(z * resolution + x);
                const auto stride = static_cast<i32>(resolution);
                // The cell's mean slope along each axis, from its four corners.
                const f32 dx = 0.5f * ((heights[i + 1] - heights[i]) + (heights[i + stride + 1] - heights[i + stride])) * riseX;
                const f32 dz = 0.5f * ((heights[i + stride] - heights[i]) + (heights[i + stride + 1] - heights[i + 1])) * riseZ;
                // Normalised first, so a large uniform scale leaves a flat cell flat.
                const glm::vec3 mapped = normalMatrix * glm::vec3(-dx, 1.0f, -dz);
                const f32 mappedLength = glm::length(mapped);
                const glm::vec3 normal = mappedLength > 0.0f && std::isfinite(mappedLength) ? mapped / mappedLength : glm::vec3(0.0f);
                const f32 horizontal = std::sqrt(normal.x * normal.x + normal.z * normal.z);
                // A normal at or past horizontal is a vertical or overhanging cell: steeper than any band.
                percent[static_cast<i32>(z * cells + x)] =
                    normal.y > 1e-6f ? 100.0f * horizontal / normal.y : kVerticalGradientPercent;
            }
        }
        return true;
    }

    void InitializeParcel(const Scene& scene, KestrelConstructionComponent& site)
    {
        site.GroundInitialized = true;
        const auto entity = FindTerrain(scene, site);
        if (!entity)
            return;
        const auto& terrain = entity->GetComponent<TerrainComponent>();
        const auto frame = AuthoredFrame(scene, *entity, site, &site.TerrainRoot);
        std::scoped_lock lock(site.Ground->Mutex);
        if (frame && ValidMapping(*frame, terrain) && !NeedsBakedTerrain(terrain) && ReadHeightfield(terrain, *site.Ground))
            site.TerrainFingerprint = TerrainFingerprint(*frame, terrain, *site.Ground);
    }
} // namespace Kestrel::Construction
