// KESTREL's generator and its domains (issue #1841): PCG32 against the reference
// implementation, the bounded and float draws, and the property the domains exist
// for: a draw added to one domain leaves every other domain's sequence unchanged.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelRng.h"
#include "Kestrel/Simulation/KestrelRngDomains.h"
#include "Kestrel/Simulation/KestrelSimulation.h"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <set>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        constexpr u64 kWorldSeed = 0x1841'0000'0000'0042ull;

        KestrelRngDomainSet SeededDomains(u64 seed)
        {
            KestrelRngDomainSet set;
            for (sizet i = 0; i < kRngDomainCount; ++i)
                set.Domains[i] = Simulation::SeedDomain(seed, static_cast<RngDomain>(i));
            return set;
        }

        std::vector<u32> Draw(KestrelRng& rng, sizet count)
        {
            std::vector<u32> out(count);
            for (u32& value : out)
                value = rng.NextU32();
            return out;
        }
    } // namespace

    // pcg32-demo's published output for pcg32_srandom_r(&rng, 42, 54).
    TEST(KestrelRng, MatchesTheReferencePcg32Sequence)
    {
        KestrelRng rng = KestrelRng::FromSeed(42u, 54u);
        constexpr std::array<u32, 6> kExpected = { 0xa15c02b7u, 0x7b47f409u, 0xba1d3330u, 0x83d2f293u, 0xbfa4784bu, 0xcbed606eu };
        for (const u32 expected : kExpected)
            EXPECT_EQ(rng.NextU32(), expected);
    }

    TEST(KestrelRng, BoundedAndFloatDrawsStayInRange)
    {
        KestrelRng rng = KestrelRng::FromSeed(7u, 11u);
        std::array<u32, 7> histogram{};
        for (int i = 0; i < 70'000; ++i)
        {
            const u32 value = rng.UniformU32(7);
            ASSERT_LT(value, 7u);
            ++histogram[value];
            const f32 unit = rng.UniformFloat01();
            ASSERT_GE(unit, 0.0f);
            ASSERT_LT(unit, 1.0f);
            const f64 unit64 = rng.UniformDouble01();
            ASSERT_GE(unit64, 0.0);
            ASSERT_LT(unit64, 1.0);
        }
        // 10 000 expected per bucket; a biased or broken reduction misses by far more.
        for (const u32 count : histogram)
            EXPECT_NEAR(static_cast<f64>(count), 10'000.0, 500.0);

        const KestrelRng before = rng;
        EXPECT_EQ(rng.UniformU32(0), 0u);
        EXPECT_EQ(rng, before) << "a bound of 0 draws nothing";
    }

    TEST(KestrelRng, AFloatDrawIsTheTopTwentyFourBitsOfOneDraw)
    {
        KestrelRng a = KestrelRng::FromSeed(3u, 5u);
        KestrelRng b = a;
        const u32 raw = a.NextU32();
        const f32 unit = b.UniformFloat01();
        // Compared as bits: the claim is exactness, not closeness.
        EXPECT_EQ(std::bit_cast<u32>(unit), std::bit_cast<u32>(static_cast<f32>(raw >> 8u) / 16777216.0f));
        EXPECT_EQ(a, b) << "one float draw consumes exactly one 32-bit draw";
    }

    // The acceptance criterion: adding draws to one domain leaves every other
    // domain's sequence unchanged, whatever the interleaving.
    TEST(KestrelRngDomainsTest, ExtraDrawsInOneDomainLeaveEveryOtherDomainUnchanged)
    {
        for (sizet changed = 0; changed < kRngDomainCount; ++changed)
        {
            KestrelRngDomainSet baseline = SeededDomains(kWorldSeed);
            KestrelRngDomainSet withExtra = SeededDomains(kWorldSeed);

            std::array<std::vector<u32>, kRngDomainCount> expected;
            std::array<std::vector<u32>, kRngDomainCount> actual;
            for (int round = 0; round < 32; ++round)
            {
                for (sizet i = 0; i < kRngDomainCount; ++i)
                {
                    expected[i].push_back(baseline.Domains[i].NextU32());
                    // The run with the extra draws takes 1 + round extra numbers from
                    // the changed domain before each of its own draws.
                    if (i == changed)
                        (void)Draw(withExtra.Domains[i], 1 + static_cast<sizet>(round));
                    actual[i].push_back(withExtra.Domains[i].NextU32());
                }
            }
            for (sizet i = 0; i < kRngDomainCount; ++i)
            {
                const auto domain = static_cast<RngDomain>(i);
                if (i == changed)
                    EXPECT_NE(actual[i], expected[i]) << "the changed domain " << RngDomainName(domain) << " must differ";
                else
                    EXPECT_EQ(actual[i], expected[i]) << RngDomainName(domain) << " moved when "
                                                      << RngDomainName(static_cast<RngDomain>(changed)) << " drew more";
            }
        }
    }

    TEST(KestrelRngDomainsTest, EveryDomainHasItsOwnStreamAndSequence)
    {
        KestrelRngDomainSet set = SeededDomains(kWorldSeed);
        std::set<u64> increments;
        std::set<std::vector<u32>> prefixes;
        for (KestrelRng& rng : set.Domains)
        {
            increments.insert(rng.Increment);
            prefixes.insert(Draw(rng, 8));
        }
        EXPECT_EQ(increments.size(), kRngDomainCount);
        EXPECT_EQ(prefixes.size(), kRngDomainCount);

        std::set<std::string> channels;
        for (sizet i = 0; i < kRngDomainCount; ++i)
            channels.insert(Simulation::RngChannel(static_cast<RngDomain>(i)));
        EXPECT_EQ(channels.size(), kRngDomainCount);
        EXPECT_EQ(Simulation::RngChannel(RngDomain::Weather), "Kestrel.Rng.Weather");
    }

    // A domain's start is a function of the seed and its name only: the same seed
    // gives the same generator, another seed another one.
    TEST(KestrelRngDomainsTest, ADomainStartsFromTheSeedAndItsNameOnly)
    {
        EXPECT_EQ(Simulation::SeedDomain(kWorldSeed, RngDomain::Lifts), Simulation::SeedDomain(kWorldSeed, RngDomain::Lifts));
        EXPECT_NE(Simulation::SeedDomain(kWorldSeed, RngDomain::Lifts), Simulation::SeedDomain(kWorldSeed + 1, RngDomain::Lifts));
        EXPECT_NE(Simulation::SeedDomain(kWorldSeed, RngDomain::Lifts).State,
                  Simulation::SeedDomain(kWorldSeed, RngDomain::Guests).State)
            << "two domains never start from the same state";
        EXPECT_EQ(kAllRngDomainsMask, (1u << kRngDomainCount) - 1u);
    }
} // namespace Kestrel::Tests
