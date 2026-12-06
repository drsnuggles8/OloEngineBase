#pragma once

// KESTREL's random-number generator (issue #1841): PCG32, the XSH-RR 64/32
// member of the PCG family (M. E. O'Neill, "PCG: A Family of Simple Fast
// Space-Efficient Statistically Good Algorithms for Random Number Generation",
// 2014; reference code pcg32_random_r / pcg32_srandom_r at pcg-random.org).
//
// Why this generator (EXP-04): see
// OloEditor/KestrelProject/docs/validation/deterministic-core.md#the-generator.
// In short: 16 bytes of state that save and digest as two integers, a selectable
// stream per domain, integer-only arithmetic that gives the same sequence under
// every compiler, and output bits sized for f32 simulation state.
//
// Every draw below is defined here, bit for bit: no std:: distribution (their
// algorithms are implementation-defined, so MSVC and libstdc++ give different
// numbers for the same engine state) and no floating-point step beyond one exact
// scale by a power of two.

#include "OloEngine/Core/Base.h"

namespace Kestrel
{
    struct KestrelRng
    {
        // The LCG state, and the stream's increment (always odd).
        u64 State = 0;
        u64 Increment = 1;

        // pcg32_srandom_r: `stream` selects one of 2^63 sequences, `seed` the
        // starting point in it.
        [[nodiscard]] static constexpr KestrelRng FromSeed(u64 seed, u64 stream) noexcept
        {
            KestrelRng rng;
            rng.State = 0;
            rng.Increment = (stream << 1u) | 1u;
            (void)rng.NextU32();
            rng.State += seed;
            (void)rng.NextU32();
            return rng;
        }

        // pcg32_random_r.
        constexpr u32 NextU32() noexcept
        {
            const u64 old = State;
            State = old * kMultiplier + Increment;
            const u32 xorshifted = static_cast<u32>(((old >> 18u) ^ old) >> 27u);
            const u32 rot = static_cast<u32>(old >> 59u);
            return (xorshifted >> rot) | (xorshifted << ((0u - rot) & 31u));
        }

        // Two draws, the first as the high half.
        constexpr u64 NextU64() noexcept
        {
            const u64 high = NextU32();
            return (high << 32u) | NextU32();
        }

        // Uniform in [0, bound), unbiased (Lemire's multiply-and-reject, "Fast
        // Random Integer Generation in an Interval", 2019). Consumes one draw, or
        // more on a rejection. A bound of 0 returns 0 and draws nothing.
        constexpr u32 UniformU32(u32 bound) noexcept
        {
            if (bound == 0)
                return 0;
            u64 product = static_cast<u64>(NextU32()) * bound;
            u32 low = static_cast<u32>(product);
            if (low < bound)
            {
                const u32 threshold = (0u - bound) % bound;
                while (low < threshold)
                {
                    product = static_cast<u64>(NextU32()) * bound;
                    low = static_cast<u32>(product);
                }
            }
            return static_cast<u32>(product >> 32u);
        }

        // Uniform in [0, 1) on the 2^24 grid an f32 represents exactly there: the
        // top 24 bits of one draw, scaled by 2^-24.
        constexpr f32 UniformFloat01() noexcept
        {
            return static_cast<f32>(NextU32() >> 8u) * (1.0f / 16777216.0f);
        }

        // Uniform in [0, 1) on the 2^53 grid: the top 53 bits of two draws.
        constexpr f64 UniformDouble01() noexcept
        {
            return static_cast<f64>(NextU64() >> 11u) * (1.0 / 9007199254740992.0);
        }

        // True with probability `p` (clamped to [0, 1] by the comparison). One draw.
        constexpr bool Chance(f32 p) noexcept
        {
            return UniformFloat01() < p;
        }

        [[nodiscard]] constexpr bool operator==(const KestrelRng&) const = default;

      private:
        static constexpr u64 kMultiplier = 6364136223846793005ull;
    };
} // namespace Kestrel
