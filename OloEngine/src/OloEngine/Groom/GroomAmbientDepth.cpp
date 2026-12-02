#include "OloEnginePCH.h"
#include "OloEngine/Groom/GroomAmbientDepth.h"

#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomCoat.h"
#include "OloEngine/Groom/GroomCoatShadow.h"
#include "OloEngine/Task/ParallelFor.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <span>
#include <vector>

namespace OloEngine::GroomAmbientDepth
{
    namespace
    {
        constexpr u32 kMinResolution = 8;
        constexpr u32 kMaxResolution = 256;
        constexpr u32 kMinDirections = 2;
        constexpr u32 kMaxDirections = 64;

        // 1 - exp(-kMaxTau): the tau code's full scale.
        [[nodiscard]] f64 TauCodeScale() noexcept
        {
            return -std::expm1(-static_cast<f64>(kMaxTau));
        }

        // What one crossing takes at the reference kappa, 1 - exp(-kappa): the
        // factor GroomCoatShadow::CoatTransmittance puts on tau.
        [[nodiscard]] f64 ReferencePerCrossing() noexcept
        {
            return -std::expm1(-static_cast<f64>(kReferenceKappa));
        }

        // The cook's volume as the resolve length reads it: the density alone,
        // trilinear between voxel centres.
        struct DensityGrid
        {
            const std::vector<f32>* Density = nullptr;
            glm::ivec3 Dimensions{ 0 };
            glm::vec3 BoundsMin{ 0.0f };
            glm::vec3 BoundsMax{ 0.0f };
            f32 VoxelLength = 0.0f;
            // A ray's longest walk through the grid at one voxel a step: its
            // diagonal. The walk ends where the ray leaves the bounds; this only
            // keeps a ray that never does (a NaN) from spinning.
            i32 MaxSteps = 0;

            explicit DensityGrid(const GroomCoatShadow::DensityVolume& volume) noexcept
                : Density(&volume.Density), Dimensions(volume.Dimensions), BoundsMin(volume.BoundsMin),
                  BoundsMax(volume.BoundsMax)
            {
                const glm::vec3 voxel = volume.VoxelSize();
                VoxelLength = std::min({ voxel.x, voxel.y, voxel.z });
                MaxSteps = static_cast<i32>(std::ceil(glm::length(glm::vec3(Dimensions)))) + 2;
            }

            [[nodiscard]] f32 Sample(const glm::vec3& position) const noexcept
            {
                const glm::vec3 local = ((position - BoundsMin) / VoxelLength) - glm::vec3(0.5f);
                const glm::vec3 clamped = glm::clamp(local, glm::vec3(0.0f), glm::vec3(Dimensions - glm::ivec3(1)));
                const glm::ivec3 lo = glm::ivec3(glm::floor(clamped));
                const glm::ivec3 hi = glm::min(lo + glm::ivec3(1), Dimensions - glm::ivec3(1));
                const glm::vec3 f = clamped - glm::vec3(lo);
                const std::vector<f32>& data = *Density;
                const auto at = [&](i32 x, i32 y, i32 z)
                {
                    return data[(static_cast<sizet>(z) * static_cast<sizet>(Dimensions.y) + static_cast<sizet>(y)) *
                                    static_cast<sizet>(Dimensions.x) +
                                static_cast<sizet>(x)];
                };
                const f32 x00 = glm::mix(at(lo.x, lo.y, lo.z), at(hi.x, lo.y, lo.z), f.x);
                const f32 x10 = glm::mix(at(lo.x, hi.y, lo.z), at(hi.x, hi.y, lo.z), f.x);
                const f32 x01 = glm::mix(at(lo.x, lo.y, hi.z), at(hi.x, lo.y, hi.z), f.x);
                const f32 x11 = glm::mix(at(lo.x, hi.y, hi.z), at(hi.x, hi.y, hi.z), f.x);
                return glm::mix(glm::mix(x00, x10, f.y), glm::mix(x01, x11, f.y), f.z);
            }

            // The fibre along a ray, and where it lies: the density's column
            // from `origin` along the unit `direction` to the volume's edge, and
            // its first moment about the origin. Their quotient is the mean
            // distance of what occludes the origin that way. Isotropic, and at
            // one voxel a step: a length for the gate, not a depth to shade by
            // (that is GroomCoatShadow::SampleDensityVolume's).
            struct Column
            {
                f64 Fibre = 0.0;
                f64 Moment = 0.0;
            };
            //
            // A point outside the volume (a strand the bake's stride dropped,
            // past the box the kept ones span) walks from where the ray enters
            // it, as GroomCoatShadow::SampleDensityVolume does; the moment stays
            // about the point itself.
            [[nodiscard]] Column Along(const glm::vec3& origin, const glm::vec3& direction) const noexcept
            {
                Column column;
                // Whole steps before the first midpoint, kept a float: a point far
                // outside the volume is more steps away than an i32 holds.
                f32 skipped = 0.0f;
                if (glm::any(glm::lessThan(origin, BoundsMin)) || glm::any(glm::greaterThan(origin, BoundsMax)))
                {
                    f32 tNear = 0.0f;
                    f32 tFar = std::numeric_limits<f32>::max();
                    for (i32 axis = 0; axis < 3; ++axis)
                    {
                        if (std::abs(direction[axis]) < 1.0e-12f)
                        {
                            if (origin[axis] < BoundsMin[axis] || origin[axis] > BoundsMax[axis])
                            {
                                return column;
                            }
                            continue;
                        }
                        const f32 a = (BoundsMin[axis] - origin[axis]) / direction[axis];
                        const f32 b = (BoundsMax[axis] - origin[axis]) / direction[axis];
                        tNear = std::max(tNear, std::min(a, b));
                        tFar = std::min(tFar, std::max(a, b));
                    }
                    if (!(tNear <= tFar))
                    {
                        return column;
                    }
                    // The first step midpoint a hair inside the entry face.
                    skipped = std::ceil((tNear / VoxelLength) - 0.5f + 1.0e-3f);
                }
                for (i32 i = 0; i < MaxSteps; ++i)
                {
                    const f32 t = (skipped + static_cast<f32>(i) + 0.5f) * VoxelLength;
                    const glm::vec3 position = origin + (direction * t);
                    if (glm::any(glm::lessThan(position, BoundsMin)) || glm::any(glm::greaterThan(position, BoundsMax)))
                    {
                        break;
                    }
                    const f64 fibre = static_cast<f64>(Sample(position)) * static_cast<f64>(VoxelLength);
                    column.Fibre += fibre;
                    column.Moment += fibre * static_cast<f64>(t);
                }
                return column;
            }
        };

