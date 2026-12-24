#pragma once

#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "Platform/Vulkan/VulkanCapabilities.h"
#include "Platform/Vulkan/VulkanGpuFence.h"
#include "Platform/Vulkan/VulkanRendererAPI.h"
#include "VulkanCoverageReport.h"
#include "PropertyTests/TestRenderBackend.h"
#include "../TestOptions.h"

#include <gtest/gtest.h>
#include <volk.h>
#include <GLFW/glfw3.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    // The submit of a test frame recorded through VulkanRendererAPI.
    //
    // A fence made inside the frame (RenderCommand::CreateFence, and so every
    // fenced readback and the per-frame resource fence) is a timeline
    // semaphore whose signal is STAGED and rides on the next submit: every
    // submit site owes VulkanGpuFence::DrainPendingSubmitOps a call. A harness
    // that submitted with a bare vkQueueSubmit left those fences unsignalled
    // for good, so anything that waits for its own copy to finish (the virtual
    // shadow map's statistics, #1697) never saw it finish in a device test,
    // while the same code worked in the real frame loop.
    [[nodiscard]] inline VkResult SubmitWithStagedFenceOps(VkQueue queue, VkCommandBuffer commandBuffer,
                                                           VkFence fence)
    {
        std::vector<VkSemaphoreSubmitInfo> waits;
        std::vector<VkSemaphoreSubmitInfo> signals;
        VulkanGpuFence::DrainPendingSubmitOps(waits, signals);

        VkCommandBufferSubmitInfo commandBufferInfo{};
        commandBufferInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        commandBufferInfo.commandBuffer = commandBuffer;

        VkSubmitInfo2 submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
        submit.waitSemaphoreInfoCount = static_cast<u32>(waits.size());
        submit.pWaitSemaphoreInfos = waits.data();
        submit.commandBufferInfoCount = 1;
        submit.pCommandBufferInfos = &commandBufferInfo;
        submit.signalSemaphoreInfoCount = static_cast<u32>(signals.size());
        submit.pSignalSemaphoreInfos = signals.data();
        return vkQueueSubmit2(queue, 1, &submit, fence);
    }

    struct VulkanDeviceTestGateResult
    {
        bool Available = false;
        std::string Reason;
        // The first device that satisfied the contract. Empty when the gate
        // refused. Reported in the end-of-run coverage banner so "EXERCISED"
        // names the hardware it was exercised on — two developers' boxes are
        // not the same evidence.
        std::string DeviceName;
    };

    class ScopedVulkanProbeInstance
    {
      public:
        explicit ScopedVulkanProbeInstance(VkInstance instance)
            : m_Instance(instance)
        {
        }

        ~ScopedVulkanProbeInstance()
        {
            static_cast<void>(ResetVolk());
        }

        ScopedVulkanProbeInstance(const ScopedVulkanProbeInstance&) = delete;
        ScopedVulkanProbeInstance& operator=(const ScopedVulkanProbeInstance&) = delete;

        [[nodiscard]] bool ResetVolk()
        {
            if (m_Instance == VK_NULL_HANDLE)
                return true;

            vkDestroyInstance(m_Instance, nullptr);
            m_Instance = VK_NULL_HANDLE;

            // volkInitialize() refreshes loader functions but deliberately
            // leaves the loaded instance/device and their entry points alone.
            // Finalize first so no global pointer can retain this destroyed
            // probe instance, then leave Volk ready for the real bring-up.
            volkFinalize();
            return volkInitialize() == VK_SUCCESS;
        }

      private:
        VkInstance m_Instance = VK_NULL_HANDLE;
    };

    // Use the same deliberately small bring-up ladder for every device tenant.
    // A loader-without-ICD Windows ASan runner survives this bare-instance probe,
    // while entering the full VulkanDevice/VulkanContext bring-up there can SEH-
    // fault before an exception can be reported. Restore volk's loader-scoped
    // entry points after the instance probe so the real bring-up starts cleanly.
    //
    // The volkFinalize in that restore also drops a LIVE device's entry points,
    // so this may run only while no VulkanDevice exists: the --olo-rhi=vulkan
    // process (#1556) calls it once, before its windowless context comes up.
    [[nodiscard]] inline VulkanDeviceTestGateResult ProbeVulkanDeviceAvailability()
    {
        // `--olo-gl-backend=none` is the suite's "this run tests no GPU"
        // contract (#1015): the sanitizer jobs pass it on the self-hosted box so
        // a run there means what the hosted run means. A Vulkan device is a GPU
        // too, and the box's Mesa may well satisfy this gate, so honour the
        // flag here as well rather than letting the Vulkan suites become the
        // one place the box still tests hardware the hosted arm does not.
        if (OloEngine::Tests::Options().GlBackend == OloEngine::Tests::GlBackend::None)
            return { false, "No GPU / GL 4.5+ context available in this environment (GL backend pinned to "
                            "'none' by --olo-gl-backend=none; the Vulkan gate honours it too)." };

        if (volkInitialize() != VK_SUCCESS)
            return { false, "No Vulkan loader on this machine." };

        VkApplicationInfo appInfo{};
        appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        appInfo.pApplicationName = "OloEngine-Tests";
        appInfo.apiVersion = VulkanCapabilities::kMinApiVersion;

        VkInstanceCreateInfo instanceInfo{};
        instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        instanceInfo.pApplicationInfo = &appInfo;

        VkInstance probe = VK_NULL_HANDLE;
        if (vkCreateInstance(&instanceInfo, nullptr, &probe) != VK_SUCCESS)
            return { false, "vkCreateInstance failed (no Vulkan 1.4-capable ICD available)." };

        volkLoadInstance(probe);
        ScopedVulkanProbeInstance scopedProbe(probe);
        const auto finishProbe = [&](const bool available, std::string reason)
        {
            if (!scopedProbe.ResetVolk())
                return VulkanDeviceTestGateResult{ false, "Vulkan loader re-initialisation failed." };
            return VulkanDeviceTestGateResult{ available, std::move(reason) };
        };

        std::uint32_t deviceCount = 0;
        if (vkEnumeratePhysicalDevices(probe, &deviceCount, nullptr) != VK_SUCCESS)
            return finishProbe(false, "vkEnumeratePhysicalDevices (count) failed on this machine.");

        std::vector<VkPhysicalDevice> devices(deviceCount);
        if (deviceCount > 0)
        {
            const VkResult listResult = vkEnumeratePhysicalDevices(probe, &deviceCount, devices.data());
            if (listResult != VK_SUCCESS && listResult != VK_INCOMPLETE)
                return finishProbe(false, "vkEnumeratePhysicalDevices (list) failed on this machine.");
            devices.resize(deviceCount);
        }

        for (const VkPhysicalDevice device : devices)
        {
            if (!VulkanCapabilities::Evaluate(device).Satisfied)
                continue;

            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(device, &properties);
            VulkanDeviceTestGateResult admitted = finishProbe(true, {});
            if (admitted.Available)
                admitted.DeviceName = properties.deviceName;
            return admitted;
        }

        return finishProbe(false,
                           "No device satisfies the ADR 0010 capability contract here — the gate would refuse --rhi=vulkan.");
    }

    // Why a suite that brings up its own Vulkan instance or device does not
    // run in the --olo-rhi=vulkan process (#1556, #1693). That process's
    // windowless VulkanContext owns the device, the RenderCommand facade and
    // volk's process-global entry points from the first scene test to the
    // end of the run. A second device, a facade swap, or the probe's
    // volkFinalize/volkLoadInstance would pull them out from under it, and
    // whether one did would depend on test order. These suites run in the
    // OpenGL process, where nothing else owns a Vulkan device.
    inline constexpr const char* kVulkanProcessOwnsTheDeviceReason =
        "This process runs --olo-rhi=vulkan: its windowless VulkanContext owns the Vulkan device, the RenderCommand "
        "facade and volk's entry points, and this suite brings up its own instance or device. Run it in the OpenGL "
        "process.";

    // The gate for the device-level suites, which each build their own
    // VulkanDevice and swap the RenderCommand facade for one test. In the
    // --olo-rhi=vulkan process they refuse with the reason above (and FAIL
    // under --olo-require-vulkan, which CI pairs with a filter that selects
    // none of them). They run in the OpenGL process, as before.
    [[nodiscard]] inline VulkanDeviceTestGateResult ProbeVulkanDeviceTestGate()
    {
        if (TestRenderBackend::IsVulkanProcess())
            return { false, kVulkanProcessOwnsTheDeviceReason };
        return ProbeVulkanDeviceAvailability();
    }

    // For a Vulkan suite that is not a device tenant but still touches volk's
    // process-global state (a bare capability-probe instance). Not a device
    // gate: it neither marks the test device-gated nor fails under
    // --olo-require-vulkan. First statement of the fixture's SetUp.
