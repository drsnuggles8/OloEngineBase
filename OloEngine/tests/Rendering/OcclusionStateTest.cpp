#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Occlusion/OcclusionCuller.h"
#include "OloEngine/Renderer/Occlusion/OcclusionState.h"

#include <glm/gtc/matrix_transform.hpp>

using namespace OloEngine; // NOLINT(google-build-using-namespace) — test file, brevity preferred

// =============================================================================
// OcclusionState Default Values
// =============================================================================

TEST(OcclusionState, DefaultConstruction)
{
    OcclusionState state{};
    EXPECT_EQ(state.QueryIndex, UINT32_MAX);
    EXPECT_TRUE(state.WasVisible);
    EXPECT_EQ(state.InvisibleFrameCount, 0u);
    EXPECT_EQ(state.LastTestedFrame, 0u);
}

TEST(OcclusionState, MutableFields)
{
    OcclusionState state{};
    state.QueryIndex = 42;
    state.WasVisible = false;
    state.InvisibleFrameCount = 5;
    state.LastTestedFrame = 100;

    EXPECT_EQ(state.QueryIndex, 42u);
    EXPECT_FALSE(state.WasVisible);
    EXPECT_EQ(state.InvisibleFrameCount, 5u);
    EXPECT_EQ(state.LastTestedFrame, 100u);
}

// =============================================================================
// OcclusionStateManager Fixture — isolates singleton state per test
// =============================================================================

class OcclusionStateManagerTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        auto& mgr = OcclusionStateManager::GetInstance();
        mgr.Clear();
        mgr.SetMaxQueries(64);
    }

    void TearDown() override
    {
        OcclusionStateManager::GetInstance().Clear();
    }
};

// =============================================================================
// Basic State Management
// =============================================================================

TEST_F(OcclusionStateManagerTest, GetOrCreateNewState)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    const auto& state = mgr.GetOrCreate(1001);

    // Newly created state should have defaults
    EXPECT_EQ(state.QueryIndex, UINT32_MAX);
    EXPECT_TRUE(state.WasVisible);
    EXPECT_EQ(state.InvisibleFrameCount, 0u);
}

TEST_F(OcclusionStateManagerTest, GetOrCreateReturnsSameState)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    auto& state1 = mgr.GetOrCreate(1001);
    state1.WasVisible = false;
    state1.InvisibleFrameCount = 7;

    auto& state2 = mgr.GetOrCreate(1001);
    EXPECT_FALSE(state2.WasVisible);
    EXPECT_EQ(state2.InvisibleFrameCount, 7u);
    EXPECT_EQ(&state1, &state2) << "Should return same object for same ID";
}

TEST_F(OcclusionStateManagerTest, HasReturnsFalseForUnknown)
{
    const auto& mgr = OcclusionStateManager::GetInstance();
    EXPECT_FALSE(mgr.Has(9999));
}

TEST_F(OcclusionStateManagerTest, HasReturnsTrueAfterCreate)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    mgr.GetOrCreate(42);
    EXPECT_TRUE(mgr.Has(42));
}

TEST_F(OcclusionStateManagerTest, RemoveDeletesState)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    mgr.GetOrCreate(42);
    ASSERT_TRUE(mgr.Has(42));

    mgr.Remove(42);
    EXPECT_FALSE(mgr.Has(42));
}

TEST_F(OcclusionStateManagerTest, RemoveNonExistentNoOp)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    // Should not crash
    mgr.Remove(9999);
    EXPECT_FALSE(mgr.Has(9999));
}

TEST_F(OcclusionStateManagerTest, MultipleObjects)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    auto& s1 = mgr.GetOrCreate(100);
    auto& s2 = mgr.GetOrCreate(200);
    auto& s3 = mgr.GetOrCreate(300);

    s1.WasVisible = false;
    s2.WasVisible = true;
    s3.WasVisible = false;

    EXPECT_FALSE(mgr.GetOrCreate(100).WasVisible);
    EXPECT_TRUE(mgr.GetOrCreate(200).WasVisible);
    EXPECT_FALSE(mgr.GetOrCreate(300).WasVisible);
}

