#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "FrameDataBufferFixture.h"
#include "RenderingTestUtils.h"
#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Commands/CommandAllocator.h"
#include "OloEngine/Renderer/Commands/CommandPacket.h"
#include "OloEngine/Renderer/Commands/FrameDataBuffer.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Math/Math.h"

#include <algorithm>
#include <barrier>
#include <memory>
#include <thread>
#include <numeric>
#include <random>
#include <vector>

using namespace OloEngine; // NOLINT(google-build-using-namespace) — test file

// =============================================================================
// Fixture with shared allocator
// =============================================================================

class CommandBucketTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        m_Allocator = std::make_unique<CommandAllocator>();
    }

    void TearDown() override
    {
        m_Allocator.reset();
    }

    /// Submit N synthetic DrawMeshCommands with unique shader IDs
    void SubmitNDrawMeshCommands(CommandBucket& bucket, u32 count, bool randomOrder = false) const
    {
        std::vector<u32> ids(count);
        std::iota(ids.begin(), ids.end(), 1);
        if (randomOrder)
        {
            std::shuffle(ids.begin(), ids.end(), MakeTestRNG());
        }

        for (u32 id : ids)
        {
            auto cmd = MakeSyntheticDrawMeshCommand(id, id, static_cast<f32>(id) * 0.01f, static_cast<i32>(id));
            PacketMetadata meta;
            meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, id, id, id * 10);
            bucket.Submit(cmd, meta, m_Allocator.get());
        }
    }

    std::unique_ptr<CommandAllocator> m_Allocator;
};

// =============================================================================
// Sort Preserves All Commands
// =============================================================================

TEST_F(CommandBucketTest, SortPreservesAllCommands)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = false;
    CommandBucket bucket(config);

    constexpr u32 N = 100;
    SubmitNDrawMeshCommands(bucket, N, /*randomOrder=*/true);

    EXPECT_EQ(bucket.GetCommandCount(), N);

    bucket.SortCommands();

    EXPECT_EQ(bucket.GetCommandCount(), N);
    EXPECT_TRUE(bucket.IsSorted());

    const auto& sorted = bucket.GetSortedCommands();
    EXPECT_EQ(sorted.size(), N);
}

// =============================================================================
// Sort Order Matches DrawKey
// =============================================================================

TEST_F(CommandBucketTest, SortOrderMatchesDrawKey)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = false;
    CommandBucket bucket(config);

    // Submit commands with known, deterministic keys
    constexpr u32 N = 50;
    SubmitNDrawMeshCommands(bucket, N, /*randomOrder=*/true);

    bucket.SortCommands();
    ASSERT_TRUE(bucket.IsSorted());

    const auto& sorted = bucket.GetSortedCommands();

    // Extract DrawKeys and verify they're in ascending raw key order
    // (radix sort produces ascending order; lower raw keys first)
    std::vector<DrawKey> keys;
    keys.reserve(sorted.size());
    for (const auto* pkt : sorted)
    {
        keys.push_back(pkt->GetMetadata().m_SortKey);
    }
    ExpectCommandOrder(keys);
}

// =============================================================================
// Sort Stability (equal keys preserve insertion order)
// =============================================================================

TEST_F(CommandBucketTest, SortStabilityForEqualKeys)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = false;
    CommandBucket bucket(config);

    // Submit 10 commands with the SAME key but different entityIDs
    PacketMetadata meta;
    meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, 100);

    std::vector<i32> entityOrder;
    for (i32 i = 0; i < 10; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.5f, i);
        bucket.Submit(cmd, meta, m_Allocator.get());
        entityOrder.push_back(i);
    }

    bucket.SortCommands();
    const auto& sorted = bucket.GetSortedCommands();
    ASSERT_EQ(sorted.size(), 10u);

    // With stable sort, the entity IDs should be in original insertion order
    for (sizet i = 0; i < sorted.size(); ++i)
    {
        const auto* data = sorted[i]->GetCommandData<DrawMeshCommand>();
        EXPECT_EQ(data->entityID, entityOrder[i])
            << "Stability violated at index " << i;
    }
}

// =============================================================================
// Empty Bucket Sort
// =============================================================================

TEST_F(CommandBucketTest, EmptyBucketSort)
{
    CommandBucket bucket;
    EXPECT_EQ(bucket.GetCommandCount(), 0u);

    bucket.SortCommands();
    EXPECT_TRUE(bucket.IsSorted());
    EXPECT_EQ(bucket.GetSortedCommands().size(), 0u);
}

// =============================================================================
// Single Command Sort
// =============================================================================

TEST_F(CommandBucketTest, SingleCommandSort)
{
    CommandBucket bucket;

    auto cmd = MakeSyntheticClearCommand();
    bucket.Submit(cmd, {}, m_Allocator.get());
    EXPECT_EQ(bucket.GetCommandCount(), 1u);

    bucket.SortCommands();
    EXPECT_TRUE(bucket.IsSorted());
    EXPECT_EQ(bucket.GetSortedCommands().size(), 1u);
}

// =============================================================================
// Clear Resets State
// =============================================================================

TEST_F(CommandBucketTest, ClearResetsState)
{
    CommandBucket bucket;

    SubmitNDrawMeshCommands(bucket, 20);
    EXPECT_EQ(bucket.GetCommandCount(), 20u);

    bucket.SortCommands();
    EXPECT_TRUE(bucket.IsSorted());

    bucket.Clear();
    EXPECT_EQ(bucket.GetCommandCount(), 0u);
    EXPECT_FALSE(bucket.IsSorted());
    EXPECT_FALSE(bucket.IsBatched());
}

// =============================================================================
// Reset Frees Memory
// =============================================================================

TEST_F(CommandBucketTest, ResetFreesMemory)
{
    CommandBucket bucket;

    SubmitNDrawMeshCommands(bucket, 50);
    bucket.SortCommands();

    bucket.Reset(*m_Allocator);
    EXPECT_EQ(bucket.GetCommandCount(), 0u);
    EXPECT_FALSE(bucket.IsSorted());
    EXPECT_FALSE(bucket.IsBatched());
}

// =============================================================================
// Sort Reduces State Changes
// =============================================================================

TEST_F(CommandBucketTest, SortReducesStateChanges)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = false;
    CommandBucket bucket(config);

    // Submit commands with 3 different shaders in random order
    // This ensures sorting groups same shaders together
    std::vector<u32> shaderIds = { 1, 2, 3, 1, 2, 3, 1, 2, 3, 1 };
    std::shuffle(shaderIds.begin(), shaderIds.end(), MakeTestRNG());

    for (u32 sid : shaderIds)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(sid, 1, 0.5f);
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, sid, 1, 100);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    // Count shader changes before sort
    u32 changesBefore = 0;
    {
        const auto& packets = bucket.GetPackets();
        u32 lastShader = 0;
        for (const auto* pkt : packets)
        {
            u32 s = pkt->GetMetadata().m_SortKey.GetShaderID();
            if (s != lastShader)
            {
                ++changesBefore;
                lastShader = s;
            }
        }
    }

    bucket.SortCommands();

    // Count shader changes after sort
    const auto& sorted = bucket.GetSortedCommands();
    std::vector<DrawKey> keys;
    for (const auto* pkt : sorted)
    {
        keys.push_back(pkt->GetMetadata().m_SortKey);
    }
    u32 changesAfter = CountShaderChanges(keys);

    // After sort, shader changes should be <= 3 (at most one per unique shader)
    EXPECT_LE(changesAfter, 3u);
    // Sorting should not increase state changes
    EXPECT_LE(changesAfter, changesBefore);
}

