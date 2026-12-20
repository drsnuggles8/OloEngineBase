// OLO_TEST_LAYER: plumbing
//
// #691, the device-gated half: the render graph's execution layer on
// a REAL Vulkan device under the validation layer (debug builds also enable
// synchronization validation — the actual test of the barrier translation).
//
// What runs on-device here:
//   1. TransientPool acquisitions materialize as VMA-backed VulkanTexture2D /
//      VulkanStorageBuffer through the ordinary factories (the pool itself is
//      backend-neutral — the factory arm IS the seam), including LIFO
//      reuse across a simulated frame and Trim-driven deferred reclaim.
//   2. The graph's transition records, resolved to RHI::Barriers and lowered
//      to vkCmdPipelineBarrier2 batches through VulkanRendererAPI, with the
//      layout tracker supplying exact oldLayouts across two simulated frames
//      (frame 2's barriers start from tracked layouts, not UNDEFINED).
//   3. The poison instrument's clears (ClearTextureFloat / ClearBufferFloat).
//   4. CommandBucket packets dispatched through the SAME Molecular-Matters
//      dispatch table against the Vulkan backend (state packets record
//      dynamic state; draw packets hit the loud unimplemented stubs and are
//      COUNTED, never silent).
//
// The gate: VulkanDevice::GetValidationErrorCount() must stay 0 across all
// of it. Most tenants inject a local VulkanRendererAPI. The #807 fence tenant
// deliberately owns a hidden no-API GLFW window and a real VulkanContext so
// production acquire/segment/continuation/present code is exercised, then it
// restores the displaced GL facade for later GPU tests.
//
// SKIP ladder mirrors VulkanBringUpTest: no loader / no instance / no device
// satisfying the ADR 0010 contract -> clean SKIP, headless CI stays green.

#include "OloEngine/Core/Base.h"

#include <gtest/gtest.h>

#if !OLO_WITH_VULKAN

TEST(VulkanRenderGraphExecution, SkipsWhenNotCompiledIn)
{
    GTEST_SKIP() << "Built with OLO_WITH_VULKAN=OFF — the Vulkan backend is not compiled in.";
}

#else

#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/Commands/CommandAllocator.h"
#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Commands/RenderCommand.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/RenderGraph.h"
#include "OloEngine/Renderer/RenderGraphNode.h"
#include "OloEngine/Renderer/RenderGraphPlanExecutor.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/TransientPool.h"
#include "OloEngine/Renderer/RHI/RHIGpuFence.h"
#include "Platform/Vulkan/VulkanCapabilities.h"
#include "Platform/Vulkan/VulkanContext.h"
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanFrameArena.h"
#include "Platform/Vulkan/VulkanGpuFence.h"
#include "Platform/Vulkan/VulkanRendererAPI.h"
#include "Platform/Vulkan/VulkanResourceHeap.h"
#include "Platform/Vulkan/VulkanStorageBuffer.h"
#include "Platform/Vulkan/VulkanTransientResources.h"

#include "RenderingTestUtils.h"
#include "ScopedRendererApi.h"
#include "VulkanTestSupport.h"

#include <volk.h>
#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <limits>
#include <stdexcept>
#include <memory>

namespace
{
    using namespace OloEngine;
    using OloEngine::Tests::ScopedVulkanRenderCommandSelection;

    // RAII flip of the process-wide API selector around the factory calls —
    // Texture2D::Create / StorageBuffer::Create switch on it. Restores the API
    // it found (ScopedRendererApi.h, #1693). Deliberately does NOT touch
    // RenderCommand's process-wide backend (swapping it mid-suite would
    // destroy an initialized GL backend under later GPU tests) — everything
    // here injects a local VulkanRendererAPI instead.
    using OloEngine::Tests::ScopedVulkanApiSelection;

    class ScopedNoApiGlfwWindow
    {
      public:
        ScopedNoApiGlfwWindow()
        {
            if (glfwInit() != GLFW_TRUE || glfwVulkanSupported() != GLFW_TRUE)
                return;
            glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
            glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
            m_Window = glfwCreateWindow(64, 64, "OloEngine Vulkan fence test", nullptr, nullptr);
            glfwDefaultWindowHints();
        }

        ~ScopedNoApiGlfwWindow()
        {
            if (m_Window != nullptr)
                glfwDestroyWindow(m_Window);
        }

        [[nodiscard]] GLFWwindow* Get() const
        {
            return m_Window;
        }

      private:
        GLFWwindow* m_Window = nullptr;
    };

    // Minimal setup-lambda node (the RenderGraphTest.cpp stub pattern —
    // local because that helper is file-local there).
    class VkExecStubPass : public RenderGraphNode
    {
      public:
        using SetupFn = std::function<void(RGBuilder&)>;
        using ExecuteFn = std::function<void()>;

        VkExecStubPass(const std::string& name, SetupFn setup, ExecuteFn execute = {})
            : m_Setup(std::move(setup)), m_Execute(std::move(execute))
        {
            m_Name = name;
        }