// =============================================================================
// Query Index Allocation (Free-List)
// =============================================================================

TEST_F(OcclusionStateManagerTest, AllocateSequential)
{
    auto& mgr = OcclusionStateManager::GetInstance();

    u32 idx0 = mgr.AllocateQueryIndex();
    u32 idx1 = mgr.AllocateQueryIndex();
    u32 idx2 = mgr.AllocateQueryIndex();

    EXPECT_EQ(idx0, 0u);
    EXPECT_EQ(idx1, 1u);
    EXPECT_EQ(idx2, 2u);
}

TEST_F(OcclusionStateManagerTest, AllocateRespectsMaxQueries)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    mgr.Clear();
    mgr.SetMaxQueries(3);

    EXPECT_NE(mgr.AllocateQueryIndex(), UINT32_MAX);
    EXPECT_NE(mgr.AllocateQueryIndex(), UINT32_MAX);
    EXPECT_NE(mgr.AllocateQueryIndex(), UINT32_MAX);
    EXPECT_EQ(mgr.AllocateQueryIndex(), UINT32_MAX) << "Should exhaust after max";
}

TEST_F(OcclusionStateManagerTest, FreeAndReallocate)
{
    auto& mgr = OcclusionStateManager::GetInstance();

    u32 idx0 = mgr.AllocateQueryIndex();
    u32 idx1 = mgr.AllocateQueryIndex();

    mgr.FreeQueryIndex(idx0);

    u32 reused = mgr.AllocateQueryIndex();
    EXPECT_EQ(reused, idx0) << "Free-list should reuse the freed index";
}

TEST_F(OcclusionStateManagerTest, RemoveFreesQueryIndex)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    mgr.Clear();
    mgr.SetMaxQueries(2);

    // Allocate both query indices
    auto& s1 = mgr.GetOrCreate(100);
    s1.QueryIndex = mgr.AllocateQueryIndex(); // 0
    auto& s2 = mgr.GetOrCreate(200);
    s2.QueryIndex = mgr.AllocateQueryIndex(); // 1

    // Pool should be exhausted
    EXPECT_EQ(mgr.AllocateQueryIndex(), UINT32_MAX);

    // Removing s1 should free its query index
    mgr.Remove(100);
    u32 freed = mgr.AllocateQueryIndex();
    EXPECT_EQ(freed, 0u) << "Remove() should return query index to free-list";
}

TEST_F(OcclusionStateManagerTest, RemoveWithNoQueryNoFreeListCorruption)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    mgr.Clear();
    mgr.SetMaxQueries(2);

    // Create state but don't assign a query (QueryIndex = UINT32_MAX)
    mgr.GetOrCreate(100);
    mgr.Remove(100);

    // Allocation should still work normally (nothing was incorrectly freed)
    u32 idx = mgr.AllocateQueryIndex();
    EXPECT_EQ(idx, 0u);
}

// =============================================================================
// Frame Counter
// =============================================================================

TEST_F(OcclusionStateManagerTest, FrameCounterStartsAtZero)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    mgr.Clear();
    EXPECT_EQ(mgr.GetCurrentFrame(), 0u);
}

TEST_F(OcclusionStateManagerTest, BeginFrameIncrementsCounter)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    mgr.Clear();

    mgr.BeginFrame();
    EXPECT_EQ(mgr.GetCurrentFrame(), 1u);

    mgr.BeginFrame();
    EXPECT_EQ(mgr.GetCurrentFrame(), 2u);

    mgr.BeginFrame();
    EXPECT_EQ(mgr.GetCurrentFrame(), 3u);
}

TEST_F(OcclusionStateManagerTest, ClearResetsFrameCounter)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    mgr.BeginFrame();
    mgr.BeginFrame();
    ASSERT_EQ(mgr.GetCurrentFrame(), 2u);

    mgr.Clear();
    EXPECT_EQ(mgr.GetCurrentFrame(), 0u);
}

