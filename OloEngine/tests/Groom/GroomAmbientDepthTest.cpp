#include "OloEnginePCH.h"

// OLO_TEST_LAYER: unit
// =============================================================================
// GroomAmbientDepthTest — issue #1815, the cooked ambient depth's contract.
//
// The strand pass shadows the sky by a volume march that cannot resolve a coat
// thinner than half its step; where it cannot, both LOD tiers take a depth the
// cook measured instead (GroomAmbientDepth.h). What ships on that is pinned
// here, with no GPU:
//
//   * the code: what its three fields hold, that zero is "not cooked", and what a
//     corrupt input encodes to;
//   * the gate: closed while the march step is no longer than the resolve
//     length, open from twice it, and closed for a point that is not cooked;
//   * the cook: a root under a coat is deeper than a tip above it, a denser
//     coat is deeper, a thicker coat resolves at a longer step, a point the
//     rebuilt skin stops every way is not cooked black, and the result is a
//     function of the groom;
//   * a card takes its members' visibility-weighted mean, exactly, and a base
//     is not baked again under the levels pooled from it;
//   * the code reaches the vertex stream, the cooked file and a reordered
//     groom unchanged, and stays out of the stream of a coat whose entity
//     settings draw other fibre than the cook measured.
//
// The picture is GroomAnimalsAcceptanceEvidenceTest's
// TheCookedDepthHoldsTheSkyAtTheShippedShadowLod; the shader twin's parity is
// GroomAmbientDepthParityTest's.
// =============================================================================

#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Groom/GroomAmbientDepth.h"
#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomBuilder.h"
#include "OloEngine/Groom/GroomCoat.h"
#include "OloEngine/Groom/GroomCoatShadow.h"
#include "OloEngine/Groom/GroomCooker.h"
#include "OloEngine/Groom/GroomLodBuilder.h"
#include "OloEngine/Groom/GroomStrandMesh.h"

#include "GroomStrandFixture.h"
#include "TestPaths.h"

#include <glm/gtc/constants.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using namespace OloEngine;

namespace
{
    // A lawn: `Side` x `Side` strands over a square of `Extent` metres, combed
    // 60 degrees off the ground's normal toward +x, `Height` tall, `Diameter`
    // wide, in `GroupCount` interleaved groups. Root UVs are the position on
    // the square, so a clump cell is a patch of ground.
    //
    // Leaning, not standing: the ambient march runs perpendicular to a fibre,
    // and around a fibre standing on end every such direction is along the
    // ground, so a root and a tip would see the same lawn.
    struct LawnSettings
    {
        // 28 x 28 strands 2 mm wide: the fibre area a square metre of a 40 x 40
        // lawn of 1 mm strands has (to 2 %), in half the points a bake walks.
        // A sanitizer build bakes some 340 times slower; at 40 x 40 the suite
        // outran its TSan budget (#1925).
        u32 Side = 28;
        f32 Extent = 0.4f;
        f32 Height = 0.03f;
        f32 Diameter = 2.0e-3f;
        u32 PointsPerStrand = 5;
        u32 GroupCount = 1;
        bool Canonical = true;
        // When non-zero, every second strand has this many points instead.
        u32 ShortStrandPoints = 0;
        // Strands added after the lawn's, in this order.
        std::vector<std::vector<glm::vec3>> Extra;
    };

    [[nodiscard]] Ref<GroomAsset> MakeLawn(const LawnSettings& lawn, std::string& outReason)
    {
        GroomBuilder builder;
        std::vector<u16> groups(lawn.GroupCount);
        for (u32 g = 0; g < lawn.GroupCount; ++g)
        {
            if (!builder.AddGroup("lawn" + std::to_string(g), groups[g], outReason))
            {
                return nullptr;
            }
        }
        const glm::vec3 lean = glm::normalize(glm::vec3(std::sqrt(3.0f), 1.0f, 0.0f)); // 60 degrees off +y
        const f32 length = lawn.Height / lean.y;
        std::vector<glm::vec3> points;
        std::vector<f32> widths;
        for (u32 z = 0; z < lawn.Side; ++z)
        {
            for (u32 x = 0; x < lawn.Side; ++x)
            {
                const bool isShort = lawn.ShortStrandPoints != 0u && (((z * lawn.Side) + x) % 2u) == 1u;
                const u32 pointCount = isShort ? lawn.ShortStrandPoints : lawn.PointsPerStrand;
                points.resize(pointCount);
                widths.assign(pointCount, lawn.Diameter);
                const glm::vec2 uv{ (static_cast<f32>(x) + 0.5f) / static_cast<f32>(lawn.Side),
                                    (static_cast<f32>(z) + 0.5f) / static_cast<f32>(lawn.Side) };
                const glm::vec3 root{ uv.x * lawn.Extent, 0.0f, uv.y * lawn.Extent };
                for (u32 p = 0; p < pointCount; ++p)
                {
                    const f32 t = static_cast<f32>(p) / static_cast<f32>(pointCount - 1u);
                    points[p] = root + lean * (length * t);
                }
                GroomCurveInput input;
                input.Points = points;
                input.Widths = widths;
                input.RootUV = uv;
                input.GroupId = groups[((z * lawn.Side) + x) % lawn.GroupCount];
                if (!builder.AddCurve(input, outReason))
                {
                    return nullptr;
                }
            }
        }
        for (const std::vector<glm::vec3>& strand : lawn.Extra)
        {
            GroomCurveInput input;
            input.Points = strand;
            const std::vector<f32> strandWidths(strand.size(), lawn.Diameter);
            input.Widths = strandWidths;
            input.RootUV = glm::vec2(0.5f);
            input.GroupId = groups[0];
            if (!builder.AddCurve(input, outReason))
            {
                return nullptr;
            }
        }
        Ref<GroomAsset> groom = builder.Build(outReason);
        if (groom && lawn.Canonical && !GroomCooker::Canonicalize(*groom, outReason))
        {
            return nullptr;
        }
        return groom;
    }

    // Small enough for a Debug run: the grid a lawn 0.4 m across needs to
    // resolve a 3 cm coat, not the shipped 128.
    [[nodiscard]] GroomAmbientDepth::BakeSettings TestBake()
    {
        GroomAmbientDepth::BakeSettings settings;
        settings.Resolution = 64;
        return settings;
    }

    // The mean of `pick` over the strands well inside the lawn (a strand at its
    // edge has open air on one side, and says nothing about a coat's depth).
    template<typename Pick>
    [[nodiscard]] f64 InteriorMean(const GroomAsset& groom, u32 pointIndex, Pick&& pick)
    {
        const TArray<GroomAmbientDepth::Code>& codes = groom.GetPointAmbientDepth();
        f64 sum = 0.0;
        u32 count = 0;
        for (u32 curve = 0; curve < groom.GetCurveCount(); ++curve)
        {
            const glm::vec2& uv = groom.GetRootUVs()[curve];
            if (uv.x < 0.3f || uv.x > 0.7f || uv.y < 0.3f || uv.y > 0.7f)
            {
                continue;
            }
            sum += static_cast<f64>(pick(codes[static_cast<i32>(groom.GetCurveFirstPoint(curve) + pointIndex)]));
            ++count;
        }
        return count > 0u ? sum / static_cast<f64>(count) : 0.0;
    }

    [[nodiscard]] f32 TauOf(GroomAmbientDepth::Code code)
    {
        return GroomAmbientDepth::Tau(code);
    }

    [[nodiscard]] f32 LengthOf(GroomAmbientDepth::Code code)
    {
        return GroomAmbientDepth::ResolveLength(code);
    }

    [[nodiscard]] f32 FarOf(GroomAmbientDepth::Code code)
    {
        return GroomAmbientDepth::FarTau(code);
    }
} // namespace

// ── The code ────────────────────────────────────────────────────────────────

TEST(GroomAmbientDepth, ZeroIsNotCookedAndEveryPackedCodeIsCooked)
{
    EXPECT_FALSE(GroomAmbientDepth::IsCooked(0u));
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Tau(0u), 0.0f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::ResolveLength(0u), 0.0f);

    // Whatever is packed is cooked: a point with no occlusion at the shortest
    // length still is, which is what lets a zeroed lane mean "the groom cooked
    // nothing" and never "this point sees the whole sky".
    for (const f32 tau : { 0.0f, 0.01f, 1.0f, 100.0f })
    {
        for (const f32 length : { 0.0f, 1.0e-6f, 0.02f, 1.0e6f })
        {
            EXPECT_TRUE(GroomAmbientDepth::IsCooked(GroomAmbientDepth::Pack(tau, length))) << tau << " " << length;
        }
    }
    // A tau code of zero under a cooked length keeps its tau of zero.
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Tau(GroomAmbientDepth::Pack(0.0f, 0.02f)), 0.0f);
}