        void Init(const FramebufferSpecification& /*spec*/) override {}
        void Setup(RGBuilder& builder, FrameBlackboard& blackboard) override
        {
            RenderGraphNode::Setup(builder, blackboard);
            if (m_Setup)
                m_Setup(builder);
        }
        void Execute(RGCommandContext& /*context*/) override
        {
            if (m_Execute)
                m_Execute();
        }
        [[nodiscard]] Ref<Framebuffer> GetTarget() const override
        {
            return nullptr;
        }

      private:
        SetupFn m_Setup;
        ExecuteFn m_Execute;
    };
} // namespace

class VulkanRenderGraphExecution : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        OLO_VULKAN_DEVICE_OR_SKIP();

        m_Device = std::make_unique<VulkanDevice>();
        try
        {
            // Headless: no surface — the device pick requires graphics only.
            m_Device->Init([](VkInstance)
                           { return VK_NULL_HANDLE; });
        }
        catch (const std::exception& e)
        {
            m_Device.reset();
            GTEST_SKIP() << "Vulkan bring-up refused on a contract-satisfying machine: " << e.what();
        }

        VulkanDevice::ResetValidationErrorCount();

        VkCommandBufferAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.commandPool = m_Device->GetCommandPool();
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        ASSERT_EQ(vkAllocateCommandBuffers(m_Device->GetDevice(), &allocInfo, &m_Cmd), VK_SUCCESS);

        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        ASSERT_EQ(vkCreateFence(m_Device->GetDevice(), &fenceInfo, nullptr, &m_Fence), VK_SUCCESS);
    }

    void TearDown() override
    {
        if (!m_Device)
            return;
        vkDeviceWaitIdle(m_Device->GetDevice());
        // The frame arena and resource heap are leaked process-wide
        // singletons; their buffers belong to THIS test's device and must
        // not survive it.
        VulkanFrameArena::Get().ReleaseBuffers();
        VulkanResourceHeap::Get().Release();
        VulkanDeferredReclaim::Get().FlushAll();
        if (m_Fence != VK_NULL_HANDLE)
            vkDestroyFence(m_Device->GetDevice(), m_Fence, nullptr);
        // Command buffer returns with the pool inside VulkanDevice::Shutdown.
        EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u)
            << "The bar: ZERO validation errors (sync validation included in debug builds)";
        m_Device->Shutdown();
        m_Device.reset();
    }

    // Record `work` into the command buffer through the Vulkan backend,
    // submit, and wait — one simulated frame.
    void SubmitFrame(VulkanRendererAPI& api, const std::function<void()>& work)
    {
        ASSERT_EQ(vkResetCommandBuffer(m_Cmd, 0), VK_SUCCESS);
        VkCommandBufferBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        ASSERT_EQ(vkBeginCommandBuffer(m_Cmd, &beginInfo), VK_SUCCESS);

        auto queryCompletion = api.BeginRecording(m_Cmd);
        work();
        api.EndRecording();

        ASSERT_EQ(vkEndCommandBuffer(m_Cmd), VK_SUCCESS);

        ASSERT_EQ(vkResetFences(m_Device->GetDevice(), 1, &m_Fence), VK_SUCCESS);
        ASSERT_EQ(OloEngine::Tests::SubmitWithStagedFenceOps(m_Device->GetQueue(), m_Cmd, m_Fence), VK_SUCCESS);
        queryCompletion->SubmittedFence = m_Fence;
        ASSERT_EQ(vkWaitForFences(m_Device->GetDevice(), 1, &m_Fence, VK_TRUE, UINT64_MAX), VK_SUCCESS);
        queryCompletion->Completed = true;
        VulkanDeferredReclaim::Get().NotifyFrameCompleted();
    }

    std::unique_ptr<VulkanDevice> m_Device;
    VkCommandBuffer m_Cmd = VK_NULL_HANDLE;
    VkFence m_Fence = VK_NULL_HANDLE;
};

TEST_F(VulkanRenderGraphExecution, TransientPoolMaterializesVmaResourcesAndReusesThem)
{
    ScopedVulkanApiSelection vulkanSelected;

    TransientPool pool;

    TextureSpecification spec;
    spec.Width = 128;
    spec.Height = 128;
    spec.Format = ImageFormat::RGBA16F;

    const auto tex = pool.AcquireTexture(spec);
    ASSERT_TRUE(tex);
    EXPECT_TRUE(tex->GetRHIHandle().IsValid()) << "A Vulkan transient mints an identity like the GL twin";
    EXPECT_EQ(tex->GetRendererID(), 0u) << "No GL name exists under Vulkan — the diagnostics field is 0";

    const auto buffer = pool.AcquireBuffer(4096);
    ASSERT_TRUE(buffer);
    EXPECT_TRUE(buffer->GetRHIHandle().IsValid());

    // LIFO reuse: release-all then re-acquire the same descriptor must hand
    // back the SAME physical object (the pool's aliasing model is
    // backend-neutral — the execution layer must not have disturbed it).
    const auto firstHandle = tex->GetRHIHandle();
    pool.ReleaseAll();
    const auto reacquired = pool.AcquireTexture(spec);
    ASSERT_TRUE(reacquired);
    EXPECT_EQ(reacquired->GetRHIHandle(), firstHandle) << "Same descriptor -> same pooled object (LIFO)";

    // Trim to zero: pooled objects are destroyed -> the VMA backing goes
    // through the deferred-reclaim queue, drained in TearDown after the
    // fence — destroying in-flight memory inline is the hazard the queue
    // exists for.
    pool.ReleaseAll();
    pool.Trim(0);
    pool.Clear();
}

