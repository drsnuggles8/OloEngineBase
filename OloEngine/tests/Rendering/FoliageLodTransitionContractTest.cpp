#include "OloEnginePCH.h"

// OLO_TEST_LAYER: cullinglod
// =============================================================================
// FoliageLodTransitionContractTest — issue #1237.
//
// Pins the math in OloEngine/src/OloEngine/Terrain/Foliage/FoliageLodTransition.h
// and, through it, the GLSL twin every foliage stage and the cull kernel
// compile (OloEditor/assets/shaders/include/FoliageLodTransition.glsl). The two
// carry the same functions with the same names; nothing makes a drift between
// them a compile error, so the contracts here are what the evidence captures
// are checked against when one moves.
//
// The four things worth asserting, and why each is the one that would break:
//
//   1. **Identity when unauthored.** Every field defaults to the value that
//      makes the whole file a no-op. A scene, a save or a test that predates
//      #1237 has to render EXACTLY as it did — the feature must be asked for.
//   2. **Coverage invariance.** `effectiveKeep * compensation^2 == 1` is the
//      whole claim of "coverage-preserving". The subtle half is that the
//      EFFECTIVE keep counts a partially-faded plant at its fade value, which
//      is the integral of the fade ramp and not `k`. Compensating by `k` alone
//      over-grows the survivors by the whole fade band — a half-right that
//      survives a screenshot.
//   3. **The hand-over still happens where the author said.** The per-instance
//      spread is centred, so its MEAN over a layer is the authored threshold.
//      An off-centre spread would move every authored ladder the moment the
//      feature was switched on, which is the one thing a transition-smoothing
//      change must not do.
//   4. **The anti-oscillation bound, as it actually is.** Hysteresis here is
//      one frame of memory (the sign of the distance derivative), not a latch,
//      so a two-frame camera oscillation still flips plants. What decorrelation
//      buys is that it flips a BOUNDED FRACTION rather than the whole layer.
//      The test asserts that bound and not an absolute guarantee the design
//      does not have — see the header.
// =============================================================================