// =============================================================================
// Statistics Tracking
// =============================================================================

TEST_F(CommandBucketTest, StatisticsTrackSubmissions)
{
    CommandBucket bucket;

    auto stats = bucket.GetStatistics();
    EXPECT_EQ(stats.TotalCommands, 0u);

    SubmitNDrawMeshCommands(bucket, 10);
    stats = bucket.GetStatistics();
    EXPECT_EQ(stats.TotalCommands, 10u);
}

// =============================================================================
// Parallel Submission
// =============================================================================

TEST_F(CommandBucketTest, ParallelSubmissionMerge)
{
    CommandBucketConfig config;
    config.InitialCapacity = 2048;
    CommandBucket bucket(config);
    bucket.SetAllocator(m_Allocator.get());

    bucket.PrepareForParallelSubmission();

    // Simulate 4 workers each submitting 10 commands
    constexpr u32 numWorkers = 4;
    constexpr u32 commandsPerWorker = 10;

    for (u32 worker = 0; worker < numWorkers; ++worker)
    {
        for (u32 i = 0; i < commandsPerWorker; ++i)
        {
            auto cmd = MakeSyntheticDrawMeshCommand(
                worker * 100 + i, 1, static_cast<f32>(i) * 0.1f, static_cast<i32>(worker * 100 + i));
            PacketMetadata meta;
            meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, worker * 100 + i, 1, i * 10);

            auto* packet = m_Allocator->CreateCommandPacket(cmd, meta);
            ASSERT_NE(packet, nullptr);
            bucket.SubmitPacketParallel(packet, worker);
        }
    }

    // Merge thread-local commands into global list
    bucket.MergeThreadLocalCommands();

    // All commands should be present
    EXPECT_EQ(bucket.GetCommandCount(), numWorkers * commandsPerWorker);

    // Should be sortable after merge
    bucket.SortCommands();
    EXPECT_TRUE(bucket.IsSorted());
    EXPECT_EQ(bucket.GetSortedCommands().size(), numWorkers * commandsPerWorker);
}

// A frame submits serially (every static MeshComponent) and then in one or more
// parallel regions (each Model or animated batch above SubmitMeshesParallel's
// threshold), all into the one geometry bucket. The merge used to REPLACE the
// bucket's contents, so a scene with a 40-mesh model drew that model and
// nothing else: no ground, no other meshes, no earlier model. Found by the
// renderer state-machine harness (#1349), whose premise check counted 92
// submitted packets and 40 replayed.
TEST_F(CommandBucketTest, ParallelSubmissionMergeAppendsToWhatTheBucketAlreadyHolds)
{
    CommandBucketConfig config;
    config.EnableBatching = false;
    CommandBucket bucket(config);
    bucket.SetAllocator(m_Allocator.get());

    // Serial submissions first, as Scene submits its static meshes.
    SubmitNDrawMeshCommands(bucket, 3);
    ASSERT_EQ(bucket.GetCommandCount(), 3u);

    // Two parallel regions, as two models would each open one.
    i32 nextEntity = 100;
    for (const u32 regionSize : { 4u, 5u })
    {
        bucket.PrepareForParallelSubmission(regionSize);
        for (u32 i = 0; i < regionSize; ++i)
        {
            const i32 entity = nextEntity++;
            auto cmd = MakeSyntheticDrawMeshCommand(7u, 7u, 0.5f, entity);
            PacketMetadata meta;
            meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 7u, 7u, static_cast<u32>(entity));
            bucket.SubmitPacketParallel(m_Allocator->CreateCommandPacket(cmd, meta), i % 2u);
        }
        bucket.MergeThreadLocalCommands();
    }

    EXPECT_EQ(bucket.GetCommandCount(), 12u) << "a merge must append to the serial packets and to earlier regions";
    bucket.SortCommands();
    std::vector<i32> entities;
    for (const CommandPacket* packet : bucket.GetSortedCommands())
    {
        if (packet != nullptr)
            entities.push_back(packet->GetCommandData<DrawMeshCommand>()->entityID);
    }
    std::ranges::sort(entities);
    const std::vector<i32> expected{ 1, 2, 3, 100, 101, 102, 103, 104, 105, 106, 107, 108 };
    EXPECT_EQ(entities, expected);
}

// Parallel submission sizes its slot array once, before any worker runs, and
// never resizes it while they write. It used to grow inside ClaimBatch — under
// the bucket lock, but the workers' own slot writes take no lock, so the array
// moved under them: a frame of more than InitialCapacity (1024) submitted meshes
// could lose packets or write freed memory. Eight real threads push 6000 packets
// through a bucket whose configured capacity is 64; every one must arrive.
TEST_F(CommandBucketTest, ParallelSubmissionBeyondInitialCapacityLosesNothing)
{
    CommandBucketConfig config;
    config.InitialCapacity = 64;
    CommandBucket bucket(config);

    constexpr u32 kThreads = 8;
    constexpr u32 kPerThread = 750;
    bucket.PrepareForParallelSubmission(kThreads * kPerThread);

    // Commands are built HERE, not on the workers: a value-initialised
    // DrawMeshCommand default-constructs its AssetHandles, and UUID's default
    // constructor draws from one process-wide generator that is not
    // thread-safe (TSan flags it; issue #1420). The race under test is the
    // bucket's.
    std::vector<DrawMeshCommand> commands;
    commands.reserve(kThreads * kPerThread);
    for (u32 i = 0; i < kThreads * kPerThread; ++i)
        commands.push_back(MakeSyntheticDrawMeshCommand(1, 1, 0.5f, static_cast<i32>(i)));

    std::vector<std::unique_ptr<CommandAllocator>> allocators;
    for (u32 t = 0; t < kThreads; ++t)
        allocators.push_back(std::make_unique<CommandAllocator>());

    std::barrier start(static_cast<std::ptrdiff_t>(kThreads));
    {
        std::vector<std::jthread> workers;
        for (u32 t = 0; t < kThreads; ++t)
        {
            workers.emplace_back([&, t]
                                 {
                start.arrive_and_wait();
                for (u32 i = 0; i < kPerThread; ++i)
                {
                    const DrawMeshCommand& cmd = commands[t * kPerThread + i];
                    CommandPacket* packet = allocators[t]->CreateCommandPacket(cmd, PacketMetadata{});
                    bucket.SubmitPacketParallel(packet, t);
                } });
        }
    }
    bucket.MergeThreadLocalCommands();

    ASSERT_EQ(bucket.GetCommandCount(), kThreads * kPerThread);
    std::vector<i32> seen;
    for (const CommandPacket* packet : bucket.GetPackets())
        seen.push_back(packet->GetCommandData<DrawMeshCommand>()->entityID);
    std::ranges::sort(seen);
    for (u32 i = 0; i < kThreads * kPerThread; ++i)
        ASSERT_EQ(seen[i], static_cast<i32>(i)) << "packet for entity " << i << " was lost or duplicated";
}

// An estimate that is too small is refused loudly at the bound rather than
// growing the array under the workers: 1000 packets into 512 slots (the
// configured 64, raised to one batch per worker slot) keep the first 512.
TEST_F(CommandBucketTest, ParallelSubmissionPastItsBoundIsRefusedNotRegrown)
{
    CommandBucketConfig config;
    config.InitialCapacity = 64;
    CommandBucket bucket(config);
    bucket.PrepareForParallelSubmission(0);

    for (u32 i = 0; i < 1000; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.5f, static_cast<i32>(i));
        bucket.SubmitPacketParallel(m_Allocator->CreateCommandPacket(cmd, PacketMetadata{}), 0);
    }
    bucket.MergeThreadLocalCommands();

    EXPECT_EQ(bucket.GetCommandCount(), static_cast<sizet>(MAX_RENDER_WORKERS) * TLS_BATCH_SIZE);
}