TEST_F(VulkanRenderGraphExecution, GraphTransitionsLowerToValidationCleanBarrierBatches)
{
    ScopedVulkanApiSelection vulkanSelected;

    // Pool-acquired Vulkan resources, imported into the graph BY HANDLE —
    // the identity currency is what makes a Vulkan graph resolvable
    // (native-only imports are GL's migration tail).
    TransientPool pool;
    TextureSpecification colorSpec;
    colorSpec.Width = 64;
    colorSpec.Height = 64;
    colorSpec.Format = ImageFormat::RGBA16F;
    const auto colorTex = pool.AcquireTexture(colorSpec);
    ASSERT_TRUE(colorTex);
    const auto storageBuf = pool.AcquireBuffer(1024);
    ASSERT_TRUE(storageBuf);

    RenderGraph graph;
    graph.SetRuntimeBarrierExecutionEnabled(false); // we drive the barriers ourselves below

    RGResourceDesc texDesc;
    texDesc.Kind = RGResourceHandle::Kind::Texture2D;
    texDesc.Format = RGResourceFormat::RGBA16Float;
    texDesc.Width = 64;
    texDesc.Height = 64;
    [[maybe_unused]] const auto texHandle = graph.ImportTextureHandle("VkColor", colorTex->GetRHIHandle(), texDesc);

    // Producer writes the imported texture as a storage image; a second
    // writer follows (the §1.5 WAW shape); a consumer samples it. The plan
    // therefore carries a RAW *and* a WAW transition to lower.
    const auto colorIdentity = colorTex->GetRHIHandle();
    auto producer = Ref<VkExecStubPass>::Create(
        "VkProducer",
        [&texDesc, colorIdentity](RGBuilder& builder)
        {
            auto tex = builder.ImportTextureHandle("VkColor", colorIdentity, texDesc);
            builder.Write(tex, RGWriteUsage::ShaderImage);
        });
    graph.AddNode(producer);

    auto rewriter = Ref<VkExecStubPass>::Create(
        "VkRewriter",
        [&texDesc, colorIdentity](RGBuilder& builder)
        {
            auto tex = builder.ImportTextureHandle("VkColor", colorIdentity, texDesc);
            builder.Write(tex, RGWriteUsage::ShaderImage);
        });
    graph.AddNode(rewriter);

    auto consumer = Ref<VkExecStubPass>::Create(
        "VkConsumer",
        [&texDesc, colorIdentity](RGBuilder& builder)
        {
            auto tex = builder.ImportTextureHandle("VkColor", colorIdentity, texDesc);
            [[maybe_unused]] const auto sampled = builder.Read(tex, RGReadUsage::ShaderSample);
        });
    graph.AddNode(consumer);

    graph.AddExecutionDependency("VkProducer", "VkRewriter");
    graph.AddExecutionDependency("VkRewriter", "VkConsumer");
    graph.SetFinalPass("VkConsumer");
    graph.BuildFrameGraph();
    graph.Execute();

    // EVERY MemoryBarrier command in the plan gets lowered and executed —
    // the graph plans one batch per consuming pass (the WAW before
    // VkRewriter AND the RAW before VkConsumer), and exercising only the
    // first would leave the second lowering untested on-device.
    const auto plan = graph.GetSubmissionPlan();
    struct BarrierBatch
    {
        MemoryBarrierFlags Flags = MemoryBarrierFlags::None;
        std::vector<RHI::Barrier> Resolved;
    };
    std::vector<BarrierBatch> batches;
    bool sawWaw = false;
    bool sawRaw = false;
    for (const auto& cmd : plan)
    {
        if (cmd.CommandKind != RenderGraph::SubmissionCommand::Kind::MemoryBarrier)
            continue;
        for (const auto& transition : cmd.Transitions)
        {
            sawWaw |= transition.ToAccess == RHI::Access::StorageWrite;
            sawRaw |= transition.ToAccess == RHI::Access::ShaderSampleRead;
        }
        BarrierBatch batch;
        batch.Flags = cmd.Barriers;
        {
            const auto resolvedBarriers = graph.ResolveTransitionsToBarriers(
                std::span<const RenderGraph::ResourceTransition>(cmd.Transitions.GetData(), static_cast<sizet>(cmd.Transitions.Num())));
            batch.Resolved.assign(resolvedBarriers.begin(), resolvedBarriers.end());
        }
        batches.push_back(std::move(batch));
    }
    ASSERT_GE(batches.size(), 2u) << "Expected a WAW batch (before VkRewriter) and a RAW batch (before VkConsumer)";
    EXPECT_TRUE(sawWaw) << "The plan must carry the write->write transition (ADR 0011 §1.5)";
    EXPECT_TRUE(sawRaw) << "The plan must carry the read-after-write transition";
    for (const auto& batch : batches)
        ASSERT_FALSE(batch.Resolved.empty()) << "A handle-imported resource must resolve to RHI::Barriers";

    VulkanRendererAPI api;
    api.Init();

    // Frame 1: first-use transitions (tracker answers UNDEFINED — discard).
    SubmitFrame(api, [&]
                {
                    for (const auto& batch : batches)
                        api.IssueBarrierBatch(batch.Flags, batch.Resolved); });

    // Frame 2: the tracker now knows the layouts — the same batches must
    // transition FROM the tracked layouts, not UNDEFINED, and still validate
    // clean (this is the state machine the phase exists to get right).
    SubmitFrame(api, [&]
                {
                    for (const auto& batch : batches)
                        api.IssueBarrierBatch(batch.Flags, batch.Resolved); });

    // A MIXED batch — one resolvable barrier plus one whose handle cannot
    // resolve — must keep the synchronisation the flags promised for the
    // unresolved remainder (the conservative global fallback) instead of
    // silently ordering only the resolved half. Validation-clean is the
    // observable contract.
    {
        std::vector<RHI::Barrier> mixed = batches.front().Resolved;
        RHI::Barrier unresolvable;
        unresolvable.Resource = RHI::ResourceHandle{}; // null handle — never resolves
        unresolvable.Before = RHI::Access::StorageWrite;
        unresolvable.After = RHI::Access::ShaderSampleRead;
        mixed.push_back(unresolvable);
        SubmitFrame(api, [&]
                    { api.IssueBarrierBatch(MemoryBarrierFlags::ShaderStorage, mixed); });
    }

    EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u);
    pool.ReleaseAll();
    pool.Clear();
}

