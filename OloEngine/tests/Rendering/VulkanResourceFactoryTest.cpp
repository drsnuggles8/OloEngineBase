// OLO_TEST_LAYER: plumbing
// =============================================================================
// VulkanResourceFactoryTest — #691.2: the buffer/texture
// factory arms on Vulkan.
//
// Device-gated (VulkanShaderPipelineTest's probe ladder): headless CI and
// machines below the ADR 0010 contract SKIP cleanly. What it pins:
//
//  - The engine factories (UniformBuffer/VertexBuffer/IndexBuffer/
//    VertexArray/Texture2D/StorageBuffer::Create) produce live Vulkan
//    objects under RendererAPI::API::Vulkan with a device up.
//  - VulkanUniformBuffer's arena-versioned address contract: cached within
//    a frame, NEW range after SetData (the GL command-ordering semantics),
//    re-pushed on a new frame.
//  - Texture uploads round-trip bytes through GetData, including the
//    RGB→RGBA widening and the mip blit chain.
//  - VulkanDescriptorSlotCache: same view → same slot; layout is part of
//    the key; destroyed images recycle their slots through the deferred
//    reclaim delay.
//  - StorageBuffer SetData/GetData/ClearData on both usage classes.
//
// Zero validation errors is asserted in TearDown — sync validation included
// (debug builds), per the validation bar.
// =============================================================================

// Initialize the HAL before gtest or Base.h can introduce the Windows Yield /
// MemoryBarrier macros: the PathTracing headers below reach the task system.
#include "OloEnginePCH.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/PathTracing/ReferenceScene.h"
#include "OloEngine/Renderer/PathTracing/ReferenceTextureCapture.h"

#include <gtest/gtest.h>

#if !OLO_WITH_VULKAN

TEST(VulkanResourceFactory, SkipsWhenNotCompiledIn)
{
    GTEST_SKIP() << "Built with OLO_WITH_VULKAN=OFF — the Vulkan backend is not compiled in.";
}

#else

#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/IndexBuffer.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/Texture2DArray.h"
#include "OloEngine/Renderer/Texture3D.h"
#include "OloEngine/Renderer/TextureCubemap.h"
#include "OloEngine/Renderer/TextureCubemapArray.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "Rendering/Texture2DArrayRoundTrip.h"
#include "Platform/Vulkan/VulkanBufferHeap.h"
#include "Platform/Vulkan/VulkanBufferResources.h"
#include "Platform/Vulkan/VulkanCapabilities.h"
#include "Platform/Vulkan/VulkanDescriptorSlotCache.h"
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanFrameArena.h"
#include "Platform/Vulkan/VulkanImageInfoRegistry.h"
#include "Platform/Vulkan/VulkanOneShot.h"
#include "Platform/Vulkan/VulkanResourceHeap.h"
#include "Platform/Vulkan/VulkanTexture.h" // GetHostImageCopyUploadCount (#809)
#include "Platform/Vulkan/VulkanTexture2DArray.h"
#include "Platform/Vulkan/VulkanTexture3D.h"
#include "Platform/Vulkan/VulkanTextureCubemap.h"
#include "Platform/Vulkan/VulkanTransientResources.h"
#include "Platform/Vulkan/VulkanTransientUpload.h"
#include "OloEngine/Renderer/Instancing/InstanceBuffer.h"
#include "OloEngine/Renderer/GPUScene/GPUScene.h"

#include <glad/gl.h>
#include <volk.h>
#include <GLFW/glfw3.h>
#include <spdlog/sinks/callback_sink.h>

// After glad: VulkanTestSupport.h includes GLFW, which must not pull in gl.h first.
#include "ScopedRendererApi.h"
#include "VulkanTestSupport.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace
{
    using namespace OloEngine;

    // Restores the API it found, which is Vulkan in the --olo-rhi=vulkan process
    // (ScopedRendererApi.h, #1693).
    using OloEngine::Tests::ScopedVulkanApiSelection;

    // The shared RGBA16F contract uses the public RenderCommand readback
    // facade, so this one resource-factory tenant swaps that process-global
    // facade for Vulkan too, and puts back the backend it found.
    using ScopedVulkanRenderCommand = OloEngine::Tests::ScopedVulkanRenderCommandSelection;
} // namespace

class VulkanResourceFactory : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        // The shared gate (testing-architecture rule 16): the bare-probe ladder,
        // --olo-gl-backend=none, --olo-require-vulkan, the coverage banner, and a
        // skip in the --olo-rhi=vulkan process, whose windowless context owns the
        // device this fixture would build a second of (#1693).
        OLO_VULKAN_DEVICE_OR_SKIP();

        m_Device = std::make_unique<VulkanDevice>();
        try
        {
            m_Device->Init([](VkInstance)
                           { return VK_NULL_HANDLE; });
        }
        catch (const std::exception& e)
        {
            m_Device.reset();
            GTEST_SKIP() << "Vulkan bring-up refused on a contract-satisfying machine: " << e.what();
        }

        VulkanDevice::ResetValidationErrorCount();
    }

    void TearDown() override
    {
        // Disarm unconditionally, before the early return. The injection
        // counter is a process-global static and every path that consumes it
        // is conditional (GenerateMipmaps early-returns on a depth/BC format,
        // and takes the in-frame branch when a recording API exists), so a
        // test that armed it and did not reach a one-shot would otherwise
        // leave the NEXT test's first submit silently failing.
        VulkanOneShot::SetFailNextSubmitsForTesting(0u);
        FailBufferBackingsForTesting(0u);
        VulkanOneShot::SetFailNextRecordedSubmitsForTesting(0u);
        VulkanOneShot::SetFailNextFenceWaitsForTesting(0u);
        if (!m_Device)
            return;
        vkDeviceWaitIdle(m_Device->GetDevice());
        VulkanFrameArena::Get().ReleaseBuffers();
        VulkanResourceHeap::Get().Release(); // also resets the slot cache
        VulkanDeferredReclaim::Get().FlushAll();
        EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u)
            << "Zero validation errors (sync validation included in debug builds)";
        m_Device->Shutdown();
        m_Device.reset();
    }

    // Advance the deferred-reclaim generation as a frame boundary would.
    static void CompleteFrames(u32 count)
    {
        for (u32 i = 0; i < count; ++i)
            VulkanDeferredReclaim::Get().NotifyFrameCompleted();
    }

    std::unique_ptr<VulkanDevice> m_Device;
};

TEST_F(VulkanResourceFactory, FailedResizeKeepsPreviouslyPublishedStorage)
{
    ScopedVulkanApiSelection vulkanApi;
    auto buffer = StorageBuffer::Create(sizeof(u32), StorageBuffer::kNoBinding);
    ASSERT_TRUE(buffer);
    const auto identity = buffer->GetRHIHandle();
    const auto before = ResolveVulkanBufferView(identity);
    const u32 value = 0x1234abcdu;
    buffer->SetData(&value, sizeof(value));

    // An oversize request needs a fresh backing even if a page has space.
    FailBufferBackingsForTesting(1);
    EXPECT_THROW(buffer->Resize(VulkanBufferRanges::PageBytes), std::runtime_error);
    EXPECT_EQ(buffer->GetSize(), sizeof(value));
    EXPECT_EQ(buffer->GetRHIHandle(), identity);
    EXPECT_EQ(ResolveVulkanBufferView(identity).Address, before.Address);
    u32 actual = 0;
    ASSERT_TRUE(buffer->GetData(&actual, sizeof(actual)));
    EXPECT_EQ(actual, value);
}

TEST_F(VulkanResourceFactory, HeapAllocationFailureRetriesOnlyTheRequestedBytes)
{
    ScopedVulkanApiSelection vulkanApi;
    if (Levers::VulkanDedicatedBuffers())
        GTEST_SKIP() << "Dedicated allocation control arm";

    const auto before = GetVulkanBufferHeapStats();
    FailBufferBackingsForTesting(1);
    auto storage = StorageBuffer::Create(64, StorageBuffer::kNoBinding);
    ASSERT_TRUE(storage);
    const auto fallback = ResolveVulkanBufferView(storage->GetRHIHandle());
    EXPECT_EQ(fallback.Size, 64u);
    EXPECT_NE(fallback.Address, 0u);
    EXPECT_EQ(GetVulkanBufferHeapStats().Dedicated - before.Dedicated, 1u);
    FailBufferBackingsForTesting(2);
    EXPECT_THROW((void)StorageBuffer::Create(64, StorageBuffer::kNoBinding), std::runtime_error);
    EXPECT_EQ(GetVulkanBufferHeapStats().AddressQueries - before.AddressQueries, 1u);
}

TEST_F(VulkanResourceFactory, HeapFamiliesPreserveGeometryAndMappingUsage)
{
    ScopedVulkanApiSelection vulkanApi;
    if (Levers::VulkanDedicatedBuffers())
        GTEST_SKIP() << "Dedicated allocation control arm";

    const auto before = GetVulkanBufferHeapStats();
    const u32 words[] = { 7, 11, 13 };
    auto first = VertexBuffer::Create(words, sizeof(words));
    auto second = VertexBuffer::Create(words, sizeof(words));
    auto index = IndexBuffer::CreateImmutable(words, 3);
    auto otherIndex = IndexBuffer::CreateImmutable(words, 3);
    auto storage = StorageBuffer::Create(sizeof(words), StorageBuffer::kNoBinding);
    auto otherStorage = StorageBuffer::Create(sizeof(words), StorageBuffer::kNoBinding);
    auto gpu = StorageBuffer::Create(sizeof(words), StorageBuffer::kNoBinding, StorageBufferUsage::DynamicCopy);
    ASSERT_TRUE(first && second && index && otherIndex && storage && otherStorage && gpu);
    const auto checkPair = [](const auto& a, const auto& b)
    {
        const auto left = ResolveVulkanBufferView(a->GetRHIHandle());
        const auto right = ResolveVulkanBufferView(b->GetRHIHandle());
        EXPECT_NE(left.Buffer, VK_NULL_HANDLE);
        EXPECT_EQ(left.Buffer, right.Buffer);
        EXPECT_GE(right.Offset, left.Offset + left.Size);
        EXPECT_EQ(right.Address - left.Address, right.Offset - left.Offset);
    };
    checkPair(first, second);
    checkPair(index, otherIndex);
    checkPair(storage, otherStorage);
    const auto after = GetVulkanBufferHeapStats();
    EXPECT_EQ(after.Requests - before.Requests, 7u);
    EXPECT_EQ(after.Pages - before.Pages, 4u);
    EXPECT_EQ(after.AddressQueries - before.AddressQueries, 4u);

    storage->SetData(words, sizeof(words));
    otherStorage->SetData(words, sizeof(words));
    otherStorage->ClearData(sizeof(u32), sizeof(u32));
    u32 actual[3]{};
    ASSERT_TRUE(storage->GetData(actual, sizeof(actual)));
    EXPECT_EQ(std::memcmp(words, actual, sizeof(words)), 0);
    ASSERT_TRUE(otherStorage->GetData(actual, sizeof(actual)));
    EXPECT_EQ(actual[0], words[0]);
    EXPECT_EQ(actual[1], 0u);
    EXPECT_EQ(actual[2], words[2]);
}

