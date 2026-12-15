#include "OloEnginePCH.h"

#include "OloEngine/Math/PortableMath.h"

#include <cmath>
#include <limits>
#include <numbers>

namespace OloEngine::PortableMath
{
    namespace
    {
        // ln 2 split so k × kLn2High is exact for |k| < 2^20 (Cody and Waite).
        constexpr f64 kLn2High = 6.93147180369123816490e-01;
        constexpr f64 kLn2Low = 1.90821492927058770002e-10;
        constexpr f64 kInverseLn2 = 1.44269504088896338700e+00;
        constexpr f64 kMaxExp = 709.782712893384;
        constexpr f64 kMinExp = -745.1332191019411;
        constexpr f64 kNaN = std::numeric_limits<f64>::quiet_NaN();
        constexpr f64 kInfinity = std::numeric_limits<f64>::infinity();
        // pi/2 in three parts of 33, 33 and more bits (fdlibm), and 2/pi.
        constexpr f64 kHalfPi1 = 1.57079632673412561417e+00;
        constexpr f64 kHalfPi2 = 6.07710050630396597660e-11;
        constexpr f64 kHalfPi3 = 2.02226624871116645580e-21;
        constexpr f64 kTwoOverPi = 6.36619772367581382433e-01;
    } // namespace

    f64 Exp(f64 x)
    {
        if (std::isnan(x))
            return kNaN;
        if (x > kMaxExp)
            return kInfinity;
        if (x < kMinExp)
            return 0.0;
        // x = k ln 2 + r with |r| <= ln 2 / 2; e^r by its Taylor series in
        // Horner form (the 18th term is below 1e-23), then scaled exactly by 2^k.
        const f64 k = std::floor(x * kInverseLn2 + 0.5);
        const f64 r = (x - k * kLn2High) - k * kLn2Low;
        f64 sum = 1.0;
        for (int n = 18; n >= 1; --n)
            sum = 1.0 + sum * r / static_cast<f64>(n);
        return std::ldexp(sum, static_cast<int>(k));
    }

    f64 Log(f64 x)
    {
        if (std::isnan(x) || x < 0.0)
            return kNaN;
        if (!(x > 0.0)) // zero: neither NaN nor negative is left
            return -kInfinity;
        if (std::isinf(x))
            return kInfinity;
        // x = m × 2^e with m in [sqrt(1/2), sqrt(2)); log m = 2 atanh(s) with
        // s = (m - 1) / (m + 1), |s| <= 0.172, as an odd series (the 23rd power
        // is below 1e-17).
        int exponent = 0;
        f64 m = std::frexp(x, &exponent);
        if (m < std::numbers::sqrt2 * 0.5)
        {
            m *= 2.0;
            --exponent;
        }
        const f64 s = (m - 1.0) / (m + 1.0);
        const f64 s2 = s * s;
        f64 sum = 0.0;
        for (int n = 25; n >= 1; n -= 2)
            sum = 1.0 / static_cast<f64>(n) + s2 * sum;
        const auto e = static_cast<f64>(exponent);
        return (e * kLn2High + (e * kLn2Low + 2.0 * s * sum));
    }

    f64 Sinh(f64 x)
    {
        if (std::isnan(x))
            return kNaN;
        const f64 a = std::abs(x);
        f64 result = 0.0;
        if (a < 1.0)
        {
            // x (1 + x²/3! + x⁴/5! + ...), to x^21.
            const f64 a2 = a * a;
            f64 sum = 1.0;
            for (int n = 21; n >= 3; n -= 2)
                sum = 1.0 + sum * a2 / static_cast<f64>(n * (n - 1));
            result = a * sum;
        }
        else if (a < 700.0)
        {
            const f64 e = Exp(a);
            result = 0.5 * (e - 1.0 / e);
        }
        else
        {
            // e^a overflows a little above 709.78 while sinh(a) fits to about
            // 710.47: build it from two half exponentials.
            const f64 half = Exp(a * 0.5);
            result = (0.5 * half) * half;
        }
        return x < 0.0 ? -result : result;
    }

    f64 Asinh(f64 x)
    {
        if (std::isnan(x))
            return kNaN;
        const f64 a = std::abs(x);
        f64 result = 0.0;
        if (a < 0.125)
        {
            // a - a³/6 + 3a⁵/40 - ...: the series with coefficients
            // (-1)^n (2n)! / (4^n (n!)² (2n + 1)), to a^21.
            const f64 a2 = a * a;
            f64 coefficient = 1.0;
            f64 power = a;
            f64 sum = 0.0;
            for (int n = 0; n <= 10; ++n)
            {
                sum += coefficient * power / static_cast<f64>(2 * n + 1);
                coefficient *= -static_cast<f64>((2 * n + 1) * (2 * n + 2)) / static_cast<f64>(4 * (n + 1) * (n + 1));
                power *= a2;
            }
            result = sum;
        }
        else if (a > 1.0e150)
            result = Log(a) + kLn2High + kLn2Low;
        else
            result = Log(a + std::sqrt(a * a + 1.0));
        return x < 0.0 ? -result : result;
    }

    f64 Sin(f64 x)
    {
        if (!std::isfinite(x) || std::abs(x) > kMaxSinArgument)
            return kNaN;
        // The nearest quarter turn k, and r = x - k·pi/2 with pi/2 split in three
        // (Cody and Waite, fdlibm's pio2_1..3): k × each part is exact for
        // |k| < 2^20, so r carries the error of the third part only and the series
        // runs on [-pi/4, pi/4].
        const f64 k = std::floor(x * kTwoOverPi + 0.5);
        const f64 r = ((x - k * kHalfPi1) - k * kHalfPi2) - k * kHalfPi3;
        const auto quadrant = static_cast<long long>(k) % 4;
        const f64 r2 = r * r;
        f64 sine = 1.0;
        for (int n = 17; n >= 3; n -= 2)
            sine = 1.0 - sine * r2 / static_cast<f64>(n * (n - 1));
        sine *= r;
        f64 cosine = 1.0;
        for (int n = 18; n >= 2; n -= 2)
            cosine = 1.0 - cosine * r2 / static_cast<f64>(n * (n - 1));
        switch ((quadrant + 4) % 4)
        {
            case 1:
                return cosine;
            case 2:
                return -sine;
            case 3:
                return -cosine;
            default:
                return sine;
        }
    }
} // namespace OloEngine::PortableMath