TEST_F(VulkanRenderGraphExecution, PoisonClearsAndBucketDispatchRunOnVulkan)
{
    ScopedVulkanApiSelection vulkanSelected;

    TransientPool pool;
    TextureSpecification spec;
    spec.Width = 32;
    spec.Height = 32;
    spec.Format = ImageFormat::RGBA8;
    const auto tex = pool.AcquireTexture(spec);
    ASSERT_TRUE(tex);
    const auto buf = pool.AcquireBuffer(256);
    ASSERT_TRUE(buf);

    VulkanRendererAPI api;
    api.Init();

    // The poison instrument's exact backend calls
    // (render-graph-transient-aliasing.md's hunt levers must stay armed on
    // the second backend).
    SubmitFrame(api, [&]
                {
                    api.ClearTextureFloat(tex->GetRHIHandle(), 0, { 1.0f, 0.0f, 1.0f, 1.0f });
                    api.ClearBufferFloat(buf->GetRHIHandle(), 1.0e9f); });

    // The same recorded CommandBucket packets the GL dispatcher executes,
    // against the Vulkan backend, through the SAME Molecular-Matters
    // dispatch table: state packets apply (dynamic state or recorded
    // pipeline-key state), draw packets would hit the LOUD unimplemented stub
    // counter — dispatched, counted, never silent.
    //
    // Initialize is idempotent (re-assigns the same table); Shutdown is
    // deliberately NOT called — the table is process-wide, the renderer's
    // one-time init populates it for the whole suite, and tearing it down
    // here nulls the dispatch resolver under every visual test that runs
    // after this one (found as 51 suite-order-only visual failures).
    CommandDispatch::Initialize();
    {
        auto allocator = std::make_unique<CommandAllocator>();
        CommandBucket bucket;

        const auto viewport = MakeSyntheticViewportCommand(0, 0, 32, 32);
        const auto depthTest = MakeSyntheticDepthTestCommand(true);

        PacketMetadata meta0;
        meta0.m_ExecutionOrder = 0;
        meta0.m_DependsOnPrevious = true;
        PacketMetadata meta1;
        meta1.m_ExecutionOrder = 1;
        meta1.m_DependsOnPrevious = true;
        bucket.Submit(viewport, meta0, allocator.get());
        bucket.Submit(depthTest, meta1, allocator.get());
        bucket.SortCommands();

        const u64 stubsBefore = api.GetUnimplementedStubHitCount();
        SubmitFrame(api, [&]
                    { bucket.Execute(api); });
        EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
            << "Pure state packets must dispatch without touching an unimplemented stub";
        bucket.Reset(*allocator);
    }

    EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u);
    pool.ReleaseAll();
    pool.Clear();
}

