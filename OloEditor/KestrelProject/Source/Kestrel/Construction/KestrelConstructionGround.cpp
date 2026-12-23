#include "OloEnginePCH.h"

#include "Kestrel/Construction/KestrelConstructionGround.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Construction/KestrelConstructionShape.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/ContentPath.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/TerrainFrame.h"
#include "OloEngine/Terrain/CorridorMask.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <limits>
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
        // Everything a footprint sample depends on besides the decoded heights,
        // compared exactly: a cached answer is reused only for the same question.
        struct SampleKey
        {
            glm::mat4 Model{ 1.0f };
            glm::vec3 TerrainDimensions{ 0.0f };
            TArray<glm::vec2> Points;
            f32 HalfWidth = 0.0f;
            glm::vec2 Anchor{ 0.0f };
            bool CheckSlope = false;
            u64 Overlay = 0;

            bool Matches(const SampleKey& other) const
            {
                if (Points.Num() != other.Points.Num())
                    return false;
                for (i32 i = 0; i < Points.Num(); ++i)
                {
                    if (!Math::BitwiseEqual(Points[i], other.Points[i]))
                        return false;
                }
                return Math::BitwiseEqual(Model, other.Model) && Math::BitwiseEqual(TerrainDimensions, other.TerrainDimensions) &&
                       Math::BitwiseEqual(HalfWidth, other.HalfWidth) && Math::BitwiseEqual(Anchor, other.Anchor) &&
                       CheckSlope == other.CheckSlope && Overlay == other.Overlay;
            }
        };

        struct CachedSample
        {
            SampleKey Key;
            GroundSample Result;
            GameCommandVerdict Verdict;
        };
    } // namespace

    // The present records with a terrain or forest delta, and a hash of those
    // deltas: rebuilt only when the site's effects change (its EffectStamp, which
    // is never repeated, or the storage the records live in), not on every query,
    // because the build preview quotes every frame.
    struct EffectSet
    {
        u64 Stamp = ~0ull;
        const Record* Storage = nullptr;
        i32 Count = -1;
        TArray<const Record*> Grades;
        TArray<const Record*> Clears;
        u64 Key = 0;
    };

    // Scene copies may share these decoded inputs. The pinned fingerprint belongs
    // to the world, and the cache follows the current authored terrain source.
    struct GroundCache
    {
        EffectSet Effects;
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

        // The grade and clear effects of the site's present records: what the
        // ground is, besides the authored heights. The excluded record (one being
        // modified, undone or redone) is left out of the ground it is checked on.
        struct Overlay
        {
            const EffectSet* Set = nullptr;
            u64 Exclude = 0;
            u64 Key = 0;
        };

        // The site's effects, from the cache when the records have not changed.
        // Called with the cache's mutex held (WithParcel).
        Overlay MakeOverlay(const KestrelConstructionComponent& site, GroundCache& ground, u64 exclude)
        {
            EffectSet& set = ground.Effects;
            if (set.Stamp != site.EffectStamp || set.Storage != site.Records.GetData() || set.Count != site.Records.Num())
            {
                set.Grades.Reset();
                set.Clears.Reset();
                set.Stamp = site.EffectStamp;
                set.Storage = site.Records.GetData();
                set.Count = site.Records.Num();
                CanonicalHasher key;
                for (const Record& record : site.Records)
                {
                    if (!record.Present)
                        continue;
                    if (!record.Terrain.IsEmpty())
                    {
                        set.Grades.Add(&record);
                        key.WriteU64(record.Id);
                        key.WriteU32(record.Terrain.X0);
                        key.WriteU32(record.Terrain.Z0);
                        key.WriteU32(record.Terrain.Width);
                        key.WriteU32(record.Terrain.Depth);
                        for (const f32 offset : record.Terrain.Offsets)
                            key.WriteF32(offset);
                    }
                    if (!record.Forest.Samples.IsEmpty())
                    {
                        set.Clears.Add(&record);
                        key.WriteU64(record.Id);
                        for (const u32 sample : record.Forest.Samples)
                            key.WriteU32(sample);
                    }
                }
                set.Key = key.Finish();
            }
            CanonicalHasher key;
            key.WriteU64(set.Key);
            key.WriteU64(exclude);
            return { &set, exclude, key.Finish() };
        }

        // The authored height plus the present grades' offsets at a sample, in the
        // field's normalised units. `grade` receives the record whose nonzero
        // offset applies there, if any.
        f32 GroundAt(const GroundCache& cache, const Overlay& overlay, u32 x, u32 z, u64* grade = nullptr)
        {
            f32 height = cache.Heights[static_cast<i32>(z * cache.Resolution + x)];
            for (const Record* record : overlay.Set->Grades)
            {
                if (record->Id == overlay.Exclude)
                    continue;
                const TerrainDelta& delta = record->Terrain;
                if (x < delta.X0 || z < delta.Z0 || x - delta.X0 >= delta.Width || z - delta.Z0 >= delta.Depth)
                    continue;
                const f32 offset = delta.Offsets[static_cast<i32>((z - delta.Z0) * delta.Width + (x - delta.X0))];
                if (offset > 0.0f || offset < 0.0f)
                {
                    height += offset;
                    if (grade)
                        *grade = record->Id;
                }
            }
            return height;
        }

        bool Clears(const Record& clear, u32 sample)
        {
            const auto& samples = clear.Forest.Samples;
            return std::binary_search(samples.begin(), samples.end(), sample);
        }

        // The parcel's frame and height field, read and checked against the
        // pinned terrain; valid while the cache lock is held.
        struct Parcel
        {
            const TerrainComponent* Terrain = nullptr;
            const GroundCache* Cache = nullptr;
            TerrainFrame Frame;
            glm::mat4 Inverse{ 1.0f };
            u32 Resolution = 0;
            glm::vec2 Extent{ 0.0f };
            glm::vec2 Pitch{ 0.0f };
            glm::vec2 StepX{ 0.0f };
            glm::vec2 StepZ{ 0.0f };
            glm::vec2 Origin{ 0.0f };
            glm::vec2 CellLow{ 0.0f };
            glm::vec2 CellHigh{ 0.0f };

            [[nodiscard]] u32 Index(u32 x, u32 z) const
            {
                return z * Resolution + x;
            }

            [[nodiscard]] glm::vec2 SampleAt(u32 x, u32 z) const
            {
                return Origin + static_cast<f32>(x) * StepX + static_cast<f32>(z) * StepZ;
            }

            [[nodiscard]] glm::vec2 LocalUv(glm::vec2 world) const
            {
                const glm::vec4 local = Inverse * glm::vec4(world.x, 0.0f, world.y, 1.0f);
                return glm::vec2(local.x, local.z) / Extent;
            }

            [[nodiscard]] std::optional<glm::vec2> Uv(glm::vec2 world) const
            {
                const glm::vec2 uv = LocalUv(world);
                if (!Math::IsFinite(uv) || glm::any(glm::lessThan(uv, glm::vec2(0.0f))) || glm::any(glm::greaterThan(uv, glm::vec2(1.0f))))
                    return std::nullopt;
                return uv;
            }

            // How far, in UV, a world disc of `radius` reaches along each local
            // axis: the radius times the length of that axis's horizontal row of
            // the inverse map.
            [[nodiscard]] glm::vec2 UvReach(f32 radius) const
            {
                const f32 alongX = glm::length(glm::vec2(Inverse[0][0], Inverse[2][0]));
                const f32 alongZ = glm::length(glm::vec2(Inverse[0][2], Inverse[2][2]));
                return glm::vec2(radius * alongX, radius * alongZ) / Extent;
            }

            // The parallelogram around `center` spanned by half of each step
            // (`scale` 0.5, a sample's nearest-sample region) or a cell from its
            // first corner (`center` the corner, `scale` 1, `fromCorner`),
            // counter-clockwise.
            void Quad(Footprint& quad, glm::vec2 origin, f32 scale, bool fromCorner) const
            {
                const glm::vec2 x = StepX * scale;
                const glm::vec2 z = StepZ * scale;
                const glm::vec2 base = fromCorner ? origin : origin - 0.5f * (x + z);
                std::array<glm::vec2, 4> corners{ base, base + x, base + x + z, base + z };
                if (x.x * z.y - x.y * z.x < 0.0f)
                    std::swap(corners[1], corners[3]);
                quad.Points.SetNum(4);
                for (i32 i = 0; i < 4; ++i)
                    quad.Points[i] = corners[static_cast<sizet>(i)];
            }

            [[nodiscard]] f32 Height(const Overlay& overlay, u32 x, u32 z, u64* grade = nullptr) const
            {
                return GroundAt(*Cache, overlay, x, z, grade);
            }

            // World height of a world X/Z point on the ground, bilinear over the
            // four samples around it, as SampleTerrainHeight interpolates.
            [[nodiscard]] f32 WorldHeight(const Overlay& overlay, glm::vec2 point) const
            {
                const glm::vec4 local = Inverse * glm::vec4(point.x, 0.0f, point.y, 1.0f);
                const f32 u = local.x / Extent.x;
                const f32 v = local.z / Extent.y;
                if (!std::isfinite(u) || !std::isfinite(v))
                    return std::numeric_limits<f32>::quiet_NaN();
                const f32 fx = std::clamp(u, 0.0f, 1.0f) * static_cast<f32>(Resolution - 1);
                const f32 fz = std::clamp(v, 0.0f, 1.0f) * static_cast<f32>(Resolution - 1);
                const auto x0 = static_cast<u32>(fx);
                const auto z0 = static_cast<u32>(fz);
                const u32 x1 = std::min(x0 + 1, Resolution - 1);
                const u32 z1 = std::min(z0 + 1, Resolution - 1);
                const f32 fracX = fx - static_cast<f32>(x0);
                const f32 fracZ = fz - static_cast<f32>(z0);
                const f32 h00 = Height(overlay, x0, z0);
                const f32 h10 = Height(overlay, x1, z0);
                const f32 h01 = Height(overlay, x0, z1);
                const f32 h11 = Height(overlay, x1, z1);
                const f32 h0 = h00 + fracX * (h10 - h00);
                const f32 h1 = h01 + fracX * (h11 - h01);
                const f32 terrainY = (h0 + fracZ * (h1 - h0)) * Terrain->m_HeightScale;
                return (Frame.Model * glm::vec4(local.x, terrainY, local.z, 1.0f)).y;
            }

            // The world height of a sample at the field's normalised height `h`.
            [[nodiscard]] f64 SampleWorldHeight(u32 x, u32 z, f64 h) const
            {
                const glm::dvec4 local(static_cast<f64>(x) * Pitch.x, h * Terrain->m_HeightScale, static_cast<f64>(z) * Pitch.y, 1.0);
                return (glm::dmat4(Frame.Model) * local).y;
            }
        };

        template<typename Fn>
        Verdict WithParcel(const Scene& scene, const KestrelConstructionComponent& site, TerrainRead read, Fn&& fn)
        {
            const auto entity = FindTerrain(scene, site);
            if (!entity)
                return Verdict::Refuse("The construction parcel has no terrain.");
            const auto& terrain = entity->GetComponent<TerrainComponent>();
            const auto frame = AuthoredFrame(scene, *entity, site);
            if (!frame || !ValidMapping(*frame, terrain))
                return Verdict::Refuse("The construction parcel needs a vertical height field with valid dimensions.");
            if (NeedsBakedTerrain(terrain))
                return Verdict::Refuse("Bake the procedural construction terrain to a heightmap before construction.");
            if (!site.Ground)
                return Verdict::Refuse("The construction site has not read its ground yet.");

            auto& ground = *site.Ground;
            std::scoped_lock lock(ground.Mutex);
            if (!ReadForPlacement(terrain, ground, read))
                return Verdict::Refuse("The terrain surface is unavailable.");
            if (!site.TerrainFingerprint || *site.TerrainFingerprint != TerrainFingerprint(*frame, terrain, ground))
                return Verdict::Refuse("The construction terrain differs from the terrain pinned when this world started.");

            Parcel parcel;
            parcel.Terrain = &terrain;
            parcel.Cache = &ground;
            parcel.Frame = *frame;
            parcel.Inverse = glm::inverse(frame->Model);
            if (!Math::IsFinite(parcel.Inverse))
                return Verdict::Refuse("The construction parcel has an invalid transform.");
            parcel.Resolution = ground.Resolution;
            parcel.Extent = { terrain.m_WorldSizeX, terrain.m_WorldSizeZ };
            const auto cellsAcross = static_cast<f32>(parcel.Resolution - 1);
            parcel.Pitch = parcel.Extent / cellsAcross;
            parcel.StepX = glm::vec2(frame->Model[0].x, frame->Model[0].z) * parcel.Pitch.x;
            parcel.StepZ = glm::vec2(frame->Model[2].x, frame->Model[2].z) * parcel.Pitch.y;
            parcel.Origin = { frame->Model[3].x, frame->Model[3].z };
            parcel.CellLow = glm::min(glm::vec2(0.0f), parcel.StepX) + glm::min(glm::vec2(0.0f), parcel.StepZ);
            parcel.CellHigh = glm::max(glm::vec2(0.0f), parcel.StepX) + glm::max(glm::vec2(0.0f), parcel.StepZ);
            return fn(parcel, ground);
        }

        // Whether f32 rounding collapsed a quad: a zero-length edge or no area.
        bool IsDegenerate(const Footprint& quad)
        {
            const glm::dvec2 a(quad.Points[0]), b(quad.Points[1]), d(quad.Points[3]);
            const glm::dvec2 ab = b - a;
            const glm::dvec2 ad = d - a;
            return !(ab.x * ad.y - ab.y * ad.x > 0.0) || !(glm::dot(ab, ab) > 0.0) || !(glm::dot(ad, ad) > 0.0);
        }

        // The cells whose world bounds may meet the footprint, after checking that
        // the footprint stays on the parcel.
        Verdict CellRange(const Parcel& parcel, const Footprint& footprint, glm::ivec2& first, glm::ivec2& last)
        {
            // A corridor is its points' discs and the hull between them, so its
            // parcel-space bounds are the bounds of those discs.
            glm::vec2 lowUv(1.0f), highUv(0.0f);
            const glm::vec2 reach = parcel.UvReach(footprint.HalfWidth);
            for (const glm::vec2 point : footprint.Points)
            {
                const glm::vec2 uv = parcel.LocalUv(point);
                const glm::vec2 low = uv - reach;
                const glm::vec2 high = uv + reach;
                if (!Math::IsFinite(low) || !Math::IsFinite(high) || glm::any(glm::lessThan(low, glm::vec2(0.0f))) ||
                    glm::any(glm::greaterThan(high, glm::vec2(1.0f))))
                    return Verdict::Refuse("The footprint leaves the construction parcel.");
                lowUv = glm::min(lowUv, low);
                highUv = glm::max(highUv, high);
            }
            const auto lastCell = glm::ivec2(static_cast<i32>(parcel.Resolution) - 2);
            const auto cellsAcross = static_cast<f32>(parcel.Resolution - 1);
            first = glm::clamp(glm::ivec2(glm::floor(lowUv * cellsAcross)), glm::ivec2(0), lastCell);
            last = glm::clamp(glm::ivec2(glm::floor(highUv * cellsAcross)), glm::ivec2(0), lastCell);
            return Verdict::Accept();
        }

        // Calls fn(x, z) for each cell whose world bounds overlap the footprint,
        // row by row.
        template<typename Fn>
        Verdict ForEachCoveredCell(const Parcel& parcel, const Footprint& footprint, Fn&& fn)
        {
            glm::ivec2 first{ 0 }, last{ 0 };
            if (const auto verdict = CellRange(parcel, footprint, first, last); !verdict.Accepted)
                return verdict;
            glm::vec2 footprintLow{ 0.0f }, footprintHigh{ 0.0f };
            Shape::Bounds(footprint, footprintLow, footprintHigh);
            Footprint quad;
            for (i32 z = first.y; z <= last.y; ++z)
            {
                for (i32 x = first.x; x <= last.x; ++x)
                {
                    const glm::vec2 cell = parcel.SampleAt(static_cast<u32>(x), static_cast<u32>(z));
                    if (glm::any(glm::lessThanEqual(cell + parcel.CellHigh, footprintLow)) ||
                        glm::any(glm::greaterThanEqual(cell + parcel.CellLow, footprintHigh)))
                        continue;
                    parcel.Quad(quad, cell, 1.0f, true);
                    // Far from the origin, f32 can collapse a cell's edge. A cell
                    // whose bounds meet the footprint and whose quad is degenerate
                    // counts as covered: skipping it would skip its slope check.
                    if (!IsDegenerate(quad) && !Shape::Overlaps(footprint, quad))
                        continue;
                    if (const auto verdict = fn(static_cast<u32>(x), static_cast<u32>(z)); !verdict.Accepted)
                        return verdict;
                }
            }
            return Verdict::Accept();
        }

        // Calls fn(x, z) for each sample strictly inside the footprint, row by row.
        template<typename Fn>
        Verdict ForEachInsideSample(const Parcel& parcel, const Footprint& footprint, Fn&& fn)
        {
            glm::ivec2 first{ 0 }, last{ 0 };
            if (const auto verdict = CellRange(parcel, footprint, first, last); !verdict.Accepted)
                return verdict;
            for (i32 z = first.y; z <= last.y + 1; ++z)
            {
                for (i32 x = first.x; x <= last.x + 1; ++x)
                {
                    if (Shape::Contains(footprint, parcel.SampleAt(static_cast<u32>(x), static_cast<u32>(z))))
                        fn(static_cast<u32>(x), static_cast<u32>(z));
                }
            }
            return Verdict::Accept();
        }

        void AddUnique(TArray<u64>& ids, u64 id)
        {
            const auto it = std::lower_bound(ids.begin(), ids.end(), id);
            if (it == ids.end() || *it != id)
                ids.Insert(id, static_cast<i32>(it - ids.begin()));
        }

        Verdict CheckFootprint(const Parcel& parcel, const Overlay& overlay, const FootprintQuery& query, GroundSample& result)
        {
            const glm::mat3 normalMatrix = glm::transpose(glm::mat3(parcel.Inverse));
            const glm::vec2 gradientScale = parcel.Terrain->m_HeightScale / parcel.Pitch;
            CanonicalHasher signature;
            HashMapping(signature, parcel.Frame, *parcel.Terrain);
            signature.WriteU32(parcel.Resolution);
            const auto verdict = ForEachCoveredCell(parcel, *query.Shape, [&](u32 x, u32 z)
                                                    {
                const std::array<glm::uvec2, 4> corners{ glm::uvec2{ x, z }, glm::uvec2{ x + 1, z }, glm::uvec2{ x, z + 1 }, glm::uvec2{ x + 1, z + 1 } };
                std::array<f32, 4> samples{};
                for (sizet i = 0; i < corners.size(); ++i)
                {
                    u64 grade = 0;
                    samples[i] = parcel.Height(overlay, corners[i].x, corners[i].y, &grade);
                    if (grade)
                        AddUnique(result.Grades, grade);
                }
                for (f32 sample : samples)
                {
                    if (!std::isfinite(sample))
                        return Verdict::Refuse("The construction footprint has invalid ground.");
                }
                if (query.CheckSlope && !IsBuildableCell(samples, gradientScale, normalMatrix))
                    return Verdict::Refuse("The construction footprint is too steep or has invalid ground.");
                signature.WriteU32(x);
                signature.WriteU32(z);
                for (f32 sample : samples)
                    signature.WriteF32(sample);
                return Verdict::Accept(); });
            if (!verdict.Accepted)
                return verdict;
            // The forest a footprint stands in: the samples whose nearest-sample
            // region it overlaps, as a forest query reads the nearest sample.
            if (!overlay.Set->Clears.IsEmpty())
            {
                glm::ivec2 first{ 0 }, last{ 0 };
                if (const auto range = CellRange(parcel, *query.Shape, first, last); !range.Accepted)
                    return range;
                Footprint region;
                for (i32 z = first.y; z <= last.y + 1; ++z)
                {
                    for (i32 x = first.x; x <= last.x + 1; ++x)
                    {
                        parcel.Quad(region, parcel.SampleAt(static_cast<u32>(x), static_cast<u32>(z)), 0.5f, false);
                        if (!Shape::Overlaps(*query.Shape, region))
                            continue;
                        const u32 index = parcel.Index(static_cast<u32>(x), static_cast<u32>(z));
                        for (const Record* clear : overlay.Set->Clears)
                        {
                            if (clear->Id != overlay.Exclude && Clears(*clear, index))
                                AddUnique(result.Clears, clear->Id);
                        }
                    }
                }
            }
            if (!parcel.Uv(query.Anchor))
                return Verdict::Refuse("The footprint leaves the construction parcel.");
            result.Height = parcel.WorldHeight(overlay, query.Anchor);
            result.Signature = signature.Finish();
            if (!std::isfinite(result.Height))
                return Verdict::Refuse("The construction footprint has invalid ground.");
            return Verdict::Accept();
        }
    } // namespace

    GameCommandVerdict SampleFootprint(const Scene& scene, const KestrelConstructionComponent& site, const FootprintQuery& query,
                                       GroundSample& result, TerrainRead read)
    {
        result = {};
        if (!query.Shape || query.Shape->Points.IsEmpty())
            return Verdict::Refuse("The construction footprint has invalid dimensions.");
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache& ground)
                          {
            const Overlay overlay = MakeOverlay(site, ground, query.Exclude);
            SampleKey key;
            key.Model = parcel.Frame.Model;
            key.TerrainDimensions = { parcel.Terrain->m_WorldSizeX, parcel.Terrain->m_WorldSizeZ, parcel.Terrain->m_HeightScale };
            key.Points = query.Shape->Points;
            key.HalfWidth = query.Shape->HalfWidth;
            key.Anchor = query.Anchor;
            key.CheckSlope = query.CheckSlope;
            key.Overlay = overlay.Key;
            auto& cached = ground.LastSample;
            if (!cached || !cached->Key.Matches(key))
            {
                GroundSample sample;
                auto verdict = CheckFootprint(parcel, overlay, query, sample);
                cached = CachedSample{ std::move(key), std::move(sample), std::move(verdict) };
            }
            result = cached->Result;
            return cached->Verdict; });
    }

    GameCommandVerdict RecordsOnSamples(const Scene& scene, const KestrelConstructionComponent& site, const TArray<u32>& samples, u64 exclude,
                                        TArray<u64>& records, TerrainRead read)
    {
        records.Reset();
        if (samples.IsEmpty())
            return Verdict::Accept();
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache&)
                          {
            for (const Record& record : site.Records)
            {
                if (!record.Present || record.Id == exclude || record.Parcel != site.Parcel)
                    continue;
                bool reads = false;
                const auto verdict = ForEachCoveredCell(parcel, record.Shape, [&](u32 x, u32 z)
                                                        {
                    for (const u32 index : { parcel.Index(x, z), parcel.Index(x + 1, z), parcel.Index(x, z + 1), parcel.Index(x + 1, z + 1) })
                        reads = reads || std::binary_search(samples.begin(), samples.end(), index);
                    return Verdict::Accept(); });
                if (!verdict.Accepted)
                    return verdict;
                if (reads)
                    records.Add(record.Id);
            }
            return Verdict::Accept(); });
    }

    GameCommandVerdict BuildGrade(const Scene& scene, const KestrelConstructionComponent& site, const Footprint& footprint, f32 target,
                                  u64 exclude, TerrainDelta& delta, f64& moved, TArray<u32>& changed, TerrainRead read)
    {
        delta = {};
        moved = 0.0;
        changed.Reset();
        if (!std::isfinite(target))
            return Verdict::Refuse("The grading's target height is invalid.");
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache& ground)
                          {
            const Overlay overlay = MakeOverlay(site, ground, exclude);
            TArray<glm::uvec2> inside;
            if (const auto verdict = ForEachInsideSample(parcel, footprint, [&](u32 x, u32 z) { inside.Add({ x, z }); }); !verdict.Accepted)
                return verdict;
            if (inside.IsEmpty())
                return Verdict::Refuse("The grading covers no ground sample. Draw a larger area.");
            glm::uvec2 low = inside[0], high = inside[0];
            for (const glm::uvec2 sample : inside)
            {
                low = glm::min(low, sample);
                high = glm::max(high, sample);
            }
            delta.X0 = low.x;
            delta.Z0 = low.y;
            delta.Width = high.x - low.x + 1;
            delta.Depth = high.y - low.y + 1;
            delta.Offsets.SetNumZeroed(static_cast<i32>(delta.Width * delta.Depth));
            const f64 cellArea = std::abs(static_cast<f64>(parcel.StepX.x) * parcel.StepZ.y - static_cast<f64>(parcel.StepX.y) * parcel.StepZ.x);
            for (const glm::uvec2 sample : inside)
            {
                // The normalised height whose world height is the target, on this
                // sample's vertical line.
                const f64 base = parcel.SampleWorldHeight(sample.x, sample.y, 0.0);
                const f64 unit = parcel.SampleWorldHeight(sample.x, sample.y, 1.0) - base;
                const auto wanted = static_cast<f32>((static_cast<f64>(target) - base) / unit);
                const f32 offset = wanted - parcel.Height(overlay, sample.x, sample.y);
                if (!std::isfinite(offset))
                    return Verdict::Refuse("The grading's target height is outside the terrain's range.");
                delta.Offsets[static_cast<i32>((sample.y - low.y) * delta.Width + (sample.x - low.x))] = offset;
                moved += std::abs(static_cast<f64>(offset) * unit) * cellArea;
                if (offset > 0.0f || offset < 0.0f)
                    changed.Add(parcel.Index(sample.x, sample.y));
            }
            // Inside samples come row by row, so the indices are already ascending.
            return Verdict::Accept(); });
    }

    GameCommandVerdict BuildClear(const Scene& scene, const KestrelConstructionComponent& site, const Footprint& footprint,
                                  ForestDelta& delta, f64& area, TerrainRead read)
    {
        delta = {};
        area = 0.0;
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache&)
                          {
            if (const auto verdict = ForEachInsideSample(parcel, footprint, [&](u32 x, u32 z) { delta.Samples.Add(parcel.Index(x, z)); });
                !verdict.Accepted)
                return verdict;
            if (delta.Samples.IsEmpty())
                return Verdict::Refuse("The clearing covers no ground sample. Draw a larger area.");
            std::sort(delta.Samples.begin(), delta.Samples.end());
            const f64 cellArea = std::abs(static_cast<f64>(parcel.StepX.x) * parcel.StepZ.y - static_cast<f64>(parcel.StepX.y) * parcel.StepZ.x);
            area = static_cast<f64>(delta.Samples.Num()) * cellArea;
            return Verdict::Accept(); });
    }

    std::optional<f32> ReadGroundHeight(const Scene& scene, const KestrelConstructionComponent& site, glm::vec2 point, TerrainRead read)
    {
        std::optional<f32> height;
        (void)WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache& ground)
                         {
            if (parcel.Uv(point))
            {
                const f32 value = parcel.WorldHeight(MakeOverlay(site, ground, 0), point);
                if (std::isfinite(value))
                    height = value;
            }
            return Verdict::Accept(); });
        return height;
    }

    GameCommandVerdict WithGroundHeights(const Scene& scene, const KestrelConstructionComponent& site, TerrainRead read,
                                         const GroundVisitor& body)
    {
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache& ground)
                          {
            const auto overlay = MakeOverlay(site, ground, 0);
            const GroundHeightQuery query = [&](glm::vec2 point) -> std::optional<f32>
            {
                if (!parcel.Uv(point))
                    return std::nullopt;
                const f32 value = parcel.WorldHeight(overlay, point);
                return std::isfinite(value) ? std::optional(value) : std::nullopt;
            };
            const GroundCellCrossings cells = [&](glm::dvec2 from, glm::dvec2 to, TArray<f64>& distances)
            {
                const f64 length = glm::length(to - from);
                if (!(length > 0.0) || parcel.Resolution < 2)
                    return;
                const glm::dvec2 a(parcel.LocalUv(glm::vec2(from)));
                const glm::dvec2 b(parcel.LocalUv(glm::vec2(to)));
                const auto lines = static_cast<f64>(parcel.Resolution - 1);
                for (int axis = 0; axis < 2; ++axis)
                {
                    const f64 start = a[axis] * lines;
                    const f64 end = b[axis] * lines;
                    if (!std::isfinite(start) || !std::isfinite(end) || std::abs(end - start) < 1.0e-12)
                        continue;
                    const f64 low = std::ceil(std::min(start, end));
                    const f64 high = std::floor(std::max(start, end));
                    for (f64 cell = low; cell <= high; cell += 1.0)
                    {
                        const f64 t = (cell - start) / (end - start);
                        if (t > 0.0 && t < 1.0)
                            distances.Add(t * length);
                    }
                }
            };
            const LiftLine::BandCeiling ceiling = [&](glm::dvec2 from, glm::dvec2 to, f64 radius, const LiftLine::TrailSpan& trail) -> std::optional<f64>
            {
                Footprint swept;
                swept.Points.Add(glm::vec2(from));
                swept.Points.Add(glm::vec2(to));
                swept.HalfWidth = static_cast<f32>(radius);
                const glm::dvec2 dx(parcel.StepX), dz(parcel.StepZ);
                const f64 halfDiagonal = 0.5 * std::max(glm::length(dx + dz), glm::length(dx - dz));
                f64 highest = -std::numeric_limits<f64>::infinity();
                const auto checked = ForEachCoveredCell(parcel, swept, [&](u32 x, u32 z)
                {
                    // Enclose even a skewed cell in a disc. Bilinear height
                    // inside the cell is bounded by the four vertex heights.
                    const auto centre = glm::dvec2(parcel.SampleAt(x, z)) + 0.5 * (dx + dz);
                    if (!trail.Overlaps(centre, centre, halfDiagonal))
                        return Verdict::Accept();
                    for (const u32 ix : { x, x + 1 })
                        for (const u32 iz : { z, z + 1 })
                        {
                            const f64 h = parcel.SampleWorldHeight(ix, iz, parcel.Height(overlay, ix, iz));
                            if (!std::isfinite(h))
                                return Verdict::Refuse("The crossing has invalid ground.");
                            highest = std::max(highest, h);
                        }
                    return Verdict::Accept();
                });
                return checked.Accepted && std::isfinite(highest) ? std::optional(highest) : std::nullopt;
            };
            body(query, cells, ceiling);
            return Verdict::Accept(); });
    }

    GameCommandVerdict WithAuthoredHeights(const Scene& scene, const KestrelConstructionComponent& site,
                                           const std::function<void(const GroundHeightQuery&)>& body)
    {
        return WithParcel(scene, site, TerrainRead::VerifySource, [&](const Parcel& parcel, GroundCache&)
                          {
            const EffectSet untouched{};
            const Overlay overlay{ &untouched };
            body([&](glm::vec2 point) -> std::optional<f32>
                 {
                if (!parcel.Uv(point))
                    return std::nullopt;
                const f32 value = parcel.WorldHeight(overlay, point);
                return std::isfinite(value) ? std::optional(value) : std::nullopt; });
            return Verdict::Accept(); });
    }

    namespace
    {
        // Half the width a run's trees make way for: the bed, its walls and the path beside it.
        constexpr f32 kRunClearing = 6.5f;

        // Every eight metres of its laid line, and its end.
        template<typename Visit>
        void ForEachRunKnot(const Record& run, Visit visit)
        {
            const auto& line = run.Run.Line;
            for (i32 i = 0; i < line.Num(); i += 4)
                visit(glm::vec2(static_cast<f32>(line[i].X / 100.0), static_cast<f32>(line[i].Z / 100.0)));
            if (line.Num() > 1 && (line.Num() - 1) % 4 != 0)
                visit(glm::vec2(static_cast<f32>(line.Last().X / 100.0), static_cast<f32>(line.Last().Z / 100.0)));
        }
    } // namespace

    void ProjectTrails(const Scene& scene, KestrelConstructionComponent& site)
    {
        auto entity = FindTerrain(scene, site);
        if (!entity || !entity->HasComponent<FoliageComponent>())
            return;
        const auto& material = entity->GetComponent<TerrainComponent>().m_Material;
        auto& renderer = entity->GetComponent<FoliageComponent>().m_Renderer;
        if (!renderer || !material || !material->HasCPUSplatmaps())
            return;
        const TrailProjection projection{ RefUtils::LiveGeneration(renderer.get()), material->GetSplatmapResolution() };
        if (site.ProjectedTrails == projection)
            return;
        TArray<u8> weights;
        if (!BuildTrailExclusion(scene, site, projection.Resolution, weights))
            return;
        renderer->SetExclusion(kTrailExclusionChannel, std::move(weights));
        site.ProjectedTrails = projection;
    }

    bool BuildTrailExclusion(const Scene& scene, const KestrelConstructionComponent& site, u32 resolution, TArray<u8>& weights)
    {
        if (!resolution || static_cast<u64>(resolution) * resolution > std::numeric_limits<i32>::max() / 4)
            return false;
        const auto count = static_cast<i32>(resolution * resolution);
        TArray<f32> field;
        const auto result = WithParcel(scene, site, TerrainRead::Preview, [&](const Parcel& parcel, GroundCache&)
                                       {
            const f32 scale = static_cast<f32>(parcel.Resolution - 1) / static_cast<f32>(resolution);
            const glm::vec2 stepX = parcel.StepX * scale;
            const glm::vec2 stepZ = parcel.StepZ * scale;
            const CorridorMask::Grid grid{ parcel.Origin + 0.5f * (stepX + stepZ), stepX, stepZ, resolution, resolution };
            // Foliage reads one texel for every root inside it (SampleSplat), so
            // a texel the corridor touches anywhere must be excluded, not only
            // one whose centre it covers. Widen by the centre-to-corner reach of
            // the texel parallelogram. DistanceToEdge grows by at most
            // 1 + |taper| per metre along a tapered edge, hence the factor.
            const f64 corner = 0.5 * std::max(glm::length(glm::dvec2(stepX + stepZ)), glm::length(glm::dvec2(stepX - stepZ)));
            // No trees on the start valley's road, at its coach stop and in its village.
            if (Arrival::Of(&site))
            {
                field.Init(0.0f, count);
                bool drawn = true;
                Arrival::ForEachOpening([&](std::span<const glm::vec2> line, f32 halfWidth)
                                        {
                    TArray<CorridorMask::Knot> knots;
                    for (const glm::vec2 point : line)
                        knots.Add({ point, halfWidth + static_cast<f32>(corner) });
                    drawn = drawn && CorridorMask::Rasterize(grid, { field.GetData(), static_cast<sizet>(count) },
                                                             { knots.GetData(), static_cast<sizet>(knots.Num()) }); });
                if (!drawn)
                    return Verdict::Refuse("Invalid road projection.");
            }
            for (const Record& row : site.Records)
            {
                if (!row.Present || !row.Trail.Piste)
                    continue;
                if (field.IsEmpty())
                    field.Init(0.0f, count);
                std::array<CorridorMask::Knot, kMaxShapePoints> knots{};
                const i32 n = row.Shape.Points.Num();
                f64 taper = 0.0;
                for (i32 i = 0; i < n; ++i)
                {
                    knots[i] = { row.Shape.Points[i], static_cast<f32>(row.Trail.WidthsCm[i]) / 200.0f };
                    const f64 run = i ? glm::length(glm::dvec2(knots[i].Position) - glm::dvec2(knots[i - 1].Position)) : 0.0;
                    if (run > 0.0)
                        taper = std::max(taper, std::abs(static_cast<f64>(knots[i].HalfWidth) - knots[i - 1].HalfWidth) / run);
                }
                const auto pad = static_cast<f32>(corner * (1.0 + taper));
                for (i32 i = 0; i < n; ++i)
                    knots[i].HalfWidth += pad;
                if (!CorridorMask::Rasterize(grid, { field.GetData(), static_cast<sizet>(count) }, { knots.data(), static_cast<sizet>(n) }))
                    return Verdict::Refuse("Invalid trail projection.");
            }
            for (const Record& row : site.Records)
            {
                if (!row.Present || row.Kind != Kind::Run || row.Run.Line.Num() < 2)
                    continue;
                if (field.IsEmpty())
                    field.Init(0.0f, count);
                TArray<CorridorMask::Knot> knots;
                ForEachRunKnot(row, [&](glm::vec2 point)
                               { knots.Add({ point, kRunClearing + static_cast<f32>(corner) }); });
                if (!CorridorMask::Rasterize(grid, { field.GetData(), static_cast<sizet>(count) }, { knots.GetData(), static_cast<sizet>(knots.Num()) }))
                    return Verdict::Refuse("Invalid toboggan run projection.");
            }
            return Verdict::Accept(); });
        if (!result.Accepted)
            return false;
        weights.Reset();
        weights.Reserve(field.Num());
        for (f32 weight : field)
            weights.Add(static_cast<u8>(weight * 255.0f));
        return true;
    }

    bool ReadForestCleared(const Scene& scene, const KestrelConstructionComponent& site, glm::vec2 point)
    {
        bool cleared = false;
        (void)WithParcel(scene, site, TerrainRead::Preview, [&](const Parcel& parcel, GroundCache& ground)
                         {
            const auto uv = parcel.Uv(point);
            if (!uv)
                return Verdict::Accept();
            const auto cell = glm::uvec2(glm::round(*uv * static_cast<f32>(parcel.Resolution - 1)));
            const u32 index = parcel.Index(cell.x, cell.y);
            for (const Record* clear : MakeOverlay(site, ground, 0).Set->Clears)
                cleared = cleared || Clears(*clear, index);
            if (Arrival::Of(&site))
            {
                Arrival::ForEachOpening([&](std::span<const glm::vec2> line, f32 halfWidth)
                                        {
                    for (sizet i = 1; !cleared && i < line.size(); ++i)
                        cleared = CorridorMask::DistanceToEdge(point, { line[i - 1], halfWidth }, { line[i], halfWidth }) <= 0.0; });
            }
            for (const Record& row : site.Records)
            {
                if (!row.Present || !row.Trail.Piste)
                    continue;
                const auto knot = [&](i32 i)
                { return CorridorMask::Knot{ row.Shape.Points[i], static_cast<f32>(row.Trail.WidthsCm[i]) / 200.0f }; };
                for (i32 i = 1, n = row.Shape.Points.Num(); !cleared && i < n; ++i)
                    cleared = CorridorMask::DistanceToEdge(point, knot(i - 1), knot(i)) <= 0.0;
            }
            for (const Record& row : site.Records)
            {
                if (!row.Present || row.Kind != Kind::Run)
                    continue;
                std::optional<glm::vec2> last;
                ForEachRunKnot(row, [&](glm::vec2 here)
                               {
                    cleared = cleared || (last && CorridorMask::DistanceToEdge(point, { *last, kRunClearing }, { here, kRunClearing }) <= 0.0);
                    last = here; });
            }
            return Verdict::Accept(); });
        return cleared;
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
        // The ground the slope is read from: the authored field and the present grades.
        CanonicalHasher hash;
        hash.WriteU64(site.Ground->HeightFingerprint);
        hash.WriteU64(MakeOverlay(site, *site.Ground, 0).Key);
        return hash.Finish();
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
        // The ground placement checks: authored heights and the present grades.
        const Overlay overlay = MakeOverlay(site, ground, 0);
        const auto height = [&](u32 x, u32 z)
        { return GroundAt(ground, overlay, x, z); };
        percent.SetNumUninitialized(static_cast<i32>(cells * cells));
        for (u32 z = 0; z < cells; ++z)
        {
            for (u32 x = 0; x < cells; ++x)
            {
                // The cell's mean slope along each axis, from its four corners.
                const f32 h00 = height(x, z);
                const f32 h10 = height(x + 1, z);
                const f32 h01 = height(x, z + 1);
                const f32 h11 = height(x + 1, z + 1);
                const f32 dx = 0.5f * ((h10 - h00) + (h11 - h01)) * riseX;
                const f32 dz = 0.5f * ((h01 - h00) + (h11 - h10)) * riseZ;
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