// The far tau (#1898) rides beside the first two fields without moving them,
// and the whole code is the bit pattern of a NORMAL float: the lane that
// carries it is read back by its bits, and a vertex pipeline may flush a
// denormal to zero and owes nobody a NaN's payload.
TEST(GroomAmbientDepth, TheCodeIsThreeFieldsAndAlwaysANormalFloat)
{
    const GroomAmbientDepth::Code both = GroomAmbientDepth::Pack(1.0f, 0.02f, 0.7f);
    const GroomAmbientDepth::Code nearOnly = GroomAmbientDepth::Pack(1.0f, 0.02f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Tau(both), GroomAmbientDepth::Tau(nearOnly));
    EXPECT_FLOAT_EQ(GroomAmbientDepth::ResolveLength(both), GroomAmbientDepth::ResolveLength(nearOnly));
    EXPECT_NEAR(GroomAmbientDepth::FarTau(both), 0.7f, 0.01f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::FarTau(nearOnly), 0.0f) << "a far side nobody gave is the open sky";
    // The far tau moves only its own byte, and the two depths share one
    // encoding: the same value is the same byte in either place.
    EXPECT_EQ(both ^ nearOnly, both & 0x0000FF00u);
    const GroomAmbientDepth::Code same = GroomAmbientDepth::Pack(0.7f, 0.02f, 0.7f);
    EXPECT_EQ(same & 0xFFu, (same >> 8u) & 0xFFu);

    // Not cooked is not cooked, whatever sits in the other fields: an exponent
    // of 64 or less (zero and every denormal among them), a sign bit, a set
    // unused bit, and an exponent past the last length code (infinity and
    // every NaN).
    for (const GroomAmbientDepth::Code notOne : { 0x0000CDEFu, 0x20000000u, (64u << 23u) | 0x00003456u, 0x80000000u | both,
                                                  0x00010000u | both, 0x00400000u | both, (192u << 23u), 0x7F800000u,
                                                  0x7FC00001u })
    {
        EXPECT_FALSE(GroomAmbientDepth::IsCooked(notOne)) << std::hex << notOne;
        EXPECT_FALSE(GroomAmbientDepth::IsCode(notOne)) << std::hex << notOne;
        EXPECT_FLOAT_EQ(GroomAmbientDepth::Tau(notOne), 0.0f);
        EXPECT_FLOAT_EQ(GroomAmbientDepth::ResolveLength(notOne), 0.0f);
        EXPECT_FLOAT_EQ(GroomAmbientDepth::FarTau(notOne), 0.0f);
    }
    EXPECT_TRUE(GroomAmbientDepth::IsCode(0u));
    EXPECT_EQ(std::bit_cast<u32>(GroomAmbientDepth::ToVertexLane(0u)), 0u);

    // Every corner of the code's range is a normal, positive float, comes
    // back from the lane bit for bit, and from its three bytes on disk.
    for (const f32 tau : { 0.0f, 0.3f, 5.5f, 1000.0f })
    {
        for (const f32 length : { 0.0f, 1.0e-3f, 0.05f, 1000.0f })
        {
            for (const f32 farTau : { 0.0f, 0.3f, 5.5f, 1000.0f })
            {
                const GroomAmbientDepth::Code code = GroomAmbientDepth::Pack(tau, length, farTau);
                ASSERT_TRUE(GroomAmbientDepth::IsCooked(code));
                const f32 lane = GroomAmbientDepth::ToVertexLane(code);
                ASSERT_TRUE(std::isnormal(lane)) << std::hex << code;
                ASSERT_GT(lane, 0.0f);
                ASSERT_EQ(std::bit_cast<u32>(lane), code);
                ASSERT_EQ(GroomAmbientDepth::FromBytes(static_cast<u8>(code & 0xFFu), static_cast<u8>((code >> 8u) & 0xFFu),
                                                       static_cast<u8>(GroomAmbientDepth::ResolveCode(code))),
                          code);
            }
        }
    }
    // Three zero bytes are the "not cooked" code; depth bytes over a length
    // byte of zero are not a code, and neither is a length byte past the last.
    EXPECT_EQ(GroomAmbientDepth::FromBytes(0u, 0u, 0u), 0u);
    EXPECT_FALSE(GroomAmbientDepth::IsCode(GroomAmbientDepth::FromBytes(7u, 9u, 0u)));
    EXPECT_FALSE(GroomAmbientDepth::IsCode(GroomAmbientDepth::FromBytes(7u, 9u, 128u)));
    EXPECT_FALSE(GroomAmbientDepth::IsCode(GroomAmbientDepth::FromBytes(7u, 9u, 255u)));

    // A value that is not a code is refused by name.
    std::array<GroomAmbientDepth::Code, 2> codes{ both, 0x7FC00001u };
    std::string reason;
    EXPECT_FALSE(GroomAmbientDepth::ValidateCodes(codes, codes.size(), reason));
    EXPECT_NE(reason.find("not a code"), std::string::npos) << reason;
    codes[1] = 0u;
    reason.clear();
    EXPECT_FALSE(GroomAmbientDepth::ValidateCodes(codes, codes.size(), reason));
    EXPECT_NE(reason.find("not cooked"), std::string::npos) << reason;
    codes[1] = both;
    EXPECT_TRUE(GroomAmbientDepth::ValidateCodes(codes, codes.size(), reason)) << reason;
}

TEST(GroomAmbientDepth, TheCodeKeepsATransmittanceWithinHalfAPercentAndNeverShortensALength)
{
    // What the shader makes of tau is exp(-(1 - e^-kappa) tau); the code spends
    // its 255 steps on that. Over the whole range the transmittance at the
    // reference kappa survives the round trip within half a percent of the sky.
    const f64 perCrossing = -std::expm1(-static_cast<f64>(GroomAmbientDepth::kReferenceKappa));
    f64 worstTransmittance = 0.0;
    f32 previous = -1.0f;
    for (u32 i = 0; i <= 1100u; ++i)
    {
        const f32 tau = static_cast<f32>(i) * 0.005f;
        const f32 decoded = GroomAmbientDepth::Tau(GroomAmbientDepth::Pack(tau, 0.02f));
        EXPECT_GE(decoded, previous) << "the code is not monotonic at tau " << tau;
        previous = decoded;
        worstTransmittance = std::max(worstTransmittance, std::abs(std::exp(-perCrossing * static_cast<f64>(tau)) -
                                                                   std::exp(-perCrossing * static_cast<f64>(decoded))));
    }
    EXPECT_LT(worstTransmittance, 0.005);
    // Past the last code a depth saturates there, where 0.4% of the sky is left.
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Tau(GroomAmbientDepth::Pack(1000.0f, 0.02f)), GroomAmbientDepth::kMaxTau);

    // Twelve codes an octave from 1 mm to 1.4 m, rounded UP: up to the last
    // code a decoded length is never under the cooked one (the gate it sets
    // never opens early) and at most one code, 5.9%, over it.
    for (f32 length = 1.0e-3f; length < 1.4f; length *= 1.0137f)
    {
        const f32 decoded = GroomAmbientDepth::ResolveLength(GroomAmbientDepth::Pack(0.5f, length));
        ASSERT_GE(decoded, length * (1.0f - 1.0e-5f)) << length;
        ASSERT_LE(decoded, length * 1.0596f) << length;
    }
    // A length that is a code's own decodes to itself: the encoding is stable
    // through a card's pooling and a file's round trip.
    for (u32 code = 1; code <= GroomAmbientDepth::kResolveCodeMax; ++code)
    {
        const f32 length = GroomAmbientDepth::DecodeResolveLength(static_cast<u8>(code));
        ASSERT_EQ(GroomAmbientDepth::EncodeResolveLength(length), code);
    }
    // Under the range is the shortest code. Past it is the longest, which is
    // then SHORTER than the length cooked: only a cook whose voxel is over
    // 1.4 m reaches it, a groom some 185 m across.
    EXPECT_FLOAT_EQ(GroomAmbientDepth::ResolveLength(GroomAmbientDepth::Pack(0.5f, 1.0e-5f)),
                    GroomAmbientDepth::kMinResolveLength);
    EXPECT_NEAR(GroomAmbientDepth::ResolveLength(GroomAmbientDepth::Pack(0.5f, 50.0f)), 1.449f, 0.01f);
}

TEST(GroomAmbientDepth, ACorruptInputEncodesToTheLoudFailure)
{
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();
    // No occlusion is the loud failure for a depth that is not a number (a
    // bright coat reads as "this did not run"), and a negative one is none.
    EXPECT_EQ(GroomAmbientDepth::EncodeTau(nan), 0u);
    EXPECT_EQ(GroomAmbientDepth::EncodeTau(-3.0f), 0u);
    EXPECT_EQ(GroomAmbientDepth::EncodeTau(inf), 255u);
    // A length that is not a number is still a cooked code, never the mark.
    EXPECT_EQ(GroomAmbientDepth::EncodeResolveLength(nan), 1u);
    EXPECT_EQ(GroomAmbientDepth::EncodeResolveLength(-1.0f), 1u);
    EXPECT_EQ(GroomAmbientDepth::EncodeResolveLength(inf), GroomAmbientDepth::kResolveCodeMax);
}

// ── The gate ────────────────────────────────────────────────────────────────

TEST(GroomAmbientDepth, TheGateOpensOnlyPastTheResolveLength)
{
    constexpr f32 kLength = 0.04f;
    // A march that resolves the coat keeps its own answer...
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Gate(0.01f, kLength), 0.0f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Gate(kLength, kLength), 0.0f);
    // ...and hands over linearly to twice the length.
    EXPECT_NEAR(GroomAmbientDepth::Gate(1.5f * kLength, kLength), 0.5f, 1.0e-5f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Gate(2.0f * kLength, kLength), 1.0f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Gate(50.0f * kLength, kLength), 1.0f);

    // A point that is not cooked, and a march that does not run, never take
    // the cooked term.
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Gate(1.0f, 0.0f), 0.0f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Gate(1.0f, GroomAmbientDepth::ResolveLength(0u)), 0.0f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Gate(0.0f, kLength), 0.0f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Gate(-1.0f, kLength), 0.0f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Gate(std::numeric_limits<f32>::quiet_NaN(), kLength), 0.0f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Gate(std::numeric_limits<f32>::infinity(), kLength), 0.0f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::Gate(1.0f, std::numeric_limits<f32>::quiet_NaN()), 0.0f);
}

TEST(GroomAmbientDepth, TheBlendIsTheMarchClosedAndTheCookedDepthOpen)
{
    EXPECT_FLOAT_EQ(GroomAmbientDepth::BlendTau(0.7f, 2.0f, 1.0f, 0.0f), 0.7f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::BlendTau(0.7f, 2.0f, 1.0f, 1.0f), 2.0f);
    EXPECT_NEAR(GroomAmbientDepth::BlendTau(0.7f, 2.0f, 1.0f, 0.25f), 1.025f, 1.0e-6f);
    // The groom's width scale multiplies every fibre's cross-section, and so
    // the crossings the cook counted at a scale of one.
    EXPECT_FLOAT_EQ(GroomAmbientDepth::BlendTau(0.7f, 2.0f, 1.5f, 1.0f), 3.0f);
    EXPECT_FLOAT_EQ(GroomAmbientDepth::BlendTau(0.7f, 2.0f, -1.0f, 1.0f), 0.0f);
}