// -----------------------------------------------------------------------------
// #691, ADR 0011 §4: the frame arena hands out persistently-mapped,
// device-addressable byte ranges — the memory every root-data struct lives in.
// This is also the test that proves bufferDeviceAddress is genuinely ENABLED
// (vkGetBufferDeviceAddress on a feature-disabled device is a validation
// error, caught by the fixture's zero-errors bar).
// -----------------------------------------------------------------------------
TEST_F(VulkanRenderGraphExecution, FrameArenaAllocatesMappedDeviceAddressableRanges)
{
    ScopedVulkanApiSelection vulkanSelected;

    auto& arena = VulkanFrameArena::Get();
    arena.BeginFrame(0);

    const auto a = arena.Allocate(64);
    ASSERT_TRUE(a.IsValid()) << "A live device must yield a real allocation";
    EXPECT_NE(a.Gpu, 0u);
    EXPECT_EQ(a.Offset % 16, 0u);

    // Writes land in mapped memory without any map/unmap ceremony.
    std::memset(a.Cpu, 0xAB, 64);

    const auto b = arena.Allocate(40, 64);
    ASSERT_TRUE(b.IsValid());
    EXPECT_EQ(b.Offset % 64, 0u);
    EXPECT_GT(b.Offset, a.Offset);
    EXPECT_EQ(b.Gpu - a.Gpu, b.Offset - a.Offset) << "GPU addresses and offsets must move in lockstep";

    // The cursor rewinds per slot, and slots are independent.
    const u64 usedSlot0 = arena.GetCurrentSlotUsedBytes();
    EXPECT_GE(usedSlot0, 104u);
    arena.BeginFrame(1);
    EXPECT_EQ(arena.GetCurrentSlotUsedBytes(), 0u);
    const auto c = arena.Allocate(16);
    ASSERT_TRUE(c.IsValid());
    EXPECT_NE(c.Gpu, a.Gpu) << "Different slots are different buffers";
    arena.BeginFrame(0);
    EXPECT_EQ(arena.GetCurrentSlotUsedBytes(), 0u) << "BeginFrame(slot) resets that slot's cursor";

    // Both an oversized write and an ordinary write past the fixed cursor
    // need addressable storage. Neither may displace a prior claim (#2040).
    const u64 failures = arena.GetOverflowCount();
    const u64 bytes = arena.GetSlotCapacityBytes() + 1;
    const auto large = arena.Allocate(bytes, 256, VulkanFrameArenaConsumer::StorageSnapshot);
    ASSERT_TRUE(large.IsValid());
    EXPECT_EQ(arena.GetCurrentSlotUsedBytes(), 0u);
    EXPECT_EQ(arena.GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::StorageSnapshot), bytes);
    ASSERT_TRUE(arena.Allocate(arena.GetSlotCapacityBytes()).IsValid());
    const auto root = arena.Allocate(256, 256);
    ASSERT_TRUE(root.IsValid());
    VkBuffer buffer = VK_NULL_HANDLE;
    u64 offset = 0;
    ASSERT_TRUE(arena.ResolveAddress(large.Gpu + bytes - 1, buffer, offset));
    EXPECT_NE(buffer, arena.GetSlotBuffer(0));
    EXPECT_EQ(offset, large.Offset + bytes - 1);
    EXPECT_TRUE(arena.ResolveAddress(root.Gpu, buffer, offset));
    EXPECT_NE(buffer, arena.GetSlotBuffer(0));
    EXPECT_EQ(offset, root.Offset);
    EXPECT_EQ(root.Offset % 256u, 0u);
    EXPECT_EQ(arena.GetAllocationCountThisFrame(), 3u);
    EXPECT_EQ(arena.GetOverflowCount(), failures);
    arena.BeginFrame(1);
    EXPECT_TRUE(arena.ResolveAddress(large.Gpu, buffer, offset));
    arena.BeginFrame(0);
    EXPECT_FALSE(arena.ResolveAddress(large.Gpu, buffer, offset));
    EXPECT_FALSE(arena.ResolveAddress(root.Gpu, buffer, offset));

    EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u);
}

TEST_F(VulkanRenderGraphExecution, FrameArenaRejectsImpossibleBufferBeforeRecordingADraw)
{
    ScopedVulkanApiSelection vulkanSelected;
    auto& arena = VulkanFrameArena::Get();
    arena.BeginFrame(0);
    const u64 failures = arena.GetOverflowCount();
    EXPECT_THROW((void)arena.Allocate(std::numeric_limits<u64>::max()), std::runtime_error);
    EXPECT_EQ(arena.GetOverflowCount(), failures + 1);
    EXPECT_EQ(arena.GetAllocationCountThisFrame(), 0u);
    EXPECT_EQ(arena.GetCurrentSlotUsedBytes(), 0u);
    EXPECT_TRUE(arena.Allocate(64).IsValid());
}

