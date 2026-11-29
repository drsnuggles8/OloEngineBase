#include "OloEnginePCH.h"

// OLO_TEST_LAYER: unit
// =============================================================================
// GroomCacheDemotionsTest -- issue #1660.
//
// The strand cache keeps its 1 GiB budget: when the coats a frame draws need
// more for longer than a hand-over takes, the farthest strand-tier coats are
// drawn on cards, each demotion counted, and nothing comes back until it fits
// again with room to spare. GroomCacheDemotions is that decision on the CPU;
// GroomRenderPass feeds it each coat's draws with the bytes it measured, once
// per physical frame, and Scene reads IsDemoted when it picks a coat's tier.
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
    // A demoted coat's card-tier draw: the coat is seen, at its size.
    Coat CardCoat(i32 id, f32 pixels, u64 mib)
    {
        return { id, pixels, mib * kMiB, false, false, false };
    }
    // A cross-fade's outgoing strand tier.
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
// budget, and the bytes they hold leave with the fade. They demote nobody
// however long the fade lasts, and are not coats that cannot be demoted.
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

    // An overage NOTHING can cover stays reported every frame after it has
    // held -- not back to transient for another kSustainFrames, which re-armed
    // the pass's warning and said it twice a second.
    GroomCacheDemotions stuck;
    const std::vector<Coat> undemotable{ StrandCoat(5, 50.0f, 300, false) };
    u64 t = 1u;
    ASSERT_EQ(Hold(stuck, kBudget + 200u * kMiB, undemotable, t, GroomCacheDemotions::kSustainFrames).UncoveredBytes,
              200u * kMiB);
    const Result after = Hold(stuck, kBudget + 200u * kMiB, undemotable, t, 5u);
    EXPECT_EQ(after.UncoveredBytes, 200u * kMiB) << "a stuck overage went back to transient";
    EXPECT_EQ(after.TransientBytes, 0u);
    EXPECT_EQ(after.Undemotable, 1u);
}

// After the demotion: the demoted coat draws cards and fades its strands out.
// Those strand bytes are leaving and demote nobody else. A coat that keeps
// drawing strands as its OWN tier was not demoted by its producer: the
// demotion is dropped and counted rather than left holding the accounting.
TEST(GroomCacheDemotions, ADemotedCoatFadesOutAndOneThatKeepsItsStrandsIsDropped)
{
    GroomCacheDemotions demotions;
    u64 tick = 1u;
    ASSERT_EQ(Hold(demotions, kBudget + 30u * kMiB, { StrandCoat(1, 80.0f, 50), StrandCoat(2, 200.0f, 50) }, tick,
                   GroomCacheDemotions::kSustainFrames)
                  .Demoted,
              1u);
    ASSERT_TRUE(demotions.IsDemoted(1));

    const std::vector<Coat> fading{ CardCoat(1, 80.0f, 5), FadingTier(1, 50), StrandCoat(2, 200.0f, 50) };
    const Result out = Hold(demotions, kBudget + 30u * kMiB, fading, tick, 2u * GroomCacheDemotions::kSustainFrames);
    EXPECT_EQ(out.Demoted, 0u) << "the fade's outgoing tier demoted a second coat";
    EXPECT_EQ(out.PendingBytes, 50u * kMiB);
    EXPECT_FALSE(demotions.IsDemoted(2));
    EXPECT_TRUE(demotions.IsDemoted(1));

    // A strand draw from the frame the demotion was decided in (a later view
    // that took that frame's earlier decision) is not disobedience...
    Coat sameFrame = StrandCoat(1, 80.0f, 50);
    sameFrame.Frame = GroomCacheDemotions::kSustainFrames;
    const std::vector<Coat> early{ sameFrame };
    EXPECT_EQ(demotions.Update(kBudget, kBudget, early, tick++).Unobeyed, 0u);
    ASSERT_TRUE(demotions.IsDemoted(1));
    // ...one from a later frame is: coat 1 is back on strands as its own tier.
    Coat later = StrandCoat(1, 80.0f, 50);
    later.Frame = tick - 1u;
    const std::vector<Coat> back{ later };
    const Result unobeyed = demotions.Update(kBudget, kBudget, back, tick++);
    EXPECT_EQ(unobeyed.Unobeyed, 1u);
    EXPECT_FALSE(demotions.IsDemoted(1)) << "a demotion its producer ignored stayed";
}