// ── The visibility-weighted mean ────────────────────────────────────────────

TEST(GroomAmbientDepth, TheMeanWeighsEachSampleByHowWellItIsSeen)
{
    // Equal samples: their own depth.
    GroomAmbientDepth::VisibilityMean equal;
    for (u32 i = 0; i < 5u; ++i)
    {
        equal.Add(0.8, 0.03);
    }
    EXPECT_NEAR(equal.Tau(), 0.8f, 1.0e-5f);
    EXPECT_NEAR(equal.ResolveLength(), 0.03f, 1.0e-6f);

    // One open sample among buried ones: the buried are hardly seen, so the
    // mean is near the open one, far under the plain average of 3.2.
    GroomAmbientDepth::VisibilityMean mixed;
    mixed.Add(0.0, 0.02);
    for (u32 i = 0; i < 4u; ++i)
    {
        mixed.Add(4.0, 0.06);
    }
    EXPECT_LT(mixed.Tau(), 0.2f);
    EXPECT_GT(mixed.Tau(), 0.0f);
    // The length rides at the same weights, so it is the open sample's too.
    EXPECT_NEAR(mixed.ResolveLength(), 0.02f, 0.004f);

    // sum(T^2) / sum(T) exactly, for two samples.
    const f64 k = -std::expm1(-static_cast<f64>(GroomAmbientDepth::kReferenceKappa));
    GroomAmbientDepth::VisibilityMean two;
    two.Add(0.5);
    two.Add(1.5);
    const f64 a = std::exp(-k * 0.5);
    const f64 b = std::exp(-k * 1.5);
    EXPECT_NEAR(two.Tau(), -std::log(((a * a) + (b * b)) / (a + b)) / k, 1.0e-5);

    // THE FAR SIDE RIDES AT THE SAMPLE'S OWN WEIGHT (#1898): what lies behind
    // the samples that are seen. An open sample with a deep far side among
    // buried ones with an open far side reads deep, not their plain mean.
    GroomAmbientDepth::VisibilityMean deepBehind;
    deepBehind.Add(0.0, 0.02, 3.0);
    for (u32 i = 0; i < 4u; ++i)
    {
        deepBehind.Add(4.0, 0.06, 0.0);
    }
    EXPECT_GT(deepBehind.FarTau(), 2.0f);
    // sum(T * F) / sum(T) exactly, for two samples.
    GroomAmbientDepth::VisibilityMean twoFar;
    twoFar.Add(0.5, 0.0, 2.0);
    twoFar.Add(1.5, 0.0, 0.25);
    const f64 fa = std::exp(-k * 2.0);
    const f64 fb = std::exp(-k * 0.25);
    EXPECT_NEAR(twoFar.FarTau(), -std::log(((a * fa) + (b * fb)) / (a + b)) / k, 1.0e-5);
    // The near depth does not depend on what lies behind.
    EXPECT_FLOAT_EQ(twoFar.Tau(), two.Tau());
    // A sample the body stops is not seen from, so its far side counts for
    // nothing, and a mean nobody sees takes the plain mean of the far sides.
    GroomAmbientDepth::VisibilityMean blocked;
    blocked.AddTransmittance(0.0, 0.0, 0.25);
    blocked.AddTransmittance(0.0, 0.0, 0.75);
    EXPECT_NEAR(blocked.FarTau(), -std::log(0.5) / k, 1.0e-5);

    // The weight is an exponent on each sample's transmittance: 0 is the plain
    // mean of what the samples see, and a large one is the sample that sees the
    // sky best (what the cook's directions take, BakeSettings::DirectionWeight).
    GroomAmbientDepth::VisibilityMean plain;
    plain.Weight = 0.0;
    plain.Add(0.5);
    plain.Add(1.5);
    EXPECT_NEAR(plain.Tau(), -std::log(0.5 * (a + b)) / k, 1.0e-5);
    GroomAmbientDepth::VisibilityMean best;
    best.Weight = 64.0;
    best.Add(0.5);
    best.Add(1.5);
    EXPECT_NEAR(best.Tau(), 0.5, 1.0e-3);
    EXPECT_LT(best.Tau(), two.Tau());
    EXPECT_LT(two.Tau(), plain.Tau());

    // Nothing sampled is no occlusion; everything buried past the weights'
    // reach is the deepest code, not a division by zero.
    EXPECT_FLOAT_EQ(GroomAmbientDepth::VisibilityMean{}.Tau(), 0.0f);
    GroomAmbientDepth::VisibilityMean buried;
    buried.Add(1.0e6, 0.05);
    EXPECT_FLOAT_EQ(buried.Tau(), GroomAmbientDepth::kMaxTau);
    EXPECT_NEAR(buried.ResolveLength(), 0.05f, 1.0e-6f);
}

// ── The cook ────────────────────────────────────────────────────────────────

TEST(GroomAmbientDepth, ARootUnderACoatIsDeeperThanATipAboveIt)
{
    const LawnSettings lawn;
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;
    ASSERT_TRUE(groom->GetPointAmbientDepth().IsEmpty()) << "a built groom carries no ambient depth until it is cooked";

    GroomAmbientDepth::BakeStats stats;
    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*groom, TestBake(), reason, &stats)) << reason;
    const TArray<GroomAmbientDepth::Code>& codes = groom->GetPointAmbientDepth();
    ASSERT_EQ(static_cast<u32>(codes.Num()), groom->GetPointCount());
    EXPECT_EQ(stats.Points, groom->GetPointCount());
    EXPECT_EQ(stats.Stride, 1u);
    EXPECT_GT(stats.SegmentsBinned, 0u);
    // The ground under the lawn, rebuilt from its roots: without it a root
    // sees open sky through the ground and comes out shallower than its tip.
    EXPECT_GT(stats.RootPatches, 0u);
    EXPECT_GT(stats.SkinPatches * 2u, stats.RootPatches) << "most root patches of a flat lawn must fit a plane";
    EXPECT_EQ(stats.PointsInsideBody, 0u) << "a strand of a flat lawn started inside its own ground";
    for (i32 p = 0; p < codes.Num(); ++p)
    {
        ASSERT_TRUE(GroomAmbientDepth::IsCooked(codes[p])) << "point " << p;
    }

    const f64 rootTau = InteriorMean(*groom, 0u, TauOf);
    const f64 midTau = InteriorMean(*groom, lawn.PointsPerStrand / 2u, TauOf);
    const f64 tipTau = InteriorMean(*groom, lawn.PointsPerStrand - 1u, TauOf);
    std::printf("[groom-ambient-depth] lawn: tau root %.3f, mid %.3f, tip %.3f; grid %dx%dx%d, voxel %.4f m; %u of %u "
                "root patches fitted\n",
                rootTau, midTau, tipTau, stats.Dimensions.x, stats.Dimensions.y, stats.Dimensions.z, stats.VoxelLength,
                stats.SkinPatches, stats.RootPatches);
    // The coat is real occlusion at its roots, and the depth falls to the tips.
    EXPECT_GT(rootTau, 0.25);
    EXPECT_GT(rootTau, 1.5 * tipTau);
    EXPECT_GE(rootTau, midTau);
    EXPECT_GE(midTau, tipTau);

    // THE FAR SIDE RUNS THE OTHER WAY (#1898). A tip is seen from the sky, and
    // behind it, opposite those views, lies the whole coat down to the ground.
    // A root is seen through the coat, and what lies behind it is the ground:
    // the far depth is the COAT alone (it stands for the march of a volume
    // that holds no body), and under a lawn's roots there is none.
    const f64 rootFar = InteriorMean(*groom, 0u, FarOf);
    const f64 tipFar = InteriorMean(*groom, lawn.PointsPerStrand - 1u, FarOf);
    std::printf("[groom-ambient-depth] lawn: far tau root %.3f, tip %.3f (mean %.3f)\n", rootFar, tipFar,
                stats.MeanFarTau);
    EXPECT_GT(tipFar, tipTau) << "a tip's far side is the coat under it";
    EXPECT_GT(tipFar, 1.5 * rootFar) << "a root's far side is the ground, with no coat in it";
    EXPECT_GT(stats.MeanFarTau, 0.0);
}

