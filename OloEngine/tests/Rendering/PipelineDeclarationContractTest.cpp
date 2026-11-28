// OLO_TEST_LAYER: unit
//
// #1669 / #1651 — the device-free half of pass draw declarations and of the
// skip-while-compiling gate built on them:
//
//   1. PipelineRequestLedger: a request that comes from a declaration marks its
//      key DECLARED whatever state the key was in, a request that only replays
//      history does not, and a key a draw created with no request is undeclared
//      until something declares it. Urgent requests (content whose draw is in
//      the frame being built) are taken before the selected configuration's,
//      and a queued request asked for again more urgently is promoted.
//   2. DrawTargetSignature: what a draw into a framebuffer specification's
//      targets is, and what a draw-buffer list, a depth-only draw and a
//      texture-layer depth attachment turn it into. A pass declares with these
//      and the backend requests pipelines from them, so a wrong signature is a
//      pipeline requested for targets nobody draws into.
//   3. HashDrawDeclarations: the digest a render pipeline publishes its
//      declared set under changes with every field a pipeline key reads and
//      not with the declaring pass's name.
//   4. PipelineSkipLedger: a mesh held back for N consecutive physical frames
//      is one wait of N frames, two views of one frame are one skipped frame,
//      and the report names the longest waits.
//
// The device half — every pass's declarations against the pipelines its draws
// really use — is PipelineDeclarationCoverageTest.cpp, in the Vulkan process.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/PipelineDrawDeclaration.h"
#include "OloEngine/Renderer/PipelineRequestLedger.h"
#include "OloEngine/Renderer/PipelineSkipLedger.h"

#include <gtest/gtest.h>

#include <array>
#include <functional>
#include <string>

using namespace OloEngine;

namespace
{
    struct IntHash
    {
        sizet operator()(const int key) const
        {
            return std::hash<int>{}(key);
        }
    };
    using Ledger = PipelineRequestLedger<int, IntHash, std::string>;

    constexpr u64 kShader = 7;

    [[nodiscard]] FramebufferSpecification SceneLikeSpecification()
    {
        FramebufferSpecification spec;
        spec.Width = 64;
        spec.Height = 64;
        spec.Attachments = { FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::RED_INTEGER,
                             FramebufferTextureFormat::RG16F, FramebufferTextureFormat::Depth };
        return spec;
    }
} // namespace

// -----------------------------------------------------------------------------
// 1. The ledger: declared keys and urgent requests
// -----------------------------------------------------------------------------

TEST(PipelineDeclarationLedger, OnlyADeclarationRequestMarksAKeyDeclared)
{
    Ledger ledger;
    ASSERT_TRUE(ledger.Request(1, kShader, "history", PipelineRequestPriority::Selected, PipelineRequestOrigin::Manifest));
    EXPECT_FALSE(ledger.IsDeclared(1)) << "A key the manifest remembered is not one a pass declared";

    ASSERT_TRUE(ledger.Request(2, kShader, "declared", PipelineRequestPriority::Selected,
                               PipelineRequestOrigin::Declaration));
    EXPECT_TRUE(ledger.IsDeclared(2));
    EXPECT_FALSE(ledger.IsDeclared(3)) << "An unknown key is not declared";

    const auto& counters = ledger.GetCounters();
    EXPECT_EQ(counters.Requests, 2u);
    EXPECT_EQ(counters.DeclaredRequests, 1u);
}

TEST(PipelineDeclarationLedger, ADeclarationOfAnExistingKeyDeclaresItWhateverItsState)
{
    Ledger ledger;

    // Requested from history first, declared later: a duplicate request, but declared.
    ASSERT_TRUE(ledger.Request(1, kShader, "history"));
    EXPECT_FALSE(ledger.Request(1, kShader, "declared", PipelineRequestPriority::Selected,
                                PipelineRequestOrigin::Declaration));
    EXPECT_TRUE(ledger.IsDeclared(1));

    // Created by a draw with no request at all: undeclared, until a pass declares it.
    const auto miss = ledger.ClaimMiss(2, kShader);
    EXPECT_EQ(miss.Kind, PipelineMissKind::NeverRequested);
    EXPECT_FALSE(ledger.IsDeclared(2));
    ASSERT_TRUE(ledger.Complete(2, miss.Ticket, /*success=*/true, /*blocking=*/true, 1.0));
    EXPECT_FALSE(ledger.Request(2, kShader, "declared", PipelineRequestPriority::Selected,
                                PipelineRequestOrigin::Declaration));
    EXPECT_TRUE(ledger.IsDeclared(2)) << "A later declaration covers a pipeline that already exists";
    EXPECT_EQ(ledger.GetState(2), Ledger::State::Ready) << "Declaring must not disturb a created pipeline";

    // A later history request does not withdraw the declaration.
    EXPECT_FALSE(ledger.Request(1, kShader, "history again"));
    EXPECT_TRUE(ledger.IsDeclared(1));

    // The counter is what a pass that draws without declaring moves.
    ledger.NoteUndeclaredDraw();
    EXPECT_EQ(ledger.GetCounters().UndeclaredDraws, 1u);
}

