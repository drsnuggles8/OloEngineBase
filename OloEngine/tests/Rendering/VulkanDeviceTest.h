#pragma once

#include "VulkanTestSupport.h"
#include "Platform/Vulkan/VulkanBindingState.h"
#include "Platform/Vulkan/VulkanDeferredReclaim.h"
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanPipelineBuilder.h"
#include "Platform/Vulkan/VulkanResourceHeap.h"
#include "Platform/Vulkan/VulkanSecondaryCommandPools.h"

#include <exception>
#include <memory>
#include <string>

namespace OloEngine::Tests
{
    // GoogleTest runs one suite at a time. Keep one windowless device alive
    // from the suite's first case through its last. Rapid device destruction
    // can race an NVIDIA driver worker started during creation (#2122).
    // Tests of device destruction itself live in VulkanDeviceLifetime.
    class VulkanDeviceTest : public ::testing::Test
    {
      protected:
        static void SetUpTestSuite()
        {
            // The probe finalizes Volk. Repeating it while the suite owns a
            // device would invalidate that device's global entry points.
            s_Gate = ProbeVulkanDeviceTestGate();
            if (!s_Gate.Available)
                return;

            VulkanDevice::ResetValidationErrorCount();
            s_Device = std::make_unique<VulkanDevice>();
            try
            {
                s_Device->Init([](VkInstance)
                               { return VkSurfaceKHR(VK_NULL_HANDLE); });
            }
            catch (const std::exception& e)
            {
                s_Device.reset();
                s_Gate = { false, std::string("Vulkan bring-up refused: ") + e.what(), {} };
            }
            EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u) << "Validation during device creation";
        }

        static void TearDownTestSuite()
        {
            if (!s_Device)
                return;
            // vkDestroyDevice is where the validation layer reports leaked handles.
            s_Device.reset();
            EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u) << "Validation during device teardown";
        }

        void SetUp() final
        {
            OLO_VULKAN_GATE_OR_SKIP(s_Gate);
            VulkanDevice::ResetValidationErrorCount();
            // Copies, clears and blits can use the driver's reserved descriptors
            // (#1511). After the last case freed its heap on this same device,
            // even a transfer-only case must give BeginRecording and one-shot
            // uploads a fresh heap to bind before their first command.
            ASSERT_TRUE(VulkanResourceHeap::Get().EnsureCreated());
            m_Device = s_Device.get();
            SetUpDeviceCase();
        }

        void TearDown() final
        {
            if (!m_Device)
                return;
            EXPECT_EQ(vkDeviceWaitIdle(m_Device->GetDevice()), VK_SUCCESS);
            ReleaseCaseResources();
            if (m_Cmd != VK_NULL_HANDLE)
                vkFreeCommandBuffers(m_Device->GetDevice(), m_Device->GetCommandPool(), 1, &m_Cmd);
            if (m_Fence != VK_NULL_HANDLE)
                vkDestroyFence(m_Device->GetDevice(), m_Fence, nullptr);
            ResetDeviceState();
            RestoreBackend();
            EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u) << "Validation during the case or its cleanup";
        }

        virtual void SetUpDeviceCase() {}
        virtual void ReleaseCaseResources() {}
        virtual void RestoreBackend() {}

        void CreateSubmissionResources()
        {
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

        // Requires idle queues. Use Shutdown's ordered release list (#2102)
        // so a new singleton cannot accidentally survive a case boundary.
        static void ResetDeviceState()
        {
            RenderCommand::ReleaseParallelRecordingResources();
            VulkanDevice::ReleaseProcessWideDeviceState();
            VulkanSecondaryCommandPools::Get().ReleaseAll();
            VulkanDeferredReclaim::Get().FlushAll();
            VulkanPipelineBuilder::Get().ClearLastCreationFailure();
            VulkanBindingState::Global() = {};
        }

        VulkanDevice* m_Device = nullptr;
        VkCommandBuffer m_Cmd = VK_NULL_HANDLE;
        VkFence m_Fence = VK_NULL_HANDLE;

      private:
        inline static VulkanDeviceTestGateResult s_Gate;
        inline static std::unique_ptr<VulkanDevice> s_Device;
    };
} // namespace OloEngine::Tests