// Clear() retires the slot array's capacity with the array. Without that, a
// worker submitting before the next PrepareForParallelSubmission passed the
// capacity check against the previous frame's size and wrote index 0 of an
// emptied array; now the claim is refused and the bucket stays empty.
TEST_F(CommandBucketTest, ParallelSubmissionAfterClearWithoutPrepareIsRefused)
{
    // Keyed on NDEBUG, not OLO_ENABLE_ASSERTS: the asserts that fire here are
    // compiled into the ENGINE library, whose Debug configuration defines
    // OLO_DEBUG; the test target does not, so its own view of that macro is off.
#ifndef NDEBUG
    GTEST_SKIP() << "The misuse asserts in a Debug engine; this pins what a Release build does instead.";
#endif
    CommandBucket bucket;
    bucket.PrepareForParallelSubmission(5000);
    bucket.MergeThreadLocalCommands();
    bucket.Clear();

    auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.5f, 1);
    bucket.SubmitPacketParallel(m_Allocator->CreateCommandPacket(cmd, PacketMetadata{}), 0);

    EXPECT_EQ(bucket.GetCommandCount(), 0u);
}

// =============================================================================
// Batch Commands (DrawMesh -> DrawMeshInstanced)
// =============================================================================

// Fixture that adds FrameDataBufferManager init/shutdown for batching tests.
class CommandBucketBatchTest : public CommandBucketTest
{
  protected:
    void SetUp() override
    {
        CommandBucketTest::SetUp();
        // Reuse a manager an earlier renderer test already brought up rather
        // than re-Init()-ing it (which asserts). Only own/shutdown what we
        // initialise — see FrameDataBufferFixture for the full rationale.
        m_OwnsFrameData = !FrameDataBufferManager::IsInitialized();
        if (m_OwnsFrameData)
            FrameDataBufferManager::Init();
        FrameDataBufferManager::Get().Reset();
    }

    void TearDown() override
    {
        if (m_OwnsFrameData)
            FrameDataBufferManager::Shutdown();
        CommandBucketTest::TearDown();
    }

  private:
    bool m_OwnsFrameData = false;
};

TEST_F(CommandBucketBatchTest, BatchConvertsMeshToInstanced)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    // Submit several DrawMesh commands with same shader + material (batchable)
    for (u32 i = 0; i < 5; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, static_cast<f32>(i) * 0.1f, static_cast<i32>(i));
        // Make meshes identical (same VAO, material, shader)
        cmd.vertexArrayID = TestHandle(100u);
        cmd.indexCount = 36;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.SortCommands();
    sizet countBeforeBatch = bucket.GetSortedCommands().size();

    bucket.BatchCommands(*m_Allocator);

    // After batching, there should be fewer commands (some merged into instanced)
    // or at least no more
    sizet countAfterBatch = bucket.GetSortedCommands().size();
    EXPECT_LE(countAfterBatch, countBeforeBatch);
    EXPECT_TRUE(bucket.IsBatched());
}

TEST_F(CommandBucketBatchTest, BatchRejectsDifferentRenderStateIndex)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    // Submit two DrawMesh commands with same mesh+material but different render state
    auto cmd1 = MakeSyntheticDrawMeshCommand(1, 1, 0.1f, 1);
    cmd1.vertexArrayID = TestHandle(100u);
    cmd1.renderStateIndex = 0;
    PacketMetadata meta1;
    meta1.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, 10);
    bucket.Submit(cmd1, meta1, m_Allocator.get());

    auto cmd2 = MakeSyntheticDrawMeshCommand(1, 1, 0.2f, 2);
    cmd2.vertexArrayID = TestHandle(100u);
    cmd2.renderStateIndex = 1;
    PacketMetadata meta2;
    meta2.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, 20);
    bucket.Submit(cmd2, meta2, m_Allocator.get());

    bucket.SortCommands();
    sizet countBeforeBatch = bucket.GetSortedCommands().size();
    EXPECT_EQ(countBeforeBatch, 2u);

    bucket.BatchCommands(*m_Allocator);

    // Commands with different render states must NOT merge even if mesh+material match
    sizet countAfterBatch = bucket.GetSortedCommands().size();
    EXPECT_EQ(countAfterBatch, 2u) << "Commands with different renderStateIndex must not batch";
}

TEST_F(CommandBucketBatchTest, BatchAcceptsSameRenderStateIndex)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    // Submit 3 DrawMesh commands with identical mesh, material, AND render state
    for (u32 i = 0; i < 3; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, static_cast<f32>(i) * 0.1f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 5;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.SortCommands();
    EXPECT_EQ(bucket.GetSortedCommands().size(), 3u);

    bucket.BatchCommands(*m_Allocator);

    // Hash-table grouping merges ALL matching commands into a single instanced command
    sizet countAfterBatch = bucket.GetSortedCommands().size();
    EXPECT_EQ(countAfterBatch, 1u) << "All 3 commands with same key should merge into 1 instanced";
}

// =============================================================================
// Mixed Command Types Don't Interfere With Sort
// =============================================================================

TEST_F(CommandBucketTest, MixedCommandTypes)
{
    CommandBucket bucket;

    // Submit a mix of state and draw commands
    auto clear = MakeSyntheticClearCommand();
    auto viewport = MakeSyntheticViewportCommand();
    auto depth = MakeSyntheticDepthTestCommand();
    auto mesh = MakeSyntheticDrawMeshCommand(1, 1, 0.5f);

    bucket.Submit(clear, {}, m_Allocator.get());
    bucket.Submit(viewport, {}, m_Allocator.get());
    bucket.Submit(depth, {}, m_Allocator.get());

    PacketMetadata meshMeta;
    meshMeta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, 100);
    bucket.Submit(mesh, meshMeta, m_Allocator.get());

    EXPECT_EQ(bucket.GetCommandCount(), 4u);

    bucket.SortCommands();
    EXPECT_TRUE(bucket.IsSorted());
    EXPECT_EQ(bucket.GetSortedCommands().size(), 4u);
}

// =============================================================================
// Timing Accessors
// =============================================================================

TEST_F(CommandBucketTest, TimingAccessors)
{
    CommandBucket bucket;

    SubmitNDrawMeshCommands(bucket, 100, true);
    bucket.SortCommands();

    // Sort time should be non-negative (may be 0 for small datasets on fast machines)
    EXPECT_GE(bucket.GetLastSortTimeMs(), 0.0);
}

// =============================================================================
// Config Disabling Sort/Batch
// =============================================================================

TEST_F(CommandBucketTest, DisabledSortingSkipsSort)
{
    CommandBucketConfig config;
    config.EnableSorting = false;
    config.EnableBatching = false;
    CommandBucket bucket(config);

    SubmitNDrawMeshCommands(bucket, 10, true);

    bucket.SortCommands();
    // With sorting disabled, sorted commands may still be populated for execution
    // but the IsSorted flag behavior depends on implementation
    EXPECT_EQ(bucket.GetCommandCount(), 10u);
}

// =============================================================================
// Batching — Material Data Index
// =============================================================================