TEST(PipelineDeclarationLedger, InvalidatingAShaderForgetsItsDeclarations)
{
    // A reloaded shader's pipelines are requested again from the declarations
    // (VulkanPipelinePrecache::OnShaderReloaded); until then they are gone.
    Ledger ledger;
    ASSERT_TRUE(ledger.Request(1, kShader, "declared", PipelineRequestPriority::Selected,
                               PipelineRequestOrigin::Declaration));
    (void)ledger.InvalidateShader(kShader);
    EXPECT_FALSE(ledger.IsDeclared(1));
}

TEST(PipelineDeclarationLedger, UrgentRequestsAreTakenBeforeTheSelectedConfigurations)
{
    Ledger ledger;
    ASSERT_TRUE(ledger.Request(1, kShader, "speculative", PipelineRequestPriority::Speculative));
    ASSERT_TRUE(ledger.Request(2, kShader, "selected", PipelineRequestPriority::Selected));
    ASSERT_TRUE(ledger.Request(3, kShader, "urgent", PipelineRequestPriority::Urgent));

    auto job = ledger.TakeNextQueued();
    ASSERT_TRUE(job.has_value());
    EXPECT_EQ(job->RequestKey, 3) << "Content whose draw is in this frame goes first";
    job = ledger.TakeNextQueued();
    ASSERT_TRUE(job.has_value());
    EXPECT_EQ(job->RequestKey, 2);
    job = ledger.TakeNextQueued();
    ASSERT_TRUE(job.has_value());
    EXPECT_EQ(job->RequestKey, 1);
    EXPECT_FALSE(ledger.TakeNextQueued().has_value());
}

TEST(PipelineDeclarationLedger, AQueuedRequestAskedForMoreUrgentlyIsPromotedAndCreatedOnce)
{
    Ledger ledger;
    ASSERT_TRUE(ledger.Request(1, kShader, "pass-owned", PipelineRequestPriority::Selected));
    ASSERT_TRUE(ledger.Request(2, kShader, "also selected", PipelineRequestPriority::Selected));
    // Key 2 turns out to be content submitted this frame.
    EXPECT_FALSE(ledger.Request(2, kShader, "content", PipelineRequestPriority::Urgent,
                                PipelineRequestOrigin::Declaration));

    auto job = ledger.TakeNextQueued();
    ASSERT_TRUE(job.has_value());
    EXPECT_EQ(job->RequestKey, 2) << "Promoted ahead of the request queued before it";
    EXPECT_EQ(job->Data, "also selected") << "A promotion keeps the snapshot the first request carried";
    job = ledger.TakeNextQueued();
    ASSERT_TRUE(job.has_value());
    EXPECT_EQ(job->RequestKey, 1);
    EXPECT_FALSE(ledger.TakeNextQueued().has_value()) << "The slot the promotion left behind is skipped, not created twice";

    // A less urgent repeat never demotes.
    ASSERT_TRUE(ledger.Request(3, kShader, "urgent", PipelineRequestPriority::Urgent));
    EXPECT_FALSE(ledger.Request(3, kShader, "speculative", PipelineRequestPriority::Speculative));
    ASSERT_TRUE(ledger.Request(4, kShader, "selected", PipelineRequestPriority::Selected));
    job = ledger.TakeNextQueued();
    ASSERT_TRUE(job.has_value());
    EXPECT_EQ(job->RequestKey, 3);
}

// -----------------------------------------------------------------------------
// 2. The target signature
// -----------------------------------------------------------------------------

