#include "OloEnginePCH.h"

#include "Kestrel/Construction/KestrelConstructionGround.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Construction/KestrelConstructionShape.h"
#include "Kestrel/Construction/KestrelTrailLine.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/ContentPath.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/TerrainFrame.h"
#include "OloEngine/Terrain/CorridorMask.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/Foliage/Forest.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainHeightSampling.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <numbers>
#include <optional>
#include <set>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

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

    // One delta of a present record.
    struct MovedGround
    {
        const TerrainDelta* Delta = nullptr;
        u64 Record = 0;
        bool Grading = false;
        bool Kept = false; // that record is gone, its ground stayed
    };

    // The present records' terrain and forest deltas, and a hash of them: rebuilt
    // only when the site's effects change (its EffectStamp, which is never repeated,
    // or the storage the records live in), not on every query, because the build
    // preview quotes every frame.
    struct EffectSet
    {
        u64 Stamp = ~0ull;
        const Record* Storage = nullptr;
        i32 Count = -1;
        TArray<MovedGround> Moved; // in record order
        TArray<const Record*> Clears;
        u64 Key = 0;
    };

    // Scene copies may share these decoded inputs. The pinned fingerprint belongs
    // to the world, and the cache follows the current authored terrain source.
    // What decides where the mountain has trees.
    struct ForestKey
    {
        ForestMask Mask;
        bool HasMask = false;
        // The kinds of tree, if the mountain says which: each has its own heights and slopes.
        std::optional<TArray<FoliageLayer>> Kinds;

        [[nodiscard]] bool operator==(const ForestKey& other) const
        {
            return HasMask == other.HasMask && Kinds == other.Kinds && Mask == other.Mask;
        }
    };

    struct GroundCache
    {
        EffectSet Effects;
        std::mutex Mutex;
        TArray<f32> Heights;
        // The ground as it is: Heights with every delta of Effects added in record
        // order, and a flag per sample some delta reaches. Every building and lift
        // on a slope moves ground (#2157), and the crowd reads the ground for each
        // guest, so a plain read must not walk the records.
        TArray<f32> Composed;
        TArray<u8> Touched;
        TArray<u32> Composition; // the samples Touched marks
        u64 SourceKey = 0;
        u64 HeightFingerprint = 0;
        u32 Resolution = 0;
        std::optional<ForestMask> Forest;
        // Where trees grow, by the whole metre, for the forest and limits of TreesKey (NaturalForest).
        std::unordered_map<u64, bool> Trees;
        std::optional<ForestKey> TreesKey;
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
            cache.Forest.reset();
            cache.Trees.clear();
            if (terrain.m_TerrainData && terrain.m_TerrainData->GetRecipe() && terrain.m_TerrainData->GetRecipe()->Forest)
                cache.Forest = terrain.m_TerrainData->GetRecipe()->Forest;
            else if (terrain.m_HeightmapPath.ends_with(".terrain.json"))
            {
                if (const auto recipe = TerrainRecipe::Read(ResolveContentPath(terrain.m_HeightmapPath)); recipe && recipe->Forest)
                    cache.Forest = recipe->Forest;
            }
            cache.LastSample.reset();
            cache.Effects = {};
            cache.Composed = cache.Heights;
            cache.Touched.Reset();
            cache.Touched.SetNumZeroed(cache.Heights.Num());
            cache.Composition.Reset();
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

        // A delta's offset at a sample, 0 outside its rectangle.
        f32 OffsetAt(const TerrainDelta& delta, u32 x, u32 z)
        {
            if (x < delta.X0 || z < delta.Z0 || x - delta.X0 >= delta.Width || z - delta.Z0 >= delta.Depth)
                return 0.0f;
            return delta.Offsets[static_cast<i32>((z - delta.Z0) * delta.Width + (x - delta.X0))];
        }

        bool Moves(f32 offset)
        {
            return offset > 0.0f || offset < 0.0f;
        }

        template<typename Fn>
        void ForEachMovedSample(const TerrainDelta& delta, u32 resolution, Fn&& fn)
        {
            for (u32 z = 0; z < delta.Depth; ++z)
            {
                for (u32 x = 0; x < delta.Width; ++x)
                {
                    if (const f32 offset = delta.Offsets[static_cast<i32>(z * delta.Width + x)]; Moves(offset))
                        fn((delta.Z0 + z) * resolution + delta.X0 + x, offset);
                }
            }
        }

        void HashDelta(CanonicalHasher& key, const TerrainDelta& delta)
        {
            key.WriteU32(delta.X0);
            key.WriteU32(delta.Z0);
            key.WriteU32(delta.Width);
            key.WriteU32(delta.Depth);
            for (const f32 offset : delta.Offsets)
                key.WriteF32(offset);
        }

        // The deltas of the site's present records, with one record's replaced: what
        // the ground is, besides the authored heights.
        struct Overlay
        {
            const EffectSet* Set = nullptr;
            GroundChange Change;
            bool Changed = false;
            u64 Key = 0;
        };

        // The site's effects, from the cache when the records have not changed.
        // Called with the cache's mutex held (WithParcel).
        Overlay MakeOverlay(const KestrelConstructionComponent& site, GroundCache& ground, const GroundChange& change)
        {
            EffectSet& set = ground.Effects;
            if (set.Stamp != site.EffectStamp || set.Storage != site.Records.GetData() || set.Count != site.Records.Num())
            {
                set.Moved.Reset();
                set.Clears.Reset();
                set.Stamp = site.EffectStamp;
                set.Storage = site.Records.GetData();
                set.Count = site.Records.Num();
                for (const u32 sample : ground.Composition)
                {
                    ground.Composed[static_cast<i32>(sample)] = ground.Heights[static_cast<i32>(sample)];
                    ground.Touched[static_cast<i32>(sample)] = 0;
                }
                ground.Composition.Reset();
                CanonicalHasher key;
                const auto move = [&](const TerrainDelta& delta, u64 record, bool grading, bool kept)
                {
                    set.Moved.Add({ &delta, record, grading, kept });
                    key.WriteU64(record);
                    HashDelta(key, delta);
                    // A delta made for another height field (a file replaced under
                    // the running world) is refused with the fingerprint.
                    if (delta.X0 + delta.Width > ground.Resolution || delta.Z0 + delta.Depth > ground.Resolution)
                        return;
                    ForEachMovedSample(delta, ground.Resolution, [&](u32 sample, f32 offset)
                                       {
                        ground.Composed[static_cast<i32>(sample)] += offset;
                        if (!std::exchange(ground.Touched[static_cast<i32>(sample)], u8{ 1 }))
                            ground.Composition.Add(sample); });
                };
                // Ground that stayed keeps its place in the order the ground was moved in.
                i32 kept = 0;
                const auto keptBefore = [&](u64 record)
                {
                    for (; kept < site.Kept.Num() && site.Kept[kept].Record < record; ++kept)
                        move(site.Kept[kept].Delta, site.Kept[kept].Record, false, true);
                };
                for (const Record& record : site.Records)
                {
                    keptBefore(record.Id);
                    if (!record.Present)
                        continue;
                    for (const TerrainDelta& delta : record.Terrain)
                        move(delta, record.Id, record.Kind == Kind::Grade, false);
                    if (!record.Forest.Samples.IsEmpty())
                    {
                        set.Clears.Add(&record);
                        key.WriteU64(record.Id);
                        for (const u32 sample : record.Forest.Samples)
                            key.WriteU32(sample);
                    }
                }
                keptBefore(std::numeric_limits<u64>::max());
                set.Key = key.Finish();
            }
            CanonicalHasher key;
            key.WriteU64(set.Key);
            key.WriteU64(change.Record);
            key.WriteU64(change.Without);
            key.WriteU64(change.Until);
            if (change.Deltas)
            {
                for (const TerrainDelta& delta : *change.Deltas)
                    HashDelta(key, delta);
            }
            // Asked only when a query names a record: every plain height read comes here.
            const bool replaces = (change.Record || change.Without || change.Until) &&
                                  std::ranges::any_of(set.Moved, [&](const MovedGround& moved)
                                                      { return moved.Record == change.Record || moved.Record == change.Without || (change.Until && moved.Record > change.Until); });
            return { &set, change, replaces || (change.Deltas && !change.Deltas->IsEmpty()), key.Finish() };
        }

        // The authored height plus the present records' offsets at a sample, in the
        // field's normalised units, added in record order as the composed ground
        // adds them. `gradings` leaves the level pads out: the slope of the mountain
        // and its gradings.
        f32 GroundAt(const GroundCache& cache, const Overlay& overlay, u32 x, u32 z, bool gradings = false)
        {
            const auto index = static_cast<i32>(z * cache.Resolution + x);
            if (!overlay.Changed && !gradings)
                return cache.Composed[index];
            f32 height = cache.Heights[index];
            const GroundChange& change = overlay.Change;
            bool added = gradings || !change.Deltas;
            const auto add = [&]
            {
                for (const TerrainDelta& delta : *change.Deltas)
                    height += OffsetAt(delta, x, z);
                added = true;
            };
            if (cache.Touched[index])
            {
                for (const MovedGround& moved : overlay.Set->Moved)
                {
                    if (!added && moved.Record > change.Record)
                        add();
                    if (moved.Record != change.Record && moved.Record != change.Without && (!change.Until || moved.Record <= change.Until) && (moved.Grading || !gradings))
                        height += OffsetAt(*moved.Delta, x, z);
                }
            }
            if (!added)
                add();
            return height;
        }

        bool Clears(const Record& clear, u32 sample)
        {
            const auto& samples = clear.Forest.Samples;
            return std::binary_search(samples.begin(), samples.end(), sample);
        }

        // What lies between a cell's four corners: the ground the rules read, or the picture's.
        enum class CellShape : u8
        {
            Bilinear,
            Drawn,
        };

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

            [[nodiscard]] f32 Height(const Overlay& overlay, u32 x, u32 z, bool gradings = false) const
            {
                return GroundAt(*Cache, overlay, x, z, gradings);
            }

            // Calls fn(moved) for each delta of a record the overlay keeps that moves
            // the sample.
            template<typename Fn>
            void ForEachDeltaAt(const Overlay& overlay, u32 x, u32 z, Fn&& fn) const
            {
                if (!Cache->Touched[static_cast<i32>(Index(x, z))])
                    return;
                for (const MovedGround& moved : overlay.Set->Moved)
                {
                    if (moved.Record != overlay.Change.Record && moved.Record != overlay.Change.Without && Moves(OffsetAt(*moved.Delta, x, z)))
                        fn(moved);
                }
            }

            // World height of a world X/Z point on the ground, from the four samples around
            // it: bilinear as SampleTerrainHeight interpolates, or as the cell is drawn.
            [[nodiscard]] f32 WorldHeight(const Overlay& overlay, glm::vec2 point, CellShape shape = CellShape::Bilinear) const
            {
                return WorldHeightOf([&](u32 x, u32 z)
                                     { return Height(overlay, x, z); }, point, shape);
            }

            template<typename Fn>
            [[nodiscard]] f32 WorldHeightOf(Fn&& height, glm::vec2 point, CellShape shape = CellShape::Bilinear) const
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
                const f32 h00 = height(x0, z0);
                const f32 h10 = height(x1, z0);
                const f32 h01 = height(x0, z1);
                const f32 h11 = height(x1, z1);
                const f32 h0 = h00 + fracX * (h10 - h00);
                const f32 h1 = h01 + fracX * (h11 - h01);
                const f32 between = shape == CellShape::Drawn ? DrawnTerrainCellHeight(h00, h10, h01, h11, fracX, fracZ) : h0 + fracZ * (h1 - h0);
                const f32 terrainY = between * Terrain->m_HeightScale;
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
                return Fault("the construction parcel has no terrain");
            const auto& terrain = entity->GetComponent<TerrainComponent>();
            const auto frame = AuthoredFrame(scene, *entity, site);
            if (!frame || !ValidMapping(*frame, terrain))
                return Fault("the construction parcel needs a vertical height field with valid dimensions");
            if (NeedsBakedTerrain(terrain))
                return Fault("the procedural terrain must be baked to a height map before anything is built on it");
            if (!site.Ground)
                return Verdict::Refuse("The mountain is still loading. Try again in a moment.");

            auto& ground = *site.Ground;
            std::scoped_lock lock(ground.Mutex);
            if (!ReadForPlacement(terrain, ground, read))
                return Verdict::Refuse("The mountain is still loading. Try again in a moment.");
            if (!site.TerrainFingerprint || *site.TerrainFingerprint != TerrainFingerprint(*frame, terrain, ground))
                return Verdict::Refuse("The mountain is not the one this game began on. Load the save in the version that made it.");

            Parcel parcel;
            parcel.Terrain = &terrain;
            parcel.Cache = &ground;
            parcel.Frame = *frame;
            parcel.Inverse = glm::inverse(frame->Model);
            if (!Math::IsFinite(parcel.Inverse))
                return Fault("the construction parcel has an invalid transform");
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
        // the footprint stays on the parcel (or, `clip`, of its part on the parcel).
        Verdict CellRange(const Parcel& parcel, const Footprint& footprint, glm::ivec2& first, glm::ivec2& last, bool clip = false)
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
                if (!Math::IsFinite(low) || !Math::IsFinite(high) ||
                    (!clip && (glm::any(glm::lessThan(low, glm::vec2(0.0f))) || glm::any(glm::greaterThan(high, glm::vec2(1.0f))))))
                    return Verdict::Refuse("This reaches over the edge of the resort's land. Move it inside.");
                lowUv = glm::min(lowUv, low);
                highUv = glm::max(highUv, high);
            }
            const auto lastCell = glm::ivec2(static_cast<i32>(parcel.Resolution) - 2);
            const auto cellsAcross = static_cast<f32>(parcel.Resolution - 1);
            // Clamped before the conversion: a clipped footprint may lie far outside.
            first = glm::clamp(glm::ivec2(glm::floor(glm::clamp(lowUv, 0.0f, 1.0f) * cellsAcross)), glm::ivec2(0), lastCell);
            last = glm::clamp(glm::ivec2(glm::floor(glm::clamp(highUv, 0.0f, 1.0f) * cellsAcross)), glm::ivec2(0), lastCell);
            return Verdict::Accept();
        }

        // Cells (x, z) of a rectangle, both corners included.
        struct CellWindow
        {
            glm::ivec2 First{ 0 };
            glm::ivec2 Last{ std::numeric_limits<i32>::max() };
        };

        // Calls fn(x, z) for each cell whose world bounds overlap the footprint,
        // row by row: those in `window` only, when one is given.
        template<typename Fn>
        Verdict ForEachCoveredCell(const Parcel& parcel, const Footprint& footprint, Fn&& fn, bool clip = false, const CellWindow& window = {})
        {
            glm::ivec2 first{ 0 }, last{ 0 };
            if (const auto verdict = CellRange(parcel, footprint, first, last, clip); !verdict.Accepted)
                return verdict;
            first = glm::max(first, window.First);
            last = glm::min(last, window.Last);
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
                std::array<f32, 4> mountain{};
                for (sizet i = 0; i < corners.size(); ++i)
                {
                    samples[i] = parcel.Height(overlay, corners[i].x, corners[i].y);
                    mountain[i] = query.CheckSlope ? parcel.Height(overlay, corners[i].x, corners[i].y, true) : 0.0f;
                    parcel.ForEachDeltaAt(overlay, corners[i].x, corners[i].y, [&](const MovedGround& moved)
                                          {
                        if (moved.Grading)
                            AddUnique(result.Grades, moved.Record); });
                }
                for (f32 sample : samples)
                {
                    if (!std::isfinite(sample))
                        return Verdict::Refuse("Nothing can be built on this ground. Choose another place.");
                }
                if (query.CheckSlope && !IsBuildableCell(mountain, gradientScale, normalMatrix))
                    return Verdict::Refuse("The ground is too steep here. Choose a flatter place.");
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
                            if (clear->Id != overlay.Change.Record && clear->Id != overlay.Change.Without && Clears(*clear, index))
                                AddUnique(result.Clears, clear->Id);
                        }
                    }
                }
            }
            if (!parcel.Uv(query.Anchor))
                return Verdict::Refuse("This reaches over the edge of the resort's land. Move it inside.");
            result.Height = parcel.WorldHeight(overlay, query.Anchor);
            result.Signature = signature.Finish();
            if (!std::isfinite(result.Height))
                return Verdict::Refuse("Nothing can be built on this ground. Choose another place.");
            return Verdict::Accept();
        }
    } // namespace

    GameCommandVerdict CheckMountain(const Scene& scene, const KestrelConstructionComponent& site, TerrainRead read)
    {
        return WithParcel(scene, site, read, [](const Parcel&, GroundCache&)
                          { return Verdict::Accept(); });
    }

    GameCommandVerdict SampleFootprint(const Scene& scene, const KestrelConstructionComponent& site, const FootprintQuery& query,
                                       GroundSample& result, TerrainRead read)
    {
        result = {};
        if (!query.Shape || query.Shape->Points.IsEmpty())
            return Fault("the footprint has no points or no size");
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache& ground)
                          {
            const Overlay overlay = MakeOverlay(site, ground, query.Change);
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
            // Only cells next to a sample can read it: most records are elsewhere.
            CellWindow window{ glm::ivec2(std::numeric_limits<i32>::max()), glm::ivec2(-1) };
            for (const u32 sample : samples)
            {
                const glm::ivec2 at(static_cast<i32>(sample % parcel.Resolution), static_cast<i32>(sample / parcel.Resolution));
                window.First = glm::min(window.First, at - 1);
                window.Last = glm::max(window.Last, at);
            }
            for (const Record& record : site.Records)
            {
                if (!record.Present || record.Id == exclude || record.Parcel != site.Parcel)
                    continue;
                bool reads = false;
                for (const TerrainDelta& delta : record.Terrain)
                {
                    if (reads || static_cast<i32>(delta.X0) > window.Last.x || static_cast<i32>(delta.Z0) > window.Last.y ||
                        static_cast<i32>(delta.X0 + delta.Width) <= window.First.x || static_cast<i32>(delta.Z0 + delta.Depth) <= window.First.y)
                        continue;
                    ForEachMovedSample(delta, parcel.Resolution, [&](u32 index, f32)
                                       { reads = reads || std::binary_search(samples.begin(), samples.end(), index); });
                }
                const auto verdict = ForEachCoveredCell(parcel, TracedShape(record), [&](u32 x, u32 z)
                                                        {
                    for (const u32 index : { parcel.Index(x, z), parcel.Index(x + 1, z), parcel.Index(x, z + 1), parcel.Index(x + 1, z + 1) })
                        reads = reads || std::binary_search(samples.begin(), samples.end(), index);
                    return Verdict::Accept(); }, false, window);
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
            return Fault("the grading's target height is not finite");
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache& ground)
                          {
            const Overlay overlay = MakeOverlay(site, ground, { exclude, nullptr });
            TArray<glm::uvec2> inside;
            if (const auto verdict = ForEachInsideSample(parcel, footprint, [&](u32 x, u32 z) { inside.Add({ x, z }); }); !verdict.Accepted)
                return verdict;
            if (inside.IsEmpty())
                return Verdict::Refuse("This area is too small to level. Draw a larger one.");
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
                // The renderer's and the physics' field holds 0 to 1 (TerrainData::ReplaceRegion).
                if (!std::isfinite(offset) || wanted < 0.0f || wanted > 1.0f)
                    return Verdict::Refuse("The ground cannot be brought that high or that low. Choose a height nearer to it.");
                delta.Offsets[static_cast<i32>((sample.y - low.y) * delta.Width + (sample.x - low.x))] = offset;
                moved += std::abs(static_cast<f64>(offset) * unit) * cellArea;
                if (offset > 0.0f || offset < 0.0f)
                    changed.Add(parcel.Index(sample.x, sample.y));
            }
            // Inside samples come row by row, so the indices are already ascending.
            return Verdict::Accept(); });
    }

    namespace
    {
        // Heights closer than this are the same ground, in metres: the field's own
        // rounding at a mountain's height is a tenth of it.
        constexpr f64 kLevelTolerance = 1.0e-3;
        // Held ground within this of one height is level to build against.
        constexpr f64 kJoinTolerance = 5.0e-3;
        // The metres of bank the price looks at around a pad's margin.
        constexpr f64 kPricedBank = 12.0;

        // A rectangle's own axes: its first corner, its sides and their lengths.
        struct Box
        {
            glm::dvec2 Corner{ 0.0 };
            glm::dvec2 AlongU{ 0.0 };
            glm::dvec2 AlongV{ 0.0 };
            f64 U = 0.0;
            f64 V = 0.0;

            [[nodiscard]] glm::dvec2 At(f64 u, f64 v) const
            {
                return Corner + AlongU * u + AlongV * v;
            }
            // How far (u, v) lies outside, in metres; 0 inside.
            [[nodiscard]] f64 Outside(f64 u, f64 v) const
            {
                return glm::length(glm::dvec2(std::max({ -u, u - U, 0.0 }), std::max({ -v, v - V, 0.0 })));
            }
        };

        std::optional<Box> BoxOf(const Footprint& area, f64 margin)
        {
            if (area.IsCorridor() || area.Points.Num() != 4)
                return std::nullopt;
            const glm::dvec2 corner(area.Points[0]);
            const glm::dvec2 u = glm::dvec2(area.Points[1]) - corner;
            const glm::dvec2 v = glm::dvec2(area.Points[3]) - corner;
            Box box{ corner, {}, {}, glm::length(u), glm::length(v) };
            if (!(box.U > 0.0) || !(box.V > 0.0))
                return std::nullopt;
            box.AlongU = u / box.U;
            box.AlongV = v / box.V;
            box.Corner -= (box.AlongU + box.AlongV) * margin;
            box.U += 2.0 * margin;
            box.V += 2.0 * margin;
            return box;
        }

        Footprint AreaOf(const Box& box)
        {
            Footprint area;
            for (const glm::dvec2 corner : { box.At(0.0, 0.0), box.At(box.U, 0.0), box.At(box.U, box.V), box.At(0.0, box.V) })
                area.Points.Add(glm::vec2(corner));
            return area;
        }

        // Levels the sites of one record in turn: a later site stands on the ground
        // the earlier ones made.
        class PadBuilder
        {
          public:
            PadBuilder(const Parcel& parcel, const Overlay& overlay, const PadQuery& query, PadResult& result)
                : m_Parcel(parcel), m_Overlay(overlay), m_Query(query), m_Result(result)
            {
            }

            Verdict Build()
            {
                for (const PadSite& site : m_Query.Sites)
                {
                    if (auto verdict = Level(site); !verdict.Accepted)
                        return verdict;
                }
                for (const auto& [sample, height] : m_Moved)
                {
                    if (Moves(height - m_Parcel.Height(m_Overlay, X(sample), Z(sample))))
                        m_Result.Changed.Add(sample);
                }
                return Verdict::Accept();
            }

          private:
            using Samples = std::set<u32>;

            [[nodiscard]] u32 X(u32 sample) const
            {
                return sample % m_Parcel.Resolution;
            }
            [[nodiscard]] u32 Z(u32 sample) const
            {
                return sample / m_Parcel.Resolution;
            }
            // The ground so far, in the field's units and in metres.
            [[nodiscard]] f32 Height(u32 x, u32 z) const
            {
                const auto it = m_Moved.find(m_Parcel.Index(x, z));
                return it != m_Moved.end() ? it->second : m_Parcel.Height(m_Overlay, x, z);
            }
            [[nodiscard]] f64 Metres(u32 sample) const
            {
                return m_Parcel.SampleWorldHeight(X(sample), Z(sample), Height(X(sample), Z(sample)));
            }

            // The corners of every cell an area touches.
            void Cover(const Footprint& area, Samples& samples, const CellWindow& window = {}) const
            {
                (void)ForEachCoveredCell(m_Parcel, area, [&](u32 x, u32 z)
                                         {
                    samples.insert({ m_Parcel.Index(x, z), m_Parcel.Index(x + 1, z), m_Parcel.Index(x, z + 1), m_Parcel.Index(x + 1, z + 1) });
                    return Verdict::Accept(); }, true, window);
            }

            template<typename Fn>
            void ForEachNeighbour(u32 sample, Fn&& fn) const
            {
                const auto last = static_cast<i32>(m_Parcel.Resolution) - 1;
                const auto x = static_cast<i32>(X(sample));
                const auto z = static_cast<i32>(Z(sample));
                for (i32 dz = -1; dz <= 1; ++dz)
                {
                    for (i32 dx = -1; dx <= 1; ++dx)
                    {
                        if ((dx || dz) && x + dx >= 0 && z + dz >= 0 && x + dx <= last && z + dz <= last)
                            fn(m_Parcel.Index(static_cast<u32>(x + dx), static_cast<u32>(z + dz)));
                    }
                }
            }

            // Sets a sample to a world height; the change so far goes into `site`.
            Verdict Move(u32 sample, f64 metres, std::map<u32, f32>& site)
            {
                const u32 x = X(sample);
                const u32 z = Z(sample);
                const f64 base = m_Parcel.SampleWorldHeight(x, z, 0.0);
                const f64 unit = m_Parcel.SampleWorldHeight(x, z, 1.0) - base;
                const auto wanted = static_cast<f32>((metres - base) / unit);
                if (!std::isfinite(wanted) || wanted < 0.0f || wanted > 1.0f)
                    return Verdict::Refuse("The ground cannot be levelled at this height. Choose another place.");
                const f32 before = Height(x, z);
                const f32 offset = wanted - before;
                site[sample] = offset;
                // What the delta gives when it is added, not what was asked for.
                m_Moved[sample] = before + offset;
                return Verdict::Accept();
            }

            // The slope of the plane that fits the site's ground best, on the mountain and
            // its gradings (a neighbour's bank is replaced). Not its steepest cell: a cell
            // is up to 9.8 m wide, and one the site only touches says little about it.
            [[nodiscard]] f64 SlopeUnder(const Box& box, i32 columns, i32 rows) const
            {
                const f64 du = box.U / columns;
                const f64 dv = box.V / rows;
                f64 alongU = 0.0, alongV = 0.0, squaresU = 0.0, squaresV = 0.0;
                for (i32 j = 0; j < rows; ++j)
                {
                    for (i32 i = 0; i < columns; ++i)
                    {
                        const f64 u = (i + 0.5) * du;
                        const f64 v = (j + 0.5) * dv;
                        const f64 height = m_Parcel.WorldHeightOf([&](u32 x, u32 z)
                                                                  { return m_Parcel.Height(m_Overlay, x, z, true); }, glm::vec2(box.At(u, v)));
                        const f64 fromU = u - 0.5 * box.U;
                        const f64 fromV = v - 0.5 * box.V;
                        alongU += fromU * height;
                        alongV += fromV * height;
                        squaresU += fromU * fromU;
                        squaresV += fromV * fromV;
                    }
                }
                return glm::length(glm::dvec2(alongU / squaresU, alongV / squaresV));
            }

            // The held and track samples a pad could reach.
            void ReadSurroundings(const Samples& level)
            {
                const auto reach = static_cast<i32>(std::ceil(kMaxBankReach / std::min(glm::length(m_Parcel.StepX), glm::length(m_Parcel.StepZ)))) + 1;
                CellWindow window{ glm::ivec2(std::numeric_limits<i32>::max()), glm::ivec2(0) };
                for (const u32 sample : level)
                {
                    const glm::ivec2 at(static_cast<i32>(X(sample)), static_cast<i32>(Z(sample)));
                    window.First = glm::min(window.First, at - reach);
                    window.Last = glm::max(window.Last, at + reach);
                }
                m_Held.clear();
                const auto hold = [&](const HeldGround& held)
                {
                    Samples samples;
                    Cover(held.Area, samples, window);
                    for (const u32 sample : samples)
                        m_Held.try_emplace(sample, &held);
                };
                for (const HeldGround& held : m_Query.Held)
                    hold(held);
                for (const HeldGround& own : m_Own)
                    hold(own);
                m_Track.clear();
                if (m_Query.TrackGradient > 0.0 && m_Query.Sites.size() > 1)
                {
                    Footprint track;
                    for (const PadSite& site : m_Query.Sites)
                    {
                        const auto box = BoxOf(site.Area, 0.0);
                        track.Points.Add(glm::vec2(box->At(0.5 * box->U, 0.5 * box->V)));
                    }
                    track.HalfWidth = 0.05f;
                    Cover(track, m_Track, window);
                }
            }

            static Verdict CloseStations()
            {
                return Verdict::Refuse("The two stations stand too close together to level the ground under both. Make the line longer.");
            }

            Verdict HeldRefusal(const HeldGround& held, const PadSite& site) const
            {
                if (held.Record == m_Query.Record)
                    return CloseStations();
                glm::vec2 aLow{ 0.0f }, aHigh{ 0.0f }, bLow{ 0.0f }, bHigh{ 0.0f };
                Shape::Bounds(site.Area, aLow, aHigh);
                Shape::Bounds(held.Area, bLow, bHigh);
                const glm::dvec2 aCenter = 0.5 * glm::dvec2(aLow + aHigh);
                const glm::dvec2 bCenter = 0.5 * glm::dvec2(bLow + bHigh);
                const f64 cell = std::max(glm::length(m_Parcel.StepX), glm::length(m_Parcel.StepZ));
                const f64 current = glm::length(aCenter - bCenter);
                const f64 halfA = 0.5 * std::max(aHigh.x - aLow.x, aHigh.y - aLow.y) + m_Query.Rules.Margin;
                const f64 halfB = 0.5 * std::max(bHigh.x - bLow.x, bHigh.y - bLow.y);
                const f64 needed = std::max(std::ceil(current + 1.0), std::ceil(halfA + halfB + cell));
                return Verdict::Refuse(std::format("This would move the ground under another {}. Build at least {:.0f} m away from it.",
                                                   KindName(held.Kind), needed));
            }

            Verdict Level(const PadSite& site)
            {
                const auto box = BoxOf(site.Area, m_Query.Rules.Margin);
                if (!box)
                    return Fault("the footprint has invalid dimensions");
                const Footprint area = AreaOf(*box);
                if (!std::ranges::all_of(area.Points, [&](glm::vec2 corner)
                                         { return m_Parcel.Uv(corner).has_value(); }))
                    return Verdict::Refuse(std::format("The level ground of the {} would reach over the edge of the resort's land. Move it inside.", site.Name));
                Samples level;
                Cover(area, level);
                if (level.empty())
                    return Verdict::Refuse("This reaches over the edge of the resort's land. Move it inside.");
                ReadSurroundings(level);

                // The ground under the pad, read every metre or finer: its mean height
                // needs as much cut as fill.
                const auto columns = static_cast<i32>(std::max(4.0, std::ceil(box->U)));
                const auto rows = static_cast<i32>(std::max(4.0, std::ceil(box->V)));
                const f64 du = box->U / columns;
                const f64 dv = box->V / rows;
                const auto ground = [&](f64 u, f64 v) -> f64
                {
                    return m_Parcel.WorldHeightOf([&](u32 x, u32 z)
                                                  { return Height(x, z); }, glm::vec2(box->At(u, v)));
                };
                f64 sum = 0.0;
                f64 lowest = std::numeric_limits<f64>::infinity();
                f64 highest = -lowest;
                for (i32 j = 0; j < rows; ++j)
                {
                    for (i32 i = 0; i < columns; ++i)
                    {
                        sum += ground((i + 0.5) * du, (j + 0.5) * dv);
                    }
                }
                // The limits hold up to the margin's edge and at the field's own peaks.
                const auto extend = [&](f64 height)
                {
                    lowest = std::min(lowest, height);
                    highest = std::max(highest, height);
                };
                for (i32 j = 0; j <= rows; ++j)
                {
                    for (i32 i = 0; i <= columns; ++i)
                        extend(ground(i * du, j * dv));
                }
                for (const u32 sample : level)
                {
                    const glm::dvec2 from = glm::dvec2(m_Parcel.SampleAt(X(sample), Z(sample))) - box->Corner;
                    if (box->Outside(glm::dot(from, box->AlongU), glm::dot(from, box->AlongV)) <= 0.0)
                        extend(Metres(sample));
                }
                if (!std::isfinite(sum))
                    return Verdict::Refuse("Nothing can be built on this ground. Choose another place.");
                if (const f64 slope = site.MaxSlope > 0.0 ? SlopeUnder(*box, columns, rows) : 0.0; slope > site.MaxSlope)
                    return Verdict::Refuse(std::format("The ground is too steep for the {}: it slopes {:.0f} %, and {:.0f} % is the most. Choose a flatter place.", site.Name,
                                                       100.0 * slope, 100.0 * site.MaxSlope));
                f64 meanHeight = sum / (static_cast<f64>(rows) * columns);
                const HeldGround* joined = nullptr;
                f64 joinedHeight = 0.0;
                for (const u32 sample : level)
                {
                    const auto it = m_Held.find(sample);
                    if (it == m_Held.end())
                        continue;
                    const f64 here = Metres(sample);
                    if (!joined)
                    {
                        joined = it->second;
                        joinedHeight = here;
                    }
                    else if (std::abs(here - joinedHeight) > kJoinTolerance)
                        return HeldRefusal(*it->second, site);
                }

                const auto tryAtHeight = [&](f64 height, const HeldGround* against, const HeldGround*& hitHeld, f64& hitHeight) -> Verdict
                {
                    hitHeld = nullptr;
                    const f64 cut = std::max(0.0, highest - height);
                    const f64 fill = std::max(0.0, height - lowest);
                    for (const auto& [depth, most, work] : { std::tuple{ cut, m_Query.Rules.MaxCut, "cut" }, std::tuple{ fill, m_Query.Rules.MaxFill, "fill" } })
                    {
                        if (depth <= most + kLevelTolerance)
                            continue;
                        if (against && against->Record == m_Query.Record)
                            return CloseStations();
                        if (against)
                            return Verdict::Refuse(std::format("Level with the {} beside it, the {} needs a {:.1f} m {}, and {:.1f} m is the most. Build "
                                                               "farther away from it.",
                                                               KindName(against->Kind), site.Name, depth, work, most));
                        return Verdict::Refuse(std::format("The ground is too steep to level: the {} needs a {:.1f} m {}, and {:.1f} m is the most. Choose a flatter place.",
                                                           site.Name, depth, work, most));
                    }

                    GroundPad pad = PadOf(level);
                    pad.Level = static_cast<f32>(height);
                    pad.Cut = cut;
                    pad.Fill = fill;
                    f64 moved = 0.0;
                    const auto around = [](f64 step)
                    { return static_cast<i32>(std::ceil(kPricedBank / step)); };
                    for (i32 j = -around(dv); j < rows + around(dv); ++j)
                    {
                        for (i32 i = -around(du); i < columns + around(du); ++i)
                        {
                            const f64 u = (i + 0.5) * du;
                            const f64 v = (j + 0.5) * dv;
                            const f64 bank = box->Outside(u, v) * m_Query.Rules.MaxBank;
                            if (!m_Parcel.Uv(glm::vec2(box->At(u, v))))
                                continue;
                            const f64 here = ground(u, v);
                            if (std::isfinite(here))
                                moved += std::abs(here - std::clamp(here, height - bank, height + bank)) * du * dv;
                        }
                    }

                    std::map<u32, f32> offsets;
                    for (const u32 sample : level)
                    {
                        if (!m_Held.contains(sample) && std::abs(Metres(sample) - height) > kLevelTolerance)
                        {
                            if (auto verdict = Move(sample, height, offsets); !verdict.Accepted)
                                return verdict;
                        }
                    }
                    if (!offsets.empty())
                    {
                        pad.Moved = moved;
                        if (auto verdict = Bank(site, level, height, offsets, hitHeld, hitHeight); !verdict.Accepted)
                            return verdict;
                    }
                    Keep(level, offsets);
                    m_Result.Pads.Add(pad);
                    // The record's next site joins this one's level ground or keeps off it.
                    m_Own.push_back({ m_Query.Record, Kind::Lift, area });
                    return Verdict::Accept();
                };

                const HeldGround* adjacentLift = nullptr;
                f64 adjacentHeight = 0.0;
                if (!joined && m_Query.Sites.size() > 1)
                {
                    for (const u32 sample : level)
                    {
                        ForEachNeighbour(sample, [&](u32 next)
                                         {
                            if (adjacentLift || level.contains(next))
                                return;
                            if (const auto it = m_Held.find(next);
                                it != m_Held.end() && it->second->Kind == Kind::Lift && it->second->Record != m_Query.Record)
                            {
                                adjacentLift = it->second;
                                adjacentHeight = Metres(next);
                            } });
                        if (adjacentLift)
                            break;
                    }
                }

                const auto savedMoved = m_Moved;
                const HeldGround* bankHit = nullptr;
                f64 bankHitHeight = 0.0;
                if (adjacentLift)
                {
                    if (auto shared = tryAtHeight(adjacentHeight, adjacentLift, bankHit, bankHitHeight); shared.Accepted)
                        return shared;
                    m_Moved = savedMoved;
                    bankHit = nullptr;
                    bankHitHeight = 0.0;
                }
                Verdict verdict = tryAtHeight(joined ? joinedHeight : meanHeight, joined, bankHit, bankHitHeight);
                // Two side-by-side lift stations whose banks meet can share the neighbour station's level terrace.
                if (!verdict.Accepted && !joined && m_Query.Sites.size() > 1 && bankHit && bankHit->Kind == Kind::Lift && bankHit->Record != m_Query.Record)
                {
                    m_Moved = savedMoved;
                    const HeldGround* retryHit = nullptr;
                    f64 retryHitHeight = 0.0;
                    if (auto shared = tryAtHeight(bankHitHeight, bankHit, retryHit, retryHitHeight); shared.Accepted)
                        return shared;
                    m_Moved = savedMoved;
                }
                return verdict;
            }

            // Grades the ground around the level samples until it meets the mountain:
            // outwards from them, only as far as a bank would be steeper than allowed.
            Verdict Bank(const PadSite& site, const Samples& level, f64 height, std::map<u32, f32>& offsets,
                         const HeldGround*& hitHeld, f64& hitHeight)
            {
                TArray<glm::dvec2> rim;
                Samples seen = level;
                TArray<u32> open;
                for (const u32 sample : level)
                {
                    bool edge = false;
                    ForEachNeighbour(sample, [&](u32 next)
                                     {
                        if (level.contains(next))
                            return;
                        edge = true;
                        if (seen.insert(next).second)
                            open.Add(next); });
                    if (edge)
                        rim.Add(glm::dvec2(m_Parcel.SampleAt(X(sample), Z(sample))));
                }
                for (i32 k = 0; k < open.Num(); ++k)
                {
                    const u32 sample = open[k];
                    const glm::dvec2 at(m_Parcel.SampleAt(X(sample), Z(sample)));
                    f64 distance = std::numeric_limits<f64>::infinity();
                    for (const glm::dvec2 from : rim)
                        distance = std::min(distance, glm::length(at - from));
                    const f64 steepest = m_Track.contains(sample) ? std::min(m_Query.TrackGradient, m_Query.Rules.MaxBank) : m_Query.Rules.MaxBank;
                    const f64 here = Metres(sample);
                    const f64 banked = std::clamp(here, height - steepest * distance, height + steepest * distance);
                    if (std::abs(here - banked) <= kLevelTolerance)
                        continue;
                    if (const auto held = m_Held.find(sample); held != m_Held.end())
                    {
                        hitHeld = held->second;
                        hitHeight = here;
                        return HeldRefusal(*held->second, site);
                    }
                    if (distance > kMaxBankReach)
                        return Verdict::Refuse(std::format("The ground beside the {} is too steep to level. Choose a flatter place.", site.Name));
                    if (auto verdict = Move(sample, banked, offsets); !verdict.Accepted)
                        return verdict;
                    ForEachNeighbour(sample, [&](u32 next)
                                     {
                        if (seen.insert(next).second)
                            open.Add(next); });
                }
                return Verdict::Accept();
            }

            // The cells the level samples bound, as the preview draws them.
            [[nodiscard]] GroundPad PadOf(const Samples& level) const
            {
                glm::uvec2 low(std::numeric_limits<u32>::max()), high(0);
                for (const u32 sample : level)
                {
                    low = glm::min(low, glm::uvec2(X(sample), Z(sample)));
                    high = glm::max(high, glm::uvec2(X(sample), Z(sample)));
                }
                GroundPad pad;
                const glm::vec2 across = m_Parcel.StepX * static_cast<f32>(high.x - low.x);
                const glm::vec2 along = m_Parcel.StepZ * static_cast<f32>(high.y - low.y);
                pad.Center = m_Parcel.SampleAt(low.x, low.y) + 0.5f * (across + along);
                pad.Size = { glm::length(across), glm::length(along) };
                pad.AxisX = glm::normalize(m_Parcel.StepX);
                return pad;
            }

            // The site's delta, and the records whose moved ground it is built on.
            void Keep(const Samples& level, const std::map<u32, f32>& offsets)
            {
                const auto source = [&](u32 sample)
                {
                    m_Parcel.ForEachDeltaAt(m_Overlay, X(sample), Z(sample), [&](const MovedGround& moved)
                                            {
                        if (!moved.Kept)
                            AddUnique(m_Result.Sources, moved.Record); });
                };
                for (const u32 sample : level)
                    source(sample);
                if (offsets.empty())
                    return;
                glm::uvec2 low(std::numeric_limits<u32>::max()), high(0);
                for (const auto& [sample, offset] : offsets)
                {
                    source(sample);
                    low = glm::min(low, glm::uvec2(X(sample), Z(sample)));
                    high = glm::max(high, glm::uvec2(X(sample), Z(sample)));
                }
                TerrainDelta delta;
                delta.X0 = low.x;
                delta.Z0 = low.y;
                delta.Width = high.x - low.x + 1;
                delta.Depth = high.y - low.y + 1;
                delta.Offsets.SetNumZeroed(static_cast<i32>(delta.Width * delta.Depth));
                for (const auto& [sample, offset] : offsets)
                    delta.Offsets[static_cast<i32>((Z(sample) - low.y) * delta.Width + (X(sample) - low.x))] = offset;
                m_Result.Deltas.Add(std::move(delta));
            }

            const Parcel& m_Parcel;
            const Overlay& m_Overlay;
            const PadQuery& m_Query;
            PadResult& m_Result;
            std::map<u32, f32> m_Moved; // samples moved so far, their height now
            std::map<u32, const HeldGround*> m_Held;
            std::list<HeldGround> m_Own; // the earlier sites; m_Held points into it
            Samples m_Track;
        };
    } // namespace

    GameCommandVerdict BuildPads(const Scene& scene, const KestrelConstructionComponent& site, const PadQuery& query, PadResult& result,
                                 TerrainRead read)
    {
        result = {};
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache& ground)
                          {
            const Overlay overlay = MakeOverlay(site, ground, { query.Record, nullptr });
            return PadBuilder(parcel, overlay, query, result).Build(); });
    }

    GameCommandVerdict AddGroundSources(const Scene& scene, const KestrelConstructionComponent& site, std::span<const Footprint> areas,
                                        u64 record, TArray<u64>& sources, TerrainRead read)
    {
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache& ground)
                          {
            const Overlay overlay = MakeOverlay(site, ground, { record, nullptr });
            for (const Footprint& area : areas)
            {
                (void)ForEachCoveredCell(parcel, area, [&](u32 x, u32 z)
                                         {
                    for (const u32 cornerZ : { z, z + 1 })
                    {
                        for (const u32 cornerX : { x, x + 1 })
                            parcel.ForEachDeltaAt(overlay, cornerX, cornerZ, [&](const MovedGround& moved)
                                                  {
                                if (!moved.Kept)
                                    AddUnique(sources, moved.Record); });
                    }
                    return Verdict::Accept(); }, true);
            }
            return Verdict::Accept(); });
    }

    GameCommandVerdict MovedSamples(const Scene& scene, const KestrelConstructionComponent& site, const TArray<TerrainDelta>& deltas,
                                    TArray<u32>& samples, TerrainRead read)
    {
        samples.Reset();
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache&)
                          {
            for (const TerrainDelta& delta : deltas)
                ForEachMovedSample(delta, parcel.Resolution, [&](u32 sample, f32)
                                   { samples.Add(sample); });
            std::sort(samples.begin(), samples.end());
            samples.SetNum(static_cast<i32>(std::unique(samples.begin(), samples.end()) - samples.begin()));
            return Verdict::Accept(); });
    }

    void ProjectGround(Scene& scene, KestrelConstructionComponent& site)
    {
        auto entity = FindTerrain(scene, site);
        if (!entity)
            return;
        auto& terrain = entity->GetComponent<TerrainComponent>();
        auto& projected = site.ProjectedGround;
        const auto fieldOf = [&]
        { return terrain.m_TerrainData ? terrain.m_TerrainData->GetRuntimeId() : u64{ 0 }; };
        if (projected.Stamp == site.EffectStamp && projected.Field == fieldOf())
            return;
        // Another field (a load, a regenerated terrain) starts as it was authored.
        if (projected.Field != fieldOf())
            projected.Regions.Reset();

        TArray<glm::uvec4> present;
        for (const Record& record : site.Records)
        {
            if (!record.Present)
                continue;
            for (const TerrainDelta& delta : record.Terrain)
                present.Add({ delta.X0, delta.Z0, delta.Width, delta.Depth });
        }
        for (const KeptGround& kept : site.Kept)
            present.Add({ kept.Delta.X0, kept.Delta.Z0, kept.Delta.Width, kept.Delta.Depth });
        if (present.IsEmpty() && projected.Regions.IsEmpty())
        {
            projected.Field = fieldOf();
            projected.Stamp = site.EffectStamp;
            return;
        }

        // The regions that differ, and their heights one region after another.
        TArray<glm::uvec4> edits;
        TArray<f32> heights;
        bool fits = true;
        const auto read = WithParcel(scene, site, TerrainRead::Preview, [&](const Parcel& parcel, GroundCache& ground)
                                     {
            (void)MakeOverlay(site, ground, {}); // composes the ground
            // Without a renderer nothing has built a field for a terrain that has no
            // height map: physics then stands on one generated for it alone.
            if (!terrain.m_TerrainData && terrain.m_HeightmapPath.empty())
                terrain.m_TerrainData = TerrainData::FromCPUHeights(parcel.Resolution, ground.Heights);
            fits = !terrain.m_TerrainData || terrain.m_TerrainData->GetResolution() == parcel.Resolution;
            if (!fits)
                return Verdict::Accept();
            const TArray<f32>& drawn = terrain.m_TerrainData ? terrain.m_TerrainData->GetHeightData() : ground.Heights;
            const auto add = [&](const glm::uvec4& region)
            {
                // The overlay leaves out such a delta too.
                if (region.x + region.z > parcel.Resolution || region.y + region.w > parcel.Resolution)
                {
                    fits = false;
                    return;
                }
                const i32 start = heights.Num();
                bool differs = false;
                for (u32 z = 0; z < region.w; ++z)
                {
                    const auto row = static_cast<i32>((region.y + z) * parcel.Resolution + region.x);
                    differs = differs || std::memcmp(&drawn[row], &ground.Composed[row], region.z * sizeof(f32)) != 0;
                    heights.Append(&ground.Composed[row], static_cast<i32>(region.z));
                }
                if (differs)
                    edits.Add(region);
                else
                    heights.SetNum(start);
            };
            for (const glm::uvec4& region : projected.Regions)
                add(region);
            for (const glm::uvec4& region : present)
                add(region);
            return Verdict::Accept(); });
        if (!read.Accepted)
            return; // The terrain is not readable yet: the next step asks again.
        std::span<const f32> rest(heights.GetData(), static_cast<sizet>(heights.Num()));
        for (const glm::uvec4& region : edits)
        {
            const sizet count = static_cast<sizet>(region.z) * region.w;
            if (!scene.EditTerrainHeights(*entity, region.x, region.y, region.z, region.w, rest.first(count)))
                fits = false;
            rest = rest.subspan(count);
        }
        if (!fits)
            OLO_ERROR("[Kestrel.Construction] The parcel's terrain refused the levelled ground: the drawn and the built ground differ.");
        projected.Field = fieldOf();
        projected.Stamp = site.EffectStamp;
        projected.Regions = std::move(present);
    }

    namespace
    {
        // A convex polygon as corridors along its longest side, each through the
        // middle of its strip: their edge is within half a strip of the polygon's.
        // Corners that enclose no ground add none.
        void AddStrips(std::span<const glm::dvec2> corners, TArray<ForestCorridor>& corridors)
        {
            const auto next = [&](sizet i)
            { return corners[(i + 1) % corners.size()]; };
            glm::dvec2 longest(0.0);
            for (sizet i = 0; i < corners.size(); ++i)
            {
                if (const glm::dvec2 side = next(i) - corners[i]; glm::length(side) > glm::length(longest))
                    longest = side;
            }
            if (corners.size() < 3 || !(glm::length(longest) > 0.0))
                return;
            const glm::dvec2 along = longest / glm::length(longest);
            const glm::dvec2 across(-along.y, along.x);
            f64 low = std::numeric_limits<f64>::max();
            f64 high = std::numeric_limits<f64>::lowest();
            for (const glm::dvec2 corner : corners)
            {
                low = std::min(low, glm::dot(corner, across));
                high = std::max(high, glm::dot(corner, across));
            }
            constexpr f64 kWidestStrip = 4.0;
            const f64 strips = std::max(1.0, std::ceil((high - low) / kWidestStrip));
            if (!(strips <= 100'000.0))
                return;
            const f64 width = (high - low) / strips;
            for (f64 strip = 0.5; strip < strips; strip += 1.0)
            {
                const f64 middle = low + strip * width;
                f64 from = std::numeric_limits<f64>::max();
                f64 to = std::numeric_limits<f64>::lowest();
                for (sizet i = 0; i < corners.size(); ++i)
                {
                    const f64 a = glm::dot(corners[i], across) - middle;
                    const f64 b = glm::dot(next(i), across) - middle;
                    if ((a < 0.0) == (b < 0.0))
                        continue;
                    const f64 at = glm::dot(glm::mix(corners[i], next(i), a / (a - b)), along);
                    from = std::min(from, at);
                    to = std::max(to, at);
                }
                if (from <= to)
                    corridors.Add({ glm::vec2(along * from + across * middle), glm::vec2(along * to + across * middle), static_cast<f32>(width) });
            }
        }

        // One stretch of a corridor whose half width changes evenly along it, as
        // pieces of one width that miss the edge by at most a quarter metre.
        void AddStretch(glm::dvec2 from, glm::dvec2 to, f64 startHalf, f64 endHalf, f64 scale, TArray<ForestCorridor>& corridors)
        {
            const f64 pieces = std::max(1.0, std::ceil(std::abs(endHalf - startHalf) / 0.5));
            for (f64 piece = 0.0; piece < pieces; piece += 1.0)
            {
                corridors.Add({ glm::vec2(glm::mix(from, to, piece / pieces)), glm::vec2(glm::mix(from, to, (piece + 1.0) / pieces)),
                                static_cast<f32>(2.0 * scale * glm::mix(startHalf, endHalf, (piece + 0.5) / pieces)) });
            }
        }
    } // namespace

    namespace
    {
        // The ground without trees, as corridors in terrain metres.
        void CollectClearings(const Parcel& parcel, const KestrelConstructionComponent& site, TArray<ForestCorridor>& corridors)
        {
            const glm::dvec2 size(parcel.Terrain->m_WorldSizeX, parcel.Terrain->m_WorldSizeZ);
            const auto local = [&](glm::vec2 point)
            { return glm::dvec2(parcel.LocalUv(point)) * size; };
            // Local metres per world metre, 1 unless the terrain is scaled.
            const f64 scale = 0.01 * glm::length(local(parcel.Origin + glm::vec2(100.0f, 0.0f)) - local(parcel.Origin));
            const auto polygon = [&](const Footprint& area)
            {
                std::array<glm::dvec2, kMaxShapePoints> corners{};
                const auto count = static_cast<sizet>(area.Points.Num());
                if (count > corners.size())
                    return;
                for (i32 i = 0; i < area.Points.Num(); ++i)
                    corners[i] = local(area.Points[i]);
                AddStrips(std::span(corners).first(count), corridors);
            };
            const auto clear = [&](const Record& record)
            {
                const bool trail = record.Trail.Piste != 0;
                for (const Footprint& area : record.Forest.Areas)
                    polygon(area);
                const Footprint& shape = record.Shape;
                if (record.Kind == Kind::Clear && !shape.IsCorridor())
                    polygon(shape);
                if ((!trail && !(record.Kind == Kind::Clear && shape.IsCorridor())) ||
                    (trail && record.Trail.WidthsCm.Num() != shape.Points.Num()))
                    return;
                if (trail)
                {
                    // Along the curve it runs, not from corner to corner (#2206).
                    const auto knots = TraceTrail(record).Knots;
                    for (i32 i = 1; i < knots.Num(); ++i)
                        AddStretch(local(knots[i - 1].Position), local(knots[i].Position), knots[i - 1].HalfWidth, knots[i].HalfWidth, scale, corridors);
                    return;
                }
                for (i32 i = 1; i < shape.Points.Num(); ++i)
                    AddStretch(local(shape.Points[i - 1]), local(shape.Points[i]), shape.HalfWidth, shape.HalfWidth, scale, corridors);
            };
            // No trees on the start valley's road, at its coach stop and in its village (#2209).
            if (Arrival::Of(&site))
            {
                Arrival::ForEachOpening([&](std::span<const glm::vec2> line, f32 halfWidth)
                                        {
                    for (sizet i = 1; i < line.size(); ++i)
                        AddStretch(local(line[i - 1]), local(line[i]), halfWidth, halfWidth, scale, corridors); });
            }
            for (const Record& record : site.Records)
            {
                if (!record.Present || (record.Trail.Piste == 0 && record.Kind != Kind::Clear && record.Forest.Areas.IsEmpty()))
                    continue;
                // The terrain takes all corridors or none: one record's bad ground
                // must not keep the trees on every other's.
                const i32 first = corridors.Num();
                clear(record);
                const i32 added = corridors.Num() - first;
                for (i32 i = corridors.Num() - 1; i >= first; --i)
                {
                    if (!corridors[i].IsValid())
                        corridors.RemoveAt(i);
                }
                if (added == 0 || corridors.Num() - first != added)
                    OLO_ERROR("[Kestrel.Construction] Record {} has ground that cannot be cleared: trees stay on it.", record.Id);
            }
        }

        ForestProjection ProjectionOf(const KestrelConstructionComponent& site, const TerrainData* field)
        {
            return { field ? field->GetRuntimeId() : u64{ 0 }, site.EffectStamp, Arrival::Of(&site) != nullptr };
        }
    } // namespace

    void ProjectForest(Scene& scene, KestrelConstructionComponent& site)
    {
        auto entity = FindTerrain(scene, site);
        if (!entity)
            return;
        auto& field = entity->GetComponent<TerrainComponent>().m_TerrainData;
        const ForestProjection projection = ProjectionOf(site, field.get());
        if (!field || site.ProjectedForest == projection)
            return;
        TArray<ForestCorridor> corridors;
        const auto read = WithParcel(scene, site, TerrainRead::Preview, [&](const Parcel& parcel, GroundCache&)
                                     {
            CollectClearings(parcel, site, corridors);
            return Verdict::Accept(); });
        if (!read.Accepted)
            return; // The terrain is not readable yet: the next step asks again.
        if (!field->SetForestClearings({ corridors.GetData(), static_cast<sizet>(corridors.Num()) }))
        {
            OLO_ERROR("[Kestrel.Construction] The terrain refused the cleared ground: its trees stay.");
            return; // Not projected: the next step asks again.
        }
        site.ProjectedForest = projection;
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
                return Verdict::Refuse("This area is too small to clear. Draw a larger one.");
            std::sort(delta.Samples.begin(), delta.Samples.end());
            const f64 cellArea = std::abs(static_cast<f64>(parcel.StepX.x) * parcel.StepZ.y - static_cast<f64>(parcel.StepX.y) * parcel.StepZ.x);
            area = static_cast<f64>(delta.Samples.Num()) * cellArea;
            return Verdict::Accept(); });
    }

    namespace
    {
        // Empty outside the parcel.
        std::optional<f32> HeightOn(const Parcel& parcel, const Overlay& overlay, glm::vec2 point, CellShape shape)
        {
            if (!parcel.Uv(point))
                return std::nullopt;
            const f32 value = parcel.WorldHeight(overlay, point, shape);
            return std::isfinite(value) ? std::optional(value) : std::nullopt;
        }
    } // namespace

    std::optional<f32> ReadGroundHeight(const Scene& scene, const KestrelConstructionComponent& site, glm::vec2 point, TerrainRead read)
    {
        std::optional<f32> height;
        (void)WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache& ground)
                         {
            height = HeightOn(parcel, MakeOverlay(site, ground, {}), point, CellShape::Bilinear);
            return Verdict::Accept(); });
        return height;
    }

    std::optional<f32> ReadDrawnHeight(const Scene& scene, const KestrelConstructionComponent& site, glm::vec2 point)
    {
        std::optional<f32> height;
        (void)WithDrawnHeights(scene, site, [&](const GroundHeightQuery& ground)
                               { height = ground(point); });
        return height;
    }

    GameCommandVerdict WithDrawnHeights(const Scene& scene, const KestrelConstructionComponent& site, const DrawnGroundVisitor& body)
    {
        return WithParcel(scene, site, TerrainRead::Preview, [&](const Parcel& parcel, GroundCache& ground)
                          {
            const auto overlay = MakeOverlay(site, ground, {});
            body([&](glm::vec2 point)
                 { return HeightOn(parcel, overlay, point, CellShape::Drawn); });
            return Verdict::Accept(); });
    }

    GameCommandVerdict WithGroundHeights(const Scene& scene, const KestrelConstructionComponent& site, TerrainRead read,
                                         const GroundVisitor& body, const GroundChange& change)
    {
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache& ground)
                          {
            const auto overlay = MakeOverlay(site, ground, change);
            const GroundHeightQuery query = [&](glm::vec2 point)
            { return HeightOn(parcel, overlay, point, CellShape::Bilinear); };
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
                                return Fault("the ground under the crossing is not finite");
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
            const Overlay overlay{ &untouched, {}, true }; // changed: not the composed ground, which has the gradings
            body([&](glm::vec2 point) -> std::optional<f32>
                 {
                if (!parcel.Uv(point))
                    return std::nullopt;
                const f32 value = parcel.WorldHeight(overlay, point);
                return std::isfinite(value) ? std::optional(value) : std::nullopt; });
            return Verdict::Accept(); });
    }

    void ProjectTrails(const Scene& scene, KestrelConstructionComponent& site)
    {
        auto entity = FindTerrain(scene, site);
        if (!entity || !entity->HasComponent<FoliageComponent>())
            return;
        const auto& material = entity->GetComponent<TerrainComponent>().m_Material;
        auto& renderer = entity->GetComponent<FoliageComponent>().m_Renderer;
        if (!renderer || !material || !material->HasCPUSplatmaps())
            return;
        const TrailProjection projection{ RefUtils::LiveGeneration(renderer.get()), material->GetSplatmapResolution(), Arrival::Of(&site) != nullptr };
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
                auto knots = TraceTrail(row).Knots;
                const i32 n = knots.Num();
                f64 taper = 0.0;
                for (i32 i = 0; i < n; ++i)
                {
                    const f64 run = i ? glm::length(glm::dvec2(knots[i].Position) - glm::dvec2(knots[i - 1].Position)) : 0.0;
                    if (run > 0.0)
                        taper = std::max(taper, std::abs(static_cast<f64>(knots[i].HalfWidth) - knots[i - 1].HalfWidth) / run);
                }
                const auto pad = static_cast<f32>(corner * (1.0 + taper));
                for (i32 i = 0; i < n; ++i)
                    knots[i].HalfWidth += pad;
                if (!CorridorMask::Rasterize(grid, { field.GetData(), static_cast<sizet>(count) }, { knots.GetData(), static_cast<sizet>(n) }))
                    return Fault("a trail could not be projected onto the forest mask");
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

    namespace
    {
        // What the present records have cleared inside a rectangle. A lift's quote asks at thousands of
        // points on every move of the mouse, so the pistes are traced once for all of them.
        struct ClearedGround
        {
            std::vector<const Record*> Samples;
            std::vector<const Footprint*> Areas;
            std::vector<std::pair<CorridorMask::Knot, CorridorMask::Knot>> Edges;

            ClearedGround(const Overlay& overlay, const KestrelConstructionComponent& site, glm::vec2 low, glm::vec2 high, u64 exclude = 0, bool forGood = false)
            {
                const auto counts = [&](const Record& row)
                { return row.Id != exclude && (!forGood || row.EverOpened); };
                const auto meets = [&](glm::vec2 from, glm::vec2 to)
                { return glm::all(glm::lessThanEqual(from, high)) && glm::all(glm::greaterThanEqual(to, low)); };
                const auto edge = [&](const CorridorMask::Knot& from, const CorridorMask::Knot& to)
                {
                    const f32 reach = std::max(from.HalfWidth, to.HalfWidth) + 0.1f;
                    if (meets(glm::min(from.Position, to.Position) - reach, glm::max(from.Position, to.Position) + reach))
                        Edges.emplace_back(from, to);
                };
                for (const Record* clear : overlay.Set->Clears)
                {
                    if (counts(*clear))
                        Samples.push_back(clear);
                }
                if (Arrival::Of(&site))
                {
                    Arrival::ForEachOpening([&](std::span<const glm::vec2> line, f32 halfWidth)
                                            {
                        for (sizet i = 1; i < line.size(); ++i)
                            edge({ line[i - 1], halfWidth }, { line[i], halfWidth }); });
                }
                for (const Record& row : site.Records)
                {
                    if (!row.Present || !counts(row))
                        continue;
                    for (const Footprint& area : row.Forest.Areas)
                    {
                        glm::vec2 from{ 0.0f }, to{ 0.0f };
                        Shape::Bounds(area, from, to);
                        if (meets(from, to))
                            Areas.push_back(&area);
                    }
                    if (!row.Trail.Piste)
                        continue;
                    const auto knots = TraceTrail(row).Knots;
                    for (i32 i = 1, n = knots.Num(); i < n; ++i)
                        edge(knots[i - 1], knots[i]);
                }
            }

            // Whether the point, which lies on the parcel at `uv`, is among it.
            [[nodiscard]] bool Has(const Parcel& parcel, glm::vec2 point, glm::vec2 uv) const
            {
                const auto cell = glm::uvec2(glm::round(uv * static_cast<f32>(parcel.Resolution - 1)));
                const u32 index = parcel.Index(cell.x, cell.y);
                return std::ranges::any_of(Samples, [&](const Record* clear)
                                           { return Clears(*clear, index); }) ||
                       std::ranges::any_of(Areas, [&](const Footprint* area)
                                           { return Shape::Contains(*area, point); }) ||
                       std::ranges::any_of(Edges, [&](const auto& edge)
                                           { return CorridorMask::DistanceToEdge(point, edge.first, edge.second) <= 0.0; });
            }
        };

        // Whether the mountain has trees at a place, whoever has cleared it since: the forest mask, and a
        // tree layer that grows there (FoliagePlacement). Without either, trees are everywhere.
        class NaturalForest
        {
          public:
            NaturalForest(Entity entity, const Parcel& parcel, GroundCache& ground)
                : m_Parcel(parcel), m_Ground(ground), m_Terrain(entity.GetComponent<TerrainComponent>())
            {
                ForestKey key;
                if (entity.HasComponent<FoliageComponent>())
                {
                    key.Kinds.emplace();
                    for (const auto& layer : entity.GetComponent<FoliageComponent>().m_Layers)
                    {
                        // Grass and bushes round the camera (CoverRadius) are no forest: ForestCanopy's rule.
                        if (layer.Enabled && layer.FollowsForest && !(layer.CoverRadius > 0.0f) && layer.Density > 0.0f)
                            key.Kinds->Add(layer);
                    }
                }
                const auto* data = m_Terrain.m_TerrainData.Raw();
                if (data && data->GetRecipe() && data->GetRecipe()->Forest && data->GetRecipe()->Forest->IsValid())
                    m_Mask = &*data->GetRecipe()->Forest;
                else if (ground.Forest && ground.Forest->IsValid())
                    m_Mask = &*ground.Forest;
                // The mountain does not change under a game, but the editor can change its forest.
                key.HasMask = m_Mask != nullptr;
                if (m_Mask)
                    key.Mask = *m_Mask;
                if (!ground.TreesKey || !(*ground.TreesKey == key) || ground.Trees.size() > kMostRemembered)
                {
                    ground.Trees.clear();
                    ground.TreesKey = std::move(key);
                }
            }

            // Read at the nearest whole metre and remembered: a line that is being drawn sweeps over the
            // same ground frame after frame, and the mask is dear to read.
            [[nodiscard]] bool At(glm::vec2 point)
            {
                const auto x = static_cast<i32>(std::lround(point.x)), z = static_cast<i32>(std::lround(point.y));
                const u64 key = static_cast<u64>(static_cast<u32>(x)) << 32u | static_cast<u32>(z);
                const auto [it, unknown] = m_Ground.Trees.try_emplace(key, false);
                if (unknown)
                    it->second = Read(glm::vec2(x, z));
                return it->second;
            }

          private:
            static constexpr sizet kMostRemembered = 1u << 18;

            [[nodiscard]] f32 Height(u32 x, u32 z) const
            {
                return m_Ground.Heights[static_cast<i32>(z * m_Ground.Resolution + x)];
            }

            [[nodiscard]] bool Read(glm::vec2 point) const
            {
                const glm::vec2 uv = m_Parcel.LocalUv(point);
                if (m_Mask)
                {
                    ForestGround ground;
                    ground.Heights = { m_Ground.Heights.GetData(), static_cast<sizet>(m_Ground.Heights.Num()) };
                    ground.Resolution = m_Ground.Resolution;
                    ground.Size = { m_Terrain.m_WorldSizeX, m_Terrain.m_WorldSizeZ, m_Terrain.m_HeightScale };
                    if (m_Mask->Weight(uv * glm::vec2(m_Terrain.m_WorldSizeX, m_Terrain.m_WorldSizeZ), ground) <= 0.0f)
                        return false;
                }
                const auto& kinds = m_Ground.TreesKey->Kinds;
                if (!kinds)
                    return true;
                const u32 last = m_Ground.Resolution - 1;
                const glm::vec2 cell = glm::round(glm::clamp(uv, 0.0f, 1.0f) * static_cast<f32>(last));
                const auto x = static_cast<u32>(cell.x), z = static_cast<u32>(cell.y);
                const u32 left = x > 0 ? x - 1 : x, right = std::min(x + 1, last);
                const u32 up = z > 0 ? z - 1 : z, down = std::min(z + 1, last);
                const f32 width = static_cast<f32>(right - left) * m_Terrain.m_WorldSizeX / static_cast<f32>(last);
                const f32 depth = static_cast<f32>(down - up) * m_Terrain.m_WorldSizeZ / static_cast<f32>(last);
                const glm::vec2 rise(Height(right, z) - Height(left, z), Height(x, down) - Height(x, up));
                const glm::vec2 slope = rise * m_Terrain.m_HeightScale / glm::max(glm::vec2(width, depth), 1.0e-4f);
                const f32 height = Height(x, z), upright = 1.0f / std::sqrt(1.0f + glm::dot(slope, slope));
                return std::ranges::any_of(*kinds, [&](const FoliageLayer& layer)
                                           { return FoliagePlacement::HabitatSuitability(layer, height * m_Terrain.m_HeightScale, height, upright) > 0.0f; });
            }

            const Parcel& m_Parcel;
            GroundCache& m_Ground;
            const TerrainComponent& m_Terrain;
            const ForestMask* m_Mask = nullptr;
        };
    } // namespace

    bool ReadForestCleared(const Scene& scene, const KestrelConstructionComponent& site, glm::vec2 point)
    {
        bool cleared = false;
        (void)WithParcel(scene, site, TerrainRead::Preview, [&](const Parcel& parcel, GroundCache& ground)
                         {
            if (const auto uv = parcel.Uv(point))
                cleared = ClearedGround(MakeOverlay(site, ground, {}), site, point, point).Has(parcel, point, *uv);
            return Verdict::Accept(); });
        return cleared;
    }

    bool ReadStandingTrees(const Scene& scene, const KestrelConstructionComponent& site, glm::vec2 centre, f32 reach, TArray<StandingTree>& trees)
    {
        // Below this a plant hides neither the sun nor the view.
        constexpr f32 kTreeMetres = 3.0f;
        // A spruce's crown at its foot, as a share of its height.
        constexpr f32 kCrown = 0.14f;
        trees.Reset();
        const auto entity = FindTerrain(scene, site);
        if (!entity || !entity->HasComponent<FoliageComponent>())
            return true;
        const auto& foliage = entity->GetComponent<FoliageComponent>();
        if (!foliage.m_Enabled)
            return true;
        const auto& field = entity->GetComponent<TerrainComponent>().m_TerrainData;
        if (!field)
            return false;
        if (field->GetResolution() < 2)
            return true;
        (void)WithParcel(scene, site, TerrainRead::Preview, [&](const Parcel& parcel, GroundCache& ground)
                         {
            const auto& terrain = *parcel.Terrain;
            FoliagePlacement::MaskSnapshot masks = FoliagePlacement::BorrowMasks(terrain.m_Material.get(), field.get());
            // The same trees whether the newest clearing has reached the terrain yet or not.
            if (site.ProjectedForest != ProjectionOf(site, field.get()))
            {
                masks.Clearings.Reset();
                CollectClearings(parcel, site, masks.Clearings);
            }
            const glm::vec2 middle = parcel.LocalUv(centre) * parcel.Extent, around = parcel.UvReach(reach) * parcel.Extent;
            // On the ground as nature made it: a building's levelled ground is flat enough for trees that did not
            // stand on the slope, and they must not take the sun its preview promised.
            TArray<FoliagePlacement::Placement> plants;
            for (i32 layer = 0; layer < foliage.m_Layers.Num(); ++layer)
            {
                const FoliageLayer& species = foliage.m_Layers[layer];
                if (!species.FollowsForest || !(species.Density > 0.0f) || species.MaxHeight < kTreeMetres)
                    continue;
                const f32 spacing = FoliagePlacement::SpacingForDensity(species.Density);
                const TArray<FoliagePlacement::CellWindow> window{ { glm::uvec2(glm::max(glm::floor((middle - around) / spacing), 0.0f)),
                                                                     glm::uvec2(glm::max(glm::ceil((middle + around) / spacing), 0.0f)) } };
                FoliagePlacement::GenerateCells(species, static_cast<u32>(layer), ground.Heights, parcel.Resolution, masks,
                                                parcel.Extent.x, parcel.Extent.y, terrain.m_HeightScale, window, plants);
            }
            for (const auto& plant : plants)
            {
                const f32 height = plant.m_Row.RotationHeight.y * plant.m_Row.PositionScale.w;
                const glm::vec3 foot(parcel.Frame.Model * glm::vec4(glm::vec3(plant.m_Row.PositionScale), 1.0f));
                if (height >= kTreeMetres && glm::distance(glm::vec2(foot.x, foot.z), centre) <= reach)
                    trees.Add({ foot, height, kCrown * height });
            }
            return Verdict::Accept(); });
        return true;
    }

    GameCommandVerdict MeasureLiftClearing(const Scene& scene, const KestrelConstructionComponent& site, u64 exclude,
                                           std::span<const Footprint> areas, f64& clearedArea, TerrainRead read)
    {
        clearedArea = 0.0;
        if (areas.empty())
            return Verdict::Accept();
        return WithParcel(scene, site, read, [&](const Parcel& parcel, GroundCache& ground)
                          {
            const auto entity = FindTerrain(scene, site);
            if (!entity)
                return Verdict::Accept();
            glm::vec2 low(std::numeric_limits<f32>::max()), high(std::numeric_limits<f32>::lowest());
            for (const Footprint& area : areas)
            {
                glm::vec2 from{ 0.0f }, to{ 0.0f };
                Shape::Bounds(area, from, to);
                low = glm::min(low, from);
                high = glm::max(high, to);
            }
            // What can still be undone for a full refund makes nothing cheaper: undone, it would leave the
            // ground this lift keeps cleared paid for by nobody.
            const ClearedGround cleared(MakeOverlay(site, ground, { exclude, nullptr }), site, low, high, exclude, true);
            NaturalForest forest(*entity, parcel, ground);
            for (sizet index = 0; index < areas.size(); ++index)
            {
                const auto box = BoxOf(areas[index], 0.0);
                if (!box)
                    continue;
                constexpr f64 kSampleStep = 2.0;
                const auto columns = static_cast<i32>(std::max(2.0, std::ceil(box->U / kSampleStep)));
                const auto rows = static_cast<i32>(std::max(2.0, std::ceil(box->V / kSampleStep)));
                const f64 du = box->U / columns;
                const f64 dv = box->V / rows;
                i32 trees = 0;
                for (i32 j = 0; j < rows; ++j)
                {
                    for (i32 i = 0; i < columns; ++i)
                    {
                        const glm::vec2 point(box->At((i + 0.5) * du, (j + 0.5) * dv));
                        const auto uv = parcel.Uv(point);
                        // Ground two of the areas share is paid for once.
                        if (uv && !std::ranges::any_of(areas.first(index), [&](const Footprint& earlier)
                                                       { return Shape::Contains(earlier, point); }) &&
                            forest.At(point) && !cleared.Has(parcel, point, *uv))
                            ++trees;
                    }
                }
                clearedArea += trees * du * dv;
            }
            return Verdict::Accept(); });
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
        hash.WriteU64(MakeOverlay(site, *site.Ground, {}).Key);
        return hash.Finish();
    }

    u64 ReadHeightFingerprintWhere(const Scene& scene, const KestrelConstructionComponent& site, const std::function<bool(glm::vec2, glm::vec2)>& reads)
    {
        u64 out = 0;
        (void)WithParcel(scene, site, TerrainRead::Preview, [&](const Parcel& parcel, GroundCache& ground)
                         {
            CanonicalHasher hash;
            hash.WriteU64(ground.HeightFingerprint);
            (void)MakeOverlay(site, ground, {});
            for (const MovedGround& moved : ground.Effects.Moved)
            {
                // The cells next to a moved sample slope with it.
                const TerrainDelta& delta = *moved.Delta;
                const glm::vec2 from = parcel.SampleAt(delta.X0, delta.Z0) - parcel.StepX - parcel.StepZ;
                const glm::vec2 x = static_cast<f32>(delta.Width + 1) * parcel.StepX, z = static_cast<f32>(delta.Depth + 1) * parcel.StepZ;
                const glm::vec2 low = glm::min(glm::min(from, from + x), glm::min(from + z, from + x + z));
                const glm::vec2 high = glm::max(glm::max(from, from + x), glm::max(from + z, from + x + z));
                if (reads(low, high))
                    HashDelta(hash, delta);
            }
            out = hash.Finish();
            return Verdict::Accept(); });
        return out;
    }

    bool ReadParcelGradients(const Scene& scene, const KestrelConstructionComponent& site, TArray<f32>& percent, u32& cells,
                             std::string& reason)
    {
        cells = 0;
        percent.Reset();
        const auto entity = FindTerrain(scene, site);
        if (!entity)
        {
            reason = "There is no ground here to measure.";
            return false;
        }
        const auto& terrain = entity->GetComponent<TerrainComponent>();
        const auto frame = AuthoredFrame(scene, *entity, site);
        if (NeedsBakedTerrain(terrain) || !frame || !ValidMapping(*frame, terrain))
        {
            reason = "The ground here cannot be measured.";
            return false;
        }
        // Gradients are measured in the world, as placement measures them: the local
        // surface normal through the frame's normal matrix, so a scaled or rotated
        // terrain reports its world slope.
        const glm::mat4 inverse = glm::inverse(frame->Model);
        if (!Math::IsFinite(inverse))
        {
            reason = "The ground here cannot be measured.";
            return false;
        }
        const glm::mat3 normalMatrix = glm::transpose(glm::mat3(inverse));
        // Finite, so the overlay bands it as steeper than any grade rather than as no data.
        constexpr f32 kVerticalGradientPercent = 1.0e6f;
        if (!site.Ground)
        {
            reason = "The mountain is still loading. Try again in a moment.";
            return false;
        }
        auto& ground = *site.Ground;
        std::scoped_lock lock(ground.Mutex);
        if (!ReadForPlacement(terrain, ground, TerrainRead::Preview))
        {
            reason = "The mountain is still loading. Try again in a moment.";
            return false;
        }
        const u32 resolution = ground.Resolution;
        cells = resolution - 1;
        const auto across = static_cast<f32>(cells);
        // Metres of height per unit of the normalised field, over metres per cell.
        const f32 riseX = terrain.m_HeightScale / (terrain.m_WorldSizeX / across);
        const f32 riseZ = terrain.m_HeightScale / (terrain.m_WorldSizeZ / across);
        // The ground placement checks: authored heights and the present grades.
        const Overlay overlay = MakeOverlay(site, ground, {});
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
        {
            site.TerrainFingerprint = TerrainFingerprint(*frame, terrain, *site.Ground);
            site.TerrainResolution = site.Ground->Resolution;
        }
    }
} // namespace Kestrel::Construction