        // Two unit axes perpendicular to `tangent`. The choice only turns which
        // direction is sampled first; the directions are evenly spread.
        void PerpendicularFrame(const glm::vec3& tangent, glm::vec3& outU, glm::vec3& outV) noexcept
        {
            const glm::vec3 helper =
                std::abs(tangent.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
            outU = glm::normalize(glm::cross(tangent, helper));
            outV = glm::cross(tangent, outU);
        }

        [[nodiscard]] f32 SanitizedScale(f32 value) noexcept
        {
            return std::isfinite(value) && value > 0.0f ? value : 0.0f;
        }

        // ── The body, rebuilt from the roots ────────────────────────────────
        //
        // A groom carries no body. Roots are binned into patches two voxels
        // across, and every patch fits a plane to the roots of its 3x3x3
        // neighbourhood (their covariance's thinnest axis), oriented by the mean
        // of the hair's first segments: the skin there, and which side of it is
        // out. A ray that goes UNDER the plane of the patch it is passing
        // through has entered the body and sees no sky that way.
        //
        // PLANES, NOT A SHELL OF VOXELS. The first version marked body voxels
        // under each plane in the volume's own body channel. The volume is the
        // coat's bounds, which end at the roots wherever the coat lies on one
        // side of the skin (a scalp, a lawn): no voxel was under the plane to
        // mark. A plane is tested wherever the ray goes.
        constexpr i32 kSkinPatchVoxels = 2;
        constexpr u32 kSkinMinRoots = 8;
        // A plane: the roots' thinnest axis is under this share of their middle
        // one. A leg the patch wraps half around fails it, and gets none.
        constexpr f64 kSkinPlanarity = 0.15;
        // The hair must grow OUT of the plane by at least this much of its
        // first segment on average, or the plane's side is a guess.
        constexpr f64 kSkinGrowthFloor = 0.02;
        // Under the skin by this many voxels is in the body. Most of a voxel,
        // so fibres lying on the skin, and a ray running along it, are not.
        constexpr f32 kSkinUnder = 0.75f;
        // The ray is tested every this many voxels, from one step out.
        constexpr f32 kSkinStepVoxels = 1.0f;

        struct SkinSums
        {
            u32 Count = 0;
            glm::dvec3 Sum{ 0.0 };
            // xx, yy, zz, xy, xz, yz of the roots' positions.
            std::array<f64, 6> Moments{};
            glm::dvec3 Growth{ 0.0 };

            void Add(const SkinSums& other) noexcept
            {
                Count += other.Count;
                Sum += other.Sum;
                for (sizet i = 0; i < Moments.size(); ++i)
                {
                    Moments[i] += other.Moments[i];
                }
                Growth += other.Growth;
            }
        };

        // The unit eigenvector of the smallest eigenvalue of the symmetric
        // matrix (xx, yy, zz, xy, xz, yz), by cyclic Jacobi rotations, and the
        // two smallest eigenvalues. Fixed sweeps: a 3x3 converges in a handful.
        [[nodiscard]] glm::dvec3 SmallestAxis(const std::array<f64, 6>& m, f64& outSmallest, f64& outMiddle) noexcept
        {
            f64 a[3][3] = { { m[0], m[3], m[4] }, { m[3], m[1], m[5] }, { m[4], m[5], m[2] } };
            f64 v[3][3] = { { 1.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 }, { 0.0, 0.0, 1.0 } };
            constexpr i32 pairs[3][2] = { { 0, 1 }, { 0, 2 }, { 1, 2 } };
            for (i32 sweep = 0; sweep < 16; ++sweep)
            {
                for (const auto& pair : pairs)
                {
                    const i32 p = pair[0];
                    const i32 q = pair[1];
                    if (std::abs(a[p][q]) < 1.0e-300)
                    {
                        continue;
                    }
                    const f64 theta = (a[q][q] - a[p][p]) / (2.0 * a[p][q]);
                    const f64 t = (theta >= 0.0 ? 1.0 : -1.0) / (std::abs(theta) + std::sqrt((theta * theta) + 1.0));
                    const f64 c = 1.0 / std::sqrt((t * t) + 1.0);
                    const f64 s = t * c;
                    for (i32 k = 0; k < 3; ++k)
                    {
                        const f64 kp = a[k][p];
                        const f64 kq = a[k][q];
                        a[k][p] = (c * kp) - (s * kq);
                        a[k][q] = (s * kp) + (c * kq);
                    }
                    for (i32 k = 0; k < 3; ++k)
                    {
                        const f64 pk = a[p][k];
                        const f64 qk = a[q][k];
                        a[p][k] = (c * pk) - (s * qk);
                        a[q][k] = (s * pk) + (c * qk);
                    }
                    for (i32 k = 0; k < 3; ++k)
                    {
                        const f64 kp = v[k][p];
                        const f64 kq = v[k][q];
                        v[k][p] = (c * kp) - (s * kq);
                        v[k][q] = (s * kp) + (c * kq);
                    }
                }
            }
            i32 order[3] = { 0, 1, 2 };
            std::sort(order, order + 3, [&](i32 lhs, i32 rhs)
                      { return a[lhs][lhs] < a[rhs][rhs]; });
            outSmallest = a[order[0]][order[0]];
            outMiddle = a[order[1]][order[1]];
            return glm::dvec3(v[0][order[0]], v[1][order[0]], v[2][order[0]]);
        }

        // The skin under the coat: per patch, the plane its roots lie in, in
        // the volume's space.
        struct Skin
        {
            struct Plane
            {
                glm::vec3 Point{ 0.0f };
                glm::vec3 Normal{ 0.0f }; // out of the body; zero where no plane fitted
            };

            glm::ivec3 Dimensions{ 0 };
            glm::vec3 BoundsMin{ 0.0f };
            f32 PatchLength = 0.0f;
            f32 VoxelLength = 0.0f;
            TArray<Plane> Planes;

            // The plane of the patch `position` is in, or null where none
            // fitted or the position is outside every patch.
            [[nodiscard]] const Plane* At(const glm::vec3& position) const noexcept
            {
                const glm::ivec3 cell = glm::ivec3(glm::floor((position - BoundsMin) / PatchLength));
                if (glm::any(glm::lessThan(cell, glm::ivec3(0))) || glm::any(glm::greaterThanEqual(cell, Dimensions)))
                {
                    return nullptr;
                }
                const Plane& plane = Planes[((cell.z * Dimensions.y) + cell.y) * Dimensions.x + cell.x];
                return glm::dot(plane.Normal, plane.Normal) > 0.25f ? &plane : nullptr;
            }

            // True where `position` is under the skin of the patch it is in.
            [[nodiscard]] bool IsUnder(const glm::vec3& position) const noexcept
            {
                const Plane* plane = At(position);
                return plane != nullptr && glm::dot(position - plane->Point, plane->Normal) < -(kSkinUnder * VoxelLength);
            }

            // True when the ray from `origin` along the unit `direction` goes
            // under the skin before it leaves the patches.
            [[nodiscard]] bool Stops(const glm::vec3& origin, const glm::vec3& direction) const noexcept
            {
                const f32 step = kSkinStepVoxels * VoxelLength;
                const glm::vec3 lo = BoundsMin;
                const glm::vec3 hi = BoundsMin + (glm::vec3(Dimensions) * PatchLength);
                // The patch grid's diagonal, in steps: the ray has left it by
                // then (and returns below when it does).
                const i32 maxSteps =
                    static_cast<i32>(std::ceil(glm::length(glm::vec3(Dimensions)) * (PatchLength / step))) + 2;
                for (i32 i = 1; i <= maxSteps; ++i)
                {
                    const glm::vec3 position = origin + (direction * (step * static_cast<f32>(i)));
                    if (glm::any(glm::lessThan(position, lo)) || glm::any(glm::greaterThan(position, hi)))
                    {
                        return false;
                    }
                    if (IsUnder(position))
                    {
                        return true;
                    }
                }
                return false;
            }
        };

        // Fits the skin's planes from the coat's roots. `shaped` are the points
        // the volume was binned from. The patches cover the volume's bounds and
        // one patch beyond on every side, so a ray leaving a coat that ends at
        // its roots still finds the plane it left through.
        void FitSkin(const GroomAsset& groom, std::span<const glm::vec3> shaped,
                     const GroomCoatShadow::DensityVolume& volume, Skin& skin, BakeStats& stats)
        {
            const glm::vec3 voxel = volume.VoxelSize();
            skin.VoxelLength = std::min({ voxel.x, voxel.y, voxel.z });
            skin.PatchLength = skin.VoxelLength * static_cast<f32>(kSkinPatchVoxels);
            skin.BoundsMin = volume.BoundsMin - glm::vec3(skin.PatchLength);
            skin.Dimensions =
                glm::ivec3(glm::ceil((volume.BoundsMax - volume.BoundsMin) / skin.PatchLength)) + glm::ivec3(2);
            const glm::ivec3 dims = skin.Dimensions;
            // Patches are two voxels across, of a grid of at most 256 a side:
            // their count is far inside an i32.
            const auto index = [&](const glm::ivec3& p)
            {
                return ((p.z * dims.y) + p.y) * dims.x + p.x;
            };
            const i32 patchCount = dims.x * dims.y * dims.z;

            // Relative to the skin's corner, in f64: the moments of a patch of
            // roots metres from the origin cancel badly otherwise.
            const glm::dvec3 origin(skin.BoundsMin);
            const f64 inversePatch = 1.0 / static_cast<f64>(skin.PatchLength);
            TArray<SkinSums> sums;
            sums.SetNum(patchCount);
            const u32 curveCount = groom.GetCurveCount();
            for (u32 curve = 0; curve < curveCount; ++curve)
            {
                const u32 first = groom.GetCurveFirstPoint(curve);
                if (groom.GetCurvePointCount(curve) < 2u)
                {
                    continue;
                }
                const glm::dvec3 root = glm::dvec3(shaped[first]) - origin;
                const glm::ivec3 cell =
                    glm::clamp(glm::ivec3(glm::floor(root * inversePatch)), glm::ivec3(0), dims - glm::ivec3(1));
                SkinSums& patch = sums[index(cell)];
                ++patch.Count;
                patch.Sum += root;
                patch.Moments[0] += root.x * root.x;
                patch.Moments[1] += root.y * root.y;
                patch.Moments[2] += root.z * root.z;
                patch.Moments[3] += root.x * root.y;
                patch.Moments[4] += root.x * root.z;
                patch.Moments[5] += root.y * root.z;
                const glm::dvec3 growth = glm::dvec3(shaped[first + 1u]) - glm::dvec3(shaped[first]);
                const f64 growthLength = glm::length(growth);
                if (std::isfinite(growthLength) && growthLength > 1.0e-12)
                {
                    patch.Growth += growth / growthLength;
                }
            }

            skin.Planes.Init(Skin::Plane{}, patchCount);
            const f64 voxelLength = static_cast<f64>(skin.VoxelLength);
            for (i32 pz = 0; pz < dims.z; ++pz)
            {
                for (i32 py = 0; py < dims.y; ++py)
                {
                    for (i32 px = 0; px < dims.x; ++px)
                    {
                        const bool holdsRoot = sums[index({ px, py, pz })].Count != 0u;
                        stats.RootPatches += holdsRoot ? 1u : 0u;
                        SkinSums around;
                        for (i32 dz = -1; dz <= 1; ++dz)
                        {
                            for (i32 dy = -1; dy <= 1; ++dy)
                            {
                                for (i32 dx = -1; dx <= 1; ++dx)
                                {
                                    const glm::ivec3 n{ px + dx, py + dy, pz + dz };
                                    if (glm::all(glm::greaterThanEqual(n, glm::ivec3(0))) &&
                                        glm::all(glm::lessThan(n, dims)))
                                    {
                                        around.Add(sums[index(n)]);
                                    }
                                }
                            }
                        }
                        if (around.Count < kSkinMinRoots)
                        {
                            continue;
                        }
                        const f64 inverse = 1.0 / static_cast<f64>(around.Count);
                        const glm::dvec3 centre = around.Sum * inverse;
                        const std::array<f64, 6> covariance{
                            (around.Moments[0] * inverse) - (centre.x * centre.x),
                            (around.Moments[1] * inverse) - (centre.y * centre.y),
                            (around.Moments[2] * inverse) - (centre.z * centre.z),
                            (around.Moments[3] * inverse) - (centre.x * centre.y),
                            (around.Moments[4] * inverse) - (centre.x * centre.z),
                            (around.Moments[5] * inverse) - (centre.y * centre.z),
                        };
                        f64 smallest = 0.0;
                        f64 middle = 0.0;
                        glm::dvec3 normal = SmallestAxis(covariance, smallest, middle);
                        const f64 normalLength = glm::length(normal);
                        // Spread over a surface, not a line or a point, and flat.
                        if (!std::isfinite(normalLength) || !(normalLength > 0.5) ||
                            !(middle > 0.05 * voxelLength * voxelLength) || !(smallest <= kSkinPlanarity * middle))
                        {
                            continue;
                        }
                        normal /= normalLength;
                        const f64 outward = glm::dot(normal, around.Growth) * inverse;
                        if (!(std::abs(outward) > kSkinGrowthFloor))
                        {
                            continue;
                        }
                        Skin::Plane& plane = skin.Planes[index({ px, py, pz })];
                        plane.Point = glm::vec3(centre + origin);
                        plane.Normal = glm::vec3(outward < 0.0 ? -normal : normal);
                        stats.SkinPatches += holdsRoot ? 1u : 0u;
                    }
                }
            }
        }
    } // namespace