TEST_F(CommandBucketBatchTest, BatchRejectsDifferentMaterialDataIndex)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    // Submit two commands with same mesh+renderState but different materialDataIndex
    auto cmd1 = MakeSyntheticDrawMeshCommand(1, 1, 0.1f, 1);
    cmd1.vertexArrayID = TestHandle(100u);
    cmd1.renderStateIndex = 0;
    cmd1.materialDataIndex = 0; // material A
    PacketMetadata meta1;
    meta1.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, 10);
    bucket.Submit(cmd1, meta1, m_Allocator.get());

    auto cmd2 = MakeSyntheticDrawMeshCommand(1, 1, 0.2f, 2);
    cmd2.vertexArrayID = TestHandle(100u);
    cmd2.renderStateIndex = 0;
    cmd2.materialDataIndex = 1; // material B
    PacketMetadata meta2;
    meta2.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, 20);
    bucket.Submit(cmd2, meta2, m_Allocator.get());

    bucket.SortCommands();
    EXPECT_EQ(bucket.GetSortedCommands().size(), 2u);

    bucket.BatchCommands(*m_Allocator);

    sizet countAfterBatch = bucket.GetSortedCommands().size();
    EXPECT_EQ(countAfterBatch, 2u) << "Commands with different materialDataIndex must not batch";
}

// =============================================================================
// Batching — Skinned draws (issue #1031)
// =============================================================================
//
// A batched draw uploads ONE bone palette for all its instances, so skinned
// draws may only collapse together when they are in the same pose — current
// AND previous. These tests pin both halves of that, because each has its own
// failure mode and neither is visible in a still frame:
//
//   * batching draws in DIFFERENT poses renders the whole group in the first
//     actor's pose;
//   * batching draws that agree on the current pose but not the previous one
//     gives the whole group one actor's skeletal velocity, which appears as
//     ghosting under TAA and motion blur rather than as a batching bug.

namespace
{
    // Fill a bone palette identified by `poseSeed`. Two calls with the same seed
    // produce byte-identical palettes at DIFFERENT offsets, which is the case
    // skinned auto-batching exists to collapse — and the case an offset-equality
    // check would miss.
    [[nodiscard]] u32 WriteSyntheticPose(FrameDataBuffer& frameBuffer, u32 boneCount, f32 poseSeed)
    {
        std::vector<glm::mat4> palette(boneCount);
        for (u32 bone = 0; bone < boneCount; ++bone)
        {
            palette[bone] = glm::translate(glm::mat4(1.0f),
                                           glm::vec3(poseSeed, static_cast<f32>(bone), 0.0f));
        }

        const u32 offset = frameBuffer.AllocateBoneMatrices(boneCount);
        if (offset != UINT32_MAX)
            frameBuffer.WriteBoneMatrices(offset, palette.data(), boneCount);
        return offset;
    }

    constexpr u32 kTestBoneCount = 8;
} // namespace

TEST_F(CommandBucketBatchTest, SkinnedMeshesSharingAPoseCollapseIntoOneDraw)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    FrameDataBuffer& frameBuffer = FrameDataBufferManager::Get();

    constexpr u32 kCount = 4;
    for (u32 i = 0; i < kCount; ++i)
    {
        // A separate allocation per actor, holding identical bytes — exactly
        // what four characters on the same clip at the same phase produce.
        const u32 boneOffset = WriteSyntheticPose(frameBuffer, kTestBoneCount, 1.0f);
        const u32 prevOffset = WriteSyntheticPose(frameBuffer, kTestBoneCount, 0.5f);
        ASSERT_NE(boneOffset, UINT32_MAX);
        ASSERT_NE(prevOffset, UINT32_MAX);

        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        cmd.gpuSceneDrawLink = kCount - 1u - i;
        cmd.isAnimatedMesh = true;
        cmd.boneBufferOffset = boneOffset;
        cmd.prevBoneBufferOffset = prevOffset;
        cmd.boneCount = kTestBoneCount;
        cmd.transform = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<f32>(i), 0.0f, 0.0f));
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    ASSERT_EQ(bucket.GetSortedCommands().size(), 1u)
        << "Four same-pose skinned draws must collapse into one instanced draw";
    const auto* packet = bucket.GetSortedCommands()[0];
    ASSERT_EQ(packet->GetCommandType(), CommandType::DrawMeshInstanced);

    auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(packet->GetRawCommandData());
    EXPECT_TRUE(icmd->isAnimatedMesh);
    EXPECT_EQ(icmd->instanceCount, kCount);
    EXPECT_EQ(icmd->boneCountPerInstance, kTestBoneCount);

    // Pose sharing must not collapse per-actor transform history.
    const auto* links = frameBuffer.GetGPUSceneLinkPtr(icmd->gpuSceneLinkBufferOffset);
    const auto* ids = frameBuffer.GetEntityIDPtr(icmd->entityIDBufferOffset);
    ASSERT_NE(links, nullptr);
    ASSERT_NE(ids, nullptr);
    for (u32 i = 0; i < kCount; ++i)
        EXPECT_EQ(links[i], kCount - 1u - static_cast<u32>(ids[i]));

    // The previous palette must travel with the current one. Without it the
    // dispatcher aliases prev to current and the batch emits zero skeletal
    // velocity — the ghosting failure this feature has to avoid.
    ASSERT_NE(icmd->prevBoneBufferOffset, UINT32_MAX)
        << "Batched skinned draw dropped its previous-pose palette";

    const glm::mat4* current = frameBuffer.GetBoneMatrixRange(icmd->boneBufferOffset, kTestBoneCount);
    const glm::mat4* previous = frameBuffer.GetBoneMatrixRange(icmd->prevBoneBufferOffset, kTestBoneCount);
    ASSERT_NE(current, nullptr);
    ASSERT_NE(previous, nullptr);
    for (u32 bone = 0; bone < kTestBoneCount; ++bone)
    {
        // Bitwise, not ==: CLAUDE.md forbids == on glm types, and byte identity
        // is the exact question here — it is what the batcher itself decided on.
        EXPECT_TRUE(Math::BitwiseEqual(current[bone],
                                       glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, static_cast<f32>(bone), 0.0f))))
            << "current palette bone " << bone << " is not the pose that was written";
        EXPECT_TRUE(Math::BitwiseEqual(previous[bone],
                                       glm::translate(glm::mat4(1.0f), glm::vec3(0.5f, static_cast<f32>(bone), 0.0f))))
            << "previous palette bone " << bone << " is not the pose that was written";
    }

    const auto stats = bucket.GetStatistics();
    EXPECT_EQ(stats.SkinnedBatchGroups, 1u);
    EXPECT_EQ(stats.SkinnedBatchedCommands, kCount - 1u);
    EXPECT_EQ(stats.SkinnedBatchUnremapped, 0u);
}

TEST_F(CommandBucketBatchTest, SkinnedMeshesInDifferentPosesAreNotBatched)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    FrameDataBuffer& frameBuffer = FrameDataBufferManager::Get();

    constexpr u32 kCount = 4;
    for (u32 i = 0; i < kCount; ++i)
    {
        // A distinct pose each — independently phased actors.
        const u32 boneOffset = WriteSyntheticPose(frameBuffer, kTestBoneCount, static_cast<f32>(i) + 1.0f);
        ASSERT_NE(boneOffset, UINT32_MAX);

        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        cmd.isAnimatedMesh = true;
        cmd.boneBufferOffset = boneOffset;
        cmd.boneCount = kTestBoneCount;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    const auto& sorted = bucket.GetSortedCommands();
    EXPECT_EQ(sorted.size(), kCount) << "Differently posed skinned draws must each keep their own draw";
    for (const auto* packet : sorted)
    {
        EXPECT_NE(packet->GetCommandType(), CommandType::DrawMeshInstanced)
            << "A skinned draw may only batch with one in the identical pose";
    }
    EXPECT_EQ(bucket.GetStatistics().SkinnedBatchedCommands, 0u);
}