#include "OloEngine/Terrain/Foliage/FoliageLayer.h"
#include "OloEngine/Terrain/Foliage/FoliageLodTransition.h"
#include "OloEngine/Terrain/Foliage/FoliageTreeTable.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace OloEngine
{
    namespace
    {
        // A layer of plants, each with the draw it would get in the shader: the tree table's
        // hash over the packed position of a plant somewhere in its chunk.
        f32 PlantDraw(u32 x, u32 z)
        {
            const u32 plan = (x * 7919u & 0xffffu) | (z * 104729u & 0xffffu) << 16u;
            return FoliageTreeTable::SeedFromHash(FoliageTreeTable::Hash(plan, (x / 8u) | (z / 8u) << 16u, 31u));
        }

        std::vector<f32> MakeLayerHashes(u32 count)
        {
            std::vector<f32> hashes;
            hashes.reserve(count);
            for (u32 i = 0; i < count; ++i)
                hashes.push_back(PlantDraw(i % 97u, i / 97u));
            return hashes;
        }
    } // namespace

    // ── 1. Identity ─────────────────────────────────────────────────────────

    TEST(FoliageLodTransitionContract, AnUnauthoredLayerIsTheIdentityAtEveryDistance)
    {
        const FoliageLayer layer;
        EXPECT_FLOAT_EQ(layer.LodTransitionSpread, 0.0f);
        EXPECT_FLOAT_EQ(layer.LodHysteresis, 0.0f);
        EXPECT_FALSE(layer.LodStochasticCoverage);
        EXPECT_FALSE(layer.LodSolidFade);
        EXPECT_FALSE(layer.UseDensityLod);

        const auto params = FoliageLod::Params::Identity();
        ASSERT_FALSE(params.Enabled);
        ASSERT_FALSE(params.StochasticCoverage);
        EXPECT_FLOAT_EQ(FoliageLod::PackFlags(params), 0.0f);

        for (f32 dist = 0.0f; dist <= 500.0f; dist += 2.5f)
        {
            for (const f32 hash : { 0.0f, 0.25f, 0.5f, 0.999f })
            {
                const auto d = FoliageLod::EvaluateDensity(params, hash, dist);
                EXPECT_FLOAT_EQ(d.Alpha, 1.0f) << "dist " << dist << " hash " << hash;
                EXPECT_FLOAT_EQ(d.ScaleCompensation, 1.0f) << "dist " << dist << " hash " << hash;
            }
        }

        // A zero spread puts every plant on the authored number, which is what
        // makes the pre-#1237 hand-over bit-identical rather than merely close.
        for (const f32 hash : { 0.0f, 0.3f, 0.7f, 0.999f })
        {
            EXPECT_FLOAT_EQ(FoliageLod::TransitionDistance(30.0f, hash, 0.0f, 0.0f), 30.0f);
            EXPECT_FLOAT_EQ(FoliageLod::HysteresisOffset(30.0f, true, 0.0f), 0.0f);
            EXPECT_FLOAT_EQ(FoliageLod::HysteresisOffset(30.0f, false, 0.0f), 0.0f);
        }
    }

    TEST(FoliageLodTransitionContract, TheFlagBitfieldPacksItsSwitchesIndependently)
    {
        FoliageLod::Params p;
        EXPECT_FLOAT_EQ(FoliageLod::PackFlags(p), 0.0f);
        p.Enabled = true;
        EXPECT_FLOAT_EQ(FoliageLod::PackFlags(p), 1.0f);
        p.Enabled = false;
        p.StochasticCoverage = true;
        EXPECT_FLOAT_EQ(FoliageLod::PackFlags(p), 2.0f);
        p.Enabled = true;
        EXPECT_FLOAT_EQ(FoliageLod::PackFlags(p), 3.0f);
        p.SolidFade = true;
        EXPECT_FLOAT_EQ(FoliageLod::PackFlags(p), 7.0f);
        p.Enabled = false;
        p.StochasticCoverage = false;
        EXPECT_FLOAT_EQ(FoliageLod::PackFlags(p), 4.0f);
    }

    // ── 2. Coverage preservation ────────────────────────────────────────────

    TEST(FoliageLodTransitionContract, CompensationInvertsTheEffectiveKeepFractionExactly)
    {
        // The relation the whole feature rests on, over a sweep rather than at
        // one point. maxScale is far above anything the clamp would reach so
        // the identity is tested, not the cap.
        constexpr f32 kUncapped = 1000.0f;
        for (f32 keep = 1.0f; keep > 0.02f; keep -= 0.01f)
        {
            for (const f32 fade : { 0.0f, 0.05f, 0.2f, 0.5f })
            {
                const f32 effective = FoliageLod::EffectiveKeepFraction(keep, fade);
                const f32 comp = FoliageLod::CoverageCompensation(keep, fade, kUncapped);
                EXPECT_NEAR(effective * comp * comp, 1.0f, 1e-4f)
                    << "keep " << keep << " fade " << fade;
            }
        }
    }

    TEST(FoliageLodTransitionContract, ThinningALayerPreservesItsSummedApparentCoverage)
    {
        // The relation above, but measured the way the image is: over a real
        // population of hashes, summing each survivor's fade times the area it
        // covers. This is what "apparent coverage is preserved" means, and it
        // is the assertion that would fail if the half-fade-band correction
        // were dropped — the closed-form one above would still pass.
        const std::vector<f32> hashes = MakeLayerHashes(20000);

        FoliageLod::Params params;
        params.Enabled = true;
        params.Start = 20.0f;
        params.End = 120.0f;
        params.MinFraction = 0.2f;
        params.FadeFraction = 0.12f;
        params.MaxScale = 8.0f; // well above 1/sqrt(effective keep), so never capped
        params = FoliageLod::Sanitise(params);

        const auto coverageAt = [&](f32 dist)
        {
            f64 sum = 0.0;
            for (const f32 h : hashes)
            {
                const auto d = FoliageLod::EvaluateDensity(params, h, dist);
                // Area scales with the SQUARE of the linear compensation.
                sum += static_cast<f64>(d.Alpha) * static_cast<f64>(d.ScaleCompensation) *
                       static_cast<f64>(d.ScaleCompensation);
            }
            return sum;
        };

        const f64 unthinned = coverageAt(0.0f);
        ASSERT_DOUBLE_EQ(unthinned, static_cast<f64>(hashes.size()))
            << "inside the start distance nothing is thinned and nothing is grown";

        // 1% is the sampling error of 20 000 uniform hashes against the
        // continuum the closed form describes, not a slack tolerance — the
        // uncompensated arm below misses by ~60%, three orders of magnitude out.
        for (const f32 dist : { 30.0f, 50.0f, 80.0f, 120.0f, 400.0f })
        {
            EXPECT_NEAR(coverageAt(dist) / unthinned, 1.0, 0.01) << "dist " << dist;
        }

        // The control: without the compensation the layer visibly thins. If
        // this passed too, the assertion above would be measuring nothing.
        f64 uncompensated = 0.0;
        for (const f32 h : hashes)
            uncompensated += FoliageLod::EvaluateDensity(params, h, 400.0f).Alpha;
        EXPECT_LT(uncompensated / unthinned, 0.3) << "the un-grown survivors cover far less";
    }

    TEST(FoliageLodTransitionContract, TheDensityFloorIsAFloorAndTheKeepFractionIsMonotone)
    {
        constexpr f32 kStart = 25.0f;
        constexpr f32 kEnd = 90.0f;
        constexpr f32 kFloor = 0.3f;

        f32 previous = 2.0f;
        for (f32 dist = 0.0f; dist <= 500.0f; dist += 1.0f)
        {
            const f32 keep = FoliageLod::DensityKeepFraction(dist, kStart, kEnd, kFloor);
            EXPECT_LE(keep, previous + 1e-6f) << "keep fraction must never rise with distance, at " << dist;
            EXPECT_GE(keep, kFloor - 1e-6f) << "never thins past the floor, at " << dist;
            EXPECT_LE(keep, 1.0f);
            previous = keep;
        }
        EXPECT_FLOAT_EQ(FoliageLod::DensityKeepFraction(0.0f, kStart, kEnd, kFloor), 1.0f);
        EXPECT_FLOAT_EQ(FoliageLod::DensityKeepFraction(kStart, kStart, kEnd, kFloor), 1.0f);
        EXPECT_NEAR(FoliageLod::DensityKeepFraction(kEnd, kStart, kEnd, kFloor), kFloor, 1e-6f);
    }

    TEST(FoliageLodTransitionContract, AThinningPlantFadesRatherThanVanishing)
    {
        // The per-plant pop the fade band exists to remove: walk one plant out
        // and assert its alpha never steps by more than a little between
        // adjacent metres. With a zero fade band the same walk steps by 1.
        FoliageLod::Params params;
        params.Enabled = true;
        params.Start = 10.0f;
        params.End = 60.0f;
        params.MinFraction = 0.1f;
        params.FadeFraction = 0.2f;
        params = FoliageLod::Sanitise(params);

        FoliageLod::Params hard = params;
        hard.FadeFraction = 0.0f;

        // A hash comfortably inside the range the threshold sweeps through.
        constexpr f32 kHash = 0.55f;
        f32 worstSmooth = 0.0f;
        f32 worstHard = 0.0f;
        f32 prevSmooth = FoliageLod::EvaluateDensity(params, kHash, 0.0f).Alpha;
        f32 prevHard = FoliageLod::EvaluateDensity(hard, kHash, 0.0f).Alpha;
        for (f32 dist = 0.05f; dist <= 80.0f; dist += 0.05f)
        {
            const f32 s = FoliageLod::EvaluateDensity(params, kHash, dist).Alpha;
            const f32 h = FoliageLod::EvaluateDensity(hard, kHash, dist).Alpha;
            worstSmooth = std::max(worstSmooth, std::abs(s - prevSmooth));
            worstHard = std::max(worstHard, std::abs(h - prevHard));
            prevSmooth = s;
            prevHard = h;
        }
        EXPECT_FLOAT_EQ(worstHard, 1.0f) << "a zero fade band IS the pop — the control must show it";
        EXPECT_LT(worstSmooth, 0.05f) << "with a fade band the plant dims out over metres";
    }

    // ── 3. The ladder does not move ─────────────────────────────────────────

    TEST(FoliageLodTransitionContract, TheSpreadIsCentredSoTheMeanHandoverIsTheAuthoredDistance)
    {
        const std::vector<f32> hashes = MakeLayerHashes(20000);
        constexpr f32 kNominal = 30.0f;
        constexpr f32 kSpread = 12.0f;

        f64 sum = 0.0;
        f32 lo = 1e9f;
        f32 hi = -1e9f;
        for (const f32 h : hashes)
        {
            const f32 d = FoliageLod::TransitionDistance(kNominal, h, kSpread, 0.0f);
            sum += d;
            lo = std::min(lo, d);
            hi = std::max(hi, d);
        }
        EXPECT_NEAR(sum / static_cast<f64>(hashes.size()), kNominal, 0.1)
            << "raising the spread must not move where the layer hands over on average";
        EXPECT_NEAR(hi - lo, kSpread, 0.05) << "the offsets span exactly the authored spread";
        EXPECT_GE(lo, kNominal - 0.5f * kSpread - 0.05f);
        EXPECT_LE(hi, kNominal + 0.5f * kSpread + 0.05f);
    }

    TEST(FoliageLodTransitionContract, TheInstanceHashIsUniformAndDoesNotCollapseOntoAGrid)
    {
        // #1254 measured the neighbouring bit-reinterpreting hash collapsing an
        // 80x80 grid onto 32 distinct values. A thinning mask built on 32
        // values deletes plants in diagonal stripes, so this hash is asserted
        // both for SPREAD and for uniformity.
        std::vector<f32> values;
        values.reserve(80 * 80);
        for (u32 x = 0; x < 80; ++x)
            for (u32 z = 0; z < 80; ++z)
                values.push_back(PlantDraw(x, z));

        std::array<u32, 16> buckets{};
        for (const f32 v : values)
        {
            ASSERT_GE(v, 0.0f);
            ASSERT_LT(v, 1.0f);
            ++buckets[std::min<sizet>(15, static_cast<sizet>(v * 16.0f))];
        }
        const auto expected = static_cast<f32>(values.size()) / 16.0f;
        for (sizet i = 0; i < buckets.size(); ++i)
        {
            EXPECT_GT(static_cast<f32>(buckets[i]), expected * 0.75f) << "bucket " << i;
            EXPECT_LT(static_cast<f32>(buckets[i]), expected * 1.25f) << "bucket " << i;
        }

        // One step of the packed position, another chunk or another layer is another draw.
        const u32 plant = FoliageTreeTable::Hash(0x12345678u, 5u, 31u);
        EXPECT_NE(plant, FoliageTreeTable::Hash(0x12345679u, 5u, 31u));
        EXPECT_NE(plant, FoliageTreeTable::Hash(0x12345678u, 6u, 31u));
        EXPECT_NE(plant, FoliageTreeTable::Hash(0x12345678u, 5u, 48u));
    }

    // ── 4. Hysteresis, and the bound it actually gives ──────────────────────

    TEST(FoliageLodTransitionContract, HysteresisMovesTheBandInTheDirectionOfTravel)
    {
        constexpr f32 kNominal = 40.0f;
        constexpr f32 kH = 0.1f;
        const f32 out = FoliageLod::HysteresisOffset(kNominal, /*receding*/ true, kH);
        const f32 in = FoliageLod::HysteresisOffset(kNominal, /*receding*/ false, kH);
        EXPECT_FLOAT_EQ(out, kNominal * kH);
        EXPECT_FLOAT_EQ(in, -kNominal * kH);
        EXPECT_GT(FoliageLod::TransitionDistance(kNominal, 0.5f, 0.0f, out),
                  FoliageLod::TransitionDistance(kNominal, 0.5f, 0.0f, in))
            << "a retreating viewer holds the near representation longer";
    }

    TEST(FoliageLodTransitionContract, HysteresisSlidesTheBandWithoutChangingItsWidth)
    {
        // The property the callers rely on, and the one a per-edge FACTOR
        // silently breaks: a factor scales both edges, so the band's WIDTH
        // scales with it too and a plant's hand-over takes measurably longer
        // walking away than walking in. This was the first implementation and
        // it disagreed with its own comment — caught in review, not by a test,
        // which is why there is now a test.
        constexpr f32 kStart = 40.0f;
        constexpr f32 kEnd = 55.0f;
        constexpr f32 kSpread = 12.0f;
        constexpr f32 kH = 0.08f;

        for (const f32 hash : { 0.0f, 0.13f, 0.5f, 0.87f, 0.999f })
        {
            const f32 outShift = FoliageLod::HysteresisOffset(kStart, true, kH);
            const f32 inShift = FoliageLod::HysteresisOffset(kStart, false, kH);

            const f32 outWidth = FoliageLod::TransitionDistance(kEnd, hash, kSpread, outShift) -
                                 FoliageLod::TransitionDistance(kStart, hash, kSpread, outShift);
            const f32 inWidth = FoliageLod::TransitionDistance(kEnd, hash, kSpread, inShift) -
                                FoliageLod::TransitionDistance(kStart, hash, kSpread, inShift);
            EXPECT_NEAR(outWidth, kEnd - kStart, 1e-3f) << "hash " << hash;
            EXPECT_NEAR(inWidth, kEnd - kStart, 1e-3f) << "hash " << hash;
        }

        // And the coverage it produces is the same curve, shifted: a plant
        // crossing outward and the same plant crossing inward spend the same
        // distance mid-hand-over.
        const auto bandTravel = [&](bool receding)
        {
            f32 entered = -1.0f;
            f32 left = -1.0f;
            for (f32 d = 0.0f; d < 120.0f; d += 0.01f)
            {
                const f32 prev = receding ? d - 1.0f : d + 1.0f;
                const f32 c = FoliageLod::MeshCoverageLod(d, prev, kStart, kEnd, 0.5f, kSpread, kH);
                if (c < 1.0f && entered < 0.0f)
                    entered = d;
                if (c <= 0.0f && entered >= 0.0f && left < 0.0f)
                    left = d;
            }
            return left - entered;
        };
        EXPECT_NEAR(bandTravel(true), bandTravel(false), 0.05f)
            << "the hand-over takes a different distance depending on which way the viewer is moving";
    }

    TEST(FoliageLodTransitionContract, DecorrelationBoundsHowMuchOfALayerACameraWobbleCanFlip)
    {
        // The honest statement of the anti-oscillation property. A camera
        // oscillating across the threshold flips the plants whose OWN threshold
        // lies inside its travel — with no spread that is the whole layer (the
        // ring), and with a spread it is roughly amplitude/spread of it.
        const std::vector<f32> hashes = MakeLayerHashes(20000);
        constexpr f32 kNominal = 40.0f;
        constexpr f32 kAmplitude = 0.5f; // metres of camera wobble

        const auto flippedFraction = [&](f32 spread)
        {
            u32 flipped = 0;
            for (const f32 h : hashes)
            {
                // Two frames of a wobble: out to +amplitude (receding), then
                // back to -amplitude (approaching). A plant "flips" when the
                // two frames disagree about which side of its own threshold it
                // is on.
                const f32 outward = FoliageLod::TransitionDistance(
                    kNominal, h, spread, FoliageLod::HysteresisOffset(kNominal, true, 0.05f));
                const f32 inward = FoliageLod::TransitionDistance(
                    kNominal, h, spread, FoliageLod::HysteresisOffset(kNominal, false, 0.05f));
                const bool nearOnTheWayOut = (kNominal + kAmplitude) < outward;
                const bool nearOnTheWayIn = (kNominal - kAmplitude) < inward;
                if (nearOnTheWayOut != nearOnTheWayIn)
                    ++flipped;
            }
            return static_cast<f32>(flipped) / static_cast<f32>(hashes.size());
        };

        const f32 withoutSpread = flippedFraction(0.0f);
        const f32 withSpread = flippedFraction(20.0f);

        EXPECT_GT(withoutSpread, 0.99f)
            << "with every plant on one threshold a wobble flips the WHOLE layer — the ring";
        EXPECT_LT(withSpread, 0.25f) << "decorrelated, only the plants near their own threshold flip";
        // The bound the header claims. The hysteresis widens the interval the
        // two frames disagree over beyond the raw 2*amplitude, so the bound is
        // stated against the hysteretic width rather than the wobble alone.
        constexpr f32 kHystereticWidth = 2.0f * kAmplitude + 2.0f * 0.05f * kNominal;
        EXPECT_LE(withSpread, kHystereticWidth / 20.0f + 0.02f)
            << "the flipping fraction is bounded by the disagreement width over the spread";
    }

    // ── Sanitisation ────────────────────────────────────────────────────────

    TEST(FoliageLodTransitionContract, SanitiseNeverLetsANonFiniteAuthoredValueReachTheShaders)
    {
        const f32 nan = std::numeric_limits<f32>::quiet_NaN();
        const f32 inf = std::numeric_limits<f32>::infinity();

        FoliageLod::Params hostile;
        hostile.Enabled = true;
        hostile.StochasticCoverage = true;
        hostile.SolidFade = true;
        hostile.Start = nan;
        hostile.End = -inf;
        hostile.MinFraction = nan;
        hostile.FadeFraction = inf;
        hostile.MaxScale = nan;
        hostile.TransitionSpread = -inf;
        hostile.Hysteresis = nan;

        const auto clean = FoliageLod::Sanitise(hostile);
        for (const f32 v : { clean.Start, clean.End, clean.MinFraction, clean.FadeFraction, clean.MaxScale,
                             clean.TransitionSpread, clean.Hysteresis })
        {
            EXPECT_TRUE(std::isfinite(v));
        }
        EXPECT_GE(clean.End, clean.Start) << "an inverted band makes a smoothstep undefined";
        EXPECT_GE(clean.MinFraction, FoliageLod::kMinKeepFraction) << "guards the reciprocal square root";
        EXPECT_GE(clean.MaxScale, 1.0f) << "the compensation may never shrink a plant";
        EXPECT_TRUE(clean.Enabled);
        EXPECT_TRUE(clean.StochasticCoverage) << "sanitising must not silently switch the feature off";
        EXPECT_TRUE(clean.SolidFade) << "sanitising must not silently switch the feature off";

        // And the sanitised numbers produce finite results everywhere.
        for (f32 dist = 0.0f; dist <= 500.0f; dist += 5.0f)
        {
            const auto d = FoliageLod::EvaluateDensity(clean, 0.5f, dist);
            EXPECT_TRUE(std::isfinite(d.Alpha));
            EXPECT_TRUE(std::isfinite(d.ScaleCompensation));
            EXPECT_GE(d.ScaleCompensation, 1.0f);
        }
    }

    TEST(FoliageLodTransitionContract, SanitiseKeepsAnInvertedAuthoredBandUsable)
    {
        FoliageLod::Params inverted;
        inverted.Enabled = true;
        inverted.Start = 90.0f;
        inverted.End = 20.0f; // author dragged End below Start
        const auto clean = FoliageLod::Sanitise(inverted);
        EXPECT_FLOAT_EQ(clean.Start, 90.0f);
        EXPECT_FLOAT_EQ(clean.End, 90.0f) << "collapses to a hard step at Start rather than inverting";

        // The keep fraction is still monotone across the collapsed band.
        EXPECT_FLOAT_EQ(FoliageLod::DensityKeepFraction(0.0f, clean.Start, clean.End, clean.MinFraction), 1.0f);
        EXPECT_FLOAT_EQ(FoliageLod::DensityKeepFraction(200.0f, clean.Start, clean.End, clean.MinFraction),
                        clean.MinFraction);
    }

    // THE MESH REGION ADMITS EVERY PLANT THAT HAS MESH COVERAGE (#1533). The GPU
    // cull appends a survivor to the region its mesh parts draw only when its
    // pivot is within MeshRegionReach; a plant the vertex stage would still give
    // mesh coverage, left out, is a hole in the near field. So: over every
    // per-plant offset, both directions of travel and a spread of bands, any
    // distance with MeshCoverageLod > 0 is inside the reach. And the reach is
    // not vacuous: it is within a few percent of the band's far edge plus the
    // spread and hysteresis, so the region is a near-field region rather than
    // the whole layer.
    TEST(FoliageLodTransitionContract, TheMeshRegionReachesEveryPlantThatStillHasMeshCoverage)
    {
        struct Band
        {
            f32 Start;
            f32 End;
            f32 Spread;
            f32 Hysteresis;
        };
        constexpr std::array<Band, 5> kBands{ { { 4.5f, 6.0f, 1.0f, 0.0f },
                                                { 22.0f, 30.0f, 0.0f, 0.0f },
                                                { 22.0f, 30.0f, 6.0f, 0.15f },
                                                { 0.0f, 0.5f, 2.0f, 0.5f },
                                                { 10.0f, 10.0f, 0.0f, 0.0f } } };
        for (const Band& band : kBands)
        {
            SCOPED_TRACE(testing::Message() << "band [" << band.Start << ", " << band.End << "] spread " << band.Spread
                                            << " hysteresis " << band.Hysteresis);
            const f32 reach = FoliageLod::MeshRegionReach(band.Start, band.End, band.Spread, band.Hysteresis);
            f32 farthestCovered = 0.0f;
            for (i32 o = 0; o <= 100; ++o)
            {
                const f32 offset = static_cast<f32>(o) / 100.0f * 0.999f;
                for (const bool receding : { false, true })
                {
                    for (f32 dist = 0.0f; dist <= band.End * 2.0f + band.Spread + 10.0f; dist += 0.01f)
                    {
                        const f32 prev = receding ? dist - 0.05f : dist + 0.05f;
                        if (FoliageLod::MeshCoverageLod(dist, prev, band.Start, band.End, offset, band.Spread,
                                                        band.Hysteresis) > 0.0f)
                            farthestCovered = std::max(farthestCovered, dist);
                    }
                }
            }
            EXPECT_LE(farthestCovered, reach) << "a plant at " << farthestCovered << " m still has mesh coverage and "
                                              << "the region, reaching " << reach << " m, leaves it out";
            const f32 nominal = std::max(band.End, band.Start + 1e-3f) + 0.5f * band.Spread + band.Start * band.Hysteresis;
            EXPECT_LE(reach, nominal * 1.01f + 0.1f) << "the reach is padded well past the band: the region stops "
                                                        "being a near-field region";
        }
        EXPECT_EQ(FoliageLod::MeshRegionReach(0.0f, 0.0f, 1.0f, 0.2f), 0.0f) << "a layer with no mesh has no region";
    }

    // ── The three levels (issue #2093) ───────────────────────────────────────

    TEST(FoliageLodTransitionContract, NearMiddleAndPictureSplitEveryPixelExactlyOnce)
    {
        // Near to middle over [30, 40], middle to picture over [85, 120], decorrelated
        // per plant and hysteretic: whatever the distance, the plant and the direction of
        // travel, one dither value belongs to exactly one of the three draws.
        constexpr f32 spread = 12.0f;
        constexpr f32 hysteresis = 0.08f;
        std::array<u32, 3> kept{};
        for (f32 dist = 0.0f; dist < 140.0f; dist += 0.37f)
        {
            for (const f32 seed : { 0.0f, 0.21f, 0.5f, 0.83f, 0.999f })
            {
                for (const f32 step : { -0.5f, 0.5f })
                {
                    const auto shares = FoliageLod::SharesAt(dist, dist - step, 30.0f, 40.0f, 85.0f, 120.0f, seed, spread, hysteresis);
                    ASSERT_LE(shares.Near, shares.Mesh);
                    for (f32 dither = 0.0f; dither < 1.0f; dither += 0.0625f)
                    {
                        const std::array owns{
                            FoliageLod::LevelKeeps(true, FoliageLod::LevelShare(FoliageLod::kNearLevel, shares), dither),
                            FoliageLod::LevelKeeps(true, FoliageLod::LevelShare(FoliageLod::kMiddleLevel, shares), dither),
                            FoliageLod::LevelKeeps(false, FoliageLod::LevelShare(FoliageLod::kPictureLevel, shares), dither)
                        };
                        ASSERT_EQ(std::ranges::count(owns, true), 1)
                            << "at " << dist << " m, plant " << seed << ", dither " << dither;
                        for (sizet i = 0; i < owns.size(); ++i)
                            kept[i] += owns[i] ? 1u : 0u;
                    }
                }
            }
        }
        for (const u32 count : kept)
            EXPECT_GT(count, 1000u) << "a level never drew, so the partition proves nothing about it";
    }

    TEST(FoliageLodTransitionContract, BandsThatTouchUnderHysteresisStillSplitExactly)
    {
        // The shift of a band grows with its distance, so walking in can slide the far
        // band into the near one when the layer authored them touching.
        for (f32 dist = 20.0f; dist < 60.0f; dist += 0.13f)
        {
            const auto shares = FoliageLod::SharesAt(dist, dist + 1.0f, 30.0f, 40.0f, 40.0f, 50.0f, 0.5f, 0.0f, 0.5f);
            for (f32 dither = 0.0f; dither < 1.0f; dither += 0.03f)
            {
                const u32 owners = static_cast<u32>(FoliageLod::LevelKeeps(true, FoliageLod::LevelShare(FoliageLod::kNearLevel, shares), dither)) +
                                   static_cast<u32>(FoliageLod::LevelKeeps(true, FoliageLod::LevelShare(FoliageLod::kMiddleLevel, shares), dither)) +
                                   static_cast<u32>(FoliageLod::LevelKeeps(false, FoliageLod::LevelShare(FoliageLod::kPictureLevel, shares), dither));
                ASSERT_EQ(owners, 1u) << dist << " " << dither;
            }
        }
    }

    TEST(FoliageLodTransitionContract, WithoutAMiddleMeshTheNearMeshKeepsTheWholeMeshShare)
    {
        for (f32 dist = 0.0f; dist < 60.0f; dist += 0.5f)
        {
            const f32 before = FoliageLod::MeshCoverageLod(dist, dist, 22.0f, 30.0f, 0.4f, 6.0f, 0.0f);
            const auto shares = FoliageLod::SharesAt(dist, dist, 11.0f, 0.0f, 22.0f, 30.0f, 0.4f, 6.0f, 0.0f);
            EXPECT_FLOAT_EQ(FoliageLod::LevelShare(FoliageLod::kNearLevel, shares), before);
            EXPECT_FLOAT_EQ(FoliageLod::LevelShare(FoliageLod::kPictureLevel, shares), before);
        }
    }

    // A coarse shadow level draws cards only (#1580) and says so with a zero mesh band. The near-to-middle
    // band is still the layer's, and once took every plant within it away from the card: no shadow near by.
    TEST(FoliageLodTransitionContract, AViewWithoutMeshesGivesEveryPlantToThePicture)
    {
        for (f32 dist = 0.0f; dist < 140.0f; dist += 0.5f)
        {
            const auto shares = FoliageLod::SharesAt(dist, dist, 30.0f, 40.0f, 0.0f, 0.0f, 0.4f, 6.0f, 0.0f);
            for (const f32 dither : { 0.0f, 0.5f, 0.999f })
                ASSERT_TRUE(FoliageLod::LevelKeeps(false, FoliageLod::LevelShare(FoliageLod::kPictureLevel, shares), dither)) << dist;
        }
        EXPECT_GT(FoliageLod::SharesAt(35.0f, 35.0f, 30.0f, 40.0f, 85.0f, 120.0f, 0.4f, 6.0f, 0.0f).Mesh, 0.99f) << "the control: with meshes the card is empty there";
    }

    // ── Far levels (#2093) ──────────────────────────────────────────────────

    TEST(FoliageLodTransitionContract, APlantStopsAtItsLeastHeightOnTheScreen)
    {
        // 1080 lines at a 45 degree field of view: a metre is 1304 pixels a metre away.
        constexpr f32 kPixelScale = 1303.7f;
        EXPECT_FLOAT_EQ(FoliageLod::ScreenReach(kPixelScale, 0.0f), 0.0f);
        EXPECT_FLOAT_EQ(FoliageLod::ScreenReach(0.0f, 12.0f), 0.0f) << "an orthographic view has no such distance";
        const f32 reach = FoliageLod::ScreenReach(kPixelScale, 12.0f);
        for (const f32 height : { 4.0f, 11.0f, 24.0f })
        {
            const f32 gone = kPixelScale * height / 12.0f; // where it is 12 pixels tall
            EXPECT_FLOAT_EQ(FoliageLod::ScreenSizeAlpha(0.69f * gone, height, reach), 1.0f);
            EXPECT_FLOAT_EQ(FoliageLod::ScreenSizeAlpha(1.001f * gone, height, reach), 0.0f);
            f32 last = 1.0f;
            for (f32 dist = 0.6f * gone; dist < 1.1f * gone; dist += 0.001f * gone)
            {
                const f32 alpha = FoliageLod::ScreenSizeAlpha(dist, height, reach);
                EXPECT_LE(alpha, last);
                EXPECT_LT(last - alpha, 0.01f) << "a step that can be seen";
                last = alpha;
            }
        }
        // Off, no distance and no height is too much.
        EXPECT_FLOAT_EQ(FoliageLod::ScreenSizeAlpha(1.0e6f, 0.01f, 0.0f), 1.0f);
        // A smaller picture lets the same tree go sooner.
        EXPECT_LT(FoliageLod::ScreenReach(0.67f * kPixelScale, 12.0f), reach);
    }

    TEST(FoliageLodTransitionContract, TheCroppedCardHoldsAllOfThePlantFromEverySide)
    {
        // The crop of FoliageImpostorVertexStage.glsl, over plants from a pole to a flat bush. The
        // card is a square of half size 1 around the plant's bounding sphere.
        const auto crop = [](f32 halfWidth, const glm::vec3& toEye)
        {
            const f32 distance = glm::length(toEye);
            const f32 rise = std::abs(toEye.y) / distance;
            const f32 halfHeight = std::sqrt(1.0f - halfWidth * halfWidth);
            return glm::min(glm::vec2(halfWidth, halfHeight * std::sqrt(std::max(1.0f - rise * rise, 0.0f)) + halfWidth * rise) + 0.04f, glm::vec2(1.0f));
        };
        f32 thinnest = 1.0f;
        for (const f32 halfWidth : { 0.1f, 0.37f, 0.7f, 0.95f })
        {
            // A cylinder that touches the sphere is the largest plant with this width.
            const f32 halfHeight = std::sqrt(1.0f - halfWidth * halfWidth);
            for (f32 elevation = -80.0f; elevation <= 90.0f; elevation += 5.0f)
            {
                const f32 rise = glm::radians(elevation);
                // The nearest a cropped card gets: a 24 m tree at 220 m is 13 m to 220 m.
                const glm::vec3 eye = 16.0f * glm::vec3(std::cos(rise), std::sin(rise), 0.0f);
                const glm::vec3 z = glm::normalize(eye);
                const glm::vec3 up = std::abs(z.y) > 0.999f ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
                const glm::vec3 x = glm::normalize(glm::cross(up, z));
                const glm::vec3 y = glm::normalize(glm::cross(z, x));
                const glm::vec2 half = crop(halfWidth, eye);
                thinnest = std::min(thinnest, half.x * half.y);
                for (f32 turn = 0.0f; turn < 6.28f; turn += 0.1f)
                    for (const f32 level : { -1.0f, 1.0f })
                    {
                        const glm::vec3 rim(halfWidth * std::cos(turn), level * halfHeight, halfWidth * std::sin(turn));
                        // Where the ray from the eye through the point crosses the card.
                        const f32 along = glm::length(eye) / glm::dot(eye - rim, z);
                        const glm::vec3 onCard = eye + (rim - eye) * along;
                        // A side that is not cropped is the whole card's, which perspective overruns a little.
                        EXPECT_TRUE(half.x >= 1.0f || std::abs(glm::dot(onCard, x)) <= half.x + 1.0e-4f) << halfWidth << " at " << elevation;
                        EXPECT_TRUE(half.y >= 1.0f || std::abs(glm::dot(onCard, y)) <= half.y + 1.0e-4f) << halfWidth << " at " << elevation;
                    }
            }
        }
        EXPECT_LT(thinnest, 0.2f) << "the crop saves nothing";
    }

    // ── The solid fade (issue #2204) ────────────────────────────────────────
    //
    // KESTREL runs without temporal anti-aliasing, where a stochastic fade is a
    // screen door. What a solid layer promises instead is a statement about
    // SIZES and about which draw owns a pixel, so it is checked as one.

    namespace
    {
        // A forest layer that thins from 550 m and is gone at 1400 m. ForestTest has KESTREL's own numbers.
        [[nodiscard]] FoliageLod::Params ConiferLod()
        {
            FoliageLod::Params p;
            p.Enabled = true;
            p.StochasticCoverage = true;
            p.SolidFade = true;
            p.Start = 550.0f;
            p.End = 1350.0f;
            p.MinFraction = 0.35f;
            p.FadeFraction = 0.15f;
            p.MaxScale = 1.25f;
            return p;
        }
        constexpr f32 kConiferFadeStart = 900.0f;
        constexpr f32 kConiferViewDistance = 1400.0f;
    } // namespace

    TEST(FoliageLodTransitionContract, ASolidLayerShrinksEachPlantOnceAndEmptiesAtItsViewDistance)
    {
        const auto lod = ConiferLod();
        const auto hashes = MakeLayerHashes(20'000);
        for (const f32 hash : hashes)
        {
            EXPECT_FLOAT_EQ(FoliageLod::SolidShare(lod, hash, 0.0f, kConiferFadeStart, kConiferViewDistance), 1.0f);
            EXPECT_FLOAT_EQ(FoliageLod::SolidShare(lod, hash, lod.Start, kConiferFadeStart, kConiferViewDistance), 1.0f);
            EXPECT_FLOAT_EQ(
                FoliageLod::SolidShare(lod, hash, kConiferViewDistance, kConiferFadeStart, kConiferViewDistance), 0.0f)
                << "hash " << hash << " is still drawn at the end, where the layer stops";
        }
        for (f32 dist = 500.0f; dist <= 1400.0f; dist += 20.0f)
        {
            u32 shrinking = 0;
            for (const f32 hash : hashes)
            {
                const f32 here = FoliageLod::SolidShare(lod, hash, dist, kConiferFadeStart, kConiferViewDistance);
                const f32 farther = FoliageLod::SolidShare(lod, hash, dist + 5.0f, kConiferFadeStart, kConiferViewDistance);
                EXPECT_LE(farther, here + 1.0e-5f) << "a plant grows back as the camera leaves, at " << dist << " m";
                shrinking += (here > 0.0f && here < 1.0f) ? 1u : 0u;
            }
            // The dither made EVERY plant past FadeStartDistance partly missing.
            EXPECT_LE(static_cast<f32>(shrinking), (lod.FadeFraction + 0.02f) * static_cast<f32>(hashes.size()))
                << "at " << dist << " m";
        }
    }

    TEST(FoliageLodTransitionContract, ASolidLayerKeepsItsCoverageWhileItThins)
    {
        // A shrunken plant covers the square of its size; compensating it as if it
        // covered its size over-grows nothing visibly and is still the wrong sum.
        auto lod = ConiferLod();
        lod.MaxScale = 1000.0f;
        const auto hashes = MakeLayerHashes(20'000);
        for (f32 dist = 400.0f; dist <= 1600.0f; dist += 100.0f)
        {
            f64 covered = 0.0;
            for (const f32 hash : hashes)
            {
                const auto density = FoliageLod::EvaluateDensity(lod, hash, dist);
                const f64 size = static_cast<f64>(density.Alpha) * density.ScaleCompensation;
                covered += size * size;
            }
            EXPECT_NEAR(covered / static_cast<f64>(hashes.size()), 1.0, 0.02) << "at " << dist << " m";
        }
    }

    TEST(FoliageLodTransitionContract, TheSolidHandOverLeavesNoPixelOfAPlantUnowned)
    {
        constexpr f32 kSize = 20.0f;
        const glm::vec3 base(12.0f, 340.0f, -80.0f);
        const glm::vec3 centre = base + glm::vec3(0.0f, 0.5f * kSize, 0.0f);
        for (const f32 elevation : { 0.0f, 0.4f, 1.0f, 1.45f, 1.5707f })
        {
            for (const f32 distance : { 60.0f, 100.0f, 130.0f })
            {
                const glm::vec3 toEye(std::cos(elevation) * 0.6f, std::sin(elevation), std::cos(elevation) * 0.8f);
                const glm::vec3 eye = centre + distance * toEye;
                const glm::vec3 facing = glm::normalize(eye - centre);
                for (const glm::vec3 local : { glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.5f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f),
                                               glm::vec3(-0.3f, 0.2f, 0.4f), glm::vec3(0.0f, 0.4f, -0.5f), glm::vec3(0.1f, 0.9f, 0.1f) })
                {
                    const glm::vec3 onMesh = base + kSize * local;
                    // The card's point under the same pixel: that view ray, on the card's plane.
                    const glm::vec3 ray = onMesh - eye;
                    const glm::vec3 onCard = eye + ray * (glm::dot(centre - eye, facing) / glm::dot(ray, facing));
                    const f32 mesh = FoliageLod::SweepCoordinate(onMesh, base, eye, kSize);
                    const f32 card = FoliageLod::SweepCoordinate(onCard, base, eye, kSize);
                    ASSERT_NEAR(mesh, card, 0.2f * FoliageLod::kSweepOverlap)
                        << "the two shapes disagree about where one pixel is on the line";
                    EXPECT_LT(std::abs(mesh), FoliageLod::kSweepReach) << "a tip the sweep never reaches";
                    for (f32 share = 0.0f; share <= 1.0f; share += 0.01f)
                    {
                        const bool meshKeeps = FoliageLod::SweepKeep(true, FoliageLod::SweepMargin(share, mesh));
                        const bool cardKeeps = FoliageLod::SweepKeep(false, FoliageLod::SweepMargin(share, card));
                        EXPECT_TRUE(meshKeeps || cardKeeps) << "a hole at share " << share;
                    }
                    EXPECT_FALSE(FoliageLod::SweepKeep(false, FoliageLod::SweepMargin(1.0f, card)));
                    EXPECT_FALSE(FoliageLod::SweepKeep(true, FoliageLod::SweepMargin(0.0f, mesh)));
                }
            }
        }
    }

    TEST(FoliageLodTransitionContract, TheSolidHandOverTurnsAPlantIntoItsCardFromTheTopDown)
    {
        constexpr f32 kSize = 20.0f;
        const glm::vec3 base(0.0f);
        const glm::vec3 eye(0.0f, 60.0f, 80.0f);
        const f32 top = FoliageLod::SweepCoordinate({ 0.0f, kSize, 0.0f }, base, eye, kSize);
        const f32 foot = FoliageLod::SweepCoordinate(base, base, eye, kSize);
        ASSERT_GT(top, foot);
        // Halfway through the band the foot is still the mesh's and the tip the card's.
        EXPECT_TRUE(FoliageLod::SweepKeep(true, FoliageLod::SweepMargin(0.5f, foot)));
        EXPECT_FALSE(FoliageLod::SweepKeep(true, FoliageLod::SweepMargin(0.5f, top)));
        EXPECT_TRUE(FoliageLod::SweepKeep(false, FoliageLod::SweepMargin(0.5f, top)));
        EXPECT_FALSE(FoliageLod::SweepKeep(false, FoliageLod::SweepMargin(0.5f, foot)));
    }

    TEST(FoliageLodTransitionContract, TheThreeLevelsOfASolidLayerLeaveNoPixelOfAPlantUnowned)
    {
        // #2093's middle mesh under #2204's sweep: the near and middle mesh hand over along one line, the
        // middle mesh and the picture along another, and only the strip along a line is drawn twice.
        std::array<u32, 3> kept{};
        u32 twice = 0;
        u32 pixels = 0;
        for (f32 dist = 0.0f; dist < 140.0f; dist += 0.37f)
        {
            for (const f32 seed : { 0.0f, 0.21f, 0.5f, 0.83f, 0.999f })
            {
                const auto shares = FoliageLod::SharesAt(dist, dist, 30.0f, 40.0f, 85.0f, 120.0f, seed, 12.0f, 0.08f);
                for (f32 height = -0.85f; height <= 0.85f; height += 0.05f)
                {
                    const auto owns = [&](bool isMesh, f32 level)
                    {
                        return FoliageLod::SweepKeep(isMesh, FoliageLod::SolidHandover(FoliageLod::LevelShare(level, shares), height));
                    };
                    const std::array drawn{ owns(true, FoliageLod::kNearLevel), owns(true, FoliageLod::kMiddleLevel),
                                            owns(false, FoliageLod::kPictureLevel) };
                    const auto owners = std::ranges::count(drawn, true);
                    ASSERT_GE(owners, 1) << "a hole at " << dist << " m, plant " << seed << ", height " << height;
                    ASSERT_LE(owners, 2) << "at " << dist << " m, plant " << seed << ", height " << height;
                    twice += owners == 2 ? 1u : 0u;
                    ++pixels;
                    for (sizet i = 0; i < drawn.size(); ++i)
                        kept[i] += drawn[i] ? 1u : 0u;
                }
            }
        }
        for (const u32 count : kept)
            EXPECT_GT(count, 1000u) << "a level never drew, so the partition proves nothing about it";
        EXPECT_LT(static_cast<f32>(twice), 0.02f * static_cast<f32>(pixels)) << "two levels are drawn over each other";
    }

    TEST(FoliageLodTransitionContract, TheDrawnCoverOfASolidLayerIsWhatItsPlantsCover)
    {
        // The canopy takes over 1 minus this, so it has to follow the plants that shrink, not a dither.
        const auto lod = ConiferLod();
        const auto hashes = MakeLayerHashes(20'000);
        for (f32 dist = 400.0f; dist <= 1400.0f; dist += 100.0f)
        {
            const f64 grown = FoliageLod::EvaluateDensity(lod, 0.0f, dist).ScaleCompensation;
            f64 covered = 0.0;
            for (const f32 hash : hashes)
            {
                const f64 size = grown * FoliageLod::SolidShare(lod, hash, dist, kConiferFadeStart, kConiferViewDistance);
                covered += size * size;
            }
            EXPECT_NEAR(FoliageLod::DrawnCover(lod, kConiferFadeStart, kConiferViewDistance, 10.0f, 20.0f, 0.0f, dist),
                        std::min(covered / static_cast<f64>(hashes.size()), 1.0), 0.03)
                << "at " << dist << " m";
        }
    }
} // namespace OloEngine