    u8 EncodeTau(f32 tau) noexcept
    {
        if (!(tau > 0.0f))
        {
            return 0u; // also a NaN: no occlusion is the loud failure
        }
        const f64 clamped = std::min(static_cast<f64>(tau), static_cast<f64>(kMaxTau));
        const f64 code = std::round(255.0 * (-std::expm1(-clamped)) / TauCodeScale());
        return static_cast<u8>(std::clamp(code, 0.0, 255.0));
    }

    f32 DecodeTau(u8 code) noexcept
    {
        const f64 q = (static_cast<f64>(code) / 255.0) * TauCodeScale();
        return static_cast<f32>(-std::log1p(-q));
    }

    u8 EncodeResolveLength(f32 length) noexcept
    {
        if (!(length > kMinResolveLength))
        {
            return 1u; // also a NaN: the shortest length gates the cooked term on
        }
        if (!std::isfinite(length))
        {
            return static_cast<u8>(kResolveCodeMax);
        }
        // UP to the code: the length a fragment decodes is never under the one
        // the cook measured. The epsilon keeps a length that IS a code's from
        // climbing to the next on its own rounding (a float's error in the
        // logarithm is about 1e-6 of a code; 1e-4 of one is 0.0006% of a length).
        const f64 code = 1.0 + std::ceil((static_cast<f64>(kResolveCodesPerOctave) *
                                          std::log2(static_cast<f64>(length) / static_cast<f64>(kMinResolveLength))) -
                                         1.0e-4);
        return static_cast<u8>(std::clamp(code, 1.0, static_cast<f64>(kResolveCodeMax)));
    }

