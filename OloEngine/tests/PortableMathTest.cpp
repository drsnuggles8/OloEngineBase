// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Math/PortableMath.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

// =============================================================================
// PortableMathTest: the platform-independent transcendental functions. Two
// claims: they are within a few ULP of the C library, and they give the same
// bits everywhere. The pinned bit patterns below were computed by running the
// same operations in the same order in Python (IEEE doubles, correctly rounded
// + - * / sqrt, exact floor, remainder, ldexp and frexp), independently of this
// build; the Windows and Linux test jobs must both reproduce them.
// =============================================================================

namespace
{
    namespace Portable = OloEngine::PortableMath;

    struct Pinned
    {
        f64 (*Function)(f64);
        f64 Input;
        u64 Bits;
    };

    TEST(PortableMathTest, GivesThePinnedBitsOnEveryPlatform)
    {
        const Pinned pinned[] = {
            { &Portable::Exp, 0.5, 0x3ffa61298e1e069cull },
            { &Portable::Exp, -3.25, 0x3fa3da368521902dull },
            { &Portable::Exp, 10.0, 0x40d5829dcf950560ull },
            { &Portable::Exp, 700.0, 0x7f0d945df4f8ec8eull },
            { &Portable::Log, 0.75, 0xbfd269621134db92ull },
            { &Portable::Log, 2.0, 0x3fe62e42fefa39efull },
            { &Portable::Log, 1234.5, 0x401c79436f818745ull },
            { &Portable::Log, 1e-10, 0xc037069e2aa2aa5bull },
            { &Portable::Sinh, 0.1, 0x3fb9a487337b59b4ull },
            { &Portable::Sinh, -0.75, 0xbfea506b2dd3c690ull },
            { &Portable::Sinh, 2.5, 0x40183368cdb0b6d3ull },
            { &Portable::Sinh, 30.0, 0x429370470aec28ecull },
            { &Portable::Asinh, 0.05, 0x3fa996df55a826bcull },
            { &Portable::Asinh, -0.3, 0xbfd2ec4ea565fcc3ull },
            { &Portable::Asinh, 4.0, 0x4000c1f8a6e80eebull },
            { &Portable::Asinh, 1000000.0, 0x402d046ec97fa3ccull },
            { &Portable::Sin, 0.2, 0x3fc96dff233dd2bcull },
            { &Portable::Sin, 1.3, 0x3feed577f9c51e4bull },
            { &Portable::Sin, -2.9, 0xbfce9fb8d64830e2ull },
            { &Portable::Sin, 100.0, 0xbfe03425b78c4db8ull },
            { &Portable::Sin, 12345.678, 0xbfe687d5890974a5ull },
        };
        for (const Pinned& entry : pinned)
            EXPECT_EQ(std::bit_cast<u64>(entry.Function(entry.Input)), entry.Bits) << "input " << entry.Input;
    }

    TEST(PortableMathTest, StaysWithinAFewUlpOfTheCLibrary)
    {
        const auto close = [](f64 value, f64 reference, f64 ulps)
        {
            const f64 scale = std::max(std::abs(reference), std::numeric_limits<f64>::min());
            return std::abs(value - reference) <= ulps * std::numeric_limits<f64>::epsilon() * scale;
        };
        for (f64 x = -40.0; x <= 40.0; x += 0.0371)
        {
            EXPECT_TRUE(close(Portable::Exp(x), std::exp(x), 8.0)) << "exp " << x;
            EXPECT_TRUE(close(Portable::Sinh(x), std::sinh(x), 8.0)) << "sinh " << x;
            EXPECT_TRUE(close(Portable::Asinh(x), std::asinh(x), 8.0)) << "asinh " << x;
            if (x > 0.0)
                EXPECT_TRUE(close(Portable::Log(x), std::log(x), 8.0)) << "log " << x;
        }
        // Sine over its whole supported domain: the three-part pi/2 keeps the phase,
        // so the error stays a few ULP of the result's scale even a million radians out.
        for (f64 x = -Portable::kMaxSinArgument; x <= Portable::kMaxSinArgument; x += 37.123)
            EXPECT_NEAR(Portable::Sin(x), std::sin(x), 4.0 * std::numeric_limits<f64>::epsilon()) << "sin " << x;
        for (f64 x = -10.0; x <= 10.0; x += 0.0137)
            EXPECT_NEAR(Portable::Sin(x), std::sin(x), 4.0 * std::numeric_limits<f64>::epsilon()) << "sin " << x;
    }

    TEST(PortableMathTest, HandlesTheEdges)
    {
        constexpr f64 kNan = std::numeric_limits<f64>::quiet_NaN();
        constexpr f64 kInf = std::numeric_limits<f64>::infinity();
        EXPECT_TRUE(std::isnan(Portable::Exp(kNan)));
        EXPECT_TRUE(std::isinf(Portable::Exp(800.0)) && Portable::Exp(800.0) > 0.0);
        EXPECT_EQ(std::bit_cast<u64>(Portable::Exp(-800.0)), 0ull);
        EXPECT_EQ(std::bit_cast<u64>(Portable::Exp(0.0)), std::bit_cast<u64>(1.0));
        EXPECT_TRUE(std::isnan(Portable::Log(-1.0)));
        EXPECT_TRUE(std::isinf(Portable::Log(0.0)) && Portable::Log(0.0) < 0.0);
        EXPECT_TRUE(std::isinf(Portable::Log(kInf)) && Portable::Log(kInf) > 0.0);
        EXPECT_EQ(std::bit_cast<u64>(Portable::Log(1.0)), 0ull);
        EXPECT_EQ(std::bit_cast<u64>(Portable::Sinh(0.0)), 0ull);
        EXPECT_NEAR(Portable::Asinh(1.0e200), std::asinh(1.0e200), 1.0e-12);
        EXPECT_TRUE(std::isnan(Portable::Sin(kInf)));
        EXPECT_TRUE(std::isnan(Portable::Sin(2.0 * Portable::kMaxSinArgument))) << "outside its domain, not a wrong phase";
        // sinh past e^x's overflow, up to its own limit near 710.47.
        EXPECT_TRUE(std::isfinite(Portable::Sinh(710.0)));
        EXPECT_NEAR(Portable::Sinh(710.0) / std::sinh(710.0), 1.0, 1.0e-14);
        EXPECT_TRUE(std::isinf(Portable::Sinh(711.0)));
    }
} // namespace