// A coat is demoted WHOLE and charged what it frees: all its strand-tier
// entries together, and a rest stream it draws through two of them once. It
// comes back only when the cache has room for what its return costs: its own
// entries again, plus each of its streams nobody else is still drawing.
TEST(GroomCacheDemotions, ACoatIsDemotedWholeAndReleasedAtWhatItsReturnCosts)
{
    GroomCacheDemotions demotions;
    constexpr u64 kStream = 7u;
    // Coat 1: a 40 MiB entry of its own, and two entries (20 and 10 MiB) on a
    // 600 MiB stream it shares with herd mates, 180 MiB of it its share.
    Coat own = StrandCoat(1, 60.0f, 40);
    Coat onStream = StrandCoat(1, 60.0f, 20);
    onStream.StreamKey = kStream;
    onStream.StreamBytes = 600u * kMiB;
    onStream.StreamShare = 180u * kMiB;
    Coat alsoOnStream = onStream;
    alsoOnStream.Bytes = 10u * kMiB;
    const std::vector<Coat> coats{ own, onStream, alsoOnStream, StrandCoat(2, 300.0f, 100) };
    u64 tick = 1u;
    // 240 MiB over: coat 1 frees 40 + 20 + 10 + 180 (the stream once) = 250.
    const Result over = Hold(demotions, kBudget + 240u * kMiB, coats, tick, GroomCacheDemotions::kSustainFrames);
    EXPECT_EQ(over.Demoted, 1u) << "one coat covers a 240 MiB overage when its stream is charged once";
    EXPECT_EQ(over.UncoveredBytes, 0u);
    EXPECT_TRUE(demotions.IsDemoted(1));
    EXPECT_FALSE(demotions.IsDemoted(2));

    tick += GroomCacheDemotions::kMinHoldFrames;
    // Its herd mates gone, nobody draws the stream: its return costs 70 + 600
    // MiB, which does not fit beside 300 MiB with the spare.
    const std::vector<Coat> alone{ CardCoat(1, 60.0f, 5) };
    EXPECT_EQ(demotions.Update(300u * kMiB, kBudget, alone, tick++).Released, 0u)
        << "released without charging a stream nobody else draws";
    // A herd mate still draws the stream: its return costs only its own 70 MiB.
    Coat mate = StrandCoat(3, 200.0f, 30);
    mate.StreamKey = kStream;
    const std::vector<Coat> withMate{ CardCoat(1, 60.0f, 5), mate };
    EXPECT_EQ(demotions.Update(800u * kMiB, kBudget, withMate, tick++).Released, 1u)
        << "charged a stream its herd mates still hold";
}

// The resource rules at their edges: a coat's OWN fading draw of its stream is
// not another coat holding it; fading bytes count each resource once; and a
// host whose frame index never advances still catches an ignored demotion by
// the step it was drawn at.
TEST(GroomCacheDemotions, OwnDrawsAreNotHerdMatesAndAStuckFrameIndexStillCatchesDisobedience)
{
    constexpr u64 kStream = 9u;
    GroomCacheDemotions demotions;
    Coat lone = StrandCoat(1, 60.0f, 20);
    lone.StreamKey = kStream;
    lone.StreamBytes = 600u * kMiB;
    lone.StreamShare = 600u * kMiB;
    u64 tick = 1u;
    ASSERT_EQ(Hold(demotions, kBudget + 100u * kMiB, { lone }, tick, GroomCacheDemotions::kSustainFrames).Demoted, 1u);

    // Fading out through two entries on the same stream: the stream counts once.
    Coat fadeA = FadingTier(1, 20);
    fadeA.EntryKey = 11u;
    fadeA.StreamKey = kStream;
    fadeA.StreamBytes = 600u * kMiB;
    fadeA.StreamShare = 600u * kMiB;
    Coat fadeB = fadeA;
    fadeB.EntryKey = 12u;
    const std::vector<Coat> fading{ CardCoat(1, 60.0f, 5), fadeA, fadeB };
    EXPECT_EQ(demotions.Update(kBudget + 10u * kMiB, kBudget, fading, tick++).PendingBytes, 640u * kMiB)
        << "a stream fading out through two entries was counted twice";

    // Past the hold, still fading out on its own stream: that is not a herd
    // mate keeping it, so its return costs the whole stream.
    tick += GroomCacheDemotions::kMinHoldFrames;
    // 400 + 620 + 64 does not fit; 400 + 20 + 64 would.
    EXPECT_EQ(demotions.Update(400u * kMiB, kBudget, fading, tick++).Released, 0u)
        << "its own fading draw was taken for a herd mate holding its stream";

    // A host whose frame index never advances: every draw carries the deciding
    // frame's index, but a later step's strand draw is still disobedience.
    Coat stuck = StrandCoat(1, 60.0f, 20);
    stuck.Frame = GroomCacheDemotions::kSustainFrames; // the deciding frame, as Update defaults it
    stuck.Step = tick;
    const std::vector<Coat> stuckFrame{ stuck };
    EXPECT_EQ(demotions.Update(kBudget, kBudget, stuckFrame, tick++).Unobeyed, 1u)
        << "an ignored demotion on a host with a constant frame index was never dropped";
}