    f32 DecodeResolveLength(u8 code) noexcept
    {
        if (code == 0u)
        {
            return 0.0f;
        }
        const u32 clamped = std::min(static_cast<u32>(code), kResolveCodeMax);
        return kMinResolveLength * std::exp2(static_cast<f32>(clamped - 1u) / kResolveCodesPerOctave);
    }

    Code Pack(f32 tau, f32 resolveLength, f32 farTau) noexcept
    {
        return FromBytes(EncodeTau(tau), EncodeTau(farTau), EncodeResolveLength(resolveLength));
    }

    f32 Tau(Code packed) noexcept
    {
        return IsCooked(packed) ? DecodeTau(static_cast<u8>(packed & 0xFFu)) : 0.0f;
    }

    f32 ResolveLength(Code packed) noexcept
    {
        return IsCooked(packed) ? DecodeResolveLength(static_cast<u8>(ResolveCode(packed))) : 0.0f;
    }

    f32 FarTau(Code packed) noexcept
    {
        return IsCooked(packed) ? DecodeTau(static_cast<u8>((packed >> 8u) & 0xFFu)) : 0.0f;
    }

    f32 Gate(f32 marchStep, f32 resolveLength) noexcept
    {
        if (!(marchStep > 0.0f) || !(resolveLength > 0.0f) || !std::isfinite(marchStep))
        {
            return 0.0f;
        }
        return std::clamp((marchStep / resolveLength) - 1.0f, 0.0f, 1.0f);
    }