TEST_F(VulkanResourceFactory, HeapRangesStayReservedUntilTheFrameFencesComplete)
{
    ScopedVulkanApiSelection vulkanApi;
    if (Levers::VulkanDedicatedBuffers())
        GTEST_SKIP() << "Dedicated allocation control arm";

    constexpr u32 half = VulkanBufferRanges::PageBytes / 2;
    const auto makeBuffer = [](u32 bytes)
    { return StorageBuffer::Create(bytes, StorageBuffer::kNoBinding, StorageBufferUsage::DynamicCopy); };
    const auto before = GetVulkanBufferHeapStats();
    auto left = makeBuffer(half);
    auto right = makeBuffer(half);
    ASSERT_TRUE(left && right);
    const auto a = ResolveVulkanBufferView(left->GetRHIHandle());
    const auto b = ResolveVulkanBufferView(right->GetRHIHandle());
    ASSERT_NE(a.Buffer, VK_NULL_HANDLE);
    ASSERT_EQ(a.Buffer, b.Buffer);
    EXPECT_EQ(b.Offset, half);
    EXPECT_EQ(b.Address, a.Address + half);
    EXPECT_NE(left->GetRHIHandle(), right->GetRHIHandle());
    const auto after = GetVulkanBufferHeapStats();
    EXPECT_EQ(after.Requests - before.Requests, 2u);
    EXPECT_EQ(after.Pages - before.Pages, 1u);
    EXPECT_EQ(after.AddressQueries - before.AddressQueries, 1u);

    constexpr u32 sentinel = 0xcafe1234u;
    left->SetData(&sentinel, sizeof(sentinel), half - sizeof(sentinel));
    right->SetData(&sentinel, sizeof(sentinel), 0);
    right->ClearData();
    u32 value = 0;
    ASSERT_TRUE(left->GetData(&value, sizeof(value), half - sizeof(value)));
    EXPECT_EQ(value, sentinel);
    ASSERT_TRUE(right->GetData(&value, sizeof(value)));
    EXPECT_EQ(value, 0u);

    right = nullptr;
    CompleteFrames(VulkanDeferredReclaim::kFramesInFlight - 1);
    auto blocked = makeBuffer(half);
    ASSERT_TRUE(blocked);
    EXPECT_NE(ResolveVulkanBufferView(blocked->GetRHIHandle()).Buffer, a.Buffer);
    CompleteFrames(1);
    auto reused = makeBuffer(half);
    ASSERT_TRUE(reused);
    EXPECT_EQ(reused->GetDeviceAddress(), b.Address);

    const auto identity = reused->GetRHIHandle();
    reused->Resize(half + 4);
    EXPECT_EQ(reused->GetRHIHandle(), identity);
    const auto dedicated = ResolveVulkanBufferView(identity);
    EXPECT_NE(dedicated.Buffer, a.Buffer);
    EXPECT_EQ(dedicated.Offset, 0u);
    EXPECT_EQ(GetVulkanBufferHeapStats().Dedicated - before.Dedicated, 1u);
}

TEST_F(VulkanResourceFactory, FactoriesProduceLiveVulkanObjects)
{
    ScopedVulkanApiSelection vulkanApi;

    auto ubo = UniformBuffer::Create(64, 7);
    ASSERT_NE(ubo, nullptr);
    EXPECT_EQ(ubo->GetRendererID(), 0u) << "no native GL name exists on this backend";
    EXPECT_TRUE(ubo->GetRHIHandle().IsValid());

    f32 vertices[] = { 0.f, 1.f, 2.f, 3.f, 4.f, 5.f };
    auto vb = VertexBuffer::Create(vertices, sizeof(vertices));
    ASSERT_NE(vb, nullptr);
    EXPECT_TRUE(vb->GetRHIHandle().IsValid());
    EXPECT_NE(vb->GetDeviceAddress(), 0u)
        << "vertex pulling needs a device address";

    u32 indices[] = { 0, 1, 2 };
    auto ib = IndexBuffer::Create(indices, 3);
    ASSERT_NE(ib, nullptr);
    EXPECT_EQ(ib->GetCount(), 3u);
    EXPECT_TRUE(ib->GetRHIHandle().IsValid());
    EXPECT_NE(ib->GetDeviceAddress(), 0u)
        << "GPU-scene indexed geometry needs a device address";
    EXPECT_NE(static_cast<VulkanIndexBuffer*>(ib.Raw())->GetVkBuffer(), VK_NULL_HANDLE);

    auto vao = VertexArray::Create();
    ASSERT_NE(vao, nullptr);
    vao->AddVertexBuffer(vb);
    vao->SetIndexBuffer(ib);
    const auto* vkVao = static_cast<VulkanVertexArray*>(vao.Raw());
    EXPECT_EQ(vkVao->GetPullVertexBuffer(), static_cast<VulkanVertexBuffer*>(vb.Raw()));
    EXPECT_EQ(vkVao->GetVulkanIndexBuffer(), static_cast<VulkanIndexBuffer*>(ib.Raw()));

    // The root-object registry resolves the packet currency (handles) back
    // to the objects the draw path needs.
    const auto* uboEntry = VulkanRootObjectRegistry::Get().Lookup(ubo->GetRHIHandle());
    ASSERT_NE(uboEntry, nullptr);
    EXPECT_EQ(uboEntry->Kind, VulkanRootObjectKind::UniformBuffer);
    EXPECT_EQ(uboEntry->Object, ubo.Raw());

    const auto* vaoEntry = VulkanRootObjectRegistry::Get().Lookup(vkVao->GetRHIHandle());
    ASSERT_NE(vaoEntry, nullptr);
    EXPECT_EQ(vaoEntry->Kind, VulkanRootObjectKind::VertexArray);
}