// =============================================================================
// Temporal Coherence Simulation
// =============================================================================

TEST_F(OcclusionStateManagerTest, SimulateTemporalCoherence)
{
    auto& mgr = OcclusionStateManager::GetInstance();

    // Simulate object becoming occluded over multiple frames
    auto& state = mgr.GetOrCreate(42);
    state.QueryIndex = mgr.AllocateQueryIndex();

    // Frame 1: visible
    mgr.BeginFrame();
    state.WasVisible = true;
    state.LastTestedFrame = mgr.GetCurrentFrame();
    EXPECT_TRUE(state.WasVisible);

    // Frames 2-5: occluded
    for (u32 i = 0; i < 4; ++i)
    {
        mgr.BeginFrame();
        state.WasVisible = false;
        ++state.InvisibleFrameCount;
        state.LastTestedFrame = mgr.GetCurrentFrame();
    }

    EXPECT_FALSE(state.WasVisible);
    EXPECT_EQ(state.InvisibleFrameCount, 4u);
    EXPECT_EQ(state.LastTestedFrame, 5u);

    // After kOcclusionRetestInterval invisible frames, temporal logic would re-test
    bool shouldRetest = (state.InvisibleFrameCount % kOcclusionRetestInterval == 0);
    EXPECT_TRUE(shouldRetest);
}

TEST_F(OcclusionStateManagerTest, StressAllocFree)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    mgr.Clear();
    mgr.SetMaxQueries(128);

    // Allocate all
    std::vector<u32> indices;
    for (u32 i = 0; i < 128; ++i)
    {
        u32 idx = mgr.AllocateQueryIndex();
        ASSERT_NE(idx, UINT32_MAX) << "Should succeed for index " << i;
        indices.push_back(idx);
    }

    // Pool exhausted
    EXPECT_EQ(mgr.AllocateQueryIndex(), UINT32_MAX);

    // Free all in reverse
    for (auto it = indices.rbegin(); it != indices.rend(); ++it)
    {
        mgr.FreeQueryIndex(*it);
    }

    // Re-allocate all (from free-list)
    for (u32 i = 0; i < 128; ++i)
    {
        u32 idx = mgr.AllocateQueryIndex();
        EXPECT_NE(idx, UINT32_MAX) << "Free-list should supply index " << i;
    }

    // Exhausted again
    EXPECT_EQ(mgr.AllocateQueryIndex(), UINT32_MAX);
}

// =============================================================================
// ResolveOcclusion: the culling rule (#1935)
// =============================================================================

namespace
{
    const BoundingBox kBox(glm::vec3(-1.0f), glm::vec3(1.0f));
    const BoundingBox kPadded(glm::vec3(-1.1f), glm::vec3(1.1f));
    const BoundingBox kFarViewer(glm::vec3(0.0f, 0.0f, 50.0f), glm::vec3(0.0f, 0.0f, 50.1f));
    const BoundingBox kViewerInside(glm::vec3(0.5f), glm::vec3(0.6f));

    // One object's query with an ideal GPU: `latency` frames after a query is
    // issued its answer is read. `hidden(frame)` is what the depth buffer says.
    struct OcclusionRig
    {
        OcclusionState State;
        OcclusionQueryState Query;
        BoundingBox Viewer = kFarViewer;
        u32 Latency = 1;
        // Mesa's radeonsi: the answer is available once the query's buffer is idle, and
        // a draw gated on the query uses that buffer. The latency counts from the last use.
        bool GateHoldsTheAnswer = false;
        u32 Tests = 0;