    f32 BlendTau(f32 marchedTau, f32 cookedTau, f32 widthScale, f32 gate) noexcept
    {
        const f32 cooked = std::max(cookedTau, 0.0f) * std::max(widthScale, 0.0f);
        return glm::mix(marchedTau, cooked, std::clamp(gate, 0.0f, 1.0f));
    }

    void VisibilityMean::Add(f64 tau, f64 resolveLength, f64 farTau) noexcept
    {
        AddTransmittance(std::exp(-ReferencePerCrossing() * std::max(tau, 0.0)), resolveLength,
                         std::exp(-ReferencePerCrossing() * std::max(farTau, 0.0)));
    }

    void VisibilityMean::AddTransmittance(f64 transmittance, f64 resolveLength, f64 farTransmittance) noexcept
    {
        // Also a NaN, which fails the comparison: a sample that sees nothing.
        const auto share = [](f64 value)
        {
            return value > 0.0 ? std::min(value, 1.0) : 0.0;
        };
        const f64 t = share(transmittance);
        const f64 farSide = share(farTransmittance);
        // SumT is the weights' sum and SumTT the weighted transmittances':
        // t and t^2 at the default weight of 1.
        const f64 weight = std::pow(t, Weight);
        SumT += weight;
        SumTT += weight * t;
        SumLengthT += resolveLength * weight;
        SumLength += resolveLength;
        SumFarT += weight * farSide;
        SumFar += farSide;
        ++Count;
    }

    f32 VisibilityMean::Tau() const noexcept
    {
        if (Count == 0u)
        {
            return 0.0f;
        }
        // Every sample fully occluded (the weights underflowed): nothing sees
        // this point and it sees nothing.
        if (!(SumT > 0.0) || !(SumTT > 0.0))
        {
            return kMaxTau;
        }
        const f64 mean = SumTT / SumT;
        const f64 tau = -std::log(mean) / ReferencePerCrossing();
        return static_cast<f32>(std::clamp(tau, 0.0, static_cast<f64>(kMaxTau)));
    }

    f32 VisibilityMean::ResolveLength() const noexcept
    {
        if (Count == 0u)
        {
            return 0.0f;
        }
        if (SumT > 0.0)
        {
            return static_cast<f32>(SumLengthT / SumT);
        }
        return static_cast<f32>(SumLength / static_cast<f64>(Count));
    }

    f32 VisibilityMean::FarTau() const noexcept
    {
        if (Count == 0u)
        {
            return 0.0f;
        }
        // Seen from nowhere: the plain mean of what lies behind it.
        const f64 mean = SumT > 0.0 ? SumFarT / SumT : SumFar / static_cast<f64>(Count);
        if (!(mean > 0.0))
        {
            return kMaxTau;
        }
        const f64 tau = -std::log(mean) / ReferencePerCrossing();
        return static_cast<f32>(std::clamp(tau, 0.0, static_cast<f64>(kMaxTau)));
    }

