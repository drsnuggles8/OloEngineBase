#include "OloEnginePCH.h"

// OLO_TEST_LAYER: unit
// =============================================================================
// GroomCacheDemotionsTest -- issue #1660.
//
// The strand cache keeps its 1 GiB budget: when the coats a frame draws need
// more, the farthest strand-tier coats are drawn on cards, each demotion
// counted, and nothing comes back until it fits again with room to spare.
// GroomCacheDemotions is that decision on the CPU; GroomRenderPass feeds it the
// bytes it measured and Scene reads IsDemoted when it picks a coat's tier.
// =============================================================================

#include <gtest/gtest.h>

#include "OloEngine/Groom/GroomCacheDemotions.h"

#include <vector>

using namespace OloEngine;

namespace
{
    constexpr u64 kMiB = 1024ull * 1024ull;
    constexpr u64 kBudget = 1024ull * kMiB;

    GroomCacheDemotions::Coat CoatAt(i32 id, f32 pixels, u64 mib, bool demotable = true)
    {
        return { id, pixels, mib * kMiB, demotable };
    }
} // namespace

// Over budget: the farthest coats (smallest on screen) are demoted until their
// bytes cover the overage, and no more; within budget nothing is demoted.
TEST(GroomCacheDemotions, TheFarthestStrandCoatsCoverTheOverageAndNoMore)
{
    GroomCacheDemotions demotions;
    const std::vector<GroomCacheDemotions::Coat> coats{ CoatAt(1, 400.0f, 60), CoatAt(2, 90.0f, 40),
                                                        CoatAt(3, 250.0f, 50), CoatAt(4, 120.0f, 45) };

    const GroomCacheDemotions::Result within = demotions.Update(kBudget, kBudget, coats, 1u);
    EXPECT_EQ(within.Demoted, 0u) << "a cache at its budget demoted a coat";

    // 70 MiB over: coat 2 (90 px, 40 MiB) then coat 4 (120 px, 45 MiB) cover it.
    const GroomCacheDemotions::Result over = demotions.Update(kBudget + 70u * kMiB, kBudget, coats, 2u);
    EXPECT_EQ(over.Demoted, 2u);
    EXPECT_EQ(over.UncoveredBytes, 0u);
    EXPECT_TRUE(demotions.IsDemoted(2));
    EXPECT_TRUE(demotions.IsDemoted(4));
    EXPECT_FALSE(demotions.IsDemoted(3)) << "a nearer coat gave way before a farther one";
    EXPECT_FALSE(demotions.IsDemoted(1));
    EXPECT_EQ(demotions.Count(), 2u);
}

// A coat that cannot be drawn on cards is counted, never demoted; an overage
// no candidate can cover is reported as uncovered, which is when the pass
// still warns.
TEST(GroomCacheDemotions, AnUndemotableCoatIsCountedAndTheUncoveredOverageReported)
{
    GroomCacheDemotions demotions;
    const std::vector<GroomCacheDemotions::Coat> coats{ CoatAt(1, 50.0f, 30, false), CoatAt(2, 300.0f, 20) };
    const GroomCacheDemotions::Result result = demotions.Update(kBudget + 100u * kMiB, kBudget, coats, 1u);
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
    const std::vector<GroomCacheDemotions::Coat> coats{ CoatAt(1, 80.0f, 50), CoatAt(2, 200.0f, 50) };
    ASSERT_EQ(demotions.Update(kBudget + 30u * kMiB, kBudget, coats, 1u).Demoted, 1u);
    ASSERT_TRUE(demotions.IsDemoted(1));
    // Frame 2: coat 1 fades out on its strand tier, still 50 MiB in use.
    demotions.Seen(1, 80.0f, 2u);
    const GroomCacheDemotions::Result fading = demotions.Update(kBudget + 30u * kMiB, kBudget, coats, 2u);
    EXPECT_EQ(fading.Demoted, 0u) << "the fade's outgoing tier demoted a second coat";
    EXPECT_EQ(fading.PendingBytes, 50u * kMiB);
    EXPECT_FALSE(demotions.IsDemoted(2));
}

// NO THRASHING: a demotion holds kMinHoldFrames, comes back one coat a frame,
// nearest first, and only when its strand bytes fit with a sixteenth of the
// budget to spare. A coat no longer drawn is forgotten.
TEST(GroomCacheDemotions, ReleaseWaitsTheHoldTakesTheNearestFirstAndNeedsRoom)
{
    GroomCacheDemotions demotions;
    const std::vector<GroomCacheDemotions::Coat> coats{ CoatAt(1, 60.0f, 40), CoatAt(2, 70.0f, 40) };
    ASSERT_EQ(demotions.Update(kBudget + 70u * kMiB, kBudget, coats, 1u).Demoted, 2u);

    const std::vector<GroomCacheDemotions::Coat> none;
    const u64 roomy = kBudget - 200u * kMiB;
    u64 tick = 2u;
    for (; tick < 1u + GroomCacheDemotions::kMinHoldFrames; ++tick)
    {
        demotions.Seen(1, 60.0f, tick);
        demotions.Seen(2, 70.0f, tick);
        ASSERT_EQ(demotions.Update(roomy, kBudget, none, tick).Released, 0u) << "released inside the hold, tick " << tick;
    }
    // The hold is over, but there is no room: 40 MiB plus the 64 MiB spare does
    // not fit beside 1000 MiB.
    demotions.Seen(1, 60.0f, tick);
    demotions.Seen(2, 70.0f, tick);
    EXPECT_EQ(demotions.Update(kBudget - 24u * kMiB, kBudget, none, tick).Released, 0u) << "released without room";
    ++tick;
    demotions.Seen(1, 60.0f, tick);
    demotions.Seen(2, 70.0f, tick);
    EXPECT_EQ(demotions.Update(roomy, kBudget, none, tick).Released, 1u);
    EXPECT_FALSE(demotions.IsDemoted(2)) << "the nearer coat should come back first";
    EXPECT_TRUE(demotions.IsDemoted(1)) << "two came back in one frame";

    // Coat 1 is never drawn again: forgotten after kForgetFrames.
    tick += GroomCacheDemotions::kForgetFrames + 1u;
    (void)demotions.Update(kBudget, kBudget, none, tick);
    EXPECT_EQ(demotions.Count(), 0u) << "a coat no longer drawn stayed demoted";
}