TEST_F(VulkanResourceFactory, CubemapArrayCopiesEveryFaceAndMipWithoutOverwritingItsNeighbor)
{
    ScopedVulkanRenderCommand renderCommand;
    constexpr u32 resolution = 8u;
    constexpr u32 layers = 2u;
    CubemapSpecification sourceSpec;
    sourceSpec.Width = resolution;
    sourceSpec.Height = resolution;
    sourceSpec.Format = ImageFormat::R32F;
    sourceSpec.GenerateMips = true;
    auto source = TextureCubemap::Create(sourceSpec);
    auto array = TextureCubemapArray::Create({ resolution, layers, ImageFormat::R32F });
    ASSERT_TRUE(source && source->IsLoaded());
    ASSERT_TRUE(array && array->IsLoaded());
    ASSERT_EQ(array->GetMipLevelCount(), 4u);
    ASSERT_EQ(array->GetMipLevelCount(), source->GetMipLevelCount());

    const auto pattern = [](u32 face, u32 mip, u32 texel)
    {
        return static_cast<f32>(1000u * (mip + 1u) + 100u * face + texel);
    };
    for (u32 mip = 0; mip < array->GetMipLevelCount(); ++mip)
    {
        const u32 extent = resolution >> mip;
        const u32 faceTexels = extent * extent;
        std::vector<f32> faceData(faceTexels);
        for (u32 face = 0; face < 6u; ++face)
        {
            for (u32 texel = 0; texel < faceTexels; ++texel)
                faceData[texel] = pattern(face, mip, texel);
            ASSERT_TRUE(source->SetFaceDataMip(face, mip, faceData.data(), faceTexels * sizeof(f32)));
        }
        const std::vector<f32> neighbor(faceTexels * 6u, -5.0f);
        ASSERT_TRUE(array->SetLayerMipData(0u, mip, neighbor.data(), neighbor.size() * sizeof(f32)));
    }

    VulkanOneShot::SetFailNextSubmitsForTesting(1u);
    EXPECT_FALSE(array->CopyLayerFromCubemap(1u, *source));

    // A copy settles the array to its sampled layout. A prior transfer
    // layout on one face therefore exercises the rollback, even when the
    // remaining faces were already in the sampled layout.
    const VkImage image = static_cast<const VulkanTextureCubemapArray*>(array.Raw())->GetVkImage();
    auto& tracker = renderCommand.Get().LayoutTracker();
    const auto sampled = m_Device->GetSampledImageLayout();
    const VkImageSubresourceRange probeFace{ VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 7u, 1u };
    const VkImageSubresourceRange neighborFace{ VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u };
    ASSERT_EQ(tracker.CurrentLayout(image, probeFace), sampled);
    ASSERT_TRUE(VulkanOneShot::Submit("establish mixed cubemap array layout", [&](VkCommandBuffer cmd)
                                      {
                                         VkImageMemoryBarrier2 barrier{};
                                         barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                                         barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                                         barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
                                         barrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
                                         barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
                                         barrier.oldLayout = sampled;
                                         barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                                         barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                                         barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                                         barrier.image = image;
                                         barrier.subresourceRange = probeFace;
                                         VkDependencyInfo dep{};
                                         dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
                                         dep.imageMemoryBarrierCount = 1u;
                                         dep.pImageMemoryBarriers = &barrier;
                                         vkCmdPipelineBarrier2(cmd, &dep);
                                         tracker.SetLayout(image, probeFace, barrier.newLayout); }));
    VulkanOneShot::SetFailNextRecordedSubmitsForTesting(1u);
    EXPECT_FALSE(array->CopyLayerFromCubemap(1u, *source));
    EXPECT_EQ(VulkanOneShot::GetPendingFailNextRecordedSubmitsForTesting(), 0u);
    EXPECT_EQ(tracker.CurrentLayout(image, probeFace), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    EXPECT_EQ(tracker.CurrentExecutedLayout(image, probeFace), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    EXPECT_EQ(tracker.CurrentLayout(image, neighborFace), sampled);
    ASSERT_TRUE(array->CopyLayerFromCubemap(1u, *source));
    EXPECT_FALSE(array->CopyLayerFromCubemap(layers, *source));
    for (u32 mip = 0; mip < array->GetMipLevelCount(); ++mip)
    {
        const u32 extent = resolution >> mip;
        const u32 faceTexels = extent * extent;
        const u32 layerTexels = faceTexels * 6u;
        TArray64<u8> bytes;
        ASSERT_TRUE(array->GetData(bytes, mip));
        ASSERT_EQ(bytes.Num(), static_cast<i64>(layerTexels * layers * sizeof(f32)));
        for (u32 face = 0; face < 6u; ++face)
        {
            for (u32 texel = 0; texel < faceTexels; ++texel)
            {
                SCOPED_TRACE(::testing::Message() << "mip " << mip << ", face " << face << ", texel " << texel);
                const u32 index = face * faceTexels + texel;
                f32 value;
                std::memcpy(&value, bytes.GetData() + index * sizeof(f32), sizeof(value));
                EXPECT_FLOAT_EQ(value, -5.0f);
                std::memcpy(&value, bytes.GetData() + (layerTexels + index) * sizeof(f32), sizeof(value));
                EXPECT_FLOAT_EQ(value, pattern(face, mip, texel));
            }
        }
    }
}

TEST_F(VulkanResourceFactory, CubemapMipGenerationPreservesFacesUploadedInTheRecording)
{
    ScopedVulkanRenderCommand renderCommand;
    CubemapSpecification spec;
    spec.Width = 4u;
    spec.Height = 4u;
    spec.Format = ImageFormat::RGBA32F;
    spec.GenerateMips = true;
    auto cube = TextureCubemap::Create(spec);
    ASSERT_TRUE(cube && cube->IsLoaded());
    ASSERT_EQ(cube->GetMipLevelCount(), 3u);

    bool uploaded = true;
    ASSERT_TRUE(VulkanOneShot::Submit("cubemap mixed-layout regression", [&](VkCommandBuffer cmd)
                                      {
                                         auto& api = renderCommand.Get();
                                         [[maybe_unused]] const auto recording = api.BeginRecording(cmd);
                                         std::array<f32, 4u * 4u * 4u> pixels;
                                         for (u32 face = 0; face < 6u; ++face)
                                         {
                                             pixels.fill(static_cast<f32>(face + 1u));
                                             uploaded &= cube->SetFaceDataMip(face, 0u, pixels.data(), sizeof(pixels));
                                         }
                                         cube->GenerateMipmaps();
                                         api.EndRecording(); }));
    ASSERT_TRUE(uploaded);

    TArray64<u8> smallestMip;
    ASSERT_TRUE(cube->GetData(smallestMip, 2u));
    ASSERT_EQ(smallestMip.Num(), 6u * 4u * sizeof(f32));
    for (u32 face = 0; face < 6u; ++face)
    {
        std::array<f32, 4> texel{};
        std::memcpy(texel.data(), smallestMip.GetData() + face * sizeof(texel), sizeof(texel));
        for (const f32 channel : texel)
            EXPECT_FLOAT_EQ(channel, static_cast<f32>(face + 1u));
    }
}

TEST_F(VulkanResourceFactory, UniformBufferAddressFollowsWritesAndFrames)
{
    ScopedVulkanApiSelection vulkanApi;

    auto& arena = VulkanFrameArena::Get();
    arena.BeginFrame(0);

    auto ubo = UniformBuffer::Create(64, 3);
    ASSERT_NE(ubo, nullptr);
    auto* vkUbo = static_cast<VulkanUniformBuffer*>(ubo.Raw());

    const u32 payloadA[4] = { 1, 2, 3, 4 };
    ubo->SetData(payloadA, sizeof(payloadA));

    const VkDeviceAddress addr1 = vkUbo->GetRootDataAddress();
    ASSERT_NE(addr1, 0u);
    const u64 allocsAfterFirst = arena.GetAllocationCountThisFrame();

    // Unchanged data, same frame: the cached range is reused — no new push.
    const VkDeviceAddress addr1Again = vkUbo->GetRootDataAddress();
    EXPECT_EQ(addr1Again, addr1);
    EXPECT_EQ(arena.GetAllocationCountThisFrame(), allocsAfterFirst);

    // A mid-frame write allocates a NEW range: draws recorded before the
    // write keep addr1's contents — GL's command-ordering semantics.
    const u32 payloadB[4] = { 9, 9, 9, 9 };
    ubo->SetData(payloadB, sizeof(payloadB));
    const VkDeviceAddress addr2 = vkUbo->GetRootDataAddress();
    ASSERT_NE(addr2, 0u);
    EXPECT_NE(addr2, addr1);

    // A new frame re-pushes even without a write (the old slot's ranges are
    // rewound two frames later — the address must never dangle).
    arena.BeginFrame(1);
    const u64 allocsBefore = arena.GetAllocationCountThisFrame();
    const VkDeviceAddress addr3 = vkUbo->GetRootDataAddress();
    ASSERT_NE(addr3, 0u);
    EXPECT_EQ(arena.GetAllocationCountThisFrame(), allocsBefore + 1);
}

TEST_F(VulkanResourceFactory, UniformBufferRejectsWrappedGrowthWithoutChangingItsShadow)
{
    ScopedVulkanApiSelection vulkanApi;
    auto& arena = VulkanFrameArena::Get();
    arena.BeginFrame(0);
    auto ubo = UniformBuffer::Create(16, 3);
    ASSERT_TRUE(ubo);
    const std::array<u32, 4> original{ 1u, 2u, 3u, 4u };
    ubo->SetData(original.data(), sizeof(original));
    const auto before = ubo->GetCachedData();
    ASSERT_EQ(before.size(), sizeof(original));
    const std::vector<u8> saved(before.begin(), before.end());

    // Both entry points used to wrap offset+size to a small allocation and
    // then memcpy near UINT32_MAX, corrupting memory before arena publication.
    const u32 value = 9u;
    constexpr u32 kWrappedOffset = std::numeric_limits<u32>::max() - 1u;
    ubo->SetData(&value, sizeof(value), kWrappedOffset);
    ubo->SetData(UniformData{ .data = &value, .size = sizeof(value), .offset = kWrappedOffset });
    EXPECT_EQ(ubo->GetSize(), sizeof(original));
    const auto after = ubo->GetCachedData();
    EXPECT_EQ(std::vector<u8>(after.begin(), after.end()), saved);
}

TEST_F(VulkanResourceFactory, InstanceBufferRefusesUnrepresentableGrowthAndRange)
{
    ScopedVulkanApiSelection vulkanApi;
    auto buffer = Ref<InstanceBuffer>::Create(std::numeric_limits<u32>::max());
    ASSERT_TRUE(buffer->GetStorage());
    EXPECT_EQ(buffer->GetCapacity(), 1u);
    buffer->EnsureCapacity(std::numeric_limits<u32>::max());
    EXPECT_EQ(buffer->GetCapacity(), 1u);
    const InstanceData one{};
    buffer->UploadRange(std::numeric_limits<u32>::max(), std::span<const InstanceData>(&one, 1));
    EXPECT_EQ(buffer->GetCapacity(), 1u);
    EXPECT_EQ(buffer->GetCount(), 0u);
}

TEST_F(VulkanResourceFactory, GPUScenePublishesDistinctPersistentVersionsAcrossFrames)
{
    ScopedVulkanApiSelection vulkanApi;
    GPUScene scene;
    scene.InitializeGPU(GPUSceneCapacities{ .m_Instances = 1, .m_Geometries = 1 });
    const GPUSceneGeometryKey geometryKey{ .m_VertexBuffer = 10, .m_IndexBuffer = 20 };
    const GPUSceneGeometryInput geometry{
        .m_VertexBuffer = RHI::ResourceHandle{ 10, 1 },
        .m_IndexBuffer = RHI::ResourceHandle{ 20, 1 },
        .m_IndexCount = 3,
        .m_VertexCount = 3,
    };
    const GPUSceneInstanceKey instanceKey{ .m_EntityId = 100, .m_Geometry = geometryKey };
    const auto uploadFrame = [&](f32 x)
    {
        scene.BeginExtraction(1, glm::vec3(0.0f));
        scene.ExtractGeometry(geometryKey, geometry);
        GPUSceneInstanceInput instance;
        instance.m_WorldTransform[3].x = x;
        scene.ExtractInstance(instanceKey, instance);
        (void)scene.EndExtraction();
        scene.Upload();
    };
    const auto captureBuffer = [&]() -> Ref<VulkanStorageBuffer>
    {
        const auto* entry = VulkanRootObjectRegistry::Get().Lookup(scene.GetInstanceBufferHandle());
        if (entry == nullptr || entry->Kind != VulkanRootObjectKind::StorageBuffer)
            return nullptr;
        return Ref<VulkanStorageBuffer>(static_cast<VulkanStorageBuffer*>(entry->Object));
    };

    uploadFrame(0.25f);
    auto firstBuffer = captureBuffer();
    ASSERT_TRUE(firstBuffer);
    const u64 firstAddress = firstBuffer->GetDeviceAddress();
    GPUSceneInstance firstBefore{};
    firstBuffer->GetData(&firstBefore, sizeof(firstBefore));
    EXPECT_FLOAT_EQ(firstBefore.CurrentTransform.Row0.w, 0.25f);

    // The second upload happens before the first version has retired. Both
    // persistent addresses must continue to return their own frame's bytes.
    uploadFrame(0.75f);
    auto secondBuffer = captureBuffer();
    ASSERT_TRUE(secondBuffer);
    EXPECT_NE(secondBuffer->GetDeviceAddress(), firstAddress);
    GPUSceneInstance firstAfter{};
    GPUSceneInstance secondAfter{};
    firstBuffer->GetData(&firstAfter, sizeof(firstAfter));
    secondBuffer->GetData(&secondAfter, sizeof(secondAfter));
    EXPECT_FLOAT_EQ(firstAfter.CurrentTransform.Row0.w, 0.25f);
    EXPECT_FLOAT_EQ(secondAfter.CurrentTransform.Row0.w, 0.75f);

    // A replacement world owns a new physical table. Its first slot can
    // have the same number without validating a handle from the old world.
    const auto oldHandle = scene.FindInstance(instanceKey);
    ASSERT_TRUE(oldHandle.IsValid());
    scene.BeginExtraction(2, {});
    scene.ExtractGeometry(geometryKey, geometry);
    scene.ExtractInstance(instanceKey, {});
    (void)scene.EndExtraction();
    scene.Upload();
    const auto newHandle = scene.FindInstance(instanceKey);
    EXPECT_EQ(newHandle.m_Index, oldHandle.m_Index);
    EXPECT_TRUE(scene.IsInstanceHandleLive(newHandle));
    EXPECT_FALSE(scene.IsInstanceHandleLive(oldHandle));
    auto replacement = captureBuffer();
    ASSERT_TRUE(replacement);
    EXPECT_NE(replacement->GetDeviceAddress(), secondBuffer->GetDeviceAddress());
    ASSERT_TRUE(secondBuffer->GetData(&secondAfter, sizeof(secondAfter)));
    EXPECT_FLOAT_EQ(secondAfter.CurrentTransform.Row0.w, 0.75f);
}

TEST_F(VulkanResourceFactory, GPUSceneRetainsOldVersionUntilDelayedComputeReadCompletes)
{
    if (!m_Device->HasAsyncComputeQueue())
        GTEST_SKIP() << "A separate compute queue is needed to hold the old read while the graphics queue uploads.";

    ScopedVulkanApiSelection vulkanApi;
    GPUScene scene;
    scene.InitializeGPU(GPUSceneCapacities{ .m_Instances = 1, .m_Geometries = 1 });
    const GPUSceneGeometryKey geometryKey{ .m_VertexBuffer = 10, .m_IndexBuffer = 20 };
    const GPUSceneGeometryInput geometry{
        .m_VertexBuffer = RHI::ResourceHandle{ 10, 1 },
        .m_IndexBuffer = RHI::ResourceHandle{ 20, 1 },
        .m_IndexCount = 3,
        .m_VertexCount = 3,
    };
    const GPUSceneInstanceKey instanceKey{ .m_EntityId = 100, .m_Geometry = geometryKey };
    const auto upload = [&](f32 x)
    {
        scene.BeginExtraction(1, glm::vec3(0.0f));
        scene.ExtractGeometry(geometryKey, geometry);
        GPUSceneInstanceInput instance;
        instance.m_WorldTransform[3].x = x;
        scene.ExtractInstance(instanceKey, instance);
        (void)scene.EndExtraction();
        scene.Upload();
    };
    upload(0.25f);
    const auto* oldEntry = VulkanRootObjectRegistry::Get().Lookup(scene.GetInstanceBufferHandle());
    ASSERT_NE(oldEntry, nullptr);
    const auto oldView = ResolveVulkanBufferView(scene.GetInstanceBufferHandle());
    auto readback = StorageBuffer::Create(sizeof(GPUSceneInstance), 0, StorageBufferUsage::DynamicCopy);
    ASSERT_TRUE(readback);
    const auto readbackView = ResolveVulkanBufferView(readback->GetRHIHandle());

    VkCommandPool pool = VK_NULL_HANDLE;
    VkSemaphore gate = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    struct Cleanup
    {
        VkDevice Device;
        VkCommandPool& Pool;
        VkSemaphore& Gate;
        VkFence& Fence;
        bool Submitted = false;
        bool GateReleased = false;
        ~Cleanup()
        {
            if (Submitted)
            {
                if (!GateReleased)
                {
                    VkSemaphoreSignalInfo signal{ VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
                    signal.semaphore = Gate;
                    signal.value = 1;
                    vkSignalSemaphore(Device, &signal);
                }
                vkWaitForFences(Device, 1, &Fence, VK_TRUE, UINT64_MAX);
            }
            if (Fence != VK_NULL_HANDLE)
                vkDestroyFence(Device, Fence, nullptr);
            if (Gate != VK_NULL_HANDLE)
                vkDestroySemaphore(Device, Gate, nullptr);
            if (Pool != VK_NULL_HANDLE)
                vkDestroyCommandPool(Device, Pool, nullptr);
        }
    } cleanup{ m_Device->GetDevice(), pool, gate, fence };

    VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    poolInfo.queueFamilyIndex = m_Device->GetAsyncComputeQueueFamily();
    ASSERT_EQ(vkCreateCommandPool(m_Device->GetDevice(), &poolInfo, nullptr, &pool), VK_SUCCESS);
    VkCommandBufferAllocateInfo alloc{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    alloc.commandPool = pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    ASSERT_EQ(vkAllocateCommandBuffers(m_Device->GetDevice(), &alloc, &cmd), VK_SUCCESS);
    VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    ASSERT_EQ(vkBeginCommandBuffer(cmd, &begin), VK_SUCCESS);
    VkBufferCopy copy{ oldView.Offset, readbackView.Offset, sizeof(GPUSceneInstance) };
    vkCmdCopyBuffer(cmd, oldView.Buffer, readbackView.Buffer, 1, &copy);
    ASSERT_EQ(vkEndCommandBuffer(cmd), VK_SUCCESS);

    VkSemaphoreTypeCreateInfo type{ VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo semInfo{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    semInfo.pNext = &type;
    ASSERT_EQ(vkCreateSemaphore(m_Device->GetDevice(), &semInfo, nullptr, &gate), VK_SUCCESS);
    VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    ASSERT_EQ(vkCreateFence(m_Device->GetDevice(), &fenceInfo, nullptr, &fence), VK_SUCCESS);
    const u64 waitValue = 1;
    VkTimelineSemaphoreSubmitInfo timeline{ VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    timeline.waitSemaphoreValueCount = 1;
    timeline.pWaitSemaphoreValues = &waitValue;
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.pNext = &timeline;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &gate;
    submit.pWaitDstStageMask = &waitStage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    ASSERT_EQ(vkQueueSubmit(m_Device->GetAsyncComputeQueue(), 1, &submit, fence), VK_SUCCESS);
    cleanup.Submitted = true;

    // The compute copy is blocked on an unsignaled timeline value here.
    // Publish the next frame, dropping the scene's last owner of the old
    // allocation before allowing the old read to execute.
    upload(0.75f);
    scene.Shutdown();
    scene.InitializeGPU(GPUSceneCapacities{ .m_Instances = 1, .m_Geometries = 1 });
    upload(1.25f); // retired slot forces growth after the renderer reset
    const auto currentHandle = scene.FindInstance(instanceKey);
    const auto* currentEntry = VulkanRootObjectRegistry::Get().Lookup(scene.GetInstanceBufferHandle());
    if (!currentHandle.IsValid() || currentEntry == nullptr)
        ADD_FAILURE() << "GPUScene reset/growth failed to publish the new instance";
    else
    {
        GPUSceneInstance currentRecord{};
        static_cast<VulkanStorageBuffer*>(currentEntry->Object)
            ->GetData(&currentRecord, sizeof(currentRecord), currentHandle.m_Index * sizeof(currentRecord));
        EXPECT_FLOAT_EQ(currentRecord.CurrentTransform.Row0.w, 1.25f);
    }
    VkSemaphoreSignalInfo signal{ VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
    signal.semaphore = gate;
    signal.value = waitValue;
    ASSERT_EQ(vkSignalSemaphore(m_Device->GetDevice(), &signal), VK_SUCCESS);
    cleanup.GateReleased = true;
    ASSERT_EQ(vkWaitForFences(m_Device->GetDevice(), 1, &fence, VK_TRUE, UINT64_MAX), VK_SUCCESS);
    cleanup.Submitted = false;
    GPUSceneInstance oldRecord{};
    readback->GetData(&oldRecord, sizeof(oldRecord));
    EXPECT_FLOAT_EQ(oldRecord.CurrentTransform.Row0.w, 0.25f);
}

TEST_F(VulkanResourceFactory, FrameArenaAdjacentSlotSurvivesDelayedReadAndFenceGatedWrap)
{
    if (!m_Device->HasAsyncComputeQueue())
        GTEST_SKIP() << "A separate compute queue is needed to delay the first slot's read.";

    ScopedVulkanApiSelection vulkanApi;
    auto& arena = VulkanFrameArena::Get();
    arena.BeginFrame(0);
    const u32 firstValue = 41;
    const auto first = arena.Push(&firstValue, sizeof(firstValue));
    ASSERT_TRUE(first.IsValid());
    // Both kinds of backing must survive an adjacent frame. Delay a read
    // from the far end of an upload larger than the fixed slot (#2040).
    const u64 bytes = arena.GetSlotCapacityBytes() + sizeof(u32);
    const auto large = arena.Allocate(bytes);
    ASSERT_TRUE(large.IsValid());
    ASSERT_NE(large.Buffer, first.Buffer);
    const u32 tail = 58;
    std::memcpy(static_cast<u8*>(large.Cpu) + bytes - sizeof(tail), &tail, sizeof(tail));
    arena.FlushWrite(large, bytes);
    auto readback = StorageBuffer::Create(sizeof(u32) * 2u, 0, StorageBufferUsage::DynamicCopy);
    ASSERT_TRUE(readback);

    VkCommandPool pool = VK_NULL_HANDLE;
    VkSemaphore gate = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    struct Cleanup
    {
        VkDevice Device;
        VkCommandPool& Pool;
        VkSemaphore& Gate;
        VkFence& Fence;
        bool Submitted = false;
        bool GateReleased = false;
        ~Cleanup()
        {
            if (Submitted)
            {
                if (!GateReleased)
                {
                    VkSemaphoreSignalInfo signal{ VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
                    signal.semaphore = Gate;
                    signal.value = 1;
                    vkSignalSemaphore(Device, &signal);
                }
                vkWaitForFences(Device, 1, &Fence, VK_TRUE, UINT64_MAX);
            }
            if (Fence != VK_NULL_HANDLE)
                vkDestroyFence(Device, Fence, nullptr);
            if (Gate != VK_NULL_HANDLE)
                vkDestroySemaphore(Device, Gate, nullptr);
            if (Pool != VK_NULL_HANDLE)
                vkDestroyCommandPool(Device, Pool, nullptr);
        }
    } cleanup{ m_Device->GetDevice(), pool, gate, fence };

    VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    poolInfo.queueFamilyIndex = m_Device->GetAsyncComputeQueueFamily();
    ASSERT_EQ(vkCreateCommandPool(m_Device->GetDevice(), &poolInfo, nullptr, &pool), VK_SUCCESS);
    VkCommandBufferAllocateInfo alloc{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    alloc.commandPool = pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    ASSERT_EQ(vkAllocateCommandBuffers(m_Device->GetDevice(), &alloc, &cmd), VK_SUCCESS);
    VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    ASSERT_EQ(vkBeginCommandBuffer(cmd, &begin), VK_SUCCESS);
    const auto readbackOffset = static_cast<VulkanStorageBuffer*>(readback.Raw())->GetBufferOffset();
    const VkBufferCopy copy{ first.Offset, readbackOffset, sizeof(firstValue) };
    const auto destination = static_cast<VulkanStorageBuffer*>(readback.Raw())->GetVkBuffer();
    vkCmdCopyBuffer(cmd, first.Buffer, destination, 1, &copy);
    const VkBufferCopy copyTail{ large.Offset + bytes - sizeof(tail), readbackOffset + sizeof(firstValue), sizeof(tail) };
    vkCmdCopyBuffer(cmd, large.Buffer, destination, 1, &copyTail);
    ASSERT_EQ(vkEndCommandBuffer(cmd), VK_SUCCESS);

    VkSemaphoreTypeCreateInfo type{ VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo semInfo{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    semInfo.pNext = &type;
    ASSERT_EQ(vkCreateSemaphore(m_Device->GetDevice(), &semInfo, nullptr, &gate), VK_SUCCESS);
    VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    ASSERT_EQ(vkCreateFence(m_Device->GetDevice(), &fenceInfo, nullptr, &fence), VK_SUCCESS);
    const u64 waitValue = 1;
    VkTimelineSemaphoreSubmitInfo timeline{ VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    timeline.waitSemaphoreValueCount = 1;
    timeline.pWaitSemaphoreValues = &waitValue;
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.pNext = &timeline;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &gate;
    submit.pWaitDstStageMask = &waitStage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    ASSERT_EQ(vkQueueSubmit(m_Device->GetAsyncComputeQueue(), 1, &submit, fence), VK_SUCCESS);
    cleanup.Submitted = true;

    // Slot 0 is still in use. An adjacent frame can publish into slot 1
    // without modifying the pending read from slot 0.
    arena.BeginFrame(1);
    const u32 secondValue = 73;
    const auto second = arena.Push(&secondValue, sizeof(secondValue));
    EXPECT_TRUE(second.IsValid());
    const auto next = arena.Allocate(bytes);
    ASSERT_TRUE(next.IsValid());
    EXPECT_NE(next.Buffer, large.Buffer);
    std::memcpy(static_cast<u8*>(next.Cpu) + bytes - sizeof(secondValue), &secondValue, sizeof(secondValue));
    arena.FlushWrite(next, bytes);
    auto currentReadback = StorageBuffer::Create(sizeof(u32), 0, StorageBufferUsage::DynamicCopy);
    ASSERT_TRUE(currentReadback);
    const VkBufferCopy currentCopy{ next.Offset + bytes - sizeof(secondValue), static_cast<VulkanStorageBuffer*>(currentReadback.Raw())->GetBufferOffset(), sizeof(secondValue) };
    ASSERT_TRUE(VulkanOneShot::Submit("read adjacent frame upload", [&](VkCommandBuffer current)
                                      { vkCmdCopyBuffer(current, next.Buffer, static_cast<VulkanStorageBuffer*>(currentReadback.Raw())->GetVkBuffer(),
                                                        1, &currentCopy); }));
    u32 published = 0;
    ASSERT_TRUE(currentReadback->GetData(&published, sizeof(published)));
    ASSERT_EQ(published, secondValue);
    EXPECT_NE(arena.GetSlotBuffer(0), arena.GetSlotBuffer(1));
    VkSemaphoreSignalInfo signal{ VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
    signal.semaphore = gate;
    signal.value = waitValue;
    ASSERT_EQ(vkSignalSemaphore(m_Device->GetDevice(), &signal), VK_SUCCESS);
    cleanup.GateReleased = true;
    ASSERT_EQ(vkWaitForFences(m_Device->GetDevice(), 1, &fence, VK_TRUE, UINT64_MAX), VK_SUCCESS);
    cleanup.Submitted = false;
    std::array<u32, 2> observed{};
    ASSERT_TRUE(readback->GetData(observed.data(), sizeof(observed)));
    EXPECT_EQ(observed[0], firstValue);
    EXPECT_EQ(observed[1], tail);

    // The fence is the caller's permission to wrap the ring back to slot 0.
    arena.BeginFrame(0);
    const u32 wrappedValue = 99;
    const auto wrapped = arena.Push(&wrappedValue, sizeof(wrappedValue));
    ASSERT_TRUE(wrapped.IsValid());
    EXPECT_EQ(wrapped.Offset, first.Offset);
    EXPECT_EQ(*static_cast<const u32*>(wrapped.Cpu), wrappedValue);
}

TEST_F(VulkanResourceFactory, TextureUploadRoundTripsThroughGetData)
{
    ScopedVulkanApiSelection vulkanApi;

    TextureSpecification spec;
    spec.Width = 4;
    spec.Height = 4;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = false;

    auto texture = Texture2D::Create(spec);
    ASSERT_NE(texture, nullptr);

    TArray64<u8> pixels(4 * 4 * 4);
    for (sizet i = 0; i < pixels.Num(); ++i)
        pixels[i] = static_cast<u8>(i * 7 + 3);
    texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));

    TArray64<u8> readback;
    ASSERT_TRUE(texture->GetData(readback, 0));
    ASSERT_EQ(readback.Num(), pixels.Num());
    EXPECT_EQ(std::memcmp(readback.GetData(), pixels.GetData(), pixels.Num()), 0);
}

TEST_F(VulkanResourceFactory, AReadbackWhoseFenceWaitTimesOutStillReturnsTheData)
{
    ScopedVulkanApiSelection vulkanApi;

    // A readback queued behind a frame that runs past the one-shot's 10 s
    // wait: CI's software rasteriser does that with a groom frame (#1556).
    // The drain waits it out, so the copy has finished and the data is good;
    // before the fix the call still failed and the caller zeroed the buffer.
    TextureSpecification spec;
    spec.Width = 4;
    spec.Height = 4;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = false;

    auto texture = Texture2D::Create(spec);
    ASSERT_NE(texture, nullptr);

    TArray64<u8> pixels(4 * 4 * 4);
    for (sizet i = 0; i < pixels.Num(); ++i)
        pixels[i] = static_cast<u8>(i * 11 + 5);
    texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));

    // A timeout the drain then settles is a slow device, not a fault: one
    // warning when the wait runs out, and no error. CI's software
    // rasteriser logged 178 false errors in one run before this (#1905).
    // Only this readback's own one-shot is counted.
    std::mutex logMutex;
    u32 oneShotErrors = 0;
    u32 outlastedWarnings = 0;
    const auto sink = std::make_shared<spdlog::sinks::callback_sink_mt>(
        [&](const spdlog::details::log_msg& msg)
        {
            const std::string_view text(msg.payload.data(), msg.payload.size());
            if (text.find("VulkanOneShot::Submit(VulkanTexture2D::GetData)") == std::string_view::npos)
                return;
            const std::scoped_lock lock(logMutex);
            oneShotErrors += msg.level >= spdlog::level::err ? 1u : 0u;
            outlastedWarnings += msg.level == spdlog::level::warn && text.find("outlasted") != std::string_view::npos ? 1u : 0u;
        });
    Log::Get().AttachSink(sink);
    VulkanOneShot::SetFailNextFenceWaitsForTesting(1u);
    TArray64<u8> readback;
    const bool read = texture->GetData(readback, 0);
    Log::Get().DetachSink(sink);
    EXPECT_EQ(VulkanOneShot::GetPendingFailNextFenceWaitsForTesting(), 0u)
        << "the injected timeout must have been consumed by the readback's one-shot";
    EXPECT_EQ(oneShotErrors, 0u) << "a fence wait the drain settled was logged as an error";
    EXPECT_EQ(outlastedWarnings, 1u) << "a fence wait the drain settled must still be reported, as a warning";
    ASSERT_TRUE(read) << "the drain retired the copy, so the readback completed";
    ASSERT_EQ(readback.Num(), pixels.Num());
    EXPECT_EQ(std::memcmp(readback.GetData(), pixels.GetData(), pixels.Num()), 0);
}

TEST_F(VulkanResourceFactory, Rgba16fTextureArrayLayersRoundTripBitExactlyThroughThePublicFacade)
{
    ScopedVulkanRenderCommand vulkanCommand;
    EXPECT_TRUE(OloEngine::Tests::KnownHalfEncodedTextureArrayLayersRoundTrip());
}

TEST_F(VulkanResourceFactory, RgbUploadWidensToRgbaWithOpaqueAlpha)
{
    ScopedVulkanApiSelection vulkanApi;

    TextureSpecification spec;
    spec.Width = 2;
    spec.Height = 2;
    spec.Format = ImageFormat::RGB8;
    spec.GenerateMips = false;

    auto texture = Texture2D::Create(spec);
    ASSERT_NE(texture, nullptr);

    const u8 rgb[2 * 2 * 3] = { 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120 };
    texture->SetData(const_cast<u8*>(rgb), sizeof(rgb));

    TArray64<u8> readback;
    ASSERT_TRUE(texture->GetData(readback, 0));
    ASSERT_EQ(readback.Num(), sizet{ 2 * 2 * 4 }) << "the VkImage is the widened RGBA form";
    for (u32 pixel = 0; pixel < 4; ++pixel)
    {
        EXPECT_EQ(readback[pixel * 4 + 0], rgb[pixel * 3 + 0]);
        EXPECT_EQ(readback[pixel * 4 + 1], rgb[pixel * 3 + 1]);
        EXPECT_EQ(readback[pixel * 4 + 2], rgb[pixel * 3 + 2]);
        EXPECT_EQ(readback[pixel * 4 + 3], 0xFFu);
    }
}

// The reference path tracer's texture captor read an RGB8 readback at three
// bytes per texel. Vulkan reads RGB8 back widened (the test above), so every
// texel after the first was decoded one channel out of phase: a red texture
// came back red, green, blue, red... This uploads four distinct colours and
// requires the captor to return them in place (found while building
// olo_texture_probe, issue #607).
TEST_F(VulkanResourceFactory, ReferenceTextureCaptorDecodesWidenedRgb8)
{
    ScopedVulkanApiSelection vulkanApi;

    TextureSpecification spec;
    spec.Width = 2;
    spec.Height = 2;
    spec.Format = ImageFormat::RGB8;
    spec.GenerateMips = false;
    auto texture = Texture2D::Create(spec);
    ASSERT_NE(texture, nullptr);
    const u8 rgb[2 * 2 * 3] = { 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0 };
    texture->SetData(const_cast<u8*>(rgb), sizeof(rgb));

    PathTracing::ReferenceTextureCaptor captor;
    const auto captured = captor.Capture(texture);
    ASSERT_NE(captured, nullptr) << "a 4-byte RGB8 readback must be decoded, not refused";
    ASSERT_EQ(captured->Texels.Num(), 4u);
    for (u32 texel = 0; texel < 4; ++texel)
    {
        const glm::vec4& value = captured->Texels[texel];
        EXPECT_NEAR(value.r, rgb[texel * 3 + 0] / 255.0f, 1e-3f) << "texel " << texel;
        EXPECT_NEAR(value.g, rgb[texel * 3 + 1] / 255.0f, 1e-3f) << "texel " << texel;
        EXPECT_NEAR(value.b, rgb[texel * 3 + 2] / 255.0f, 1e-3f) << "texel " << texel;
        EXPECT_FLOAT_EQ(value.a, 1.0f);
    }
}

TEST_F(VulkanResourceFactory, MipChainGeneratesAndReadsBack)
{
    ScopedVulkanApiSelection vulkanApi;

    TextureSpecification spec;
    spec.Width = 8;
    spec.Height = 8;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = true;

    auto texture = Texture2D::Create(spec);
    ASSERT_NE(texture, nullptr);
    EXPECT_EQ(texture->GetMipLevelCount(), 4u);

    // Solid mid-grey: every mip of a constant image is the same constant, so
    // the blit chain's correctness is byte-checkable without filtering math.
    TArray64<u8> pixels(8 * 8 * 4, 0x80);
    texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));

    TArray64<u8> mip2;
    ASSERT_TRUE(texture->GetData(mip2, 2));
    ASSERT_EQ(mip2.Num(), sizet{ 2 * 2 * 4 });
    for (const u8 byte : mip2)
        EXPECT_EQ(byte, 0x80u);
}

// --- #809: the Vulkan 1.4 conveniences ------------------------------------
//
// The two upload tests above are ALREADY the host-image-copy path's functional
// coverage on a machine that has it: UploadPixels prefers vkCopyMemoryToImage
// whenever the device enabled hostImageCopy and the format allows the usage
// bit, so a round-trip that still matches (with the fixture's zero-validation-
// errors assertion) is the route working. What those tests cannot state is the
// GATE — whether the route was taken for the right reason, and whether it
// declines coherently when it is unavailable. That is what these pin.

TEST_F(VulkanResourceFactory, HostImageCopyGateIsSelfConsistent)
{
    // The spec guarantees VK_IMAGE_LAYOUT_GENERAL in BOTH host-copy layout
    // lists. The whole host upload path is built on that guarantee (it is the
    // only layout it copies into without asking first), so a driver or a
    // two-call query bug that loses it must fail here rather than as a VUID
    // buried in an asset load.
    if (!m_Device->IsHostImageCopyEnabled())
    {
        // Not a skip: the DISABLED direction is a real contract too — every
        // per-format and per-layout answer must be a hard no, so no caller can
        // reach vkCopyMemoryToImage through a stale yes.
        EXPECT_FALSE(m_Device->SupportsHostImageCopyForFormat(VK_FORMAT_R8G8B8A8_UNORM));
        EXPECT_FALSE(m_Device->IsHostCopySrcLayoutSupported(VK_IMAGE_LAYOUT_GENERAL));
        EXPECT_FALSE(m_Device->IsHostCopyDstLayoutSupported(VK_IMAGE_LAYOUT_GENERAL));
        GTEST_SUCCEED() << "host image copy unavailable — every upload takes the staging path";
        return;
    }

    EXPECT_TRUE(m_Device->IsHostCopySrcLayoutSupported(VK_IMAGE_LAYOUT_GENERAL))
        << "VK_IMAGE_LAYOUT_GENERAL is spec-guaranteed in pCopySrcLayouts";
    EXPECT_TRUE(m_Device->IsHostCopyDstLayoutSupported(VK_IMAGE_LAYOUT_GENERAL))
        << "VK_IMAGE_LAYOUT_GENERAL is spec-guaranteed in pCopyDstLayouts";
    EXPECT_TRUE(m_Device->IsHostTransitionTargetSupported(VK_IMAGE_LAYOUT_GENERAL));

    // The per-format answer is memoized behind a lock; a second call must
    // agree with the first (a memo that keys on the wrong thing shows up as
    // an answer that changes).
    const bool first = m_Device->SupportsHostImageCopyForFormat(VK_FORMAT_R8G8B8A8_UNORM);
    EXPECT_EQ(m_Device->SupportsHostImageCopyForFormat(VK_FORMAT_R8G8B8A8_UNORM), first);
}

TEST_F(VulkanResourceFactory, HostImageCopyRouteIsActuallyTakenNotJustPermitted)
{
    // The load-bearing test of #809. Every other upload test here passes
    // identically whether the host route ran or silently declined to staging —
    // same pixels, same final layout — so a decline would look exactly like
    // success. The counter is the only outside-visible difference, and this is
    // what would catch the host path being permitted but never entered.
    if (!m_Device->IsHostImageCopyEnabled())
    {
        GTEST_SKIP() << "host image copy unavailable — every upload legitimately takes the staging path";
    }

    ScopedVulkanApiSelection vulkanApi;

    const u64 before = VulkanTexture2D::GetHostImageCopyUploadCount();

    TextureSpecification spec;
    spec.Width = 4;
    spec.Height = 4;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = false;

    auto texture = Texture2D::Create(spec);
    ASSERT_NE(texture, nullptr);

    TArray64<u8> pixels(4 * 4 * 4);
    for (sizet i = 0; i < pixels.Num(); ++i)
        pixels[i] = static_cast<u8>(i * 5 + 1);
    texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));

    EXPECT_GT(VulkanTexture2D::GetHostImageCopyUploadCount(), before)
        << "an un-mipped RGBA8 upload on a host-image-copy device must take the host route "
           "(no staging buffer, no queue submit), not fall back to staging";

    // ...and the pixels must still be right, which is what makes the counter
    // an assertion about a working route rather than about a code path.
    TArray64<u8> readback;
    ASSERT_TRUE(texture->GetData(readback, 0));
    ASSERT_EQ(readback.Num(), pixels.Num());
    EXPECT_EQ(std::memcmp(readback.GetData(), pixels.GetData(), pixels.Num()), 0);

    // ...and a RE-upload of the same texture must NOT take it. A host copy
    // executes on the CPU with no queue ordering and no fence, so an image an
    // already-submitted frame may still be sampling has to keep the command
    // path — which is what confines the route to load time. This is the
    // assertion that would catch the per-frame re-uploaders
    // (VideoTexture::UpdateFrame, OceanFFTField::Upload) being handed a
    // racy upload.
    const u64 afterFirst = VulkanTexture2D::GetHostImageCopyUploadCount();
    for (sizet i = 0; i < pixels.Num(); ++i)
        pixels[i] = static_cast<u8>(255 - pixels[i]);
    texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));

    EXPECT_EQ(VulkanTexture2D::GetHostImageCopyUploadCount(), afterFirst)
        << "a re-upload of a live texture must stay on the staging/command path";

    TArray64<u8> reReadback;
    ASSERT_TRUE(texture->GetData(reReadback, 0));
    ASSERT_EQ(reReadback.Num(), pixels.Num());
    EXPECT_EQ(std::memcmp(reReadback.GetData(), pixels.GetData(), pixels.Num()), 0)
        << "the staging fallback must still land the new pixels";
}

TEST_F(VulkanResourceFactory, HostUploadOfAMippedWidenedTextureRoundTrips)
{
    ScopedVulkanApiSelection vulkanApi;

    // The combination the host route's own arm has to get right: a 3-channel
    // engine format (so the client data is CPU-widened before the host copy
    // sees it) WITH a mip chain (so mip 0 arrives from the host and the blit
    // ladder still runs on the queue, starting from a host-written mip 0 in
    // GENERAL rather than a device-written one in TRANSFER_DST).
    TextureSpecification spec;
    spec.Width = 8;
    spec.Height = 8;
    spec.Format = ImageFormat::RGB8;
    spec.GenerateMips = true;

    const u64 hostUploadsBefore = VulkanTexture2D::GetHostImageCopyUploadCount();

    auto texture = Texture2D::Create(spec);
    ASSERT_NE(texture, nullptr);
    ASSERT_EQ(texture->GetMipLevelCount(), 4u);

    // Constant colour again: every mip of a constant image is that constant,
    // so no filtering math enters the assertion.
    TArray64<u8> rgb(8 * 8 * 3);
    for (sizet pixel = 0; pixel < 8 * 8; ++pixel)
    {
        rgb[pixel * 3 + 0] = 0x20;
        rgb[pixel * 3 + 1] = 0x40;
        rgb[pixel * 3 + 2] = 0x60;
    }
    texture->SetData(rgb.GetData(), static_cast<u32>(rgb.Num()));

    if (m_Device->IsHostImageCopyEnabled())
    {
        EXPECT_GT(VulkanTexture2D::GetHostImageCopyUploadCount(), hostUploadsBefore)
            << "mip 0 must have arrived from the host even though the blit chain still submits";
    }

    TArray64<u8> mip0;
    ASSERT_TRUE(texture->GetData(mip0, 0));
    ASSERT_EQ(mip0.Num(), sizet{ 8 * 8 * 4 });
    for (sizet pixel = 0; pixel < 8 * 8; ++pixel)
    {
        EXPECT_EQ(mip0[pixel * 4 + 0], 0x20u);
        EXPECT_EQ(mip0[pixel * 4 + 1], 0x40u);
        EXPECT_EQ(mip0[pixel * 4 + 2], 0x60u);
        EXPECT_EQ(mip0[pixel * 4 + 3], 0xFFu);
    }

    // GetData barriers from the tracker's EXECUTED layout, falling back to
    // VulkanImageInfo::InitialLayout when the tracker has never seen the image
    // (#803). So a mip that reads back at all is also proof the upload left the
    // image in the backend's steady-state layout AND recorded it — the
    // invariant the host path declines the whole route rather than weaken.
    TArray64<u8> mip2;
    ASSERT_TRUE(texture->GetData(mip2, 2));
    ASSERT_EQ(mip2.Num(), sizet{ 2 * 2 * 4 });
    for (sizet pixel = 0; pixel < 2 * 2; ++pixel)
    {
        EXPECT_EQ(mip2[pixel * 4 + 0], 0x20u);
        EXPECT_EQ(mip2[pixel * 4 + 1], 0x40u);
        EXPECT_EQ(mip2[pixel * 4 + 2], 0x60u);
        EXPECT_EQ(mip2[pixel * 4 + 3], 0xFFu);
    }
}

TEST_F(VulkanResourceFactory, HostUploadedTextureStillAcceptsASubImageUpdate)
{
    ScopedVulkanApiSelection vulkanApi;

    // SubImage deliberately stayed on the staging path (#809 scopes the host
    // route to the full load-time upload). It reads the image's recorded
    // layout back as its barrier's oldLayout, so this is the test that would
    // fail if the host upload ever left the image somewhere else.
    TextureSpecification spec;
    spec.Width = 4;
    spec.Height = 4;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = false;

    auto texture = Texture2D::Create(spec);
    ASSERT_NE(texture, nullptr);

    TArray64<u8> pixels(4 * 4 * 4, 0x11);
    texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));

    const u8 patch[2 * 2 * 4] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xAA, 0xBB, 0xCC, 0xDD,
                                  0xAA, 0xBB, 0xCC, 0xDD, 0xAA, 0xBB, 0xCC, 0xDD };
    texture->SubImage(1u, 1u, 2u, 2u, patch, sizeof(patch));

    TArray64<u8> readback;
    ASSERT_TRUE(texture->GetData(readback, 0));
    ASSERT_EQ(readback.Num(), pixels.Num());
    // The patched 2x2 block, and one untouched texel to prove the update was
    // partial rather than a full overwrite.
    const sizet patchedTexel = (1u * 4u + 1u) * 4u;
    EXPECT_EQ(readback[patchedTexel + 0], 0xAAu);
    EXPECT_EQ(readback[patchedTexel + 3], 0xDDu);
    EXPECT_EQ(readback[0], 0x11u);
}

// ---------------------------------------------------------------------------
// Layout tracking must not advance on a FAILED one-shot submit (#803).
//
// The desync these pin: a failed submit leaves the image in its OLD layout
// while the registry claims the new one, so the NEXT barrier names an
// oldLayout the image never reached. That is invalid usage
// (VUID-VkImageMemoryBarrier2-oldLayout-01197) and the shape behind the
// VUID-09600 family (#800). VulkanOneShot's fault injection is what makes it
// reachable without a broken driver.
// ---------------------------------------------------------------------------

TEST_F(VulkanResourceFactory, ArrayMipGenerationLeavesTheTrackedLayoutAloneWhenTheSubmitFails)
{
    ScopedVulkanApiSelection vulkanApi;

    Texture2DArraySpecification spec;
    spec.Width = 8;
    spec.Height = 8;
    spec.Layers = 2;
    spec.Format = Texture2DArrayFormat::RGBA8;
    spec.GenerateMipmaps = true;

    auto array = Texture2DArray::Create(spec);
    ASSERT_NE(array, nullptr);

    const VkImage image = static_cast<VulkanTexture2DArray*>(array.get())->GetVkImage();
    ASSERT_NE(image, VK_NULL_HANDLE);

    // Freshly created and never uploaded: UNDEFINED is the truth.
    const auto* info = VulkanImageInfoRegistry::Get().Lookup(image);
    ASSERT_NE(info, nullptr);
    ASSERT_EQ(info->InitialLayout, VK_IMAGE_LAYOUT_UNDEFINED);

    VulkanOneShot::SetFailNextSubmitsForTesting(1u);
    array->GenerateMipmaps();
    EXPECT_EQ(VulkanOneShot::GetPendingFailNextSubmitsForTesting(), 0u)
        << "the injected failure must have been consumed by the mip chain's one-shot";

    // THE assertion: nothing executed, so the tracked layout must be unmoved.
    EXPECT_EQ(VulkanImageInfoRegistry::Get().Lookup(image)->InitialLayout, VK_IMAGE_LAYOUT_UNDEFINED)
        << "a failed submit must not advance the tracked layout";

    // The A/B: the SAME call, same starting layout, no injection. It must
    // advance the tracked layout — otherwise the assertion above would also
    // pass on a version that simply never records anything.
    array->GenerateMipmaps();
    EXPECT_EQ(VulkanImageInfoRegistry::Get().Lookup(image)->InitialLayout,
              m_Device->GetSampledImageLayout())
        << "a successful mip chain does advance it";
}

TEST_F(VulkanResourceFactory, TwoDMipRegenerationPublishesTheExecutedLayoutOnQueueAcceptance)
{
    ScopedVulkanRenderCommand vulkanApi;
    TextureSpecification spec;
    spec.Width = spec.Height = 4;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = true;
    auto texture = Texture2D::Create(spec);
    ASSERT_TRUE(texture);
    std::array<u8, 4 * 4 * 4> pixels;
    pixels.fill(0x39u);
    texture->SetData(pixels.data(), static_cast<u32>(pixels.size()));
    auto& tracker = vulkanApi.Get().LayoutTracker();
    const auto image = static_cast<VulkanTexture2D*>(texture.Raw())->GetVkImage();
    const auto* info = VulkanImageInfoRegistry::Get().Lookup(image);
    ASSERT_NE(info, nullptr);
    const auto resting = m_Device->GetSampledImageLayout();
    ASSERT_EQ(info->InitialLayout, resting);
    tracker.RegisterImage(image, texture->GetMipLevelCount(), 1u, info->RegistrationId, resting);

    // Leave level zero in the layout a submitted terrain snapshot copy uses for
    // its source. The next one-shot read will consult CurrentExecutedLayout.
    const VkImageSubresourceRange base{ VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u };
    ASSERT_TRUE(VulkanOneShot::Submit("test: leave mip zero as a transfer source", [&](VkCommandBuffer cmd)
                                      {
                                          VulkanUpload::RecordImageBarrier(cmd, image, resting, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                                           VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                                                                           VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, 0u, 1u);
                                          tracker.SetLayout(image, base, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); }));
    ASSERT_EQ(tracker.CurrentExecutedLayout(image, base), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

    VulkanOneShot::SetFailNextSubmitsForTesting(1u);
    EXPECT_FALSE(texture->RegenerateMips());
    EXPECT_EQ(VulkanOneShot::GetPendingFailNextSubmitsForTesting(), 0u);
    EXPECT_EQ(tracker.CurrentLayout(image, base), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    EXPECT_EQ(tracker.CurrentExecutedLayout(image, base), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

    // Rejected after the callback recorded the chain: a tracker write made
    // while recording, outside Submit's execution scope, would show here.
    VulkanOneShot::SetFailNextRecordedSubmitsForTesting(1u);
    EXPECT_FALSE(texture->RegenerateMips());
    EXPECT_EQ(VulkanOneShot::GetPendingFailNextRecordedSubmitsForTesting(), 0u);
    EXPECT_EQ(tracker.CurrentLayout(image, base), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    EXPECT_EQ(tracker.CurrentExecutedLayout(image, base), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

    EXPECT_TRUE(texture->RegenerateMips());
    const VkImageSubresourceRange whole{ VK_IMAGE_ASPECT_COLOR_BIT, 0u, texture->GetMipLevelCount(), 0u, 1u };
    EXPECT_EQ(tracker.CurrentLayout(image, whole), resting);
    EXPECT_EQ(tracker.CurrentExecutedLayout(image, whole), resting);
    TArray64<u8> readback;
    ASSERT_TRUE(texture->GetData(readback, 0u));
    ASSERT_EQ(readback.Num(), pixels.size());
    EXPECT_TRUE(std::equal(pixels.begin(), pixels.end(), readback.begin()));
}

// A volume's wrap mode is the caller's, on both backends. The Vulkan volume
// registered clamp-to-edge whatever it was asked for, so the cloud raymarch,
// which tiles a 128-texel noise volume over kilometres of sky, read a smeared
// edge texel everywhere past the first tile: a clear sky drew a few smooth
// streaks where OpenGL drew a field of cumulus. BindTexture derives the
// sampler from this registry entry for every bind that states no sampler.
TEST_F(VulkanResourceFactory, AVolumeAskedToRepeatRegistersARepeatingSampler)
{
    ScopedVulkanApiSelection vulkanApi;

    Texture3DSpecification spec;
    spec.Width = 4;
    spec.Height = 4;
    spec.Depth = 4;
    spec.Format = Texture3DFormat::RGBA8;

    spec.Repeat = true;
    auto tiling = Texture3D::Create(spec);
    ASSERT_NE(tiling, nullptr);
    const VkImage tilingImage = static_cast<VulkanTexture3D*>(tiling.get())->GetVkImage();
    ASSERT_NE(tilingImage, VK_NULL_HANDLE);
    const auto* tilingInfo = VulkanImageInfoRegistry::Get().Lookup(tilingImage);
    ASSERT_NE(tilingInfo, nullptr);
    EXPECT_EQ(tilingInfo->ViewType, VK_IMAGE_VIEW_TYPE_3D);
    EXPECT_EQ(tilingInfo->AddressMode, VK_SAMPLER_ADDRESS_MODE_REPEAT)
        << "a volume created with Repeat = true must sample as a tiling volume";

    // The other half: the flag is read, not ignored in the other direction.
    // The froxel, groom and shadow volumes rely on the clamp.
    spec.Repeat = false;
    auto clamped = Texture3D::Create(spec);
    ASSERT_NE(clamped, nullptr);
    const VkImage clampedImage = static_cast<VulkanTexture3D*>(clamped.get())->GetVkImage();
    ASSERT_NE(clampedImage, VK_NULL_HANDLE);
    const auto* clampedInfo = VulkanImageInfoRegistry::Get().Lookup(clampedImage);
    ASSERT_NE(clampedInfo, nullptr);
    EXPECT_EQ(clampedInfo->AddressMode, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE)
        << "a volume created with Repeat = false must clamp";

    EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u);
}

TEST_F(VulkanResourceFactory, CubemapMipGenerationLeavesTheTrackedLayoutAloneWhenTheSubmitFails)
{
    ScopedVulkanApiSelection vulkanApi;

    CubemapSpecification spec;
    spec.Width = 8;
    spec.Height = 8;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = true;

    auto cubemap = TextureCubemap::Create(spec);
    ASSERT_NE(cubemap, nullptr);

    const VkImage image = static_cast<VulkanTextureCubemap*>(cubemap.get())->GetVkImage();
    ASSERT_NE(image, VK_NULL_HANDLE);

    const auto* info = VulkanImageInfoRegistry::Get().Lookup(image);
    ASSERT_NE(info, nullptr);
    ASSERT_EQ(info->InitialLayout, VK_IMAGE_LAYOUT_UNDEFINED);

    VulkanOneShot::SetFailNextSubmitsForTesting(1u);
    cubemap->GenerateMipmaps();
    EXPECT_EQ(VulkanOneShot::GetPendingFailNextSubmitsForTesting(), 0u);
    EXPECT_EQ(VulkanImageInfoRegistry::Get().Lookup(image)->InitialLayout, VK_IMAGE_LAYOUT_UNDEFINED)
        << "a failed submit must not advance the tracked layout";

    // The other half of the A/B — without it this test stays green on an
    // implementation that simply never records the layout at all.
    cubemap->GenerateMipmaps();
    EXPECT_EQ(VulkanImageInfoRegistry::Get().Lookup(image)->InitialLayout,
              m_Device->GetSampledImageLayout())
        << "a successful mip chain does advance it";
}

TEST_F(VulkanResourceFactory, ArrayMipGenerationStillRecordsTheLayoutWhenOnlyTheFenceWaitFails)
{
    ScopedVulkanApiSelection vulkanApi;

    // The other side of the same coin. A fence-wait timeout means the queue
    // ACCEPTED the chain, so it will execute and the image WILL reach
    // SHADER_READ_ONLY — keeping the old layout there is the same stale-record
    // desync, just reached from the opposite direction. Gating on the bool
    // instead of VulkanOneShot::Outcome is what gets this wrong.
    Texture2DArraySpecification spec;
    spec.Width = 8;
    spec.Height = 8;
    spec.Layers = 2;
    spec.Format = Texture2DArrayFormat::RGBA8;
    spec.GenerateMipmaps = true;

    auto array = Texture2DArray::Create(spec);
    ASSERT_NE(array, nullptr);

    const VkImage image = static_cast<VulkanTexture2DArray*>(array.get())->GetVkImage();
    ASSERT_NE(image, VK_NULL_HANDLE);
    ASSERT_EQ(VulkanImageInfoRegistry::Get().Lookup(image)->InitialLayout, VK_IMAGE_LAYOUT_UNDEFINED);

    VulkanOneShot::SetFailNextFenceWaitsForTesting(1u);
    array->GenerateMipmaps();
    EXPECT_EQ(VulkanOneShot::GetPendingFailNextFenceWaitsForTesting(), 0u)
        << "the injected timeout must have been consumed by the mip chain's one-shot";

    EXPECT_EQ(VulkanImageInfoRegistry::Get().Lookup(image)->InitialLayout,
              m_Device->GetSampledImageLayout())
        << "queued-but-unwaited work still executes, so the layout must be recorded";
}

TEST_F(VulkanResourceFactory, CubemapMipGenerationStillRecordsTheLayoutWhenOnlyTheFenceWaitFails)
{
    ScopedVulkanApiSelection vulkanApi;

    CubemapSpecification spec;
    spec.Width = 8;
    spec.Height = 8;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = true;

    auto cubemap = TextureCubemap::Create(spec);
    ASSERT_NE(cubemap, nullptr);

    const VkImage image = static_cast<VulkanTextureCubemap*>(cubemap.get())->GetVkImage();
    ASSERT_NE(image, VK_NULL_HANDLE);
    ASSERT_EQ(VulkanImageInfoRegistry::Get().Lookup(image)->InitialLayout, VK_IMAGE_LAYOUT_UNDEFINED);

    VulkanOneShot::SetFailNextFenceWaitsForTesting(1u);
    cubemap->GenerateMipmaps();
    EXPECT_EQ(VulkanOneShot::GetPendingFailNextFenceWaitsForTesting(), 0u);

    EXPECT_EQ(VulkanImageInfoRegistry::Get().Lookup(image)->InitialLayout,
              m_Device->GetSampledImageLayout())
        << "queued-but-unwaited work still executes, so the layout must be recorded";
}

TEST_F(VulkanResourceFactory, ReadbackBarriersFromTheRecordedLayoutNotAnAssumedOne)
{
    ScopedVulkanApiSelection vulkanApi;

    // A texture created but NEVER uploaded is still UNDEFINED. GetData used to
    // hardcode SHADER_READ_ONLY_OPTIMAL as its barrier's oldLayout, which is
    // invalid usage here — and the fixture's TearDown asserts zero validation
    // errors, so this test is what would catch it.
    TextureSpecification spec;
    spec.Width = 4;
    spec.Height = 4;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = false;

    auto texture = Texture2D::Create(spec);
    ASSERT_NE(texture, nullptr);

    TArray64<u8> readback;
    EXPECT_TRUE(texture->GetData(readback, 0));
    EXPECT_EQ(readback.Num(), sizet{ 4 * 4 * 4 });
}

TEST_F(VulkanResourceFactory, DeviceAddressCommandEntryPointsAreLoaded)
{
    // #1179 replaced maintenance5's vkCmdBindIndexBuffer2 (which could state
    // an index bind's real byte extent) with VK_KHR_device_address_commands,
    // whose range carries that extent unconditionally.
    //
    // Unlike its predecessor this is ASSERTED, not reported: the extension is
    // a VulkanCapabilities contract row, so a device that does not expose it
    // is refused at selection and this fixture never reaches a device without
    // it. A null pointer here therefore means the contract and the loader
    // disagree — the device was accepted and the command is not callable —
    // which is a crash at the next indexed draw, not a degraded path.
    EXPECT_NE(vkCmdBindIndexBuffer3KHR, nullptr) << "index binds (every indexed draw)";
    EXPECT_NE(vkCmdCopyMemoryKHR, nullptr) << "buffer copies";
    EXPECT_NE(vkCmdCopyMemoryToImageKHR, nullptr) << "texture uploads";
    EXPECT_NE(vkCmdDrawIndirect2KHR, nullptr) << "indirect draws";
    EXPECT_NE(vkCmdDrawIndexedIndirect2KHR, nullptr) << "indexed indirect draws";
    EXPECT_NE(vkCmdDispatchIndirect2KHR, nullptr) << "indirect dispatch";
    // The count form additionally depends on drawIndirectCount, which IS
    // feature-gated rather than contract-required, so it is only expected
    // loaded when the device enabled it.
    if (m_Device->IsDrawIndirectCountEnabled())
    {
        EXPECT_NE(vkCmdDrawIndexedIndirectCount2KHR, nullptr) << "MDI with a GPU-written count";
    }
}

TEST_F(VulkanResourceFactory, DeviceAddressCommandsIsPartOfTheCapabilityContract)
{
    // The refuse-to-initialise half of ADR 0010: the contract must NAME the
    // extension, so a device lacking it is rejected with the capability in the
    // message rather than degrading to the handle-based commands. Asserting on
    // RequiredDeviceExtensions is what keeps VulkanContext's enable list and
    // the report's verdict from drifting apart — they read this one list.
    const std::vector<const char*> required = VulkanCapabilities::RequiredDeviceExtensions();
    const bool listed = std::any_of(required.begin(), required.end(), [](const char* name)
                                    { return std::strcmp(name, VK_KHR_DEVICE_ADDRESS_COMMANDS_EXTENSION_NAME) == 0; });
    EXPECT_TRUE(listed) << "VK_KHR_device_address_commands missing from the ADR 0010 contract";

    const VulkanCapabilityReport report = VulkanCapabilities::Evaluate(m_Device->GetPhysicalDevice());
    EXPECT_TRUE(report.HasDeviceAddressCommands);
    EXPECT_TRUE(report.DeviceAddressCommandsFeature)
        << "deviceAddressCommands is false on a device this fixture accepted";
}

TEST_F(VulkanResourceFactory, UnifiedLayoutsAreOptionalAndTheDevicePolicyMatchesTheFeature)
{
    const auto required = VulkanCapabilities::RequiredDeviceExtensions();
    EXPECT_FALSE(std::ranges::any_of(required, [](const char* name)
                                     { return std::strcmp(name, VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME) == 0; }));
    const auto report = VulkanCapabilities::Evaluate(m_Device->GetPhysicalDevice());
    EXPECT_TRUE(report.Satisfied);
    EXPECT_EQ(m_Device->UsesUnifiedImageLayouts(), report.UnifiedImageLayoutsFeature && !Levers::VulkanNoUnifiedImageLayouts());
    EXPECT_EQ(m_Device->GetSampledImageLayout(), m_Device->UsesUnifiedImageLayouts()
                                                     ? VK_IMAGE_LAYOUT_GENERAL
                                                     : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

TEST_F(VulkanResourceFactory, DescriptorSlotCacheKeysViewsAndRecyclesOnDestroy)
{
    ScopedVulkanApiSelection vulkanApi;

    TextureSpecification spec;
    spec.Width = 4;
    spec.Height = 4;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = false;

    auto texture = Texture2D::Create(spec);
    ASSERT_NE(texture, nullptr);
    const VkImage image = static_cast<VulkanTexture2D*>(texture.Raw())->GetVkImage();
    ASSERT_NE(image, VK_NULL_HANDLE);

    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = VK_FORMAT_R8G8B8A8_UNORM;
    view.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

    auto& cache = VulkanDescriptorSlotCache::Get();
    const u32 slotA = cache.AcquireSlot(image, view, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    ASSERT_NE(slotA, VulkanResourceHeap::InvalidSlot);

    // Same key → same slot, no growth.
    EXPECT_EQ(cache.AcquireSlot(image, view, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
              slotA);

    // The LAYOUT is part of the key: a GENERAL-layout descriptor for the
    // same view is a different slot (a baked layout that disagrees with the
    // barrier plan is a validation error, so folding them is forbidden).
    const u32 slotGeneral =
        cache.AcquireSlot(image, view, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_IMAGE_LAYOUT_GENERAL);
    ASSERT_NE(slotGeneral, VulkanResourceHeap::InvalidSlot);
    EXPECT_NE(slotGeneral, slotA);

    const sizet cachedBefore = cache.GetCachedSlotCount();
    EXPECT_GE(cachedBefore, sizet{ 2 });

    // Destroy the texture: slots recycle when the deferred reclaim actually
    // destroys the image (>= kFramesInFlight generations later).
    texture = nullptr;
    EXPECT_EQ(cache.GetFreeSlotCount(), sizet{ 0 }) << "recycling must wait for the reclaim delay";
    CompleteFrames(2);
    EXPECT_GE(cache.GetFreeSlotCount(), sizet{ 2 });
    EXPECT_EQ(cache.GetCachedSlotCount(), cachedBefore - 2);
}

// Issue #1511: a depth-stencil image reclaims on the same generation count as
// everything else. #1198 once held depth one generation longer as a supposed
// driver workaround; the fault it masked was the engine recording copies and
// clears with the descriptor heaps unbound, and the hold is gone. This pins
// that no format is special-cased back in without a reason of its own.
TEST_F(VulkanResourceFactory, DepthStencilImagesReclaimWithEverythingElse)
{
    ScopedVulkanApiSelection vulkanApi;
    auto& reclaim = VulkanDeferredReclaim::Get();

    TextureSpecification colourSpec;
    colourSpec.Width = 4;
    colourSpec.Height = 4;
    colourSpec.Format = ImageFormat::RGBA8;
    colourSpec.GenerateMips = false;
    TextureSpecification depthSpec = colourSpec;
    depthSpec.Format = ImageFormat::DEPTH24STENCIL8;

    auto colour = Texture2D::Create(colourSpec);
    auto depth = Texture2D::Create(depthSpec);
    ASSERT_NE(colour, nullptr);
    ASSERT_NE(depth, nullptr);

    // Start from a drained queue so the counts below are only these two images.
    CompleteFrames(static_cast<u32>(VulkanDeferredReclaim::kFramesInFlight));
    const sizet baseline = reclaim.GetPendingCount();

    colour = nullptr;
    depth = nullptr;
    ASSERT_GE(reclaim.GetPendingCount() - baseline, sizet{ 2 });

    CompleteFrames(static_cast<u32>(VulkanDeferredReclaim::kFramesInFlight));
    EXPECT_EQ(reclaim.GetPendingCount(), baseline)
        << "after kFramesInFlight generations the colour AND the depth image must both be destroyed";
}

// Issue #1511: a resize to the extent a framebuffer already has keeps its
// attachments — no image is replaced, so nothing is enqueued for reclaim. A
// render-path switch resizes every graph node to the unchanged viewport, and
// replacing every scene attachment on each switch was the trigger the freed-
// scene-target fault needed. A real resize still replaces them.
TEST_F(VulkanResourceFactory, FramebufferResizeToTheSameExtentKeepsItsAttachments)
{
    ScopedVulkanApiSelection vulkanApi;
    auto& reclaim = VulkanDeferredReclaim::Get();

    FramebufferSpecification spec;
    spec.Width = 16;
    spec.Height = 16;
    spec.Attachments = { FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::DEPTH24STENCIL8 };
    auto fb = Framebuffer::Create(spec);
    ASSERT_NE(fb, nullptr);
    const auto colourBefore = fb->GetColorAttachmentHandle(0);
    const auto depthBefore = fb->GetDepthAttachmentHandle();
    ASSERT_TRUE(colourBefore.IsValid());
    ASSERT_TRUE(depthBefore.IsValid());
    fb->SetRenderViewportSize(8u, 8u);
    const sizet pendingBefore = reclaim.GetPendingCount();

    fb->Resize(16u, 16u);

    EXPECT_EQ(fb->GetColorAttachmentHandle(0), colourBefore);
    EXPECT_EQ(fb->GetDepthAttachmentHandle(), depthBefore);
    EXPECT_EQ(reclaim.GetPendingCount(), pendingBefore) << "no attachment may be retired by a same-extent resize";
    EXPECT_EQ(fb->GetRenderViewportWidth(), 0u) << "a resize still clears the DRS override";

    fb->Resize(24u, 16u);
    EXPECT_NE(fb->GetColorAttachmentHandle(0), colourBefore) << "a real resize replaces the attachments";
    EXPECT_GE(reclaim.GetPendingCount(), pendingBefore + 2u);
    fb = nullptr;
    CompleteFrames(static_cast<u32>(VulkanDeferredReclaim::kFramesInFlight));
}

TEST_F(VulkanResourceFactory, StorageBufferDataPathsRoundTrip)
{
    ScopedVulkanApiSelection vulkanApi;

    // DynamicDraw: CPU writes, GPU reads — mapped write-through (or staged).
    auto cpuFed = StorageBuffer::Create(64, 5, StorageBufferUsage::DynamicDraw);
    ASSERT_NE(cpuFed, nullptr);
    const u32 payload[4] = { 11, 22, 33, 44 };
    cpuFed->SetData(payload, sizeof(payload));
    u32 readback[4] = {};
    cpuFed->GetData(readback, sizeof(readback));
    EXPECT_EQ(std::memcmp(readback, payload, sizeof(payload)), 0);

    cpuFed->ClearData();
    cpuFed->GetData(readback, sizeof(readback));
    for (const u32 value : readback)
        EXPECT_EQ(value, 0u);

    // DynamicCopy: device-local — SetData stages, ClearData fills on-device.
    auto gpuOwned = StorageBuffer::Create(64, 6, StorageBufferUsage::DynamicCopy);
    ASSERT_NE(gpuOwned, nullptr);
    gpuOwned->SetData(payload, sizeof(payload));
    u32 gpuReadback[4] = {};
    gpuOwned->GetData(gpuReadback, sizeof(gpuReadback));
    EXPECT_EQ(std::memcmp(gpuReadback, payload, sizeof(payload)), 0);

    gpuOwned->ClearData();
    gpuOwned->GetData(gpuReadback, sizeof(gpuReadback));
    for (const u32 value : gpuReadback)
        EXPECT_EQ(value, 0u);

    EXPECT_NE(static_cast<VulkanStorageBuffer*>(cpuFed.Raw())->GetDeviceAddress(), 0u);
    EXPECT_NE(static_cast<VulkanStorageBuffer*>(gpuOwned.Raw())->GetDeviceAddress(), 0u);
}

TEST_F(VulkanResourceFactory, LinearColourArraysSupportComputeStorageDescriptors)
{
    ScopedVulkanApiSelection vulkanApi;
    for (const auto format : { Texture2DArrayFormat::RGBA8, Texture2DArrayFormat::RGBA16F,
                               Texture2DArrayFormat::RGBA32F, Texture2DArrayFormat::RGBA32UI })
    {
        SCOPED_TRACE(static_cast<u32>(format));
        Texture2DArraySpecification spec;
        spec.Width = 4;
        spec.Height = 4;
        spec.Layers = 2;
        spec.Format = format;
        spec.GenerateMipmaps = false;
        auto array = Texture2DArray::Create(spec);
        ASSERT_NE(array, nullptr);
        const auto image = static_cast<VulkanTexture2DArray*>(array.get())->GetVkImage();
        const auto* info = VulkanImageInfoRegistry::Get().Lookup(image);
        ASSERT_NE(info, nullptr);
        VkImageViewCreateInfo view{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        view.image = image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        view.format = info->Format;
        view.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2 };
        const auto slot = VulkanDescriptorSlotCache::Get().AcquireSlot(
            image, view, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_IMAGE_LAYOUT_GENERAL);
        EXPECT_NE(slot, VulkanResourceHeap::InvalidSlot);
        // TearDown asserts no validation errors: without STORAGE usage the
        // descriptor write itself triggers VUID-type-11459 (ocean FFT / VT).
    }
}

#endif // OLO_WITH_VULKAN
