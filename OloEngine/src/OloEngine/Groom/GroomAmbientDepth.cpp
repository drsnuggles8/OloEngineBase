#include "OloEnginePCH.h"
#include "OloEngine/Groom/GroomAmbientDepth.h"

#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomCoat.h"
#include "OloEngine/Groom/GroomCoatShadow.h"
#include "OloEngine/Task/ParallelFor.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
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

        // The density pyramid the resolve length is read from: level L holds the
        // mean density over cubes of 2^L voxels, cells past the grid counted
        // empty.
        struct DensityPyramid
        {
            struct Level
            {
                glm::ivec3 Dimensions{ 0 };
                std::vector<f32> Density;
            };

            // Level 0 is the volume's own array, not copied.
            const std::vector<f32>* Base = nullptr;
            glm::ivec3 BaseDimensions{ 0 };
            std::vector<Level> Coarser;
            glm::vec3 BoundsMin{ 0.0f };
            f32 VoxelLength = 0.0f;

            [[nodiscard]] u32 LevelCount() const noexcept
            {
                return 1u + static_cast<u32>(Coarser.size());
            }

            [[nodiscard]] const std::vector<f32>& Data(u32 level) const noexcept
            {
                return level == 0u ? *Base : Coarser[level - 1u].Density;
            }

            [[nodiscard]] glm::ivec3 Dimensions(u32 level) const noexcept
            {
                return level == 0u ? BaseDimensions : Coarser[level - 1u].Dimensions;
            }

            // Trilinear between the cell centres of `level`, clamped at the
            // grid's edge.
            [[nodiscard]] f32 Sample(u32 level, const glm::vec3& position) const noexcept
            {
                const glm::ivec3 dims = Dimensions(level);
                const std::vector<f32>& data = Data(level);
                const f32 cell = VoxelLength * static_cast<f32>(1u << level);
                const glm::vec3 local = ((position - BoundsMin) / cell) - glm::vec3(0.5f);
                const glm::vec3 clamped = glm::clamp(local, glm::vec3(0.0f), glm::vec3(dims - glm::ivec3(1)));
                const glm::ivec3 lo = glm::ivec3(glm::floor(clamped));
                const glm::ivec3 hi = glm::min(lo + glm::ivec3(1), dims - glm::ivec3(1));
                const glm::vec3 f = clamped - glm::vec3(lo);
                const auto at = [&](i32 x, i32 y, i32 z)
                {
                    return data[(static_cast<sizet>(z) * static_cast<sizet>(dims.y) + static_cast<sizet>(y)) *
                                    static_cast<sizet>(dims.x) +
                                static_cast<sizet>(x)];
                };
                const f32 x00 = glm::mix(at(lo.x, lo.y, lo.z), at(hi.x, lo.y, lo.z), f.x);
                const f32 x10 = glm::mix(at(lo.x, hi.y, lo.z), at(hi.x, hi.y, lo.z), f.x);
                const f32 x01 = glm::mix(at(lo.x, lo.y, hi.z), at(hi.x, lo.y, hi.z), f.x);
                const f32 x11 = glm::mix(at(lo.x, hi.y, hi.z), at(hi.x, hi.y, hi.z), f.x);
                return glm::mix(glm::mix(x00, x10, f.y), glm::mix(x01, x11, f.y), f.z);
            }
        };

        void BuildPyramid(const GroomCoatShadow::DensityVolume& volume, DensityPyramid& out)
        {
            out.Base = &volume.Density;
            out.BaseDimensions = volume.Dimensions;
            out.BoundsMin = volume.BoundsMin;
            const glm::vec3 voxel = volume.VoxelSize();
            out.VoxelLength = std::min({ voxel.x, voxel.y, voxel.z });
            out.Coarser.clear();

            glm::ivec3 dims = volume.Dimensions;
            const std::vector<f32>* finer = &volume.Density;
            while (std::max({ dims.x, dims.y, dims.z }) > 1)
            {
                DensityPyramid::Level level;
                level.Dimensions = (dims + glm::ivec3(1)) / 2;
                level.Density.assign(static_cast<sizet>(level.Dimensions.x) * static_cast<sizet>(level.Dimensions.y) *
                                         static_cast<sizet>(level.Dimensions.z),
                                     0.0f);
                for (i32 z = 0; z < dims.z; ++z)
                {
                    for (i32 y = 0; y < dims.y; ++y)
                    {
                        for (i32 x = 0; x < dims.x; ++x)
                        {
                            const sizet src = (static_cast<sizet>(z) * static_cast<sizet>(dims.y) + static_cast<sizet>(y)) *
                                                  static_cast<sizet>(dims.x) +
                                              static_cast<sizet>(x);
                            const sizet dst = (static_cast<sizet>(z / 2) * static_cast<sizet>(level.Dimensions.y) +
                                               static_cast<sizet>(y / 2)) *
                                                  static_cast<sizet>(level.Dimensions.x) +
                                              static_cast<sizet>(x / 2);
                            // An eighth each: a parent past the grid's edge has
                            // fewer than eight children, and the missing ones
                            // are empty space.
                            level.Density[dst] += (*finer)[src] * 0.125f;
                        }
                    }
                }
                dims = level.Dimensions;
                out.Coarser.push_back(std::move(level));
                finer = &out.Coarser.back().Density;
            }
        }

        // The cube edge at which the mean density around `position` has fallen
        // to half of what the finest level reads there, interpolated between
        // levels in log2. Never under one voxel, which is all the grid can say
        // of a coat thinner than it.
        [[nodiscard]] f32 ResolveLengthAt(const DensityPyramid& pyramid, const glm::vec3& position) noexcept
        {
            const f32 fine = pyramid.Sample(0u, position);
            if (!(fine > 0.0f))
            {
                return pyramid.VoxelLength;
            }
            const f32 half = 0.5f * fine;
            f32 previous = fine;
            const u32 levels = pyramid.LevelCount();
            for (u32 level = 1u; level < levels; ++level)
            {
                const f32 here = pyramid.Sample(level, position);
                if (here <= half)
                {
                    const f32 span = previous - here;
                    const f32 fraction = span > 0.0f ? std::clamp((previous - half) / span, 0.0f, 1.0f) : 0.0f;
                    return pyramid.VoxelLength * std::exp2(static_cast<f32>(level - 1u) + fraction);
                }
                previous = here;
            }
            // Dense to the top of the pyramid: the coat fills its own bounds.
            return pyramid.VoxelLength * std::exp2(static_cast<f32>(levels - 1u));
        }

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
            return 255u;
        }
        const f64 code = 1.0 + std::round(static_cast<f64>(kResolveCodesPerOctave) *
                                          std::log2(static_cast<f64>(length) / static_cast<f64>(kMinResolveLength)));
        return static_cast<u8>(std::clamp(code, 1.0, 255.0));
    }

    f32 DecodeResolveLength(u8 code) noexcept
    {
        if (code == 0u)
        {
            return 0.0f;
        }
        return kMinResolveLength * std::exp2(static_cast<f32>(code - 1u) / kResolveCodesPerOctave);
    }

    u16 Pack(f32 tau, f32 resolveLength) noexcept
    {
        return static_cast<u16>((static_cast<u32>(EncodeResolveLength(resolveLength)) << 8u) |
                                static_cast<u32>(EncodeTau(tau)));
    }

    f32 Tau(u16 packed) noexcept
    {
        return IsCooked(packed) ? DecodeTau(static_cast<u8>(packed & 0xFFu)) : 0.0f;
    }

    f32 ResolveLength(u16 packed) noexcept
    {
        return DecodeResolveLength(static_cast<u8>(packed >> 8u));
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

    void VisibilityMean::Add(f64 tau, f64 resolveLength) noexcept
    {
        const f64 t = std::exp(-ReferencePerCrossing() * std::max(tau, 0.0));
        SumT += t;
        SumTT += t * t;
        SumLengthT += resolveLength * t;
        SumLength += resolveLength;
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

    bool Bake(const GroomAsset& groom, const BakeSettings& settings, TArray<u16>& outCodes, std::string& outReason,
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
        if (!std::isfinite(settings.StepVoxels) || !(settings.StepVoxels > 0.0f) || settings.MaxSegments == 0u)
        {
            outReason = "ambient depth march step and segment budget must be positive";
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
        std::vector<glm::vec3> shaped(points.size());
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
        const u32 stride =
            static_cast<u32>((totalSegments + static_cast<u64>(settings.MaxSegments) - 1u) / settings.MaxSegments);
        stats.Stride = std::max(stride, 1u);

        GroomCoatShadow::DensityVolume volume;
        {
            std::vector<GroomCoatShadow::CoatSegment> segments;
            segments.reserve(static_cast<sizet>(totalSegments / stats.Stride) + 64u);
            for (u32 curve = 0; curve < curveCount; curve += stats.Stride)
            {
                const u32 first = groom.GetCurveFirstPoint(curve);
                const u32 count = groom.GetCurvePointCount(curve);
                const GroomCoatGroupDesc desc = groom.GetGroupCoat(groupIds[curve]);
                // Density is the share of the group's strands a build keeps and
                // Width a factor on each one's diameter: both are fibre area.
                const f32 radiusScale = 0.5f * SanitizedScale(desc.Width) * SanitizedScale(desc.Density) *
                                        static_cast<f32>(stats.Stride);
                for (u32 i = 0; i + 1u < count; ++i)
                {
                    GroomCoatShadow::CoatSegment segment;
                    segment.A = shaped[first + i];
                    segment.B = shaped[first + i + 1u];
                    segment.RadiusA = widths[first + i] * radiusScale;
                    segment.RadiusB = widths[first + i + 1u] * radiusScale;
                    segments.push_back(segment);
                }
            }

            GroomCoatShadow::DensityVolumeSettings volumeSettings;
            volumeSettings.Resolution = settings.Resolution;
            volumeSettings.RadiusExtent = 1.0f / static_cast<f32>(stats.Stride);
            GroomCoatShadow::DensityVolumeBuildStats volumeStats;
            if (!GroomCoatShadow::BuildDensityVolume(segments, volumeSettings, volume, &volumeStats))
            {
                outReason = "the groom's segments bin into no density volume";
                return false;
            }
            stats.SegmentsBinned = volumeStats.SegmentsBinned;
        }

        DensityPyramid pyramid;
        BuildPyramid(volume, pyramid);
        stats.Dimensions = volume.Dimensions;
        stats.VoxelLength = pyramid.VoxelLength;

        outCodes.SetNumZeroed(static_cast<i32>(pointCount));
        u16* const codes = outCodes.GetData();
        std::vector<f32> curveTau(curveCount, 0.0f);
        std::vector<f32> curveTransmittance(curveCount, 0.0f);
        std::vector<f32> curveLength(curveCount, 0.0f);

        const u32 directions = settings.Directions;
        const f32 stepVoxels = settings.StepVoxels;
        ParallelFor("GroomAmbientDepthBake", static_cast<i32>(curveCount), 64,
                    [&](i32 index)
                    {
                        const u32 curve = static_cast<u32>(index);
                        const u32 first = groom.GetCurveFirstPoint(curve);
                        const u32 count = groom.GetCurvePointCount(curve);
                        f64 tauSum = 0.0;
                        f64 transmittanceSum = 0.0;
                        f64 lengthSum = 0.0;
                        for (u32 p = 0; p < count; ++p)
                        {
                            const glm::vec3& position = shaped[first + p];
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

                            VisibilityMean mean;
                            for (u32 d = 0; d < directions; ++d)
                            {
                                const f32 angle =
                                    glm::two_pi<f32>() * static_cast<f32>(d) / static_cast<f32>(directions);
                                const glm::vec3 direction = (u * std::cos(angle)) + (v * std::sin(angle));
                                mean.Add(GroomCoatShadow::SampleDensityVolume(volume, position, direction, true,
                                                                              stepVoxels));
                            }
                            const f32 tau = mean.Tau();
                            const f32 resolveLength = ResolveLengthAt(pyramid, position);
                            codes[first + p] = Pack(tau, resolveLength);
                            tauSum += static_cast<f64>(tau);
                            transmittanceSum += std::exp(-ReferencePerCrossing() * static_cast<f64>(tau));
                            lengthSum += static_cast<f64>(resolveLength);
                        }
                        curveTau[curve] = static_cast<f32>(tauSum);
                        curveTransmittance[curve] = static_cast<f32>(transmittanceSum);
                        curveLength[curve] = static_cast<f32>(lengthSum);
                    });

        // Summed in curve order, after the tasks: the stats are then the same
        // whatever the task count.
        for (u32 curve = 0; curve < curveCount; ++curve)
        {
            stats.MeanTau += static_cast<f64>(curveTau[curve]);
            stats.MeanTransmittance += static_cast<f64>(curveTransmittance[curve]);
            stats.MeanResolveLength += static_cast<f64>(curveLength[curve]);
        }
        stats.Points = pointCount;
        stats.MeanTau /= static_cast<f64>(pointCount);
        stats.MeanTransmittance /= static_cast<f64>(pointCount);
        stats.MeanResolveLength /= static_cast<f64>(pointCount);

        if (outStats != nullptr)
        {
            *outStats = stats;
        }
        return true;
    }

    Sample SampleCurve(std::span<const u16> curveCodes, f32 t) noexcept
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
        return out;
    }

    bool ValidateCodes(std::span<const u16> codes, u64 pointCount, std::string& outReason)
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
                outReason = std::format("ambient depth of point {} is not cooked in an array that claims to be", p);
                return false;
            }
        }
        return true;
    }
} // namespace OloEngine::GroomAmbientDepth