    bool Bake(const GroomAsset& groom, const BakeSettings& settings, TArray<Code>& outCodes, std::string& outReason,
              BakeStats* outStats)
    {
        outCodes.Reset();
        BakeStats stats;

        if (settings.Resolution < kMinResolution || settings.Resolution > kMaxResolution)
        {
            outReason = std::format("ambient depth resolution {} is outside [{}, {}]", settings.Resolution,
                                    kMinResolution, kMaxResolution);
            return false;
        }
        if (settings.Directions < kMinDirections || settings.Directions > kMaxDirections)
        {
            outReason = std::format("ambient depth direction count {} is outside [{}, {}]", settings.Directions,
                                    kMinDirections, kMaxDirections);
            return false;
        }
        // Each direction's far side is the direction opposite it.
        if ((settings.Directions % 2u) != 0u)
        {
            outReason = std::format("ambient depth direction count {} is odd: a direction's far side is the one "
                                    "opposite it",
                                    settings.Directions);
            return false;
        }
        if (!std::isfinite(settings.StepVoxels) || !(settings.StepVoxels > 0.0f) || settings.MaxSegments == 0u)
        {
            outReason = "ambient depth march step and segment budget must be positive";
            return false;
        }
        // A weight of 0 is the plain mean over directions. A negative one would
        // weight a direction the body stops (transmittance 0) infinitely.
        if (!std::isfinite(settings.DirectionWeight) || settings.DirectionWeight < 0.0f)
        {
            outReason = std::format("ambient depth direction weight {} is not a finite, non-negative number",
                                    settings.DirectionWeight);
            return false;
        }

        const u32 curveCount = groom.GetCurveCount();
        const u32 pointCount = groom.GetPointCount();
        if (curveCount == 0u || pointCount == 0u)
        {
            outReason = "groom has no curves to cook an ambient depth for";
            return false;
        }

        const std::vector<glm::vec3>& points = groom.GetPoints();
        const std::vector<f32>& widths = groom.GetPointWidths();
        const std::vector<u16>& groupIds = groom.GetCurveGroupIds();

        // The strands as the build draws them at rest, as far as the asset
        // alone says: each group's length applied from the root.
        TArray<glm::vec3> shapedPoints;
        shapedPoints.SetNumUninitialized(static_cast<i32>(points.size()));
        const std::span<glm::vec3> shaped(shapedPoints.GetData(), points.size());
        u64 totalSegments = 0;
        for (u32 curve = 0; curve < curveCount; ++curve)
        {
            const u32 first = groom.GetCurveFirstPoint(curve);
            const u32 count = groom.GetCurvePointCount(curve);
            const GroomCoatGroupDesc desc = groom.GetGroupCoat(groupIds[curve]);
            const f32 lengthScale = std::isfinite(desc.Length) && desc.Length > 0.0f ? desc.Length : 1.0f;
            const f32 invSpan = count > 1u ? 1.0f / static_cast<f32>(count - 1u) : 0.0f;
            for (u32 p = 0; p < count; ++p)
            {
                shaped[first + p] = ApplyGroomCoatShape(points[first], points[first + p], static_cast<f32>(p) * invSpan,
                                                        lengthScale, 0.0f, glm::vec3(0.0f));
            }
            totalSegments += count > 1u ? count - 1u : 0u;
        }
        if (totalSegments == 0u)
        {
            outReason = "no curve in the groom has a segment";
            return false;
        }

        // A stride over curves, whose kept radii carry the fibre of the ones it
        // dropped (GroomCoatShadow::SubsampleCoatSegments' rule): the volume
        // stores fibre area, and at this grid a subset fills it as well.
        // The budget holds for the segments the stride really submits: curves
        // of uneven length can put more than the mean's share on the kept ones,
        // so the stride grows until they fit (or one curve is all it keeps).
        const auto submittedAt = [&](u32 stride)
        {
            u64 submitted = 0;
            for (u32 curve = 0; curve < curveCount; curve += stride)
            {
                const u32 count = groom.GetCurvePointCount(curve);
                submitted += count > 1u ? count - 1u : 0u;
            }
            return submitted;
        };
        u32 stride = std::max(
            static_cast<u32>((totalSegments + static_cast<u64>(settings.MaxSegments) - 1u) / settings.MaxSegments), 1u);
        if (stride > 1u)
        {
            while (stride < curveCount && submittedAt(stride) > settings.MaxSegments)
            {
                ++stride;
            }
            // A curve longer than the whole budget fits at no stride: a curve
            // is binned whole or not at all, so the cook refuses it.
            if (submittedAt(stride) > settings.MaxSegments)
            {
                outReason = std::format("a curve of the groom has more segments than the ambient depth segment "
                                        "budget {}",
                                        settings.MaxSegments);
                return false;
            }
        }
        stats.Stride = stride;
        // Each kept curve carries the fibre of the curves its stride dropped:
        // the stride's worth, but never more curves than the groom has.
        const f32 carried = static_cast<f32>(std::min(stride, curveCount));

        GroomCoatShadow::DensityVolume volume;
        {
            TArray<GroomCoatShadow::CoatSegment> segments;
            segments.Reserve(static_cast<i32>(totalSegments / stats.Stride) + 64);
            for (u32 curve = 0; curve < curveCount; curve += stats.Stride)
            {
                const u32 first = groom.GetCurveFirstPoint(curve);
                const u32 count = groom.GetCurvePointCount(curve);
                const GroomCoatGroupDesc desc = groom.GetGroupCoat(groupIds[curve]);
                // Density is the share of the group's strands a build keeps and
                // Width a factor on each one's diameter: both are fibre area.
                const f32 radiusScale = 0.5f * SanitizedScale(desc.Width) * SanitizedScale(desc.Density) * carried;
                for (u32 i = 0; i + 1u < count; ++i)
                {
                    GroomCoatShadow::CoatSegment segment;
                    segment.A = shaped[first + i];
                    segment.B = shaped[first + i + 1u];
                    segment.RadiusA = widths[first + i] * radiusScale;
                    segment.RadiusB = widths[first + i + 1u] * radiusScale;
                    segments.Add(segment);
                }
            }

            GroomCoatShadow::DensityVolumeSettings volumeSettings;
            volumeSettings.Resolution = settings.Resolution;
            volumeSettings.RadiusExtent = 1.0f / carried;
            GroomCoatShadow::DensityVolumeBuildStats volumeStats;
            const std::span<const GroomCoatShadow::CoatSegment> binned(segments.GetData(),
                                                                       static_cast<sizet>(segments.Num()));
            if (!GroomCoatShadow::BuildDensityVolume(binned, volumeSettings, volume, &volumeStats))
            {
                outReason = "the groom's segments bin into no density volume";
                return false;
            }
            stats.SegmentsBinned = volumeStats.SegmentsBinned;
        }

        const DensityGrid grid(volume);
        stats.Dimensions = volume.Dimensions;
        stats.VoxelLength = grid.VoxelLength;
        Skin skin;
        FitSkin(groom, shaped, volume, skin, stats);

        outCodes.SetNumZeroed(static_cast<i32>(pointCount));
        Code* const codes = outCodes.GetData();
        // One slot a curve, written by the curve's own task and summed after.
        struct CurveSums
        {
            f32 Tau = 0.0f;
            f32 Transmittance = 0.0f;
            f32 Length = 0.0f;
            u32 InsideBody = 0;
            f32 FarTau = 0.0f;
        };
        TArray<CurveSums> curveSumStorage;
        curveSumStorage.SetNum(static_cast<i32>(curveCount));
        const std::span<CurveSums> curveSums(curveSumStorage.GetData(), curveCount);

        const u32 directions = settings.Directions;
        const f32 stepVoxels = settings.StepVoxels;
        ParallelFor("GroomAmbientDepthBake", static_cast<i32>(curveCount), 64,
                    [&](i32 index)
                    {
                        const u32 curve = static_cast<u32>(index);
                        const u32 first = groom.GetCurveFirstPoint(curve);
                        const u32 count = groom.GetCurvePointCount(curve);
                        f64 tauSum = 0.0;
                        f64 farTauSum = 0.0;
                        f64 transmittanceSum = 0.0;
                        f64 lengthSum = 0.0;
                        u32 insideBody = 0;
                        for (u32 p = 0; p < count; ++p)
                        {
                            const glm::vec3& position = shaped[first + p];
                            // A point that starts under the skin (a strand
                            // authored through the body, or a patch whose plane
                            // misjudges a curved skin) would be stopped in
                            // every direction. Counted, and cooked as if no body
                            // were there: too bright is the loud failure.
                            const bool underSkin = skin.IsUnder(position);
                            const u32 before = p > 0u ? p - 1u : 0u;
                            const u32 after = p + 1u < count ? p + 1u : count - 1u;
                            glm::vec3 tangent = shaped[first + after] - shaped[first + before];
                            const f32 tangentLength = glm::length(tangent);
                            // A point with no direction (a one-point curve, or
                            // coincident neighbours) still has a sky: any axis
                            // serves.
                            tangent = std::isfinite(tangentLength) && tangentLength > 1.0e-12f
                                          ? tangent / tangentLength
                                          : glm::vec3(0.0f, 1.0f, 0.0f);
                            glm::vec3 u;
                            glm::vec3 v;
                            PerpendicularFrame(tangent, u, v);

                            // What the point sees over its directions, with the
                            // body in the way or without it: the visibility
                            // mean, and what occludes the point and how far off
                            // it lies, over the directions it is seen from.
                            struct Seen
                            {
                                VisibilityMean Mean;
                                f64 OccluderFibre = 0.0;
                                f64 OccluderMoment = 0.0;
                                u32 Stopped = 0;
                            };
                            const auto look = [&](bool withBody)
                            {
                                Seen seen;
                                seen.Mean.Weight = static_cast<f64>(settings.DirectionWeight);
                                // Per direction: what reaches the point from
                                // the sky that way (nothing where the body
                                // stops the ray), and what the COAT ALONE
                                // passes along the whole ray, body or no body.
                                std::array<f64, kMaxDirections> sky{};
                                std::array<f64, kMaxDirections> coat{};
                                for (u32 d = 0; d < directions; ++d)
                                {
                                    const f32 angle =
                                        glm::two_pi<f32>() * static_cast<f32>(d) / static_cast<f32>(directions);
                                    const glm::vec3 direction = (u * std::cos(angle)) + (v * std::sin(angle));
                                    coat[d] = std::exp(-ReferencePerCrossing() *
                                                       GroomCoatShadow::SampleDensityVolume(volume, position, direction,
                                                                                            true, stepVoxels));
                                    // Into the body: no sky that way, and no eye.
                                    const bool stopped = withBody && skin.Stops(position, direction);
                                    sky[d] = stopped ? 0.0 : coat[d];
                                    seen.Stopped += stopped ? 1u : 0u;
                                    if (!stopped)
                                    {
                                        const DensityGrid::Column column = grid.Along(position, direction);
                                        const f64 weight = std::pow(sky[d], seen.Mean.Weight);
                                        seen.OccluderFibre += weight * column.Fibre;
                                        seen.OccluderMoment += weight * column.Moment;
                                    }
                                }
                                // THE FAR SIDE of a view from direction d is
                                // the direction opposite it: THE COAT ALONE,
                                // through the whole volume, on through the
                                // animal to the coat on its other side. That
                                // is what the shader's march behind a fibre
                                // reads in either bake mode: it never counts
                                // the body (GroomStrand.glsl passes countBody
                                // false there), and where the volume holds
                                // one the body texel answers for it.
                                for (u32 d = 0; d < directions; ++d)
                                {
                                    seen.Mean.AddTransmittance(sky[d], 0.0, coat[(d + (directions / 2u)) % directions]);
                                }
                                return seen;
                            };
                            Seen seen = look(!underSkin);
                            // STOPPED EVERY WAY, from above the skin: a root in
                            // a fold, or beside a patch whose plane misjudges
                            // the skin there. It has a sky all the same (along
                            // its own strand, where the cook does not look), and
                            // a fully occluded point with nothing around it to
                            // set a resolve length would be a black speck at
                            // every coat-shadow LOD. So it is cooked as a point
                            // under the skin is, and counted with them.
                            const bool enclosed = !underSkin && seen.Stopped == directions;
                            if (enclosed)
                            {
                                seen = look(false);
                            }
                            insideBody += (underSkin || enclosed) ? 1u : 0u;
                            const VisibilityMean& mean = seen.Mean;
                            const f64 occluderFibre = seen.OccluderFibre;
                            const f64 occluderMoment = seen.OccluderMoment;
                            const f32 tau = mean.Tau();
                            // THE RESOLVE LENGTH: twice the mean distance of the
                            // fibre that occludes this point. A march whose step
                            // is longer puts its first midpoint sample past that
                            // fibre. Never under one voxel of this grid, which is
                            // all it can say of a coat thinner than that, and
                            // exactly that where nothing occludes the point: the
                            // cooked depth is then zero, and a coarse march would
                            // find only what dilution put in its way.
                            const f32 resolveLength =
                                occluderFibre > 0.0
                                    ? std::max(static_cast<f32>(2.0 * occluderMoment / occluderFibre), grid.VoxelLength)
                                    : grid.VoxelLength;
                            const f32 farTau = mean.FarTau();
                            codes[first + p] = Pack(tau, resolveLength, farTau);
                            tauSum += static_cast<f64>(tau);
                            farTauSum += static_cast<f64>(farTau);
                            transmittanceSum += std::exp(-ReferencePerCrossing() * static_cast<f64>(tau));
                            lengthSum += static_cast<f64>(resolveLength);
                        }
                        curveSums[curve] = CurveSums{ static_cast<f32>(tauSum), static_cast<f32>(transmittanceSum),
                                                      static_cast<f32>(lengthSum), insideBody,
                                                      static_cast<f32>(farTauSum) };
                    });

        // Summed in curve order, after the tasks: the stats are then the same
        // whatever the task count.
        for (u32 curve = 0; curve < curveCount; ++curve)
        {
            stats.MeanTau += static_cast<f64>(curveSums[curve].Tau);
            stats.MeanTransmittance += static_cast<f64>(curveSums[curve].Transmittance);
            stats.MeanResolveLength += static_cast<f64>(curveSums[curve].Length);
            stats.PointsInsideBody += curveSums[curve].InsideBody;
            stats.MeanFarTau += static_cast<f64>(curveSums[curve].FarTau);
        }
        stats.Points = pointCount;
        stats.MeanTau /= static_cast<f64>(pointCount);
        stats.MeanTransmittance /= static_cast<f64>(pointCount);
        stats.MeanResolveLength /= static_cast<f64>(pointCount);
        stats.MeanFarTau /= static_cast<f64>(pointCount);

        if (outStats != nullptr)
        {
            *outStats = stats;
        }
        return true;
    }