// The far depth is the coat ALONE, through the whole volume: the march behind
// a fibre never counts the body, in either bake mode, so it runs on through
// the animal and finds the coat on its other side. A slab with a lawn on each
// face: behind a tip of the top lawn lie its own coat, the slab, and the
// bottom lawn. The rebuilt skin stops that tip's VIEWS (its near depth does
// not see through the slab), and must not stop its far side.
TEST(GroomAmbientDepth, TheFarSideRunsOnThroughTheBodyToTheCoatBehindIt)
{
    constexpr u32 kSide = 28; // with 2 mm strands: a 40 x 40 lawn's fibre area (LawnSettings)
    constexpr f32 kExtent = 0.4f;
    constexpr f32 kHalfSlab = 0.03f;
    constexpr f32 kHeight = 0.03f;
    constexpr u32 kPoints = 5;
    const glm::vec3 lean = glm::normalize(glm::vec3(std::sqrt(3.0f), 1.0f, 0.0f));
    const f32 length = kHeight / lean.y;
    // `faces` lawns on a slab: the top face alone, or both. Top curves first,
    // so curve c of the top face is curve c of either groom.
    const auto makeSlab = [&](u32 faces, std::string& reason) -> Ref<GroomAsset>
    {
        GroomBuilder builder;
        u16 group = 0;
        if (!builder.AddGroup("pelt", group, reason))
        {
            return nullptr;
        }
        std::array<glm::vec3, kPoints> points{};
        const std::array<f32, kPoints> widths{ 2.0e-3f, 2.0e-3f, 2.0e-3f, 2.0e-3f, 2.0e-3f };
        for (u32 f = 0; f < faces; ++f)
        {
            const f32 face = f == 0u ? 1.0f : -1.0f;
            for (u32 z = 0; z < kSide; ++z)
            {
                for (u32 x = 0; x < kSide; ++x)
                {
                    const glm::vec2 uv{ (static_cast<f32>(x) + 0.5f) / static_cast<f32>(kSide),
                                        (static_cast<f32>(z) + 0.5f) / static_cast<f32>(kSide) };
                    const glm::vec3 root{ uv.x * kExtent, face * kHalfSlab, uv.y * kExtent };
                    for (u32 p = 0; p < kPoints; ++p)
                    {
                        const f32 t = static_cast<f32>(p) / static_cast<f32>(kPoints - 1u);
                        points[p] = root + (glm::vec3(lean.x, face * lean.y, 0.0f) * (length * t));
                    }
                    GroomCurveInput input;
                    input.Points = points;
                    input.Widths = widths;
                    input.RootUV = { uv.x, (face > 0.0f ? 0.0f : 0.5f) + (0.5f * uv.y) };
                    input.GroupId = group;
                    if (!builder.AddCurve(input, reason))
                    {
                        return nullptr;
                    }
                }
            }
        }
        return builder.Build(reason);
    };
    // The mean far tau and near tau of the top face's tips, away from the
    // slab's edges.
    const auto topTips = [&](const GroomAsset& groom, f64& outFar, f64& outNear)
    {
        const TArray<GroomAmbientDepth::Code>& codes = groom.GetPointAmbientDepth();
        outFar = 0.0;
        outNear = 0.0;
        u32 count = 0;
        for (u32 z = kSide / 4u; z < (3u * kSide) / 4u; ++z)
        {
            for (u32 x = kSide / 4u; x < (3u * kSide) / 4u; ++x)
            {
                const u32 curve = (z * kSide) + x;
                const GroomAmbientDepth::Code tip =
                    codes[static_cast<i32>(groom.GetCurveFirstPoint(curve) + groom.GetCurvePointCount(curve) - 1u)];
                outFar += static_cast<f64>(GroomAmbientDepth::FarTau(tip));
                outNear += static_cast<f64>(GroomAmbientDepth::Tau(tip));
                ++count;
            }
        }
        outFar /= static_cast<f64>(count);
        outNear /= static_cast<f64>(count);
    };

    std::string reason;
    Ref<GroomAsset> both = makeSlab(2u, reason);
    ASSERT_TRUE(both) << reason;
    Ref<GroomAsset> topOnly = makeSlab(1u, reason);
    ASSERT_TRUE(topOnly) << reason;
    // One grid for both, or the two cooks would differ by their voxels: the
    // top-only groom is half as tall, so it is cooked at half the resolution
    // along the same longest axis... which is x for both. The same setting
    // gives the same voxel.
    GroomAmbientDepth::BakeStats bothStats;
    GroomAmbientDepth::BakeStats topStats;
    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*both, TestBake(), reason, &bothStats)) << reason;
    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*topOnly, TestBake(), reason, &topStats)) << reason;
    ASSERT_NEAR(bothStats.VoxelLength, topStats.VoxelLength, 0.05f * topStats.VoxelLength);
    ASSERT_GT(bothStats.SkinPatches * 2u, bothStats.RootPatches) << "both faces of the slab must fit planes";

    f64 farBoth = 0.0;
    f64 nearBoth = 0.0;
    f64 farTop = 0.0;
    f64 nearTop = 0.0;
    topTips(*both, farBoth, nearBoth);
    topTips(*topOnly, farTop, nearTop);
    std::printf("[groom-ambient-depth] slab: behind a top tip, far tau %.3f with a coat on the other face, %.3f "
                "without; near tau %.3f and %.3f\n",
                farBoth, farTop, nearBoth, nearTop);
    EXPECT_GT(farTop, 0.1) << "a tip has its own coat behind it";
    EXPECT_GT(farBoth, 1.4 * farTop) << "the far tau did not count the coat on the body's other side";
    // The views of the tip are stopped by the slab all the same: a second coat
    // under it does not deepen what the tip sees of the sky.
    EXPECT_NEAR(nearBoth, nearTop, 0.05 + (0.1 * nearTop));
}

// THE OTHER HALF OF THAT CONTRACT is the shader's: the cooked far depth stands
// for the march behind a fibre, and it is the coat through the whole volume
// only because that march never counts the body (`countBody` false; the body
// texel answers for the body, and GroomCoatBodyPropertyTests'
// AMarchThatDoesNotCountTheBodyIsBitIdentical pins that such a march reads no
// body). A far-half march that started counting the body would stop at it,
// and the cooked depth would then darken every coat that holds one by the
// coat on the animal's other side. Pinned by text, at exact counts: the one
// far-half march, with `false`; the one read of the cooked far depth, into
// that march's blend.
TEST(GroomAmbientDepth, TheFarHalfMarchesTheCoatAloneAsTheCookedFarDepthAssumes)
{
    const auto path = std::filesystem::path{ OLO_TEST_EDITOR_ROOT } / "assets" / "shaders" / "GroomStrand.glsl";
    std::ifstream file(path, std::ios::binary);
    ASSERT_TRUE(file.is_open()) << "cannot open " << path.string();
    std::ostringstream buffer;
    buffer << file.rdbuf();
    const std::string source = buffer.str();
    ASSERT_GT(source.size(), 10000u) << "GroomStrand.glsl is implausibly short; the counts below would pass on a "
                                        "truncated read";
    const auto count = [&source](std::string_view token)
    {
        sizet found = 0;
        for (sizet at = source.find(token); at != std::string::npos; at = source.find(token, at + token.size()))
        {
            ++found;
        }
        return found;
    };
    EXPECT_EQ(count("oloGroomCoatTauAndBody(behindDir,"), 1u) << "the far half has one march";
    EXPECT_EQ(count("oloGroomCoatTauAndBody(behindDir, false, behindBodyTau)"), 1u)
        << "the far-half march counts the body; the cooked far depth (the coat through the whole volume) no longer "
           "stands for it";
    EXPECT_EQ(count("v_AmbientDepth.z"), 1u) << "the cooked far depth is read once";
    EXPECT_EQ(count("oloGroomAmbientDepthBlend(behindTau, v_AmbientDepth.z, u_GroomRampWidth.y, ambientGate)"), 1u)
        << "the cooked far depth must blend into the far-half march, under the viewer side's gate";
}

TEST(GroomAmbientDepth, TheBodyUnderACurvedPeltIsRebuiltFromItsRoots)
{
    // A pelt over a sphere: the body is nowhere in the groom, and around a
    // fibre lying on the skin half the directions point into it. The cook
    // fits the skin from the roots, patch by patch; on a curved body nearly
    // every patch must fit, hardly a point may start under a neighbour's
    // plane, and a root must come out deeper than its tip.
    // A strand standing for a lock: real occlusion. 6000 of them 2 mm wide
    // carry the fibre area of 12000 1 mm ones in half the points a bake walks
    // (the sanitizer budget, as LawnSettings).
    constexpr f32 kRootDiameter = 2.0e-3f;
    auto pelt = Tests::GroomStrandFixture::MakePelt(6000u, 4u, 3u, 0.12f, 0.025f, kRootDiameter);
    ASSERT_TRUE(pelt.Groom) << pelt.FailureReason;
    std::string reason;
    GroomAmbientDepth::BakeStats stats;
    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*pelt.Groom, TestBake(), reason, &stats)) << reason;

    ASSERT_GT(stats.RootPatches, 100u);
    EXPECT_GT(stats.SkinPatches * 10u, stats.RootPatches * 9u)
        << stats.SkinPatches << " of " << stats.RootPatches << " root patches fitted a plane";
    EXPECT_LT(stats.PointsInsideBody * 100u, stats.Points) << stats.PointsInsideBody << " of " << stats.Points;

    const GroomAsset& groom = *pelt.Groom;
    const TArray<GroomAmbientDepth::Code>& codes = groom.GetPointAmbientDepth();
    f64 rootTau = 0.0;
    f64 tipTau = 0.0;
    for (u32 curve = 0; curve < groom.GetCurveCount(); ++curve)
    {
        const u32 first = groom.GetCurveFirstPoint(curve);
        const u32 count = groom.GetCurvePointCount(curve);
        rootTau += static_cast<f64>(TauOf(codes[static_cast<i32>(first)]));
        tipTau += static_cast<f64>(TauOf(codes[static_cast<i32>(first + count - 1u)]));
    }
    rootTau /= static_cast<f64>(groom.GetCurveCount());
    tipTau /= static_cast<f64>(groom.GetCurveCount());
    std::printf("[groom-ambient-depth] pelt: tau root %.3f, tip %.3f; %u of %u root patches fitted, %u of %u points "
                "under the skin\n",
                rootTau, tipTau, stats.SkinPatches, stats.RootPatches, stats.PointsInsideBody, stats.Points);
    EXPECT_GT(rootTau, 0.15);
    EXPECT_GT(rootTau, 1.3 * tipTau);
}