TEST(DrawTargetSignature, ASpecificationsColourAttachmentsInOrderItsDepthAndItsSamples)
{
    FramebufferSpecification spec = SceneLikeSpecification();
    spec.Samples = 4;
    const DrawTargetSignature signature = DrawTargetSignature::FromSpecification(spec);
    EXPECT_EQ(signature.ColorCount, 3u);
    EXPECT_EQ(signature.ColorFormats[0], FramebufferTextureFormat::RGBA16F);
    EXPECT_EQ(signature.ColorFormats[1], FramebufferTextureFormat::RED_INTEGER);
    EXPECT_EQ(signature.ColorFormats[2], FramebufferTextureFormat::RG16F);
    EXPECT_EQ(signature.DepthFormat, FramebufferTextureFormat::DEPTH24STENCIL8);
    EXPECT_EQ(signature.Samples, 4u);
    EXPECT_FALSE(signature.Backbuffer);

    // A depth attachment listed first is still the depth attachment, and a
    // sample count of 0 is one sample (the framebuffers clamp it the same way).
    FramebufferSpecification depthFirst;
    depthFirst.Samples = 0;
    depthFirst.Attachments = { FramebufferTextureFormat::ShadowDepth, FramebufferTextureFormat::RGBA8 };
    const DrawTargetSignature reordered = DrawTargetSignature::FromSpecification(depthFirst);
    EXPECT_EQ(reordered.ColorCount, 1u);
    EXPECT_EQ(reordered.ColorFormats[0], FramebufferTextureFormat::RGBA8);
    EXPECT_EQ(reordered.DepthFormat, FramebufferTextureFormat::DEPTH_COMPONENT32F);
    EXPECT_EQ(reordered.Samples, 1u);

    FramebufferSpecification swapChain;
    swapChain.SwapChainTarget = true;
    EXPECT_TRUE(DrawTargetSignature::FromSpecification(swapChain).Backbuffer);
    EXPECT_TRUE(DrawTargetSignature::ForBackbuffer() == DrawTargetSignature::FromSpecification(swapChain));
}

TEST(DrawTargetSignature, ADrawBufferListMapsOutputLocationsOntoAttachments)
{
    const DrawTargetSignature all = DrawTargetSignature::FromSpecification(SceneLikeSpecification());

    EXPECT_TRUE(all.WithDrawBuffers(std::span<const u32>{}) == all)
        << "An empty list is every attachment, as the backends treat it";

    const DrawTargetSignature first = all.WithDrawBuffers({ 0u });
    EXPECT_EQ(first.ColorCount, 1u);
    EXPECT_EQ(first.ColorFormats[0], FramebufferTextureFormat::RGBA16F);
    EXPECT_EQ(first.ColorFormats[1], FramebufferTextureFormat::None) << "No stale format past the count";
    EXPECT_EQ(first.DepthFormat, all.DepthFormat) << "A draw-buffer list does not detach the depth attachment";

    // Location 0 -> attachment 2, location 1 -> attachment 0.
    const DrawTargetSignature swapped = all.WithDrawBuffers({ 2u, 0u });
    EXPECT_EQ(swapped.ColorCount, 2u);
    EXPECT_EQ(swapped.ColorFormats[0], FramebufferTextureFormat::RG16F);
    EXPECT_EQ(swapped.ColorFormats[1], FramebufferTextureFormat::RGBA16F);

    // An index past the attachments is a location with nothing behind it.
    const DrawTargetSignature hole = all.WithDrawBuffers({ 0u, 7u });
    EXPECT_EQ(hole.ColorCount, 2u);
    EXPECT_EQ(hole.ColorFormats[1], FramebufferTextureFormat::None);

    EXPECT_FALSE(first == all) << "A narrowed draw list is a different pipeline";
}

TEST(DrawTargetSignature, DepthOnlyWithoutDepthAndTextureLayerTargets)
{
    const DrawTargetSignature all = DrawTargetSignature::FromSpecification(SceneLikeSpecification());

    const DrawTargetSignature depthOnly = all.DepthOnly();
    EXPECT_EQ(depthOnly.ColorCount, 0u);
    EXPECT_EQ(depthOnly.ColorFormats[0], FramebufferTextureFormat::None);
    EXPECT_EQ(depthOnly.DepthFormat, all.DepthFormat);

    const DrawTargetSignature colourOnly = all.WithoutDepth();
    EXPECT_EQ(colourOnly.ColorCount, all.ColorCount);
    EXPECT_EQ(colourOnly.DepthFormat, FramebufferTextureFormat::None);

    // The shadow pass's shape: no colour, the depth of a texture layer.
    const RHI::ResourceHandle cascades{ .Index = 3, .Generation = 1 };
    const DrawTargetSignature layered = DrawTargetSignature{}.WithDepthTexture(cascades);
    EXPECT_EQ(layered.ColorCount, 0u);
    EXPECT_EQ(layered.DepthFormat, FramebufferTextureFormat::None) << "The texture names the format, not a framebuffer format";
    EXPECT_TRUE(layered.DepthTexture == cascades);
    EXPECT_FALSE(layered.WithoutDepth().DepthTexture.IsValid());

    // The virtual shadow map's shape: one colour texture attached by handle.
    const RHI::ResourceHandle scope{ .Index = 9, .Generation = 2 };
    const DrawTargetSignature raster = DrawTargetSignature::ForColorTexture(scope);
    EXPECT_EQ(raster.ColorCount, 1u);
    EXPECT_TRUE(raster.ColorTextures[0] == scope);
    EXPECT_TRUE(raster.WithDrawBuffers({ 0u }).ColorTextures[0] == scope) << "A draw list carries the texture with the slot";
    EXPECT_FALSE(raster.DepthOnly().ColorTextures[0].IsValid());

    EXPECT_FALSE(all.Describe().empty());
    EXPECT_NE(all.Describe(), depthOnly.Describe());
}