#define OLO_SKIP_IN_THE_VULKAN_PROCESS()                                           \
    do                                                                             \
    {                                                                              \
        if (::OloEngine::Tests::TestRenderBackend::IsVulkanProcess())              \
            GTEST_SKIP() << ::OloEngine::Tests::kVulkanProcessOwnsTheDeviceReason; \
    } while (false)

    // The one gate every device-backed Vulkan test goes through (issue #1300).
    //
    // Use this instead of an inline probe ladder or a bare
    // `ProbeVulkanDeviceTestGate()` + `GTEST_SKIP`. It does the same skip, and
    // additionally:
    //
    //   * marks the running test as device-gated, so the end-of-run banner can
    //     say whether this run exercised Vulkan at all rather than leaving
    //     "green" ambiguous — the #1300 acceptance criterion;
    //   * honours `--olo-require-vulkan`, turning the skip into a failure for a
    //     run whose purpose is the Vulkan coverage.
    //
    // It must be the FIRST statement of the fixture's `SetUp` (or of a plain
    // `TEST` body), before any device bring-up.
#define OLO_VULKAN_DEVICE_OR_SKIP() OLO_VULKAN_GATE_OR_SKIP(::OloEngine::Tests::ProbeVulkanDeviceTestGate())

    // Shared fixtures pass their suite probe here. Coverage and skip/fail
    // decisions still belong to each running case.