        OcclusionVerdict Step(u32 frame, bool hidden, const BoundingBox& bounds = kBox)
        {
            if (Query.InFlight && frame - m_LastUse >= Latency)
            {
                Query.InFlight = false;
                Query.HasResult = true;
                Query.Visible = !m_InFlightHidden;
                Query.IssuedFrame = Query.InFlightFrame;
                Query.TestedBounds = Query.InFlightBounds;
            }
            const OcclusionVerdict verdict = ResolveOcclusion(State, frame, Query, bounds, Viewer);
            if (verdict.GateOnGPU && GateHoldsTheAnswer)
                m_LastUse = frame;
            if (verdict.QueueTest && CanTestOcclusion(kPadded, Viewer)) // as OcclusionCuller::CloseQueue
            {
                ++Tests;
                EXPECT_FALSE(Query.InFlight) << "a query was issued again before its answer was read";
                Query.InFlight = true;
                Query.InFlightFrame = frame;
                Query.InFlightBounds = kPadded;
                m_LastUse = frame;
                m_InFlightHidden = hidden;
            }
            return verdict;
        }

      private:
        bool m_InFlightHidden = false;
        u32 m_LastUse = 0;
    };
} // namespace

// The deadlock this feature shipped with: no result, so no query, so no result.
TEST(ResolveOcclusionRule, TheFirstFrameTestsAnObjectNothingIsKnownAbout)
{
    OcclusionRig rig;
    const OcclusionVerdict first = rig.Step(1, true);
    EXPECT_TRUE(first.QueueTest);
    EXPECT_FALSE(first.Culled);
    EXPECT_FALSE(first.GateOnGPU) << "nothing was issued before this frame";
}

TEST(ResolveOcclusionRule, AHiddenObjectStaysCulledBetweenItsReTestsAtAnyLatency)
{
    for (const u32 latency : { 1u, 2u, 3u })
    {
        OcclusionRig rig;
        rig.Latency = latency;
        for (u32 frame = 1; frame <= 40; ++frame)
        {
            const bool culled = rig.Step(frame, true).Culled;
            EXPECT_EQ(culled, frame > latency) << "latency " << latency << ", frame " << frame;
        }
        EXPECT_GE(rig.Tests, 6u) << "a hidden object must keep being re-tested, latency " << latency;
        EXPECT_LE(rig.Tests, 12u) << "and only periodically, latency " << latency;
    }
}

TEST(ResolveOcclusionRule, AnObjectComesBackWithinOneReTestAndTheLatency)
{
    constexpr u32 kShown = 20;
    for (const u32 latency : { 1u, 3u })
    {
        OcclusionRig rig;
        rig.Latency = latency;
        u32 back = 0;
        for (u32 frame = 1; frame <= 60 && back == 0; ++frame)
        {
            if (const bool culled = rig.Step(frame, frame < kShown).Culled; frame > kShown && !culled)
                back = frame;
        }
        ASSERT_NE(back, 0u);
        EXPECT_LE(back, kShown + (2u * kOcclusionRetestInterval) + latency);
    }
}

// On radeonsi a query that every frame's draw was gated on never got its answer:
// a hidden model was never culled (#2106). Nothing here needs that driver.
TEST(ResolveOcclusionRule, AGatedDrawDoesNotHoldItsAnswerBackForGood)
{
    for (const u32 latency : { 1u, 2u, 3u })
    {
        SCOPED_TRACE("latency " + std::to_string(latency));
        OcclusionRig rig;
        rig.Latency = latency;
        rig.GateHoldsTheAnswer = true;
        u32 gated = 0;
        u32 hiddenAt = 0;
        for (u32 frame = 1; frame <= 20; ++frame)
        {
            const OcclusionVerdict verdict = rig.Step(frame, true);
            gated += verdict.GateOnGPU ? 1u : 0u;
            if (verdict.Culled && hiddenAt == 0)
                hiddenAt = frame;
        }
        EXPECT_NE(hiddenAt, 0u) << "no answer in 20 frames";
        EXPECT_LE(hiddenAt, 2u + latency) << "the gate may cost one frame, not more";
        // At latency 1 the answer is there before a draw could be gated on it.
        EXPECT_EQ(gated > 0u, latency > 1u) << "the premise: a draw was gated on the query in flight";

        u32 back = 0;
        for (u32 frame = 21; frame <= 60 && back == 0; ++frame)
        {
            if (!rig.Step(frame, false).Culled)
                back = frame;
        }
        ASSERT_NE(back, 0u);
        EXPECT_LE(back, 21u + (2u * kOcclusionRetestInterval) + latency);
    }
}