TEST_F(CommandBucketBatchTest, SkinnedMeshesSharingCurrentButNotPreviousPoseAreNotBatched)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    FrameDataBuffer& frameBuffer = FrameDataBufferManager::Get();

    // Two actors that have arrived at the same pose from different ones: one
    // mid-motion, one that has just settled. Identical current palettes,
    // different previous palettes. Collapsing them would hand both the first
    // one's skeletal velocity.
    for (u32 i = 0; i < 2; ++i)
    {
        const u32 boneOffset = WriteSyntheticPose(frameBuffer, kTestBoneCount, 1.0f);
        const u32 prevOffset = WriteSyntheticPose(frameBuffer, kTestBoneCount, static_cast<f32>(i) + 10.0f);
        ASSERT_NE(boneOffset, UINT32_MAX);
        ASSERT_NE(prevOffset, UINT32_MAX);

        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        cmd.isAnimatedMesh = true;
        cmd.boneBufferOffset = boneOffset;
        cmd.prevBoneBufferOffset = prevOffset;
        cmd.boneCount = kTestBoneCount;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    const auto& sorted = bucket.GetSortedCommands();
    EXPECT_EQ(sorted.size(), 2u);
    for (const auto* packet : sorted)
    {
        EXPECT_NE(packet->GetCommandType(), CommandType::DrawMeshInstanced)
            << "Same current pose is not enough — the previous pose drives motion vectors";
    }
}

TEST_F(CommandBucketBatchTest, SkinnedMeshWithNoBonesIsLeftAlone)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    // boneCount 0 makes CommandDispatch::UploadBoneMatrices a no-op, so a
    // batched draw would render against whatever palette happened to be bound.
    for (u32 i = 0; i < 3; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        cmd.isAnimatedMesh = true;
        cmd.boneBufferOffset = 0;
        cmd.boneCount = 0;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    const auto& sorted = bucket.GetSortedCommands();
    EXPECT_EQ(sorted.size(), 3u);
    for (const auto* packet : sorted)
        EXPECT_NE(packet->GetCommandType(), CommandType::DrawMeshInstanced);
}

TEST_F(CommandBucketBatchTest, StaticAndSkinnedDrawsNeverShareABatch)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    FrameDataBuffer& frameBuffer = FrameDataBufferManager::Get();

    // Same geometry and material for both kinds. A static draw carries no
    // palette at all, so merging it into a skinned batch would run it through
    // the skinned shader against somebody else's bones.
    for (u32 i = 0; i < 2; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }
    for (u32 i = 0; i < 2; ++i)
    {
        const u32 boneOffset = WriteSyntheticPose(frameBuffer, kTestBoneCount, 3.0f);
        ASSERT_NE(boneOffset, UINT32_MAX);

        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i + 2));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        cmd.isAnimatedMesh = true;
        cmd.boneBufferOffset = boneOffset;
        cmd.boneCount = kTestBoneCount;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, (i + 2) * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    // Two instanced draws: one static pair, one skinned pair — never one of four.
    const auto& sorted = bucket.GetSortedCommands();
    ASSERT_EQ(sorted.size(), 2u);
    u32 animatedBatches = 0;
    for (const auto* packet : sorted)
    {
        ASSERT_EQ(packet->GetCommandType(), CommandType::DrawMeshInstanced);
        auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(packet->GetRawCommandData());
        EXPECT_EQ(icmd->instanceCount, 2u);
        if (icmd->isAnimatedMesh)
            ++animatedBatches;
    }
    EXPECT_EQ(animatedBatches, 1u);
}

// =============================================================================
// Instance Group Tables — Non-Adjacent Commands Are Grouped
// =============================================================================

TEST_F(CommandBucketBatchTest, HashTableGroupsNonAdjacentCommands)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    // Interleave two different mesh groups: A B A B A
    // Old greedy-adjacent merge could NOT group the non-adjacent A's.
    // Hash-table grouping MUST find all 3 A's and both B's.
    for (u32 i = 0; i < 5; ++i)
    {
        bool isGroupA = (i % 2 == 0);
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, static_cast<f32>(i) * 0.1f, static_cast<i32>(i));
        cmd.meshHandle = UUID(isGroupA ? 100 : 200);
        cmd.vertexArrayID = TestHandle(isGroupA ? 10u : 20u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    EXPECT_EQ(bucket.GetSortedCommands().size(), 5u);

    bucket.BatchCommands(*m_Allocator);

    // Group A: 3 instances, Group B: 2 instances → 2 commands total
    EXPECT_EQ(bucket.GetSortedCommands().size(), 2u)
        << "Non-adjacent commands with same key must merge via hash-table grouping";

    // Verify instance counts
    u32 totalInstances = 0;
    for (const auto* packet : bucket.GetSortedCommands())
    {
        ASSERT_TRUE(packet != nullptr);
        EXPECT_EQ(packet->GetCommandType(), CommandType::DrawMeshInstanced);
        auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(packet->GetRawCommandData());
        totalInstances += icmd->instanceCount;
    }
    EXPECT_EQ(totalInstances, 5u) << "Total instance count must equal original command count";
}

// =============================================================================
// Instance Group Tables — Single Commands Stay As DrawMesh
// =============================================================================

TEST_F(CommandBucketBatchTest, SingleCommandGroupsRemainDrawMesh)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    // 3 unique meshes — each appears only once, so no instancing
    for (u32 i = 0; i < 3; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, static_cast<f32>(i) * 0.1f, static_cast<i32>(i));
        cmd.meshHandle = UUID(100 + i); // Different mesh each time
        cmd.vertexArrayID = TestHandle(10u + i);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    EXPECT_EQ(bucket.GetSortedCommands().size(), 3u)
        << "Unique meshes should not be merged";

    for (const auto* packet : bucket.GetSortedCommands())
    {
        EXPECT_EQ(packet->GetCommandType(), CommandType::DrawMesh)
            << "Single-instance groups must remain as DrawMesh";
    }
}

// =============================================================================
// Instance Group Tables — MaxMeshInstances Cap
// =============================================================================

// =============================================================================
// MaxMeshInstances validation (issue #1031 review)
// =============================================================================
//
// The cap has to survive two failure modes that both end in a wrong image
// rather than a crash, and CommandBucket::SetConfig made both reachable at
// runtime rather than only at construction:
//
//   * 0 makes every group collapse to an instanced command of zero instances,
//     and the skinned counter's `totalInstances - 1` underflow a u32;
//   * a value above what CommandDispatch::DrawMeshInstanced can draw collapses
//     source draws the dispatcher then truncates away, so objects go missing
//     from the frame with only a per-draw warning at the far end.

TEST_F(CommandBucketBatchTest, MaxMeshInstancesOfZeroIsRejected)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    config.MaxMeshInstances = 0;
    CommandBucket bucket(config);

    EXPECT_GE(bucket.GetConfig().MaxMeshInstances, 1u)
        << "a cap of 0 must not survive into the bucket";

    for (u32 i = 0; i < 4; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    // Whatever the cap became, no packet may claim fewer than two instances:
    // that is the degenerate command the underflow rode on.
    for (const auto* packet : bucket.GetSortedCommands())
    {
        if (packet->GetCommandType() != CommandType::DrawMeshInstanced)
            continue;
        auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(packet->GetRawCommandData());
        EXPECT_GE(icmd->instanceCount, 2u) << "an instanced command of 0 or 1 instances was emitted";
    }
}