// -----------------------------------------------------------------------------
// Headless (no device): NextValue()'s monotonic contract at the edges — it
// anchors above the LIVE counter and saturates at UINT64_MAX instead of
// wrapping to 0 (a wrap would be an invalid timeline signal much later, far
// from the caller). Uses a stub so the counter is controllable.
// -----------------------------------------------------------------------------
TEST(GpuFenceValueDispenser, AnchorsAboveTheCounterAndSaturatesInsteadOfWrapping)
{
    class StubFence final : public RHI::GpuFence
    {
      public:
        explicit StubFence(u64 initial) : RHI::GpuFence(initial) {}
        void QueueSignal(u64 value, RHI::FenceSignalOp) override
        {
            // The backend contract: every signal path reserves its value with
            // the dispenser (VulkanGpuFence does the same) — a staged signal
            // does NOT advance the counter until "submit".
            NoteSignalValue(value);
        }
        void QueueWait(u64, RHI::FenceCompareOp) override {}
        void HostSignal(u64 value, RHI::FenceSignalOp) override
        {
            NoteSignalValue(value);
            m_Counter = value;
        }
        [[nodiscard]] bool HostWait(u64, u64, RHI::FenceCompareOp) override
        {
            return true;
        }
        [[nodiscard]] u64 CompletedValue() const override
        {
            return m_Counter;
        }

        u64 m_Counter = 0;
    };

    StubFence fence(0);
    EXPECT_EQ(fence.NextValue(), 1u);
    EXPECT_EQ(fence.NextValue(), 2u);

    // A hand-signalled jump: the dispenser must climb above the live counter,
    // never below it.
    fence.m_Counter = 100;
    EXPECT_EQ(fence.NextValue(), 101u);

    // A STAGED signal that has not submitted yet is invisible to the live
    // counter but must still reserve its value — dispensing 101..199 here
    // would become an invalid (non-increasing) signal once 200 lands.
    fence.QueueSignal(200, RHI::FenceSignalOp::AtomicMax);
    EXPECT_EQ(fence.CompletedValue(), 100u) << "Staging must not advance the counter";
    EXPECT_EQ(fence.NextValue(), 201u) << "The dispenser must respect the staged reservation";

    // Exhaustion: saturate at UINT64_MAX, never wrap to 0.
    fence.m_Counter = std::numeric_limits<u64>::max() - 1;
    EXPECT_EQ(fence.NextValue(), std::numeric_limits<u64>::max());
    EXPECT_EQ(fence.NextValue(), std::numeric_limits<u64>::max()) << "Repeat calls stay saturated";
    fence.m_Counter = std::numeric_limits<u64>::max();
    EXPECT_EQ(fence.NextValue(), std::numeric_limits<u64>::max()) << "A maxed counter must not wrap";
}

// -----------------------------------------------------------------------------
// #691, ADR 0011 §6: RHI::GpuFence is a timeline semaphore — one
// monotonic counter serving the GPU queue side (staged Signal/Wait drained
// into a submit) and the CPU side (HostSignal / HostWait / CompletedValue).
// -----------------------------------------------------------------------------
TEST_F(VulkanRenderGraphExecution, GpuFenceSignalsAndWaitsAcrossHostAndQueue)
{
    ScopedVulkanApiSelection vulkanSelected;

    Ref<RHI::GpuFence> fence = RHI::GpuFence::Create(/*initialValue=*/0);
    ASSERT_TRUE(fence) << "A live VulkanDevice must yield a real GpuFence";

    // --- CPU side: signal, observe, wait -------------------------------------
    EXPECT_EQ(fence->CompletedValue(), 0u);
    fence->HostSignal(1);
    EXPECT_EQ(fence->CompletedValue(), 1u);
    EXPECT_TRUE(fence->HostWait(1, /*timeoutNanoseconds=*/0))
        << "An already-satisfied wait must return immediately";
    EXPECT_FALSE(fence->HostWait(2, /*timeoutNanoseconds=*/1'000'000))
        << "A wait on an unsignaled value must time out, not succeed";

    // --- GPU side: staged queue ops drain into a submit ----------------------
    // Producer submission signals value 2; the host observes it. This is the
    // §6 shape: Signal attaches to the producing submission, the consumer (here
    // the CPU, standing in for a later submission's QueueWait) observes the
    // counter.
    fence->QueueSignal(2);
    EXPECT_EQ(VulkanGpuFence::GetPendingSubmitOpCount(), 1u);

    // Ordering guards on the staging seam: a second queued signal at or
    // below the staged 2 is rejected at the CALL SITE (staging it would be
    // guaranteed-invalid at submit), and a host signal that would advance
    // the counter past the staged 2 is rejected too (it would invalidate
    // the staged signal when it drains).
    fence->QueueSignal(2);
    EXPECT_EQ(VulkanGpuFence::GetPendingSubmitOpCount(), 1u)
        << "A queued signal at or below an already-staged one must be rejected";
    fence->HostSignal(3);
    EXPECT_EQ(fence->CompletedValue(), 1u)
        << "A host signal leapfrogging a staged queue signal must be rejected";

    std::vector<VkSemaphoreSubmitInfo> waits;
    std::vector<VkSemaphoreSubmitInfo> signals;
    VulkanGpuFence::DrainPendingSubmitOps(waits, signals);
    EXPECT_EQ(VulkanGpuFence::GetPendingSubmitOpCount(), 0u);
    ASSERT_EQ(signals.size(), 1u);
    EXPECT_TRUE(waits.empty());

    ASSERT_EQ(vkResetCommandBuffer(m_Cmd, 0), VK_SUCCESS);
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    ASSERT_EQ(vkBeginCommandBuffer(m_Cmd, &beginInfo), VK_SUCCESS);
    ASSERT_EQ(vkEndCommandBuffer(m_Cmd), VK_SUCCESS);

    VkCommandBufferSubmitInfo cmdInfo{};
    cmdInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cmdInfo.commandBuffer = m_Cmd;
    VkSubmitInfo2 submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &cmdInfo;
    submit.signalSemaphoreInfoCount = static_cast<u32>(signals.size());
    submit.pSignalSemaphoreInfos = signals.data();
    ASSERT_EQ(vkResetFences(m_Device->GetDevice(), 1, &m_Fence), VK_SUCCESS);
    ASSERT_EQ(vkQueueSubmit2(m_Device->GetQueue(), 1, &submit, m_Fence), VK_SUCCESS);

    EXPECT_TRUE(fence->HostWait(2, /*timeoutNanoseconds=*/UINT64_MAX))
        << "The queue-attached signal must satisfy a host wait";
    EXPECT_EQ(fence->CompletedValue(), 2u);

    // --- Consumer submission waits on the counter ----------------------------
    fence->QueueWait(2);
    waits.clear();
    signals.clear();
    VulkanGpuFence::DrainPendingSubmitOps(waits, signals);
    ASSERT_EQ(waits.size(), 1u);
    EXPECT_TRUE(signals.empty());

    ASSERT_EQ(vkWaitForFences(m_Device->GetDevice(), 1, &m_Fence, VK_TRUE, UINT64_MAX), VK_SUCCESS);
    ASSERT_EQ(vkResetCommandBuffer(m_Cmd, 0), VK_SUCCESS);
    ASSERT_EQ(vkBeginCommandBuffer(m_Cmd, &beginInfo), VK_SUCCESS);
    ASSERT_EQ(vkEndCommandBuffer(m_Cmd), VK_SUCCESS);
    submit.waitSemaphoreInfoCount = static_cast<u32>(waits.size());
    submit.pWaitSemaphoreInfos = waits.data();
    submit.signalSemaphoreInfoCount = 0;
    submit.pSignalSemaphoreInfos = nullptr;
    ASSERT_EQ(vkResetFences(m_Device->GetDevice(), 1, &m_Fence), VK_SUCCESS);
    ASSERT_EQ(vkQueueSubmit2(m_Device->GetQueue(), 1, &submit, m_Fence), VK_SUCCESS);
    ASSERT_EQ(vkWaitForFences(m_Device->GetDevice(), 1, &m_Fence, VK_TRUE, UINT64_MAX), VK_SUCCESS);

    // The value dispenser is monotonic AND anchored above the live counter:
    // the counter reached 2 via the signals above, so the next dispensable
    // values are 3, 4 — never a value a signal already used.
    EXPECT_EQ(fence->NextValue(), 3u);
    EXPECT_EQ(fence->NextValue(), 4u);

    // Destruction goes through deferred reclaim — provoke it and drain.
    fence = nullptr;
    VulkanDeferredReclaim::Get().NotifyFrameCompleted();
    VulkanDeferredReclaim::Get().NotifyFrameCompleted();

    EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u);
}