// Every draw of an object in one frame gets one verdict and one query.
TEST(ResolveOcclusionRule, TheDrawsOfOneFrameShareOneVerdict)
{
    OcclusionState state;
    OcclusionQueryState hidden;
    hidden.HasResult = true;
    hidden.Visible = false;
    hidden.IssuedFrame = 5;
    hidden.TestedBounds = kPadded;
    state.TrackedSinceFrame = 1;
    state.LastTestedFrame = 5;
    for (u32 draw = 0; draw < 3; ++draw)
        EXPECT_TRUE(ResolveOcclusion(state, 6, hidden, kBox, kFarViewer).Culled);
    EXPECT_EQ(state.InvisibleFrameCount, 1u) << "counted per draw, a 40-mesh model would be re-tested 40 times too often";
}

// The #1934 rule: an answer says nothing about geometry outside the tested box.
TEST(ResolveOcclusionRule, ADrawOutsideTheTestedBoxIsDrawn)
{
    OcclusionRig rig;
    for (u32 frame = 1; frame <= 5; ++frame)
        (void)rig.Step(frame, true);
    ASSERT_TRUE(rig.Step(6, true).Culled);
    const BoundingBox proxy(glm::vec3(-31.0f, -1.0f, -1.0f), glm::vec3(-29.0f, 1.0f, 1.0f));
    const OcclusionVerdict outside = ResolveOcclusion(rig.State, 6, rig.Query, proxy, kFarViewer);
    EXPECT_FALSE(outside.Culled);
    EXPECT_FALSE(outside.GateOnGPU);
}

// Off screen, inside its own box, or with the setting off, an object is not
// resolved. What was known before the gap is not known after it.
TEST(ResolveOcclusionRule, AnAnswerFromBeforeAGapIsIgnored)
{
    OcclusionRig rig;
    for (u32 frame = 1; frame <= 5; ++frame)
        (void)rig.Step(frame, true);
    ASSERT_TRUE(rig.Step(6, true).Culled);
    const OcclusionVerdict back = rig.Step(30, false);
    EXPECT_FALSE(back.Culled);
    EXPECT_FALSE(rig.Step(31, false).Culled);
}

// Several meshes of one entity share a box. When the viewer walks into it no new
// query can be issued, so the last answer would hide the entity for as long as the
// viewer stays, and for a few frames after.
TEST(ResolveOcclusionRule, AnAnswerAboutABoxTheViewerEnteredIsDropped)
{
    for (const u32 latency : { 1u, 3u })
    {
        SCOPED_TRACE("latency " + std::to_string(latency));
        OcclusionRig rig;
        rig.Latency = latency;
        for (u32 frame = 1; frame <= 10; ++frame)
            (void)rig.Step(frame, true);
        ASSERT_TRUE(rig.Step(11, true).Culled);

        rig.Viewer = kViewerInside;
        for (u32 frame = 12; frame <= 20; ++frame)
        {
            const OcclusionVerdict inside = rig.Step(frame, true);
            EXPECT_FALSE(inside.Culled) << "frame " << frame;
            EXPECT_FALSE(inside.GateOnGPU) << "frame " << frame;
        }

        rig.Viewer = kFarViewer;
        EXPECT_FALSE(rig.Step(21, true).Culled) << "the answer from before the visit came back";
        bool culled = false;
        for (u32 frame = 22; frame <= 30; ++frame)
            culled = rig.Step(frame, true).Culled;
        EXPECT_TRUE(culled) << "a new answer never took over";
    }
}

// =============================================================================
// The box a query draws
// =============================================================================

namespace
{
    class OcclusionBoxes : public ::testing::Test
    {
      protected:
        void TearDown() override
        {
            OcclusionCuller::GetInstance().BeginView(BoundingBox{});
        }
    };

    [[nodiscard]] BoundingBox CubeAt(const glm::vec3& center, f32 halfExtent = 0.5f)
    {
        return BoundingBox(center - glm::vec3(halfExtent), center + glm::vec3(halfExtent));
    }
} // namespace

