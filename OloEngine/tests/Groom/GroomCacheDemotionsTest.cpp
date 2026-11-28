#include "OloEnginePCH.h"

// OLO_TEST_LAYER: unit
// =============================================================================
// GroomCacheDemotionsTest -- issue #1660.
//
// The strand cache keeps its 1 GiB budget: when the coats a frame draws need
// more for longer than a hand-over takes, the farthest strand-tier coats are
// drawn on cards, each demotion counted, and nothing comes back until it fits
// again with room to spare. GroomCacheDemotions is that decision on the CPU;
// GroomRenderPass feeds it the bytes it measured and Scene reads IsDemoted when
// it picks a coat's tier.
// =============================================================================

#include <gtest/gtest.h>

#include "OloEngine/Groom/GroomCacheDemotions.h"

#include <vector>

using namespace OloEngine;

namespace
{
    using Coat = GroomCacheDemotions::Coat;
    using Result = GroomCacheDemotions::Result;

    constexpr u64 kMiB = 1024ull * 1024ull;
    constexpr u64 kBudget = 1024ull * kMiB;

    Coat StrandCoat(i32 id, f32 pixels, u64 mib, bool demotable = true)
    {
        return { id, pixels, mib * kMiB, true, false, demotable };
    }
    Coat FadingTier(i32 id, u64 mib)
    {
        return { id, 0.0f, mib * kMiB, true, true, false };
    }

    // Runs `frames` updates of an unchanged frame from `tick` on, returning the
    // last; `tick` is left at the next frame.
    Result Hold(GroomCacheDemotions& demotions, u64 cacheBytes, const std::vector<Coat>& coats, u64& tick, u64 frames)
    {
        Result last;
        for (u64 f = 0; f < frames; ++f, ++tick)
        {
            last = demotions.Update(cacheBytes, kBudget, coats, tick);
        }
        return last;
    }
} // namespace

// An overage that lasts: the farthest coats (smallest on screen) are demoted
// until their bytes cover it, and no more -- but only once it has held for
// kSustainFrames; before that it is transient and demotes nobody.
TEST(GroomCacheDemotions, TheFarthestStrandCoatsCoverASustainedOverageAndNoMore)
{
    GroomCacheDemotions demotions;
    const std::vector<Coat> coats{ StrandCoat(1, 400.0f, 60), StrandCoat(2, 90.0f, 40), StrandCoat(3, 250.0f, 50),
                                   StrandCoat(4, 120.0f, 45) };
    u64 tick = 1u;
    EXPECT_EQ(Hold(demotions, kBudget, coats, tick, 1u).Demoted, 0u) << "a cache at its budget demoted a coat";

    // 70 MiB over: transient for kSustainFrames - 1 frames...
    const Result early = Hold(demotions, kBudget + 70u * kMiB, coats, tick, GroomCacheDemotions::kSustainFrames - 1u);
    EXPECT_EQ(early.Demoted, 0u) << "a hand-over's few frames demoted a coat";
    EXPECT_EQ(early.TransientBytes, 70u * kMiB);
    EXPECT_EQ(demotions.Count(), 0u);
    // ...and on the frame it has held long enough, coat 2 (90 px, 40 MiB) then
    // coat 4 (120 px, 45 MiB) cover it.
    const Result over = Hold(demotions, kBudget + 70u * kMiB, coats, tick, 1u);
    EXPECT_EQ(over.Demoted, 2u);
    EXPECT_EQ(over.UncoveredBytes, 0u);
    EXPECT_TRUE(demotions.IsDemoted(2));
    EXPECT_TRUE(demotions.IsDemoted(4));
    EXPECT_FALSE(demotions.IsDemoted(3)) << "a nearer coat gave way before a farther one";
    EXPECT_FALSE(demotions.IsDemoted(1));
}

// The acceptance scene's camera cut: tiers cross-fading out hold the cache over
// budget for a few frames, and the bytes they hold leave with the fade. They
// demote nobody however long the fade lasts.
TEST(GroomCacheDemotions, TiersFadingOutCountAsLeavingAndDemoteNobody)
{
    GroomCacheDemotions demotions;
    const std::vector<Coat> coats{ StrandCoat(1, 80.0f, 300), FadingTier(1, 200), StrandCoat(2, 200.0f, 50) };
    u64 tick = 1u;
    const Result fading = Hold(demotions, kBudget + 150u * kMiB, coats, tick, 3u * GroomCacheDemotions::kSustainFrames);
    EXPECT_EQ(fading.Demoted, 0u) << "a cross-fade's outgoing tier demoted a coat";
    EXPECT_EQ(fading.PendingBytes, 200u * kMiB);
    EXPECT_EQ(fading.TransientBytes, 150u * kMiB);
    EXPECT_EQ(fading.Undemotable, 0u) << "a fade's outgoing copy is not a coat that cannot be demoted";
}