// -----------------------------------------------------------------------------
// 3. The published digest
// -----------------------------------------------------------------------------

TEST(DrawDeclarationHash, MovesWithEveryFieldAPipelineKeyReadsAndNotWithThePassName)
{
    const DrawTargetSignature targets = DrawTargetSignature::FromSpecification(SceneLikeSpecification());

    PipelineDrawDeclaration lane;
    lane.Pass = "ScenePass";
    lane.Lane = DrawContentLane::Geometry;
    lane.Targets = targets;
    const std::array<PipelineDrawDeclaration, 1> base{ lane };
    const u64 baseHash = HashDrawDeclarations(base);
    EXPECT_NE(baseHash, 0u);
    EXPECT_EQ(baseHash, HashDrawDeclarations(base)) << "A digest of the same list is the same digest";

    const auto hashOf = [&](const auto& mutate)
    {
        std::array<PipelineDrawDeclaration, 1> changed{ lane };
        mutate(changed[0]);
        return HashDrawDeclarations(changed);
    };

    EXPECT_EQ(baseHash, hashOf([](PipelineDrawDeclaration& d)
                               { d.Pass = "SomeOtherPass"; }))
        << "Who declared a key does not change which keys are requested";
    EXPECT_NE(baseHash, hashOf([](PipelineDrawDeclaration& d)
                               { d.Lane = DrawContentLane::Foliage; }));
    EXPECT_NE(baseHash, hashOf([](PipelineDrawDeclaration& d)
                               { d.Content = DrawContentKind::SkinnedMesh; }));
    EXPECT_NE(baseHash, hashOf([](PipelineDrawDeclaration& d)
                               { d.PatchControlPoints = 3; }));
    EXPECT_NE(baseHash, hashOf([](PipelineDrawDeclaration& d)
                               { d.Targets.Samples = 4; }));
    EXPECT_NE(baseHash, hashOf([](PipelineDrawDeclaration& d)
                               { d.Targets = d.Targets.WithDrawBuffers({ 0u }); }));
    EXPECT_NE(baseHash, hashOf([](PipelineDrawDeclaration& d)
                               { d.Targets = d.Targets.DepthOnly(); }));
    EXPECT_NE(baseHash, hashOf([](PipelineDrawDeclaration& d)
                               { d.Targets = d.Targets.WithDepthTexture(RHI::ResourceHandle{ .Index = 1, .Generation = 1 }); }));
    EXPECT_NE(baseHash, hashOf([](PipelineDrawDeclaration& d)
                               { d.Targets = DrawTargetSignature::ForBackbuffer(); }));

    // A second declaration is a different set, and an empty set has a digest too.
    const std::array<PipelineDrawDeclaration, 2> two{ lane, lane };
    EXPECT_NE(baseHash, HashDrawDeclarations(two));
    const u64 emptyHash = HashDrawDeclarations(std::span<const PipelineDrawDeclaration>{});
    EXPECT_NE(emptyHash, 0u);
    EXPECT_NE(emptyHash, baseHash);
}

TEST(DrawContentLane, LanesCombineAsBitsAndKindsAsBits)
{
    const DrawContentLane both = DrawContentLane::Geometry | DrawContentLane::Decal;
    EXPECT_TRUE(HasAnyLane(both, DrawContentLane::Geometry));
    EXPECT_TRUE(HasAnyLane(both, DrawContentLane::Decal));
    EXPECT_FALSE(HasAnyLane(both, DrawContentLane::Water));
    EXPECT_FALSE(HasAnyLane(DrawContentLane::None, DrawContentLane::Geometry));

    EXPECT_TRUE(HasAnyKind(DrawContentKind::AnyMesh, DrawContentKind::StaticMesh));
    EXPECT_TRUE(HasAnyKind(DrawContentKind::AnyMesh, DrawContentKind::SkinnedMesh));
    EXPECT_FALSE(HasAnyKind(DrawContentKind::StaticMesh, DrawContentKind::SkinnedMesh));
    EXPECT_FALSE(HasAnyKind(DrawContentKind::None, DrawContentKind::AnyMesh));

    EXPECT_STREQ(ToString(DrawContentLane::Geometry), "Geometry");
    EXPECT_STREQ(ToString(DrawContentLane::ShadowCaster), "ShadowCaster");
}