// Two meshes of one entity on opposite sides of the camera: neither box holds the
// viewer, their union does, and a union drawn from the inside reads as hidden.
TEST_F(OcclusionBoxes, AMergedBoxAroundTheViewerIsNotTested)
{
    auto& culler = OcclusionCuller::GetInstance();
    const BoundingBox viewer(glm::vec3(-0.01f), glm::vec3(0.01f));
    const BoundingBox ahead = CubeAt({ 0.0f, 0.0f, -5.0f });
    const BoundingBox behind = CubeAt({ 0.0f, 0.0f, 70.0f });
    ASSERT_TRUE(CanTestOcclusion(PadForOcclusionTest(ahead), viewer));
    ASSERT_TRUE(CanTestOcclusion(PadForOcclusionTest(behind), viewer));

    culler.BeginView(viewer);
    culler.QueueBoundingBox(3, ahead);
    culler.QueueBoundingBox(4, ahead);
    culler.QueueBoundingBox(3, behind);
    const auto queries = culler.CloseQueue();
    ASSERT_EQ(queries.size(), 1u) << "only the object whose merged box clears the viewer is tested";
    EXPECT_EQ(queries[0].QueryIndex, 4u);
    EXPECT_TRUE(ContainsBounds(queries[0].Bounds, ahead));

    // The next view starts clean: the slot of a dropped box is not reused.
    culler.BeginView(viewer);
    culler.QueueBoundingBox(3, behind);
    ASSERT_EQ(culler.CloseQueue().size(), 1u);
}

// It is the padded box that is drawn, so it is the padded box that must clear the viewer.
TEST_F(OcclusionBoxes, ABoxThatOnlyItsPaddingPutsAroundTheViewerIsNotTested)
{
    auto& culler = OcclusionCuller::GetInstance();
    const BoundingBox viewer(glm::vec3(0.0f), glm::vec3(0.0f));
    const BoundingBox large(glm::vec3(-50.0f, -50.0f, -102.0f), glm::vec3(50.0f, 50.0f, -2.0f)); // padded by 5
    ASSERT_TRUE(CanTestOcclusion(large, viewer));
    culler.BeginView(viewer);
    culler.QueueBoundingBox(0, large);
    EXPECT_TRUE(culler.CloseQueue().empty());
}

// The near plane, not the eye, clips a box. An orthographic one is metres wide.
TEST_F(OcclusionBoxes, TheViewerReachesToTheNearPlaneInBothProjections)
{
    const glm::mat4 view = glm::translate(glm::mat4(1.0f), glm::vec3(-10.0f, 0.0f, 0.0f)); // the eye at x = 10
    const BoundingBox perspective = OcclusionViewerBounds(view, glm::perspective(glm::radians(90.0f), 2.0f, 0.5f, 100.0f));
    EXPECT_NEAR(perspective.Min.x, 9.0f, 1e-3f);
    EXPECT_NEAR(perspective.Max.x, 11.0f, 1e-3f);
    EXPECT_NEAR(perspective.Min.y, -0.5f, 1e-3f);
    EXPECT_NEAR(perspective.Min.z, -0.5f, 1e-3f);
    EXPECT_NEAR(perspective.Max.z, 0.0f, 1e-3f);

    const BoundingBox orthographic = OcclusionViewerBounds(view, glm::ortho(-20.0f, 20.0f, -10.0f, 10.0f, 1.0f, 100.0f));
    EXPECT_NEAR(orthographic.Min.x, -10.0f, 1e-3f);
    EXPECT_NEAR(orthographic.Max.x, 30.0f, 1e-3f);
    EXPECT_NEAR(orthographic.Min.z, -1.0f, 1e-3f);
    EXPECT_FALSE(CanTestOcclusion(CubeAt({ 25.0f, 5.0f, -1.0f }), orthographic)) << "cut by the near plane, 15 m from the eye";
    EXPECT_TRUE(CanTestOcclusion(CubeAt({ 25.0f, 5.0f, -4.0f }), orthographic));
}