// A coat that cannot be drawn on cards is counted, never demoted; a sustained
// overage no candidate can cover is reported as uncovered, which is when the
// pass still warns.
TEST(GroomCacheDemotions, AnUndemotableCoatIsCountedAndTheUncoveredOverageReported)
{
    GroomCacheDemotions demotions;
    const std::vector<Coat> coats{ StrandCoat(1, 50.0f, 30, false), StrandCoat(2, 300.0f, 20) };
    u64 tick = 1u;
    const Result result = Hold(demotions, kBudget + 100u * kMiB, coats, tick, GroomCacheDemotions::kSustainFrames);
    EXPECT_EQ(result.Undemotable, 1u);
    EXPECT_EQ(result.Demoted, 1u);
    EXPECT_FALSE(demotions.IsDemoted(1)) << "a coat with no card level was demoted";
    EXPECT_EQ(result.UncoveredBytes, 80u * kMiB);
}

// The frames a demoted coat's strand entry is still drawn (its cross-fade's
// outgoing tier) hold the cache over budget; those bytes are already on their
// way out, so nobody else is demoted for them.
TEST(GroomCacheDemotions, ADemotedCoatsStrandBytesStillDrawnDemoteNobodyElse)
{
    GroomCacheDemotions demotions;
    const std::vector<Coat> coats{ StrandCoat(1, 80.0f, 50), StrandCoat(2, 200.0f, 50) };
    u64 tick = 1u;
    ASSERT_EQ(Hold(demotions, kBudget + 30u * kMiB, coats, tick, GroomCacheDemotions::kSustainFrames).Demoted, 1u);
    ASSERT_TRUE(demotions.IsDemoted(1));
    // Coat 1 fades out on its strand tier, still 50 MiB in use.
    for (u64 f = 0; f < 2u * GroomCacheDemotions::kSustainFrames; ++f, ++tick)
    {
        demotions.Seen(1, 80.0f, tick);
        const Result fading = demotions.Update(kBudget + 30u * kMiB, kBudget, coats, tick);
        ASSERT_EQ(fading.Demoted, 0u) << "the fade's outgoing tier demoted a second coat";
        ASSERT_EQ(fading.PendingBytes, 50u * kMiB);
    }
    EXPECT_FALSE(demotions.IsDemoted(2));
}

// NO THRASHING: a demotion holds kMinHoldFrames, comes back one coat a frame,
// nearest first, and only when its strand bytes fit with a sixteenth of the
// budget to spare. A coat no longer drawn is forgotten.
TEST(GroomCacheDemotions, ReleaseWaitsTheHoldTakesTheNearestFirstAndNeedsRoom)
{
    GroomCacheDemotions demotions;
    const std::vector<Coat> coats{ StrandCoat(1, 60.0f, 40), StrandCoat(2, 70.0f, 40) };
    u64 tick = 1u;
    ASSERT_EQ(Hold(demotions, kBudget + 70u * kMiB, coats, tick, GroomCacheDemotions::kSustainFrames).Demoted, 2u);
    const u64 demotedAt = tick - 1u;

    const std::vector<Coat> none;
    const u64 roomy = kBudget - 200u * kMiB;
    const auto seeBoth = [&]
    {
        demotions.Seen(1, 60.0f, tick);
        demotions.Seen(2, 70.0f, tick);
    };
    for (; tick < demotedAt + GroomCacheDemotions::kMinHoldFrames; ++tick)
    {
        seeBoth();
        ASSERT_EQ(demotions.Update(roomy, kBudget, none, tick).Released, 0u) << "released inside the hold, tick " << tick;
    }
    // The hold is over, but there is no room: 40 MiB plus the 64 MiB spare does
    // not fit beside 1000 MiB.
    seeBoth();
    EXPECT_EQ(demotions.Update(kBudget - 24u * kMiB, kBudget, none, tick).Released, 0u) << "released without room";
    ++tick;
    seeBoth();
    EXPECT_EQ(demotions.Update(roomy, kBudget, none, tick).Released, 1u);
    EXPECT_FALSE(demotions.IsDemoted(2)) << "the nearer coat should come back first";
    EXPECT_TRUE(demotions.IsDemoted(1)) << "two came back in one frame";

    // Coat 1 is never drawn again: forgotten after kForgetFrames.
    tick += GroomCacheDemotions::kForgetFrames + 1u;
    (void)demotions.Update(kBudget, kBudget, none, tick);
    EXPECT_EQ(demotions.Count(), 0u) << "a coat no longer drawn stayed demoted";
}