TEST_F(CommandBucketBatchTest, MaxMeshInstancesAboveTheDispatchCapIsClamped)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    config.MaxMeshInstances = CommandBucketConfig::kMaxDispatchableMeshInstances + 1024u;
    CommandBucket bucket(config);

    EXPECT_EQ(bucket.GetConfig().MaxMeshInstances, CommandBucketConfig::kMaxDispatchableMeshInstances)
        << "batching above the dispatch cap collapses draws that then never render";

    // SetConfig is the runtime door onto the same field and must validate too.
    CommandBucketConfig raised = bucket.GetConfig();
    raised.MaxMeshInstances = CommandBucketConfig::kMaxDispatchableMeshInstances * 2u;
    bucket.SetConfig(raised);
    EXPECT_EQ(bucket.GetConfig().MaxMeshInstances, CommandBucketConfig::kMaxDispatchableMeshInstances)
        << "SetConfig let an undispatchable cap through";
}

TEST_F(CommandBucketBatchTest, BatchRespectsMaxMeshInstances)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    config.MaxMeshInstances = 3; // Low cap for testing
    CommandBucket bucket(config);

    // Submit 5 identical commands — only 3 should be merged due to cap
    for (u32 i = 0; i < 5; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, static_cast<f32>(i) * 0.1f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    // 3 merged into 1 instanced + 2 remaining as DrawMesh = 3 commands
    const auto& sorted = bucket.GetSortedCommands();
    EXPECT_EQ(sorted.size(), 3u)
        << "3 merged + 2 unbatched = 3 total commands";

    bool foundInstanced = false;
    for (const auto* packet : sorted)
    {
        if (packet->GetCommandType() == CommandType::DrawMeshInstanced)
        {
            auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(packet->GetRawCommandData());
            EXPECT_EQ(icmd->instanceCount, 3u) << "Instance count must respect MaxMeshInstances";
            foundInstanced = true;
        }
    }
    EXPECT_TRUE(foundInstanced);
}

// =============================================================================
// Instance Group Tables — Transform Data Contiguity
// =============================================================================

TEST_F(CommandBucketBatchTest, BatchedTransformsAreContiguous)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    constexpr u32 kCount = 4;
    glm::mat4 expectedTransforms[kCount];
    for (u32 i = 0; i < kCount; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, static_cast<f32>(i) * 0.1f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        cmd.transform = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<f32>(i), 0.0f, 0.0f));
        expectedTransforms[i] = cmd.transform;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i * 10);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    ASSERT_EQ(bucket.GetSortedCommands().size(), 1u);
    const auto* packet = bucket.GetSortedCommands()[0];
    ASSERT_EQ(packet->GetCommandType(), CommandType::DrawMeshInstanced);

    auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(packet->GetRawCommandData());
    EXPECT_EQ(icmd->instanceCount, kCount);
    EXPECT_EQ(icmd->transformCount, kCount);

    // Verify transforms were written contiguously in FrameDataBuffer
    FrameDataBuffer& fb = FrameDataBufferManager::Get();
    const glm::mat4* storedTransforms = fb.GetTransformPtr(icmd->transformBufferOffset);
    ASSERT_NE(storedTransforms, nullptr);

    for (u32 i = 0; i < kCount; ++i)
    {
        EXPECT_EQ(storedTransforms[i], expectedTransforms[i])
            << "Transform " << i << " must match original";
    }
}

// =============================================================================
// 10k-Instance Stress: GPU Instancing acceptance criterion
// =============================================================================
// Issue #173 acceptance: "10,000+ instances rendered in 1-2 draw calls". The
// default CommandBucketConfig::MaxMeshInstances is 16384 (well below the
// FrameDataBuffer EntityID/Color/Custom capacity of 262144 raised for the
// GPU-cull InstancedMeshComponent path by issue #524 — a different subsystem;
// see CommandBucket.h), so 10k same-mesh draws collapse into a single
// DrawMeshInstanced packet without raising the cap in the test. Dispatcher
// uses a TLS heap scratch buffer, so the 10k * 224 B = 2.24 MB of per-instance
// data lives off-stack.

TEST_F(CommandBucketBatchTest, TenThousandInstancesCollapseToSinglePacket)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    // Uses the default MaxMeshInstances (16384) — no override needed.
    CommandBucket bucket(config);

    constexpr u32 kCount = 10000;
    for (u32 i = 0; i < kCount; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        cmd.transform = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<f32>(i) * 0.01f, 0.0f, 0.0f));
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    EXPECT_EQ(bucket.GetCommandCount(), kCount);

    bucket.BatchCommands(*m_Allocator);

    // Acceptance: 10k identical draws collapse into a single DrawMeshInstanced
    // packet. If this regresses, the auto-batching key matching or the
    // FrameDataBuffer transform allocator has broken.
    ASSERT_EQ(bucket.GetSortedCommands().size(), 1u);
    const auto* packet = bucket.GetSortedCommands()[0];
    ASSERT_EQ(packet->GetCommandType(), CommandType::DrawMeshInstanced);
    auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(packet->GetRawCommandData());
    EXPECT_EQ(icmd->instanceCount, kCount);
    EXPECT_EQ(icmd->transformCount, kCount);
}

// =============================================================================
// Per-Source EntityID + PrevTransform Survive Batch Collapse
// =============================================================================
// Regression: before this test, BatchCommands captured only `transform` per
// instance and dropped each source's `entityID` and `prevTransform`. The
// dispatcher then wrote -1 / aliased prev=current, silently breaking editor
// picking and TAA velocity on every auto-batched draw. The two new
// FrameDataBuffer streams (EntityIDs + the second transform allocation for
// prevs) plug both holes — this test pins the contract end-to-end.

TEST_F(CommandBucketBatchTest, BatchedEntityIDAndPrevTransformSurviveCollapse)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    constexpr u32 kCount = 8;
    i32 expectedEntityIDs[kCount];
    glm::mat4 expectedPrev[kCount];
    for (u32 i = 0; i < kCount; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(100 + i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        cmd.transform = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<f32>(i), 0.0f, 0.0f));
        // Distinct prev-transform per source so aliasing prev=current would be
        // immediately visible.
        cmd.prevTransform = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<f32>(i) - 0.5f, 0.0f, 0.0f));
        expectedEntityIDs[i] = static_cast<i32>(100 + i);
        expectedPrev[i] = cmd.prevTransform;

        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    ASSERT_EQ(bucket.GetSortedCommands().size(), 1u);
    const auto* packet = bucket.GetSortedCommands()[0];
    ASSERT_EQ(packet->GetCommandType(), CommandType::DrawMeshInstanced);
    auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(packet->GetRawCommandData());
    EXPECT_EQ(icmd->instanceCount, kCount);

    // Both auxiliary streams must be allocated.
    ASSERT_NE(icmd->entityIDBufferOffset, UINT32_MAX) << "EntityID stream must be allocated for batched draws";
    ASSERT_NE(icmd->prevTransformBufferOffset, UINT32_MAX) << "PrevTransform stream must be allocated for batched draws";

    FrameDataBuffer& fb = FrameDataBufferManager::Get();
    const i32* storedIDs = fb.GetEntityIDPtr(icmd->entityIDBufferOffset);
    const glm::mat4* storedPrev = fb.GetTransformPtr(icmd->prevTransformBufferOffset);
    ASSERT_NE(storedIDs, nullptr);
    ASSERT_NE(storedPrev, nullptr);

    for (u32 i = 0; i < kCount; ++i)
    {
        EXPECT_EQ(storedIDs[i], expectedEntityIDs[i])
            << "EntityID " << i << " lost across batch collapse";
        EXPECT_EQ(storedPrev[i], expectedPrev[i])
            << "PrevTransform " << i << " lost across batch collapse";
    }
}