// Savings are credited only when the demotion frees the resource: a coat
// sharing an entry with a coat that cannot be demoted frees none of it and is
// not demoted for it. A return pays its demotion-time charges: an allocation
// merely still in the cache is not credited (a step change while it waited
// makes it stale), only one another coat draws as its own tier.
TEST(GroomCacheDemotions, ASharedEntryIsFreedOnlyByItsLastHolderAndAReturnPaysItsCharges)
{
    constexpr u64 kShared = 21u;
    GroomCacheDemotions demotions;
    Coat distant = StrandCoat(1, 50.0f, 100);
    distant.EntryKey = kShared;
    distant.OwnBytes = 200u * kMiB;
    Coat stays = StrandCoat(2, 400.0f, 100, false); // no card level
    stays.EntryKey = kShared;
    stays.OwnBytes = 200u * kMiB;
    u64 tick = 1u;
    const Result shared =
        Hold(demotions, kBudget + 80u * kMiB, { distant, stays }, tick, GroomCacheDemotions::kSustainFrames);
    EXPECT_EQ(shared.Demoted, 0u) << "a coat whose entry another coat keeps was demoted for nothing";
    EXPECT_EQ(shared.UncoveredBytes, 80u * kMiB);

    // Its own entry: demoted. Past the hold it comes back only when its 300
    // MiB fit beside what is in use, with the spare.
    GroomCacheDemotions own;
    Coat alone = StrandCoat(3, 50.0f, 300);
    alone.EntryKey = 31u;
    tick = 1u;
    ASSERT_EQ(Hold(own, kBudget + 80u * kMiB, { alone }, tick, GroomCacheDemotions::kSustainFrames).Demoted, 1u);
    tick += GroomCacheDemotions::kMinHoldFrames;
    const std::vector<Coat> cards{ CardCoat(3, 50.0f, 5) };
    EXPECT_EQ(own.Update(900u * kMiB, kBudget, cards, tick++).Released, 0u) << "300 MiB does not fit beside 900";
    EXPECT_EQ(own.Update(600u * kMiB, kBudget, cards, tick++).Released, 1u) << "300 MiB fits beside 600";
}

// NO THRASHING: a demotion holds kMinHoldFrames, comes back one coat a frame,
// nearest first, and only when its strand bytes fit with a sixteenth of the
// budget to spare. A coat no longer drawn is forgotten.
TEST(GroomCacheDemotions, ReleaseWaitsTheHoldTakesTheNearestFirstAndNeedsRoom)
{
    GroomCacheDemotions demotions;
    u64 tick = 1u;
    ASSERT_EQ(Hold(demotions, kBudget + 70u * kMiB, { StrandCoat(1, 60.0f, 40), StrandCoat(2, 70.0f, 40) }, tick,
                   GroomCacheDemotions::kSustainFrames)
                  .Demoted,
              2u);
    const u64 demotedAt = tick - 1u;

    const std::vector<Coat> cards{ CardCoat(1, 60.0f, 5), CardCoat(2, 70.0f, 5) };
    const u64 roomy = kBudget - 200u * kMiB;
    for (; tick < demotedAt + GroomCacheDemotions::kMinHoldFrames; ++tick)
    {
        ASSERT_EQ(demotions.Update(roomy, kBudget, cards, tick).Released, 0u) << "released inside the hold, tick " << tick;
    }
    // The hold is over, but there is no room: 40 MiB plus the 64 MiB spare does
    // not fit beside 1000 MiB.
    EXPECT_EQ(demotions.Update(kBudget - 24u * kMiB, kBudget, cards, tick++).Released, 0u) << "released without room";
    EXPECT_EQ(demotions.Update(roomy, kBudget, cards, tick++).Released, 1u);
    EXPECT_FALSE(demotions.IsDemoted(2)) << "the nearer coat should come back first";
    EXPECT_TRUE(demotions.IsDemoted(1)) << "two came back in one frame";

    // Coat 1 is never drawn again: forgotten after kForgetFrames.
    tick += GroomCacheDemotions::kForgetFrames + 1u;
    (void)demotions.Update(kBudget, kBudget, {}, tick);
    EXPECT_EQ(demotions.Count(), 0u) << "a coat no longer drawn stayed demoted";
}