TEST(GroomAmbientDepth, ADenserCoatIsDeeperAndAThickerOneResolvesAtALongerStep)
{
    std::string reason;
    const auto bake = [&](const LawnSettings& lawn)
    {
        Ref<GroomAsset> groom = MakeLawn(lawn, reason);
        EXPECT_TRUE(groom) << reason;
        if (groom && !GroomLodBuilder::BakeAmbientDepth(*groom, TestBake(), reason))
        {
            ADD_FAILURE() << "the bake failed: " << reason;
            return Ref<GroomAsset>();
        }
        return groom;
    };

    const LawnSettings base;
    LawnSettings dense = base;
    dense.Diameter = base.Diameter * 2.0f; // twice the fibre area: twice the crossings
    LawnSettings thick = base;
    thick.Height = base.Height * 3.0f;

    const Ref<GroomAsset> baseGroom = bake(base);
    const Ref<GroomAsset> denseGroom = bake(dense);
    const Ref<GroomAsset> thickGroom = bake(thick);
    ASSERT_TRUE(baseGroom && denseGroom && thickGroom);

    const f64 baseTau = InteriorMean(*baseGroom, 0u, TauOf);
    const f64 denseTau = InteriorMean(*denseGroom, 0u, TauOf);
    EXPECT_GT(denseTau, 1.3 * baseTau) << "twice the fibre is not deeper";

    // The resolve length is twice the mean distance of the fibre that occludes
    // a point, over the directions it is seen from: of the order of the layer
    // it sits in, and longer in a thicker one (less than in proportion, because
    // the nearest fibre counts for most). Measured mid-strand, inside the layer.
    const u32 mid = base.PointsPerStrand / 2u;
    const f64 baseLength = InteriorMean(*baseGroom, mid, LengthOf);
    const f64 thickLength = InteriorMean(*thickGroom, mid, LengthOf);
    std::printf("[groom-ambient-depth] root tau %.3f, dense %.3f; resolve length %.4f m at %.2f m tall, %.4f m at "
                "%.2f m\n",
                baseTau, denseTau, baseLength, base.Height, thickLength, thick.Height);
    EXPECT_GT(baseLength, 0.5 * static_cast<f64>(base.Height));
    EXPECT_LT(baseLength, 4.0 * static_cast<f64>(base.Height));
    EXPECT_GT(thickLength, 1.3 * baseLength);
}

TEST(GroomAmbientDepth, NoResolveLengthIsShorterThanTheGridItWasCookedOn)
{
    // What keeps a converged volume on its march: its step is half a voxel of
    // the cook's grid, and the gate needs a step LONGER than the resolve length.
    const LawnSettings lawn;
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;
    GroomAmbientDepth::BakeStats stats;
    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*groom, TestBake(), reason, &stats)) << reason;
    ASSERT_GT(stats.VoxelLength, 0.0f);
    const f32 convergedStep = 0.5f * stats.VoxelLength;
    for (const GroomAmbientDepth::Code code : groom->GetPointAmbientDepth())
    {
        // A length is rounded UP to its code, so this holds through the
        // encoding too.
        ASSERT_GE(GroomAmbientDepth::ResolveLength(code), stats.VoxelLength * (1.0f - 1.0e-5f));
        ASSERT_FLOAT_EQ(GroomAmbientDepth::Gate(convergedStep, GroomAmbientDepth::ResolveLength(code)), 0.0f);
    }
}

TEST(GroomAmbientDepth, TheCookIsAFunctionOfTheGroom)
{
    const LawnSettings lawn;
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;
    TArray<GroomAmbientDepth::Code> first;
    TArray<GroomAmbientDepth::Code> second;
    GroomAmbientDepth::BakeStats firstStats;
    GroomAmbientDepth::BakeStats secondStats;
    ASSERT_TRUE(GroomAmbientDepth::Bake(*groom, TestBake(), first, reason, &firstStats)) << reason;
    ASSERT_TRUE(GroomAmbientDepth::Bake(*groom, TestBake(), second, reason, &secondStats)) << reason;
    ASSERT_EQ(first.Num(), second.Num());
    EXPECT_TRUE(std::equal(first.GetData(), first.GetData() + first.Num(), second.GetData()));
    EXPECT_EQ(std::bit_cast<u64>(firstStats.MeanTau), std::bit_cast<u64>(secondStats.MeanTau));

    // A segment budget under the groom's is a stride whose radii carry what it
    // dropped: the same coat, binned from a subset.
    GroomAmbientDepth::BakeSettings strided = TestBake();
    // A stride of 2: at 3, the lawn's 2 mm strands keep too few, too thick,
    // for the subset's mean transmittance to stand for the whole coat's.
    strided.MaxSegments = (groom->GetPointCount() - groom->GetCurveCount()) / 2u;
    TArray<GroomAmbientDepth::Code> subset;
    GroomAmbientDepth::BakeStats subsetStats;
    ASSERT_TRUE(GroomAmbientDepth::Bake(*groom, strided, subset, reason, &subsetStats)) << reason;
    EXPECT_GE(subsetStats.Stride, 2u);
    EXPECT_NEAR(subsetStats.MeanTau / firstStats.MeanTau, 1.0, 0.15);
}