// -----------------------------------------------------------------------------
// #807, ADR 0011 §6: a dependency discovered by the render graph becomes an
// actual producer-signal / consumer-wait pair on a live Vulkan device. The
// producer fills a buffer, the separately submitted consumer copies it, and
// the timeline semaphore is the only cross-submission dependency supplied.
// -----------------------------------------------------------------------------
TEST(VulkanRenderGraphExecutionContext, GraphDependencyFencePairOrdersProductionVulkanContextSubmissions)
{
    OLO_VULKAN_DEVICE_OR_SKIP();

    ScopedNoApiGlfwWindow window;
    if (window.Get() == nullptr)
        GTEST_SKIP() << "GLFW could not create a hidden Vulkan-capable window.";

    const bool originalSequential = Levers::RenderGraphSequential();
    struct SequentialRestore
    {
        bool Value;
        ~SequentialRestore()
        {
            Levers::SetRenderGraphSequential(Value);
        }
    } sequentialRestore{ originalSequential };
    Levers::SetRenderGraphSequential(false);

    ScopedVulkanRenderCommandSelection renderCommandSelection;
    // A temporary context does not own the process-wide renderer tracker. In
    // the full suite, the shared OpenGL renderer can still be alive here.
    u32 trackedSentinel = 0;
    auto& tracker = RendererMemoryTracker::GetInstance();
    struct SentinelCleanup
    {
        void* Address;
        ~SentinelCleanup()
        {
            if (Address)
                RendererMemoryTracker::GetInstance().TrackDeallocation(Address, __FILE__, __LINE__);
        }
    } sentinelCleanup{ &trackedSentinel };
    constexpr std::string_view sentinelOwner = "TemporaryVulkanContextTrackerRegression";
    const auto trackSentinel = [&]()
    {
        const RendererMemoryOwnerScope owner(sentinelOwner, MemoryLifetime::Persistent);
        tracker.TrackAllocation(&trackedSentinel, sizeof(trackedSentinel),
                                RendererMemoryTracker::ResourceType::Other,
                                "SurvivesTemporaryContext", false, __FILE__, __LINE__);
    };
    trackSentinel();
    {
        VulkanContext context(window.Get());
        try
        {
            context.Init();
        }
        catch (const std::exception& e)
        {
            GTEST_SKIP() << "VulkanContext bring-up refused: " << e.what();
        }
        RenderCommand::Init();
        VulkanDevice::ResetValidationErrorCount();

        auto source = StorageBuffer::Create(sizeof(u32), 30u, StorageBufferUsage::DynamicCopy);
        auto destination = StorageBuffer::Create(sizeof(u32), 31u, StorageBufferUsage::DynamicCopy);
        ASSERT_TRUE(source && destination);
        auto* vkSource = static_cast<VulkanStorageBuffer*>(source.Raw());
        auto* vkDestination = static_cast<VulkanStorageBuffer*>(destination.Raw());
        auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());

        constexpr u32 kGraphBufferIdentity = 807u;
        constexpr u32 kPattern = 0x8070A110u;
        const RGResourceDesc graphBufferDesc =
            RGResourceDesc::FromHandleKind(RGResourceHandle::Kind::StorageBuffer, "GraphFenceBuffer");

        RenderGraph graph;
        graph.SetRuntimeBarrierExecutionEnabled(false);
        auto producer = Ref<VkExecStubPass>::Create(
            "FenceProducer",
            [graphBufferDesc](RGBuilder& builder)
            {
                auto buffer = builder.ImportBuffer("GraphFenceBuffer", kGraphBufferIdentity, graphBufferDesc);
                builder.Write(buffer, RGWriteUsage::ShaderStorage);
            },
            [&]()
            {
                vkCmdFillBuffer(api.CurrentCommandBuffer(), vkSource->GetVkBuffer(), vkSource->GetBufferOffset(), sizeof(kPattern), kPattern);
            });
        graph.AddNode(producer);

        auto consumer = Ref<VkExecStubPass>::Create(
            "FenceConsumer",
            [graphBufferDesc](RGBuilder& builder)
            {
                auto buffer = builder.ImportBuffer("GraphFenceBuffer", kGraphBufferIdentity, graphBufferDesc);
                [[maybe_unused]] const auto read = builder.Read(buffer, RGReadUsage::ShaderStorage);
            },
            [&]()
            {
                VkBufferCopy copy{};
                copy.srcOffset = vkSource->GetBufferOffset();
                copy.dstOffset = vkDestination->GetBufferOffset();
                copy.size = sizeof(kPattern);
                vkCmdCopyBuffer(api.CurrentCommandBuffer(), vkSource->GetVkBuffer(),
                                vkDestination->GetVkBuffer(), 1u, &copy);
            });
        consumer->SetPassWorkType(RenderGraphNode::PassWorkType::Compute);
        graph.AddNode(consumer);
        graph.AddExecutionDependency("FenceProducer", "FenceConsumer");
        graph.SetFinalPass("FenceConsumer");
        graph.BuildFrameGraph();

        const auto plan = graph.GetSubmissionPlan();
        const auto signalCommand = std::ranges::find_if(
            plan,
            [](const RenderGraph::SubmissionCommand& command)
            { return command.CommandKind == RenderGraph::SubmissionCommand::Kind::FenceSignal; });
        const auto waitCommand = std::ranges::find_if(
            plan,
            [](const RenderGraph::SubmissionCommand& command)
            { return command.CommandKind == RenderGraph::SubmissionCommand::Kind::FenceWait; });
        ASSERT_NE(signalCommand, plan.end());
        ASSERT_NE(waitCommand, plan.end());
        ASSERT_EQ(signalCommand->FenceEdges.Num(), 1u);
        ASSERT_EQ(waitCommand->FenceEdges.Num(), 1u);
        EXPECT_EQ(signalCommand->FenceEdges[0].Index, waitCommand->FenceEdges[0].Index);

        context.SetFrameRenderCallback(
            [&](const GraphicsContext::FrameRenderTarget&)
            {
                graph.Execute();
                return false; // let VulkanContext own the backbuffer clear/present
            });
        context.SwapBuffers();
        ASSERT_NE(VulkanDevice::Get(), nullptr);
        ASSERT_EQ(vkQueueWaitIdle(VulkanDevice::Get()->GetQueue()), VK_SUCCESS);

        EXPECT_EQ(context.GetRenderGraphFenceSegmentSubmitCountThisFrame(), 2u)
            << "producer and wait-only consumer segments must travel through VulkanContext";
        EXPECT_EQ(context.GetRenderGraphTimelineSignalCountThisFrame(), 1u);
        EXPECT_EQ(context.GetRenderGraphTimelineWaitCountThisFrame(), 1u);
        EXPECT_EQ(VulkanGpuFence::GetPendingSubmitOpCount(), 0u);

        u32 copied = 0u;
        destination->GetData(&copied, sizeof(copied));
        EXPECT_EQ(copied, kPattern);
        context.SetFrameRenderCallback({});
    }

    EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u)
        << "production split submissions and VulkanContext teardown must remain validation-clean";
    const auto surviving = tracker.GetLargestAllocations(sentinelOwner, 1u);
    EXPECT_TRUE(surviving.has_value());
    if (surviving)
    {
        EXPECT_EQ(surviving->Num(), 1);
        if (!surviving->IsEmpty())
            EXPECT_EQ((*surviving)[0].m_Address, &trackedSentinel);
    }
    // Context teardown must not disable subsequent frees.
    tracker.TrackDeallocation(&trackedSentinel, __FILE__, __LINE__);
    sentinelCleanup.Address = nullptr;
    const auto released = tracker.GetLargestAllocations(sentinelOwner, 1u);
    ASSERT_TRUE(released.has_value());
    EXPECT_TRUE(released->IsEmpty());
}

#endif // OLO_WITH_VULKAN