// -----------------------------------------------------------------------------
// 4. The skip ledger
// -----------------------------------------------------------------------------

TEST(PipelineSkipLedger, ConsecutiveFramesAreOneWaitAndAGapStartsAnother)
{
    PipelineSkipLedger ledger;
    ledger.RecordSkip(/*entityID=*/5, /*frameSerial=*/100);
    ledger.RecordSkip(5, 101);
    ledger.RecordSkip(5, 102);

    PipelineSkipStats stats = ledger.GetStats(/*currentFrameSerial=*/102);
    EXPECT_EQ(stats.MeshFramesSkipped, 3u);
    EXPECT_EQ(stats.MeshesSkipped, 1u) << "Three consecutive frames are one wait";
    EXPECT_EQ(stats.MaxFramesSkipped, 3u);
    EXPECT_EQ(stats.MeshesWaitingNow, 1u);
    ASSERT_EQ(stats.LongestWaits.Num(), 1);
    EXPECT_EQ(stats.LongestWaits[0].EntityID, 5);
    EXPECT_EQ(stats.LongestWaits[0].FramesSkipped, 3u);

    // Drawn for a frame (103), then held back again: a second wait.
    ledger.RecordSkip(5, 104);
    stats = ledger.GetStats(104);
    EXPECT_EQ(stats.MeshFramesSkipped, 4u);
    EXPECT_EQ(stats.MeshesSkipped, 2u);
    EXPECT_EQ(stats.MaxFramesSkipped, 3u) << "The longest run is kept after the entity's current run restarts";
    EXPECT_EQ(stats.LongestWaits[0].FramesSkipped, 1u) << "The list reports each entity's current run";

    // Nothing was skipped in frame 105: nobody is waiting now.
    EXPECT_EQ(ledger.GetStats(105).MeshesWaitingNow, 0u);
    EXPECT_EQ(ledger.GetLastSkipFrame(), 104u);
}

TEST(PipelineSkipLedger, TwoViewsOfOneFrameSkipAnEntityOnce)
{
    PipelineSkipLedger ledger;
    ledger.RecordSkip(8, 10);
    ledger.RecordSkip(8, 10); // the second view of the same physical frame
    const PipelineSkipStats stats = ledger.GetStats(10);
    EXPECT_EQ(stats.MeshFramesSkipped, 1u);
    EXPECT_EQ(stats.MeshesSkipped, 1u);
    EXPECT_EQ(stats.MaxFramesSkipped, 1u);
}

TEST(PipelineSkipLedger, ReportsTheLongestWaitsFirstAndCapsTheList)
{
    PipelineSkipLedger ledger;
    // Entity N waits N frames, ending at frame 100.
    constexpr i32 kEntities = PipelineSkipStats::kMaxLongestWaitsReported + 4;
    for (i32 entity = 1; entity <= kEntities; ++entity)
    {
        for (i32 frame = 0; frame < entity; ++frame)
            ledger.RecordSkip(entity, static_cast<u64>(100 - entity + 1 + frame));
    }
    const PipelineSkipStats stats = ledger.GetStats(100);
    ASSERT_EQ(stats.LongestWaits.Num(), PipelineSkipStats::kMaxLongestWaitsReported);
    EXPECT_EQ(stats.LongestWaits[0].EntityID, kEntities);
    EXPECT_EQ(stats.LongestWaits[0].FramesSkipped, static_cast<u32>(kEntities));
    for (i32 i = 1; i < stats.LongestWaits.Num(); ++i)
        EXPECT_GE(stats.LongestWaits[i - 1].FramesSkipped, stats.LongestWaits[i].FramesSkipped);
    EXPECT_EQ(stats.MeshesWaitingNow, static_cast<u32>(kEntities)) << "Every run ends in the current frame";
    EXPECT_EQ(stats.MaxFramesSkipped, static_cast<u32>(kEntities));

    ledger.Reset();
    const PipelineSkipStats cleared = ledger.GetStats(100);
    EXPECT_EQ(cleared.MeshFramesSkipped, 0u);
    EXPECT_EQ(cleared.MeshesSkipped, 0u);
    EXPECT_TRUE(cleared.LongestWaits.IsEmpty());
}