// A bake kept from an earlier load of the same groom attaches as it was
// cooked, and nothing else does: a count that is not the groom's points, or a
// base under levels already pooled from it, is refused and changes nothing.
TEST(GroomAmbientDepth, AKeptBakeAttachesAsCookedAndAWrongOneIsRefused)
{
    const LawnSettings lawn;
    std::string reason;
    Ref<GroomAsset> baked = MakeLawn(lawn, reason);
    ASSERT_TRUE(baked) << reason;
    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*baked, TestBake(), reason)) << reason;
    const TArray<GroomAmbientDepth::Code>& cooked = baked->GetPointAmbientDepth();
    ASSERT_EQ(static_cast<u32>(cooked.Num()), baked->GetPointCount());

    Ref<GroomAsset> attached = MakeLawn(lawn, reason);
    ASSERT_TRUE(attached) << reason;
    ASSERT_TRUE(GroomLodBuilder::AttachAmbientDepth(*attached, cooked, reason)) << reason;
    ASSERT_EQ(attached->GetPointAmbientDepth().Num(), cooked.Num());
    EXPECT_TRUE(std::equal(cooked.GetData(), cooked.GetData() + cooked.Num(),
                           attached->GetPointAmbientDepth().GetData()));

    // One code short of the groom's points.
    Ref<GroomAsset> refused = MakeLawn(lawn, reason);
    ASSERT_TRUE(refused) << reason;
    TArray<GroomAmbientDepth::Code> shortCodes = cooked;
    shortCodes.Pop();
    reason.clear();
    EXPECT_FALSE(GroomLodBuilder::AttachAmbientDepth(*refused, std::move(shortCodes), reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_TRUE(refused->GetPointAmbientDepth().IsEmpty()) << "a refused attach changed the groom";

    // An empty array would validate as "none cooked" and drop the depth the
    // groom carries: refused, and the depth stays.
    reason.clear();
    EXPECT_FALSE(GroomLodBuilder::AttachAmbientDepth(*attached, {}, reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_EQ(attached->GetPointAmbientDepth().Num(), cooked.Num()) << "an empty attach dropped the depth";

    // Under levels: refused by the bake's own rule.
    GroomCardSettings cards;
    cards.CellSize = 0.1f;
    GroomLodLevel level;
    ASSERT_TRUE(GroomLodBuilder::BuildCardLevel(*refused, cards, level, reason)) << reason;
    ASSERT_TRUE(GroomLodBuilder::AttachLodLevels(*refused, { std::move(level) }, reason)) << reason;
    reason.clear();
    EXPECT_FALSE(GroomLodBuilder::AttachAmbientDepth(*refused, cooked, reason));
    EXPECT_NE(reason.find("then build its levels again"), std::string::npos) << reason;
    EXPECT_TRUE(refused->GetPointAmbientDepth().IsEmpty());
}

// The budget is on the segments the stride submits, not on their mean: with
// long and short strands alternating, every second strand is all long ones.
TEST(GroomAmbientDepth, TheSegmentBudgetHoldsForStrandsOfUnevenLength)
{
    LawnSettings lawn;
    lawn.PointsPerStrand = 9;
    lawn.ShortStrandPoints = 2;
    lawn.Canonical = false;
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;
    const u32 segments = groom->GetPointCount() - groom->GetCurveCount();
    GroomAmbientDepth::BakeSettings budget = TestBake();
    budget.MaxSegments = segments / 2u; // a stride of 2 by the mean, 8 of 9 segments by the strands it keeps
    TArray<GroomAmbientDepth::Code> codes;
    GroomAmbientDepth::BakeStats stats;
    ASSERT_TRUE(GroomAmbientDepth::Bake(*groom, budget, codes, reason, &stats)) << reason;
    std::printf("[groom-ambient-depth] uneven strands: %u segments, budget %u, stride %u, %u binned\n", segments,
                budget.MaxSegments, stats.Stride, stats.SegmentsBinned);
    EXPECT_GT(stats.SegmentsBinned, 0u);
    EXPECT_LE(stats.SegmentsBinned, budget.MaxSegments);

    // A curve longer than the whole budget fits at no stride, and is binned
    // whole or not at all: the cook refuses it rather than overrun the budget.
    LawnSettings single;
    single.Side = 1;
    single.PointsPerStrand = 9;
    single.Canonical = false;
    Ref<GroomAsset> one = MakeLawn(single, reason);
    ASSERT_TRUE(one) << reason;
    GroomAmbientDepth::BakeSettings tight = TestBake();
    tight.MaxSegments = 6;
    reason.clear();
    EXPECT_FALSE(GroomAmbientDepth::Bake(*one, tight, codes, reason, &stats));
    EXPECT_NE(reason.find("segment budget"), std::string::npos) << reason;
}

// A strand the stride drops can lie outside the box the kept ones span. Its
// resolve length walks from where a ray enters the volume, as its tau does:
// one floating 5 cm over a lawn sees the lawn at least that far below it, not
// the one-voxel length of a walk that ended at its first step.
TEST(GroomAmbientDepth, APointOutsideTheVolumeResolvesAtTheFibreItLooksAt)
{
    LawnSettings lawn;
    lawn.Canonical = false;
    const f32 above = 0.08f; // the lawn is 3 cm tall; the box's padding is 2 % of 0.4 m
    std::vector<glm::vec3> stray;
    for (u32 p = 0; p < lawn.PointsPerStrand; ++p)
    {
        stray.emplace_back(0.15f + (0.025f * static_cast<f32>(p)), above, 0.2f);
    }
    // The lawn's strand count is even: a stride of 2 keeps the copy right
    // after it and drops the stray after that.
    std::vector<glm::vec3> copy = stray;
    for (glm::vec3& point : copy)
    {
        point.y -= above;
    }
    lawn.Extra = { copy, stray };
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;
    GroomAmbientDepth::BakeSettings strided = TestBake();
    strided.MaxSegments = (groom->GetPointCount() - groom->GetCurveCount()) / 2u;
    TArray<GroomAmbientDepth::Code> codes;
    GroomAmbientDepth::BakeStats stats;
    ASSERT_TRUE(GroomAmbientDepth::Bake(*groom, strided, codes, reason, &stats)) << reason;
    ASSERT_EQ(stats.Stride, 2u);

    const u32 strayCurve = groom->GetCurveCount() - 1u;
    const u32 first = groom->GetCurveFirstPoint(strayCurve);
    f64 length = 0.0;
    f64 tau = 0.0;
    for (u32 p = 0; p < lawn.PointsPerStrand; ++p)
    {
        length += static_cast<f64>(LengthOf(codes[static_cast<i32>(first + p)]));
        tau += static_cast<f64>(TauOf(codes[static_cast<i32>(first + p)]));
    }
    length /= static_cast<f64>(lawn.PointsPerStrand);
    tau /= static_cast<f64>(lawn.PointsPerStrand);
    std::printf("[groom-ambient-depth] stray strand: resolve length %.4f m (voxel %.4f m), tau %.3f\n", length,
                static_cast<f64>(stats.VoxelLength), tau);
    EXPECT_GT(tau, 0.0);
    EXPECT_GT(length, static_cast<f64>(above - lawn.Height));
}

// The march the bake shares with the coat-shadow twin bounds its step count
// before it is an integer: a step scale of 1e-12 is the longest march (as 1e-3
// is), not a count of 10^12 that no i32 holds.
TEST(GroomAmbientDepth, ATinyMarchStepIsTheLongestMarchNotAnOverflow)
{
    GroomCoatShadow::CoatSegment segment;
    segment.A = glm::vec3(-0.1f, 0.0f, 0.0f);
    segment.B = glm::vec3(0.1f, 0.0f, 0.0f);
    segment.RadiusA = 0.01f;
    segment.RadiusB = 0.01f;
    GroomCoatShadow::DensityVolumeSettings settings;
    settings.Resolution = 16;
    GroomCoatShadow::DensityVolume volume;
    ASSERT_TRUE(GroomCoatShadow::BuildDensityVolume(std::span<const GroomCoatShadow::CoatSegment>(&segment, 1u),
                                                    settings, volume));
    const glm::vec3 origin(-0.09f, 0.0f, 0.0f);
    const glm::vec3 along(1.0f, 0.0f, 0.0f);
    u32 tinySteps = 0;
    u32 smallSteps = 0;
    const f64 tiny = GroomCoatShadow::SampleDensityVolume(volume, origin, along, false, 1.0e-12f, &tinySteps);
    const f64 small = GroomCoatShadow::SampleDensityVolume(volume, origin, along, false, 1.0e-3f, &smallSteps);
    EXPECT_EQ(tinySteps, static_cast<u32>(GroomCoatShadow::kMaxCoatMarchSteps));
    EXPECT_EQ(smallSteps, static_cast<u32>(GroomCoatShadow::kMaxCoatMarchSteps));
    EXPECT_GT(small, 0.0);
    EXPECT_EQ(std::bit_cast<u64>(tiny), std::bit_cast<u64>(small));
}

// A hollow ball with its hair growing inward: every direction around every
// strand ends at the far wall, which the rebuilt skin stops. The first cook
// handed such a point zero visibility in every direction, which is the full
// tau code at the shortest resolve length: black at every coat-shadow LOD,
// from a point that has a sky along its own strand. It is cooked as a point
// under the skin is, without the body, and counted with them.
TEST(GroomAmbientDepth, APointTheSkinStopsEveryWayIsCookedWithoutTheBody)
{
    constexpr u32 kStrands = 3000; // a lining that hardly shadows, at half the bake (the sanitizer budget)
    constexpr f32 kRadius = 0.2f;
    constexpr f32 kLength = 0.03f;
    GroomBuilder builder;
    u16 group = 0;
    std::string reason;
    ASSERT_TRUE(builder.AddGroup("lining", group, reason)) << reason;
    std::array<glm::vec3, 4> points{};
    // Fine hair: the lining is to be a coat that hardly shadows, so a black
    // point can only be the skin's doing.
    const std::array<f32, 4> widths{ 2.0e-4f, 2.0e-4f, 2.0e-4f, 2.0e-4f };
    const f32 golden = glm::pi<f32>() * (3.0f - std::sqrt(5.0f));
    for (u32 i = 0; i < kStrands; ++i)
    {
        // A Fibonacci sphere: even roots, no pole.
        const f32 y = 1.0f - 2.0f * (static_cast<f32>(i) + 0.5f) / static_cast<f32>(kStrands);
        const f32 ring = std::sqrt(std::max(0.0f, 1.0f - (y * y)));
        const f32 angle = golden * static_cast<f32>(i);
        const glm::vec3 outward{ ring * std::cos(angle), y, ring * std::sin(angle) };
        for (sizet p = 0; p < points.size(); ++p)
        {
            const f32 t = static_cast<f32>(p) / static_cast<f32>(points.size() - 1u);
            points[p] = outward * (kRadius - (kLength * t));
        }
        GroomCurveInput input;
        input.Points = points;
        input.Widths = widths;
        input.RootUV = { static_cast<f32>(i) / static_cast<f32>(kStrands), 0.5f * (y + 1.0f) };
        input.GroupId = group;
        ASSERT_TRUE(builder.AddCurve(input, reason)) << reason;
    }
    Ref<GroomAsset> groom = builder.Build(reason);
    ASSERT_TRUE(groom) << reason;

    GroomAmbientDepth::BakeStats stats;
    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*groom, TestBake(), reason, &stats)) << reason;
    ASSERT_GT(stats.SkinPatches * 2u, stats.RootPatches) << "the ball's wall must fit planes for the case to hold";
    // Stopped every way, nearly all of them (a patch that fitted no plane
    // leaves its neighbours a way out).
    EXPECT_GT(stats.PointsInsideBody * 10u, stats.Points * 8u)
        << stats.PointsInsideBody << " of " << stats.Points << " points were cooked without the body";
    // And none of those is black: a sparse lining 3 cm deep hardly shadows.
    EXPECT_LT(stats.MeanTau, 0.25 * static_cast<f64>(GroomAmbientDepth::kMaxTau));
    EXPECT_GT(stats.MeanTransmittance, 0.5);
    u32 black = 0;
    for (const GroomAmbientDepth::Code code : groom->GetPointAmbientDepth())
    {
        black += GroomAmbientDepth::Tau(code) > 0.9f * GroomAmbientDepth::kMaxTau ? 1u : 0u;
    }
    EXPECT_LT(black * 50u, stats.Points) << black << " of " << stats.Points << " points cooked black";
}

TEST(GroomAmbientDepth, TheCookRefusesSettingsItCannotHonourAndLeavesTheGroomAlone)
{
    const LawnSettings lawn;
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;

    std::vector<GroomAmbientDepth::BakeSettings> refused(8, TestBake());
    refused[0].Resolution = 2u;
    refused[1].Resolution = 100000u;
    refused[2].Directions = 0u;
    refused[3].StepVoxels = std::numeric_limits<f32>::quiet_NaN();
    refused[4].MaxSegments = 0u;
    // A NaN weight makes every direction's weight NaN and a negative one
    // weights a direction the body stops infinitely: either way the whole coat
    // would cook black, and the bake would say it succeeded.
    refused[5].DirectionWeight = std::numeric_limits<f32>::quiet_NaN();
    refused[6].DirectionWeight = -1.0f;
    // A direction's far side is the direction opposite it: an odd count has none.
    refused[7].Directions = 7u;
    for (sizet i = 0; i < refused.size(); ++i)
    {
        reason.clear();
        EXPECT_FALSE(GroomLodBuilder::BakeAmbientDepth(*groom, refused[i], reason)) << "setting " << i;
        EXPECT_FALSE(reason.empty()) << "setting " << i;
        EXPECT_TRUE(groom->GetPointAmbientDepth().IsEmpty()) << "setting " << i;
    }
}

// ── A card ──────────────────────────────────────────────────────────────────

TEST(GroomAmbientDepth, ACardTakesItsMembersVisibilityWeightedMean)
{
    LawnSettings lawn;
    lawn.GroupCount = 2;
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;
    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*groom, TestBake(), reason)) << reason;

    GroomCardSettings cards;
    cards.CellSize = 4.0f / static_cast<f32>(lawn.Side); // in root UV: 4 x 4 strands of ground a cell, two groups
    GroomLodLevel level;
    GroomCardBuildStats stats;
    ASSERT_TRUE(GroomLodBuilder::BuildCardLevel(*groom, cards, level, reason, &stats)) << reason;
    EXPECT_TRUE(stats.AmbientDepthPooled);
    ASSERT_EQ(static_cast<sizet>(level.PointAmbientDepth.Num()), level.Points.size());
    ASSERT_GT(stats.MeanCluster, 4.0f) << "the cards must stand for several strands each";

    const TArray<GroomAmbientDepth::Code>& base = groom->GetPointAmbientDepth();
    f64 pooledTransmittance = 0.0;
    f64 plainTransmittance = 0.0;
    u32 compared = 0;
    const f64 k = -std::expm1(-static_cast<f64>(GroomAmbientDepth::kReferenceKappa));
    for (u32 card = 0; card < level.GetCurveCount(); ++card)
    {
        const u32 representative = level.SourceCurves[card];
        const u16 group = level.CurveGroupIds[card];
        const u64 cell = GroomCoatClumpCell(groom->GetRootUVs()[representative], cards.CellSize);
        const u32 first = level.CurveOffsets[card];
        const u32 count = level.CurveOffsets[card + 1u] - first;
        for (u32 p = 0; p < count; ++p)
        {
            const f32 t = count > 1u ? static_cast<f32>(p) / static_cast<f32>(count - 1u) : 0.0f;
            // The members, found again from the groom alone, in curve order.
            GroomAmbientDepth::VisibilityMean expected;
            f64 plain = 0.0;
            u32 members = 0;
            for (u32 curve = 0; curve < groom->GetCurveCount(); ++curve)
            {
                if (groom->GetCurveGroupIds()[curve] != group ||
                    GroomCoatClumpCell(groom->GetRootUVs()[curve], cards.CellSize) != cell)
                {
                    continue;
                }
                const std::span<const GroomAmbientDepth::Code> codes{ base.GetData() + groom->GetCurveFirstPoint(curve),
                                                                      groom->GetCurvePointCount(curve) };
                const GroomAmbientDepth::Sample sample = GroomAmbientDepth::SampleCurve(codes, t);
                expected.Add(static_cast<f64>(sample.Tau), static_cast<f64>(sample.ResolveLength),
                             static_cast<f64>(sample.FarTau));
                plain += std::exp(-k * static_cast<f64>(sample.Tau));
                ++members;
            }
            ASSERT_GT(members, 0u);
            const GroomAmbientDepth::Code code = level.PointAmbientDepth[static_cast<i32>(first + p)];
            ASSERT_EQ(code, GroomAmbientDepth::Pack(expected.Tau(), expected.ResolveLength(), expected.FarTau()))
                << "card " << card << " point " << p;
            pooledTransmittance += std::exp(-k * static_cast<f64>(GroomAmbientDepth::Tau(code)));
            plainTransmittance += plain / static_cast<f64>(members);
            ++compared;
        }
    }
    ASSERT_GT(compared, 0u);
    // Weighted by how well each member is seen, a card sees at least the sky
    // its members see on a plain average (half a tau code of slack a point).
    EXPECT_GE(pooledTransmittance, plainTransmittance - (0.005 * static_cast<f64>(compared)));

    // And the level validates, attached, with its depth.
    ASSERT_TRUE(GroomLodBuilder::AttachLodLevels(*groom, { level }, reason)) << reason;
}