// Batch construction must preserve indices even when the link table has
// not resolved. A rejected request and a draw without a request differ.
TEST_F(CommandBucketBatchTest, BatchedGPUSceneLinksRemainPerInstance)
{
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    constexpr u32 kCount = 4;
    for (u32 i = 0; i < kCount; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, static_cast<f32>(i), static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        // Put every other optional stream before the only link. The batch
        // scan must not exit after finding Color, Custom, and Lightmap data;
        // it still needs to discover this later GPU Scene lane.
        if (i == 0)
            cmd.color = glm::vec4(0.5f);
        if (i == 1)
            cmd.custom = 1.0f;
        if (i == 2)
            cmd.lightmapScaleOffset = glm::vec4(0.25f);
        if (i == 3)
            cmd.gpuSceneDrawLink = 1000u; // Deliberately unresolved.
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.SortCommands();
    bucket.BatchCommands(*m_Allocator);

    ASSERT_EQ(bucket.GetSortedCommands().size(), 1u);
    const auto* cmd = bucket.GetSortedCommands()[0]->GetCommandData<DrawMeshInstancedCommand>();
    ASSERT_NE(cmd, nullptr);
    ASSERT_EQ(cmd->instanceCount, kCount);
    ASSERT_NE(cmd->gpuSceneLinkBufferOffset, UINT32_MAX);
    EXPECT_FALSE(cmd->requiresGPUSceneLinks);
    const auto& buffer = FrameDataBufferManager::Get();
    const auto* links = buffer.GetGPUSceneLinkPtr(cmd->gpuSceneLinkBufferOffset);
    const auto* ids = buffer.GetEntityIDPtr(cmd->entityIDBufferOffset);
    ASSERT_NE(links, nullptr);
    ASSERT_NE(ids, nullptr);
    for (u32 i = 0; i < kCount; ++i)
        EXPECT_EQ(links[i], ids[i] == 3 ? 1000u : GPUSceneDrawLinkNone);
}

TEST_F(CommandBucketBatchTest, IdentityColorAndCustomSkipParallelStreamAllocation)
{
    // Most scenes don't set per-entity Color / Custom on DrawMeshCommand, so
    // the batcher must NOT allocate those streams in that case — saving the
    // per-frame FrameDataBuffer pressure that the existing entityID stream
    // already pays.
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    constexpr u32 kCount = 4;
    for (u32 i = 0; i < kCount; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        // Default color (1,1,1,1) and default custom (0.0) on every source.
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    ASSERT_EQ(bucket.GetSortedCommands().size(), 1u);
    auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(
        bucket.GetSortedCommands()[0]->GetRawCommandData());
    EXPECT_EQ(icmd->instanceCount, kCount);
    EXPECT_EQ(icmd->colorBufferOffset, UINT32_MAX)
        << "All-identity colors should skip stream allocation";
    EXPECT_EQ(icmd->customBufferOffset, UINT32_MAX)
        << "All-zero customs should skip stream allocation";
}

TEST_F(CommandBucketBatchTest, SameLODBatchesAndDifferentLODsStaySeparate)
{
    // LOD selection runs before DrawMeshCommand is constructed, so
    // `cmd.meshHandle` already names the LOD-resolved mesh. The auto-batcher
    // groups by meshHandle, so same-LOD instances collapse to one draw and
    // different-LOD instances stay separate (one draw per LOD). This pins the
    // current behaviour — relaxing it to a single multi-LOD draw needs
    // glMultiDrawElementsIndirect and a merged-VAO mesh format (issue #1030).
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    // 6 entities: 4 at LOD-0 (meshHandle 100), 2 at LOD-1 (meshHandle 101).
    constexpr u32 kLOD0Count = 4;
    constexpr u32 kLOD1Count = 2;
    constexpr u32 kLOD0Handle = 100;
    constexpr u32 kLOD1Handle = 101;
    u32 nextEntity = 0;
    for (u32 i = 0; i < kLOD0Count; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(nextEntity));
        cmd.meshHandle = UUID(kLOD0Handle); // LOD-resolved mesh handle differs by LOD level.
        cmd.vertexArrayID = TestHandle(kLOD0Handle);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, kLOD0Handle, 1, nextEntity);
        bucket.Submit(cmd, meta, m_Allocator.get());
        ++nextEntity;
    }
    for (u32 i = 0; i < kLOD1Count; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(nextEntity));
        cmd.meshHandle = UUID(kLOD1Handle);
        cmd.vertexArrayID = TestHandle(kLOD1Handle);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, kLOD1Handle, 1, nextEntity);
        bucket.Submit(cmd, meta, m_Allocator.get());
        ++nextEntity;
    }

    bucket.BatchCommands(*m_Allocator);

    // Expect two DrawMeshInstanced packets — one per LOD — each holding
    // their respective instance counts.
    auto const& sorted = bucket.GetSortedCommands();
    u32 lod0InstanceCount = 0;
    u32 lod1InstanceCount = 0;
    u32 instancedPacketCount = 0;
    for (const auto* pkt : sorted)
    {
        if (!pkt || pkt->GetCommandType() != CommandType::DrawMeshInstanced)
            continue;
        auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(pkt->GetRawCommandData());
        ++instancedPacketCount;
        if (icmd->meshHandle == kLOD0Handle)
            lod0InstanceCount = icmd->instanceCount;
        else if (icmd->meshHandle == kLOD1Handle)
            lod1InstanceCount = icmd->instanceCount;
        else
        {
            // No additional handling required.
        }
    }
    EXPECT_EQ(instancedPacketCount, 2u) << "Two LOD levels should produce two instanced packets";
    EXPECT_EQ(lod0InstanceCount, kLOD0Count);
    EXPECT_EQ(lod1InstanceCount, kLOD1Count);
}

TEST_F(CommandBucketBatchTest, NonDefaultColorAndCustomSurviveCollapse)
{
    // When at least one source sets a non-identity Color or non-zero Custom,
    // the batcher must allocate the parallel stream and preserve every
    // source's value — the dispatcher reads these into InstanceData per slot.
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    constexpr u32 kCount = 4;
    glm::vec4 expectedColors[kCount];
    f32 expectedCustoms[kCount];
    for (u32 i = 0; i < kCount; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i));
        cmd.vertexArrayID = TestHandle(100u);
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        cmd.color = glm::vec4(0.1f * static_cast<f32>(i), 0.5f, 0.25f, 1.0f);
        cmd.custom = static_cast<f32>(i) * 2.5f;
        expectedColors[i] = cmd.color;
        expectedCustoms[i] = cmd.custom;

        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, 1, 1, i);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    ASSERT_EQ(bucket.GetSortedCommands().size(), 1u);
    auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(
        bucket.GetSortedCommands()[0]->GetRawCommandData());
    EXPECT_EQ(icmd->instanceCount, kCount);
    ASSERT_NE(icmd->colorBufferOffset, UINT32_MAX) << "Non-default colors must allocate stream";
    ASSERT_NE(icmd->customBufferOffset, UINT32_MAX) << "Non-default customs must allocate stream";

    FrameDataBuffer& fb = FrameDataBufferManager::Get();
    const glm::vec4* storedColors = fb.GetColorPtr(icmd->colorBufferOffset);
    const f32* storedCustoms = fb.GetCustomPtr(icmd->customBufferOffset);
    ASSERT_NE(storedColors, nullptr);
    ASSERT_NE(storedCustoms, nullptr);

    for (u32 i = 0; i < kCount; ++i)
    {
        EXPECT_EQ(storedColors[i], expectedColors[i])
            << "Color " << i << " lost across batch collapse";
        EXPECT_EQ(storedCustoms[i], expectedCustoms[i])
            << "Custom " << i << " lost across batch collapse";
    }
}