#define OLO_VULKAN_GATE_OR_SKIP(gate)                                                                 \
    do                                                                                                \
    {                                                                                                 \
        ::OloEngine::Tests::VulkanCoverage::MarkCurrentTestDeviceGated();                             \
        const auto& oloVulkanGate = (gate);                                                           \
        if (!oloVulkanGate.Available)                                                                 \
        {                                                                                             \
            ::OloEngine::Tests::VulkanCoverage::RecordGateRefusal(oloVulkanGate.Reason);              \
            if (::OloEngine::Tests::VulkanCoverage::Required())                                       \
            {                                                                                         \
                FAIL() << "--olo-require-vulkan: the Vulkan device gate refused, and this run would " \
                          "otherwise skip every device-gated Vulkan test and pass having verified "   \
                          "nothing — "                                                                \
                       << oloVulkanGate.Reason;                                                       \
            }                                                                                         \
            GTEST_SKIP() << oloVulkanGate.Reason;                                                     \
        }                                                                                             \
        ::OloEngine::Tests::VulkanCoverage::RecordGateAdmission(oloVulkanGate.DeviceName);            \
    } while (false)

    // How long a device test may wait on one submission's fence (#1294).
    //
    // Hardware keeps 10 s: a submission slower than that is a hang. A software
    // ICD gets 15 minutes, because llvmpipe compiles a fragment shader variant
    // lazily, on the queue thread, at its FIRST draw, so that draw's fence
    // wait pays the whole LLVM compile. Measured on lavapipe 26.2.0
    // (ReSTIR_PT.glsl, 16x16 target): the first draw on a fresh device waits
    // 38-41 s on a developer box and every later draw on the same pipeline
    // under 6 ms. The work itself is not slow, so this widens the wait without
    // shrinking the case.
    //
    // SIZED FOR THE SLOWEST HOSTED RUNNER SEEN (#1705), not the median one.
    // GitHub's windows-2025 runners differ ~10x in test speed from run to run:
    // the same ReSTIRPTDevice case took 32.7 s on one nightly and 371 s on PR
    // run 43962774742, where 7 of 8 cases failed at the old 300 s budget. Those
    // waits ran ~330-390 s (case time less ~20 s of setup), so 900 s is ~2.3x
    // the worst wait seen. On a real hang the ASSERT fires within 15 minutes
    // and names the case in the log, but the process is not bounded by it: a
    // fixture's TearDown then calls vkDeviceWaitIdle, which has no timeout,
    // so a hung queue holds the process until the CI step's own timeout kills
    // it. Raise it again only with a new
    // measurement. Classified by the same rule as the capability report
    // (driver id + device type), never by an environment variable.
    [[nodiscard]] inline u64 DeviceFenceWaitBudgetNs(const VkPhysicalDevice device)
    {
        constexpr u64 kHardwareNs = 10'000'000'000ull;
        constexpr u64 kSoftwareNs = 900'000'000'000ull;
        return VulkanCapabilities::Evaluate(device).IsSoftware ? kSoftwareNs : kHardwareNs;
    }

    // Temporarily installs the real process-wide Vulkan RenderCommand facade,
    // then puts back a fresh OpenGL facade (the OpenGL process's backend,
    // re-initialized when a GL context was current) and the API selector it
    // found. The facade is rebuilt for the process's backend, not for the
    // selector found: inside a ScopedVulkanApiSelection the selector was
    // already Vulkan, and rebuilding from it would leave a Vulkan facade
    // behind the outer scope's OpenGL. Keep this sequence centralized:
    // restoring only RendererAPI's selector leaves later tests dispatching
    // through the wrong backend.
    //
    // OpenGL process only. In the --olo-rhi=vulkan process the facade belongs
    // to the windowless VulkanContext, and recreating it would destroy the
    // object that context records through; there the scope does nothing and
    // fails the test. The device gate keeps every current user out of that
    // process, so the failure only fires for a new caller that skipped it.
    class ScopedVulkanRenderCommandSelection
    {
      public:
        ScopedVulkanRenderCommandSelection()
            : ScopedVulkanRenderCommandSelection(TestRenderBackend::IsVulkanProcess(), glfwGetCurrentContext() != nullptr)
        {
        }

        // A standalone test executable has no TestRenderBackend or GLFW
        // lifetime. It may switch only before creating its first context.
        struct BeforeFirstContext
        {
        };
        explicit ScopedVulkanRenderCommandSelection(BeforeFirstContext)
            : ScopedVulkanRenderCommandSelection(RendererAPI::GetAPI() != RendererAPI::API::OpenGL, false)
        {
        }

      private:
        ScopedVulkanRenderCommandSelection(bool vulkanProcess, bool hasOpenGlContext)
            : m_PreviousApi(RendererAPI::GetAPI()),
              m_PreviousDescriptorHeapEnabled(RHI::DescriptorHeap::Get().IsEnabled()),
              m_HadOpenGlContext(hasOpenGlContext),
              m_Swapped(!vulkanProcess)
        {
            if (!m_Swapped)
            {
                ADD_FAILURE() << "ScopedVulkanRenderCommandSelection in the --olo-rhi=vulkan process: it would replace "
                                 "the RenderCommand facade the windowless VulkanContext records through. Gate the "
                                 "test with OLO_VULKAN_DEVICE_OR_SKIP().";
                return;
            }
            if (m_HadOpenGlContext)
                RenderCommand::ShutdownGpuResources();
            RendererAPI::SetAPI(RendererAPI::API::Vulkan);
            RenderCommand::RecreateForSelectedBackend();
        }

      public:
        ~ScopedVulkanRenderCommandSelection()
        {
            if (!m_Swapped)
                return;
            RendererAPI::SetAPI(RendererAPI::API::OpenGL);
            RenderCommand::RecreateForSelectedBackend();
            if (m_HadOpenGlContext)
            {
                RenderCommand::Init();
                RHI::DescriptorHeap::Get().SetEnabled(m_PreviousDescriptorHeapEnabled);
            }
            RendererAPI::SetAPI(m_PreviousApi);
        }

        ScopedVulkanRenderCommandSelection(const ScopedVulkanRenderCommandSelection&) = delete;
        ScopedVulkanRenderCommandSelection& operator=(const ScopedVulkanRenderCommandSelection&) = delete;

        [[nodiscard]] VulkanRendererAPI& Get() const
        {
            return static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
        }

      private:
        RendererAPI::API m_PreviousApi;
        bool m_PreviousDescriptorHeapEnabled;
        bool m_HadOpenGlContext;
        bool m_Swapped;
    };
} // namespace OloEngine::Tests