    Sample SampleCurve(std::span<const Code> curveCodes, f32 t) noexcept
    {
        Sample out;
        if (curveCodes.empty())
        {
            return out;
        }
        const f32 span = static_cast<f32>(curveCodes.size() - 1u);
        const f32 position = std::clamp(t, 0.0f, 1.0f) * span;
        const auto lower = static_cast<sizet>(std::min(std::floor(position), std::max(span - 1.0f, 0.0f)));
        const sizet upper = std::min(lower + 1u, curveCodes.size() - 1u);
        const f32 fraction = position - static_cast<f32>(lower);
        out.Tau = glm::mix(Tau(curveCodes[lower]), Tau(curveCodes[upper]), fraction);
        out.ResolveLength = glm::mix(ResolveLength(curveCodes[lower]), ResolveLength(curveCodes[upper]), fraction);
        out.FarTau = glm::mix(FarTau(curveCodes[lower]), FarTau(curveCodes[upper]), fraction);
        return out;
    }

    bool ValidateCodes(std::span<const Code> codes, u64 pointCount, std::string& outReason)
    {
        if (static_cast<u64>(codes.size()) != pointCount)
        {
            outReason = std::format("ambient depth has {} entries for {} points", codes.size(), pointCount);
            return false;
        }
        for (sizet p = 0; p < codes.size(); ++p)
        {
            if (!IsCooked(codes[p]))
            {
                outReason = codes[p] == 0u
                                ? std::format("ambient depth of point {} is not cooked in an array that claims to be", p)
                                : std::format("ambient depth of point {} is {:#010x}, which is not a code", p, codes[p]);
                return false;
            }
        }
        return true;
    }
} // namespace OloEngine::GroomAmbientDepth