// =============================================================================
// Geometry identity — the auto-batcher must key on what the draw actually
// binds (vertex array + index range), never on the asset handle.
// =============================================================================

TEST_F(CommandBucketBatchTest, HandleZeroMeshesWithDifferentGeometryNeverMerge)
{
    // Regression: runtime-imported meshes (Model's assimp path) are never
    // registered with the AssetManager, so they ALL carry the default asset
    // handle 0. Keying instance groups on the handle merged two DIFFERENT
    // meshes whenever their material data deduplicated to the same index —
    // the batched draw then rendered the FIRST command's geometry at every
    // instance's transform. In VehiclesTest that drew the ship's hull at the
    // three cars' transforms once the camera was far enough away for boats
    // and cars to be in-frustum together (near the quay the boats cull and
    // no cross-model group forms — which disguised this as a LOD bug).
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    // Two "cars" sharing VAO 10 and one "ship" with VAO 20 — all handle 0,
    // all the same material/render state (the shared-palette scenario).
    constexpr auto kCarVAO = TestHandle(10u);
    constexpr auto kShipVAO = TestHandle(20u);
    for (u32 i = 0; i < 3; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i));
        cmd.meshHandle = UUID(0);
        cmd.vertexArrayID = (i < 2) ? kCarVAO : kShipVAO;
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, cmd.vertexArrayID.Index, 1, i);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    // The two same-VAO commands may merge; the different-VAO one must survive
    // as its own draw. Count how many draws bind each VAO, over both command
    // types (merged instanced + untouched single).
    u32 carInstances = 0;
    u32 shipInstances = 0;
    // Counted separately and ONLY from instanced packets: the totals above are
    // also satisfied by two untouched DrawMesh packets, so on their own they
    // pass even when batching does nothing at all. The merge is the behaviour
    // under test, so it needs an assertion no un-merged result can satisfy.
    // BatchCommands merges any group with size > 1 (`indices.size() <= 1`
    // continues), so a car pair merging into exactly one instanced draw is
    // deterministic, not incidental.
    u32 mergedCarDraws = 0;
    for (const auto* pkt : bucket.GetSortedCommands())
    {
        if (!pkt)
            continue;
        if (pkt->GetCommandType() == CommandType::DrawMeshInstanced)
        {
            auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(pkt->GetRawCommandData());
            if (icmd->vertexArrayID == kCarVAO)
            {
                carInstances += icmd->instanceCount;
                if (icmd->instanceCount == 2u)
                    ++mergedCarDraws;
            }
            else if (icmd->vertexArrayID == kShipVAO)
                shipInstances += icmd->instanceCount;
        }
        else if (pkt->GetCommandType() == CommandType::DrawMesh)
        {
            auto const* mcmd = static_cast<const DrawMeshCommand*>(pkt->GetRawCommandData());
            if (mcmd->vertexArrayID == kCarVAO)
                ++carInstances;
            else if (mcmd->vertexArrayID == kShipVAO)
                ++shipInstances;
        }
    }
    EXPECT_EQ(carInstances, 2u) << "both car instances must draw the car VAO";
    EXPECT_EQ(mergedCarDraws, 1u)
        << "the two car commands must MERGE into a single DrawMeshInstancedCommand "
           "with instanceCount == 2 on the car VAO — two untouched DrawMesh packets "
           "would satisfy the instance total above while batching silently did nothing";
    EXPECT_EQ(shipInstances, 1u)
        << "the ship must keep its own geometry — merging it into the car group "
           "(or vice versa) is the cars-render-as-boats bug";
}

TEST_F(CommandBucketBatchTest, SubmeshIndexRangesStaySeparateAndSurviveMerging)
{
    // Two submeshes of one MeshSource share a VAO but draw disjoint index
    // ranges (baseIndex). They must not merge with each other, and a merged
    // group must carry its members' baseIndex into the instanced command —
    // it was previously dropped (left 0), so batched non-zero-base submeshes
    // drew the wrong slice of the index buffer.
    CommandBucketConfig config;
    config.EnableSorting = true;
    config.EnableBatching = true;
    CommandBucket bucket(config);

    constexpr auto kSharedVAO = TestHandle(30u);
    constexpr u32 kBaseA = 0;
    constexpr u32 kBaseB = 72;
    // Two instances of submesh B (merge candidates) + one of submesh A.
    for (u32 i = 0; i < 3; ++i)
    {
        auto cmd = MakeSyntheticDrawMeshCommand(1, 1, 0.0f, static_cast<i32>(i));
        cmd.meshHandle = UUID(0);
        cmd.vertexArrayID = kSharedVAO;
        cmd.indexCount = 36;
        cmd.baseIndex = (i < 2) ? kBaseB : kBaseA;
        cmd.renderStateIndex = 0;
        cmd.materialDataIndex = 0;
        PacketMetadata meta;
        meta.m_SortKey = MakeSyntheticOpaqueKey(0, ViewLayerType::ThreeD, kSharedVAO.Index, 1, i);
        bucket.Submit(cmd, meta, m_Allocator.get());
    }

    bucket.BatchCommands(*m_Allocator);

    u32 baseAInstances = 0;
    u32 baseBInstances = 0;
    // As in the cars/ship test above: the totals alone are satisfied by two
    // untouched DrawMesh packets, which would pass even though nothing merged
    // — and the dropped-baseIndex bug this test exists for can ONLY appear on
    // a merged command. Assert the merge explicitly so the baseIndex carry-over
    // is genuinely exercised.
    u32 mergedBaseBDraws = 0;
    for (const auto* pkt : bucket.GetSortedCommands())
    {
        if (!pkt)
            continue;
        if (pkt->GetCommandType() == CommandType::DrawMeshInstanced)
        {
            auto const* icmd = static_cast<const DrawMeshInstancedCommand*>(pkt->GetRawCommandData());
            if (icmd->baseIndex == kBaseA)
                baseAInstances += icmd->instanceCount;
            else if (icmd->baseIndex == kBaseB)
            {
                baseBInstances += icmd->instanceCount;
                if (icmd->instanceCount == 2u)
                    ++mergedBaseBDraws;
            }
        }
        else if (pkt->GetCommandType() == CommandType::DrawMesh)
        {
            auto const* mcmd = static_cast<const DrawMeshCommand*>(pkt->GetRawCommandData());
            if (mcmd->baseIndex == kBaseA)
                ++baseAInstances;
            else if (mcmd->baseIndex == kBaseB)
                ++baseBInstances;
        }
    }
    EXPECT_EQ(baseAInstances, 1u) << "submesh A must keep its index range";
    EXPECT_EQ(baseBInstances, 2u)
        << "submesh B's instances must draw base 72 — a merged command that "
           "drops baseIndex draws the wrong slice of the shared index buffer";
    EXPECT_EQ(mergedBaseBDraws, 1u)
        << "submesh B's two commands must MERGE into a single DrawMeshInstancedCommand "
           "with instanceCount == 2 and baseIndex == "
        << kBaseB
        << " — without a merged command the baseIndex carry-over this test guards is never executed";
}