TEST(GroomAmbientDepth, ACardLevelOfAGroomWithNoneCookedCarriesNoneAndSaysSo)
{
    const LawnSettings lawn;
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;
    GroomCardSettings cards;
    cards.CellSize = 0.1f;
    GroomLodLevel level;
    GroomCardBuildStats stats;
    ASSERT_TRUE(GroomLodBuilder::BuildCardLevel(*groom, cards, level, reason, &stats)) << reason;
    EXPECT_FALSE(stats.AmbientDepthPooled);
    EXPECT_TRUE(level.PointAmbientDepth.IsEmpty());
    ASSERT_TRUE(GroomLodBuilder::AttachLodLevels(*groom, { level }, reason)) << reason;

    // The base and its levels are cooked together or not at all: baking the
    // base under a level that has none is refused, by name, and changes nothing
    // -- strands on the cooked depth beside cards on the march is the mismatch
    // the depth exists to remove.
    reason.clear();
    EXPECT_FALSE(GroomLodBuilder::BakeAmbientDepth(*groom, TestBake(), reason));
    EXPECT_NE(reason.find("then build its levels again"), std::string::npos) << reason;
    EXPECT_TRUE(groom->GetPointAmbientDepth().IsEmpty());
    // And the other way round: a level cooked from a baked base does not
    // attach to a groom whose base has none.
    {
        Ref<GroomAsset> baked = MakeLawn(lawn, reason);
        ASSERT_TRUE(baked) << reason;
        ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*baked, TestBake(), reason)) << reason;
        GroomLodLevel pooled;
        ASSERT_TRUE(GroomLodBuilder::BuildCardLevel(*baked, cards, pooled, reason)) << reason;
        ASSERT_FALSE(pooled.PointAmbientDepth.IsEmpty());
        Ref<GroomAsset> unbaked = MakeLawn(lawn, reason);
        ASSERT_TRUE(unbaked) << reason;
        reason.clear();
        EXPECT_FALSE(GroomLodBuilder::AttachLodLevels(*unbaked, { pooled }, reason));
        EXPECT_NE(reason.find("ambient depth"), std::string::npos) << reason;
        EXPECT_TRUE(unbaked->GetLodLevels().empty());

        // NOR IS A BASE BAKED AGAIN UNDER LEVELS POOLED FROM IT. Base and level
        // both carry a depth, so "both or neither" would let it through, and
        // the cards would keep the mean of codes their strands no longer have.
        ASSERT_TRUE(GroomLodBuilder::AttachLodLevels(*baked, { pooled }, reason)) << reason;
        const std::vector<GroomAmbientDepth::Code> before(baked->GetPointAmbientDepth().begin(),
                                                          baked->GetPointAmbientDepth().end());
        GroomAmbientDepth::BakeSettings other = TestBake();
        other.DirectionWeight = 1.0f;
        reason.clear();
        EXPECT_FALSE(GroomLodBuilder::BakeAmbientDepth(*baked, other, reason));
        EXPECT_NE(reason.find("then build its levels again"), std::string::npos) << reason;
        EXPECT_TRUE(std::equal(before.begin(), before.end(), baked->GetPointAmbientDepth().begin(),
                               baked->GetPointAmbientDepth().end()))
            << "a refused bake changed the groom";
    }

    // A level cooked at some points and not at others is refused by name.
    GroomLodLevel partial = level;
    partial.PointAmbientDepth.SetNumZeroed(static_cast<i32>(partial.Points.size()));
    partial.PointAmbientDepth[0] = GroomAmbientDepth::Pack(0.5f, 0.02f);
    reason.clear();
    EXPECT_FALSE(partial.Validate(groom->GetCurveCount(), groom->GetGroupCount(), reason));
    EXPECT_NE(reason.find("ambient depth"), std::string::npos) << reason;
    GroomLodLevel shortArray = level;
    shortArray.PointAmbientDepth.Add(GroomAmbientDepth::Pack(0.5f, 0.02f));
    reason.clear();
    EXPECT_FALSE(shortArray.Validate(groom->GetCurveCount(), groom->GetGroupCount(), reason));
    EXPECT_NE(reason.find("ambient depth"), std::string::npos) << reason;
}

// ── Where the code travels ──────────────────────────────────────────────────

TEST(GroomAmbientDepth, EveryCornerOfTheStreamCarriesItsPointsCode)
{
    LawnSettings lawn;
    lawn.Side = 12;
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;

    GroomStrandBuildSettings settings;
    std::vector<GroomStrandVertex> vertices;
    std::vector<u32> indices;
    (void)BuildGroomStrandMesh(GroomBuildSource::FromAsset(*groom), settings, vertices, indices);
    ASSERT_FALSE(vertices.empty());
    for (const GroomStrandVertex& vertex : vertices)
    {
        ASSERT_EQ(std::bit_cast<u32>(vertex.Coords.y), 0u) << "a groom that cooked none must carry the 'not cooked' lane";
    }

    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*groom, TestBake(), reason)) << reason;
    const TArray<GroomAmbientDepth::Code>& codes = groom->GetPointAmbientDepth();
    const GroomStrandMeshStats stats =
        BuildGroomStrandMesh(GroomBuildSource::FromAsset(*groom), settings, vertices, indices);
    ASSERT_EQ(stats.StrandsSelected, groom->GetCurveCount());
    ASSERT_EQ(vertices.size(), static_cast<sizet>(groom->GetPointCount() - groom->GetCurveCount()) * 4u);

    // Segments in curve order, four corners each: the two at P0 then the two
    // at P1 (EmitSegmentQuad).
    sizet segment = 0;
    for (u32 curve = 0; curve < groom->GetCurveCount(); ++curve)
    {
        const u32 first = groom->GetCurveFirstPoint(curve);
        for (u32 i = 0; i + 1u < groom->GetCurvePointCount(curve); ++i, ++segment)
        {
            const f32 lane0 = GroomAmbientDepth::ToVertexLane(codes[static_cast<i32>(first + i)]);
            const f32 lane1 = GroomAmbientDepth::ToVertexLane(codes[static_cast<i32>(first + i + 1u)]);
            const GroomStrandVertex* corner = vertices.data() + (segment * 4u);
            ASSERT_EQ(std::bit_cast<u32>(corner[0].Coords.y), std::bit_cast<u32>(lane0)) << "segment " << segment;
            ASSERT_EQ(std::bit_cast<u32>(corner[1].Coords.y), std::bit_cast<u32>(lane0)) << "segment " << segment;
            ASSERT_EQ(std::bit_cast<u32>(corner[2].Coords.y), std::bit_cast<u32>(lane1)) << "segment " << segment;
            ASSERT_EQ(std::bit_cast<u32>(corner[3].Coords.y), std::bit_cast<u32>(lane1)) << "segment " << segment;
            // The lane is the code, bit for bit.
            ASSERT_EQ(std::bit_cast<GroomAmbientDepth::Code>(corner[0].Coords.y), codes[static_cast<i32>(first + i)]);
        }
    }
}