// The stored bounds of a morphed source are those of its rest pose.
TEST_F(OcclusionBoxes, TheTestedBoxHoldsTheVerticesAMorphDisplaced)
{
    TArray<Vertex> vertices;
    vertices.SetNum(3);
    vertices[0].Position = { 0.0f, 0.0f, 0.0f };
    vertices[1].Position = { 1.0f, 0.0f, 0.0f };
    vertices[2].Position = { 0.0f, 1.0f, 0.0f };
    const TArray<u32> indices{ 0u, 1u, 2u };
    auto source = Ref<MeshSource>::Create(vertices, indices);
    Submesh submesh;
    submesh.m_IndexCount = 3;
    submesh.m_VertexCount = 3;
    source->AddSubmesh(submesh);
    source->CalculateSubmeshBounds();
    const Mesh mesh(source, 0);
    ASSERT_LT(OcclusionCuller::BoundsOf(mesh, glm::mat4(1.0f)).Max.y, 3.0f) << "the premise: the rest pose is small";

    source->GetVertices()[2].Position.y = 20.0f;
    source->NoteMorphWrite();
    const BoundingBox displaced = OcclusionCuller::BoundsOf(mesh, glm::mat4(1.0f));
    EXPECT_GE(displaced.Max.y, 20.0f);
    EXPECT_LE(displaced.Min.y, 0.0f) << "and the rest pose it can return to";
}

// A rotated child of a non-uniformly scaled parent is sheared. A box that is too
// small there hides behind an occluder that the mesh sticks out of.
TEST_F(OcclusionBoxes, TheTestedBoxHoldsAShearedMesh)
{
    TArray<Vertex> vertices;
    vertices.SetNum(4);
    vertices[0].Position = { -0.5f, -0.5f, 0.0f };
    vertices[1].Position = { 0.5f, -0.5f, 0.0f };
    vertices[2].Position = { 0.5f, 0.5f, 0.0f };
    vertices[3].Position = { -0.5f, 0.5f, 0.0f };
    const TArray<u32> indices{ 0u, 1u, 2u, 0u, 2u, 3u };
    auto source = Ref<MeshSource>::Create(vertices, indices);
    Submesh submesh;
    submesh.m_IndexCount = 6;
    submesh.m_VertexCount = 4;
    source->AddSubmesh(submesh);
    source->CalculateSubmeshBounds();
    const Mesh mesh(source, 0);

    const glm::mat4 world = glm::scale(glm::mat4(1.0f), glm::vec3(10.0f, 1.0f, 1.0f)) *
                            glm::rotate(glm::mat4(1.0f), glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    const BoundingBox tested = OcclusionCuller::BoundsOf(mesh, world);
    for (const Vertex& vertex : vertices)
    {
        const glm::vec3 placed(world * glm::vec4(vertex.Position, 1.0f));
        EXPECT_TRUE(glm::all(glm::greaterThanEqual(placed, tested.Min)) && glm::all(glm::lessThanEqual(placed, tested.Max)))
            << "(" << placed.x << ", " << placed.y << ", " << placed.z << ") is outside the box, which ends at x = " << tested.Max.x;
    }
}

TEST_F(OcclusionStateManagerTest, ObjectsNobodyResolvesGiveTheirQueryBack)
{
    auto& mgr = OcclusionStateManager::GetInstance();
    mgr.SetMaxQueries(1);
    mgr.BeginFrame();
    auto& destroyed = mgr.GetOrCreate(7);
    destroyed.QueryIndex = mgr.AllocateQueryIndex();
    destroyed.LastTestedFrame = mgr.GetCurrentFrame();
    ASSERT_EQ(mgr.AllocateQueryIndex(), UINT32_MAX) << "the pool of one is used up";
    for (u32 i = 0; i < 2u * OcclusionStateManager::kForgetAfterFrames; ++i)
        mgr.BeginFrame();
    EXPECT_FALSE(mgr.Has(7));
    EXPECT_NE(mgr.AllocateQueryIndex(), UINT32_MAX);
}