// The cook measured the asset's own coat. An entity that hides a role, thins
// one or binds a region map draws other fibre, and its strands would stay as
// dark as the dense coat: such a build leaves the cooked depth out of the
// stream (the gate then stays closed and the march shades the coat), and says
// so in its stats.
TEST(GroomAmbientDepth, ACoatThatDrawsOtherFibreThanTheCookSawCarriesNoCookedDepth)
{
    LawnSettings lawn;
    lawn.Side = 12;
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;
    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*groom, TestBake(), reason)) << reason;

    const auto build = [&](const GroomCoatSettings& settings, std::span<const GroomCoatGroupDesc> groups,
                           bool& outWithheld)
    {
        const GroomCoatContext coat{ &settings, groups };
        std::vector<GroomStrandVertex> vertices;
        std::vector<u32> indices;
        const GroomStrandMeshStats stats = BuildGroomStrandMesh(GroomBuildSource::FromAsset(*groom),
                                                                GroomStrandBuildSettings{}, vertices, indices, nullptr,
                                                                &coat);
        outWithheld = stats.AmbientDepthWithheld;
        u32 cooked = 0;
        for (const GroomStrandVertex& vertex : vertices)
        {
            cooked += std::bit_cast<u32>(vertex.Coords.y) != 0u ? 1u : 0u;
        }
        EXPECT_FALSE(vertices.empty());
        return std::pair<u32, u32>{ cooked, static_cast<u32>(vertices.size()) };
    };
    const std::vector<GroomCoatGroupDesc>& assetGroups = groom->GetGroupCoats();
    bool withheld = false;

    // THE COAT THE COOK SAW: active, nothing overridden. Jitter keeps it (a
    // strand varies about its own value).
    GroomCoatSettings asCooked;
    asCooked.Enabled = true;
    asCooked.LengthJitter = 0.2f;
    asCooked.ShadeJitter = 0.1f;
    auto [cookedCorners, corners] = build(asCooked, assetGroups, withheld);
    EXPECT_EQ(cookedCorners, corners);
    EXPECT_FALSE(withheld);
    EXPECT_TRUE(GroomCoatDrawsTheAssetsFibre(nullptr));

    // An inactive coat applies no group description, which here asks for none.
    GroomCoatSettings inactive;
    std::tie(cookedCorners, corners) = build(inactive, assetGroups, withheld);
    EXPECT_EQ(cookedCorners, corners);
    EXPECT_FALSE(withheld);

    // ...and is other fibre when a group does ask: the cook thinned it, the
    // inactive build draws every strand.
    std::vector<GroomCoatGroupDesc> thinnedGroups(1);
    thinnedGroups[0].Density = 0.5f;
    std::tie(cookedCorners, corners) = build(inactive, thinnedGroups, withheld);
    EXPECT_EQ(cookedCorners, 0u);
    EXPECT_TRUE(withheld);

    // Each lever that changes the fibre, one at a time.
    std::vector<GroomCoatSettings> others(5, asCooked);
    others[0].RoleVisibilityMask &= ~(1u << static_cast<u32>(GroomCoatRole::Undercoat));
    others[1].Undercoat.Density = 0.45f;
    others[2].Guard.Length = 1.3f;
    others[3].Guard.Width = 1.35f;
    const std::array<u8, 4> white{ 255, 255, 255, 255 };
    others[4].RegionMap = GroomRegionMap::FromRGBA8(1, 1, white);
    ASSERT_TRUE(others[4].RegionMap);
    for (sizet i = 0; i < others.size(); ++i)
    {
        SCOPED_TRACE(i);
        std::tie(cookedCorners, corners) = build(others[i], assetGroups, withheld);
        EXPECT_EQ(cookedCorners, 0u) << "a coat drawing other fibre kept the depth cooked for the asset's";
        EXPECT_TRUE(withheld);
    }

    // A guides-only build draws a handful of the strands the cook counted,
    // under the coat the cook saw: withheld all the same.
    {
        const GroomCoatContext coat{ &asCooked, assetGroups };
        GroomStrandBuildSettings guidesOnly;
        guidesOnly.GuidesOnly = true;
        std::vector<GroomStrandVertex> vertices;
        std::vector<u32> indices;
        EXPECT_TRUE(BuildGroomStrandMesh(GroomBuildSource::FromAsset(*groom), guidesOnly, vertices, indices, nullptr,
                                         &coat)
                        .AmbientDepthWithheld);
        for (const GroomStrandVertex& vertex : vertices)
        {
            ASSERT_EQ(std::bit_cast<u32>(vertex.Coords.y), 0u) << "a guides-only build carried the cooked depth";
        }
    }

    // A groom that cooked none has nothing to withhold.
    Ref<GroomAsset> uncooked = MakeLawn(lawn, reason);
    ASSERT_TRUE(uncooked) << reason;
    const GroomCoatContext coat{ &others[1], uncooked->GetGroupCoats() };
    std::vector<GroomStrandVertex> vertices;
    std::vector<u32> indices;
    EXPECT_FALSE(BuildGroomStrandMesh(GroomBuildSource::FromAsset(*uncooked), GroomStrandBuildSettings{}, vertices,
                                      indices, nullptr, &coat)
                     .AmbientDepthWithheld);
}

TEST(GroomAmbientDepth, TheCodesFollowTheirCurvesThroughCanonicalisation)
{
    // Two interleaved groups, not yet sorted: the cook's reorder moves every
    // curve, and a depth left behind would hand each strand a neighbour's sky.
    LawnSettings lawn;
    lawn.Side = 16;
    lawn.GroupCount = 2;
    lawn.Canonical = false;
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;
    ASSERT_FALSE(std::is_sorted(groom->GetCurveGroupIds().begin(), groom->GetCurveGroupIds().end()));
    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*groom, TestBake(), reason)) << reason;

    // Each curve's codes, keyed by its root (unique on the lawn).
    struct Before
    {
        std::array<u32, 3> Root;
        std::vector<GroomAmbientDepth::Code> Codes;
    };
    const auto rootBits = [](const glm::vec3& root)
    {
        return std::array<u32, 3>{ std::bit_cast<u32>(root.x), std::bit_cast<u32>(root.y), std::bit_cast<u32>(root.z) };
    };
    std::vector<Before> before;
    for (u32 curve = 0; curve < groom->GetCurveCount(); ++curve)
    {
        const u32 first = groom->GetCurveFirstPoint(curve);
        const GroomAmbientDepth::Code* codes = groom->GetPointAmbientDepth().GetData() + first;
        before.push_back({ rootBits(groom->GetPoints()[first]), { codes, codes + groom->GetCurvePointCount(curve) } });
    }

    ASSERT_TRUE(GroomCooker::Canonicalize(*groom, reason)) << reason;
    ASSERT_TRUE(std::is_sorted(groom->GetCurveGroupIds().begin(), groom->GetCurveGroupIds().end()));
    ASSERT_EQ(static_cast<u32>(groom->GetPointAmbientDepth().Num()), groom->GetPointCount());
    u32 moved = 0;
    for (u32 curve = 0; curve < groom->GetCurveCount(); ++curve)
    {
        const u32 first = groom->GetCurveFirstPoint(curve);
        const std::array<u32, 3> root = rootBits(groom->GetPoints()[first]);
        const auto match = std::find_if(before.begin(), before.end(), [&](const Before& b)
                                        { return b.Root == root; });
        ASSERT_NE(match, before.end());
        moved += static_cast<u32>(match - before.begin()) != curve ? 1u : 0u;
        const GroomAmbientDepth::Code* codes = groom->GetPointAmbientDepth().GetData() + first;
        ASSERT_TRUE(std::equal(match->Codes.begin(), match->Codes.end(), codes)) << "curve " << curve;
    }
    EXPECT_GT(moved, 0u) << "the reorder moved nothing; this case tested no permutation";
}

TEST(GroomAmbientDepth, TheCookedFileCarriesTheDepthOfTheGroomAndOfItsCards)
{
    LawnSettings lawn;
    lawn.Side = 20;
    std::string reason;
    Ref<GroomAsset> groom = MakeLawn(lawn, reason);
    ASSERT_TRUE(groom) << reason;

    // Nothing cooked: the file holds the "not cooked" code and reads back empty.
    {
        std::vector<u8> bytes;
        ASSERT_TRUE(GroomCooker::CookToBytes(*groom, bytes, reason)) << reason;
        Ref<GroomAsset> reloaded;
        ASSERT_TRUE(GroomSerializer::DecodeFromBytes(bytes.data(), bytes.size(), reloaded, reason)) << reason;
        EXPECT_TRUE(reloaded->GetPointAmbientDepth().IsEmpty());
    }

    ASSERT_TRUE(GroomLodBuilder::BakeAmbientDepth(*groom, TestBake(), reason)) << reason;
    GroomCardSettings cards;
    cards.CellSize = 0.1f;
    GroomLodLevel level;
    ASSERT_TRUE(GroomLodBuilder::BuildCardLevel(*groom, cards, level, reason)) << reason;
    ASSERT_TRUE(GroomLodBuilder::AttachLodLevels(*groom, { level }, reason)) << reason;

    std::vector<u8> bytes;
    ASSERT_TRUE(GroomCooker::CookToBytes(*groom, bytes, reason)) << reason;
    Ref<GroomAsset> reloaded;
    ASSERT_TRUE(GroomSerializer::DecodeFromBytes(bytes.data(), bytes.size(), reloaded, reason)) << reason;
    ASSERT_TRUE(reloaded);

    const TArray<GroomAmbientDepth::Code>& before = groom->GetPointAmbientDepth();
    const TArray<GroomAmbientDepth::Code>& after = reloaded->GetPointAmbientDepth();
    ASSERT_EQ(before.Num(), after.Num());
    EXPECT_TRUE(std::equal(before.GetData(), before.GetData() + before.Num(), after.GetData()));
    const GroomLodLevel* cardLevel = reloaded->FindLodLevel(GroomRepresentation::Card);
    ASSERT_NE(cardLevel, nullptr);
    EXPECT_FALSE(cardLevel->PointAmbientDepth.IsEmpty());
    EXPECT_TRUE(*cardLevel == level) << "the level's ambient depth did not survive the cook";

    // The resident readout counts it: a u32 a point in memory, base and level
    // (three bytes of it reach the file).
    Ref<GroomAsset> bare = MakeLawn(lawn, reason);
    ASSERT_TRUE(bare) << reason;
    GroomLodLevel bareLevel;
    ASSERT_TRUE(GroomLodBuilder::BuildCardLevel(*bare, cards, bareLevel, reason)) << reason;
    ASSERT_TRUE(GroomLodBuilder::AttachLodLevels(*bare, { bareLevel }, reason)) << reason;
    EXPECT_EQ(groom->GetCpuMemoryBytes() - bare->GetCpuMemoryBytes(),
              (static_cast<u64>(groom->GetPointCount()) + level.Points.size()) * sizeof(GroomAmbientDepth::Code));
}
