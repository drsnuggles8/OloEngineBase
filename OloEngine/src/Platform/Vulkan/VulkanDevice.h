#pragma once

#include "OloEngine/Core/Base.h"

#if OLO_WITH_VULKAN

// This header exposes Vulkan types directly — it is included only by
// Platform/Vulkan siblings and by OLO_WITH_VULKAN-guarded engine factory TUs
// (the sanctioned factory-include pattern, rhi-abstraction-boundary.md).
// NEVER include <vulkan/vulkan.h> here or anywhere: volk owns the function
// pointers and the declarations (ADR 0011 amendment 41a — an import-library
// thunk colliding with volk's data symbols is a runtime AV, not a link error).
//
// volk before VMA: vk_mem_alloc.h keys its volk import helper on
// VOLK_HEADER_VERSION.
#include <volk.h>

// Function-pointer config must match VulkanMemoryAllocator.cpp (the
// VMA_IMPLEMENTATION TU) exactly — VMA is imported through volk's loaded
// pointers, never linked statically (nothing links vulkan-1.lib). Guarded so
// a TU that already defined them (with the same value) doesn't warn.
#ifndef VMA_STATIC_VULKAN_FUNCTIONS
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#endif
#ifndef VMA_DYNAMIC_VULKAN_FUNCTIONS
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 0
#endif
#include <vk_mem_alloc.h>

// The ray-tracing capability vocabulary (#978) is API-neutral on purpose, so
// the device can publish its reason and its captured properties in the same
// type the renderer facade returns — one owner for the capability value
// instead of a Vulkan struct here and a parallel enum there.
#include "OloEngine/Renderer/RayTracing/RayTracingTypes.h"

// The async-compute queue pick (#808) is a pure policy over the family
// properties the driver reports; the device owns the RESULT, not the rule.
#include "Platform/Vulkan/VulkanQueueSelection.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"

#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace OloEngine
{
    namespace Tests
    {
        class VulkanDeviceTest;
    }

    // #691: the WINDOW-INDEPENDENT half of the Vulkan bring-up, split
    // out of VulkanContext so headless tests (and later the render graph's
    // execution layer) can bring a device up without a window. Owns: volk
    // loader init, VkInstance, debug messenger (OLO_DEBUG only), physical-
    // device selection, VkDevice, the single graphics(+present) queue, the
    // VmaAllocator, and the command pool. Does NOT own: surface, swapchain,
    // per-image present semaphores, per-frame acquire semaphores / fences /
    // command buffers — that presentation and frame-loop state stays in
    // VulkanContext.
    class VulkanDevice
    {
      public:
        VulkanDevice() = default;
        ~VulkanDevice();

        VulkanDevice(const VulkanDevice&) = delete;
        VulkanDevice& operator=(const VulkanDevice&) = delete;
        VulkanDevice(VulkanDevice&&) = delete;
        VulkanDevice& operator=(VulkanDevice&&) = delete;

        // Bring up instance + device. When `surfaceProvider` yields a surface
        // the queue-family pick requires graphics+present on ONE family (the
        // ADR 0010 contract row); when it yields VK_NULL_HANDLE (headless
        // tests) it requires graphics only. The callback is invoked between
        // instance creation and device selection — VulkanContext must create
        // its VkSurfaceKHR AFTER the instance exists but BEFORE the physical-
        // device pick (present support is per queue family, per surface).
        // VulkanDevice uses the returned surface for the pick only; it does
        // NOT own or destroy it — the caller does. Throws std::runtime_error
        // to REFUSE initialisation (never degrade — ADR 0010) when the loader
        // is absent or no device satisfies the capability contract.
        void Init(const std::function<VkSurfaceKHR(VkInstance)>& surfaceProvider);
        void Shutdown(); // also called by dtor; idempotent

        [[nodiscard]] VkInstance GetInstance() const
        {
            return m_Instance;
        }
        [[nodiscard]] VkPhysicalDevice GetPhysicalDevice() const
        {
            return m_PhysicalDevice;
        }
        [[nodiscard]] VkDevice GetDevice() const
        {
            return m_Device;
        }
        [[nodiscard]] u32 GetQueueFamily() const
        {
            return m_QueueFamily;
        }
        [[nodiscard]] VkQueue GetQueue() const
        {
            return m_Queue;
        }
        [[nodiscard]] VmaAllocator GetAllocator() const
        {
            return m_Allocator;
        }
        [[nodiscard]] VkCommandPool GetCommandPool() const
        {
            return m_CommandPool;
        }

        // --- The async compute queue (issue #808) -------------------------
        // OPTIONAL and deliberately not an ADR 0010 contract row: a device
        // without a compute-only queue family still satisfies the contract,
        // and the renderer keeps every compute pass on the graphics queue.
        // TRUE means all of it holds — a family was selected, the logical
        // device was created with a queue on it, vkGetDeviceQueue returned a
        // handle and its command pool exists — so this is safe to branch on
        // rather than merely informative. Why it is FALSE is carried
        // separately by GetAsyncComputeUnavailableReason so a session that
        // expected overlap can find out why it got none.
        [[nodiscard]] bool HasAsyncComputeQueue() const
        {
            return m_AsyncComputeQueue != VK_NULL_HANDLE;
        }
        [[nodiscard]] u32 GetAsyncComputeQueueFamily() const
        {
            return m_AsyncComputeQueueFamily;
        }
        [[nodiscard]] bool AreCheckpointsEnabled() const
        {
            return m_CheckpointsEnabled;
        }
        [[nodiscard]] VkQueue GetAsyncComputeQueue() const
        {
            return m_AsyncComputeQueue;
        }
        // Command buffers submitted to the async compute queue MUST come from
        // this pool: a pool is bound to one queue family for the life of every
        // buffer allocated from it.
        [[nodiscard]] VkCommandPool GetAsyncComputeCommandPool() const
        {
            return m_AsyncComputeCommandPool;
        }
        [[nodiscard]] VulkanQueueSelection::AsyncComputeUnavailableReason GetAsyncComputeUnavailableReason() const
        {
            return m_AsyncComputeUnavailableReason;
        }

        // Core features enabled at device creation (when supported — never
        // required, they are not contract rows). Barrier stage masks may only
        // name stages whose features are ENABLED (VUID-…-03929/-03930), so
        // VulkanRendererAPI narrows its shader-stage unions by these.
        [[nodiscard]] bool IsTessellationShaderEnabled() const
        {
            return m_TessellationShaderEnabled;
        }
        [[nodiscard]] bool IsGeometryShaderEnabled() const
        {
            return m_GeometryShaderEnabled;
        }
        // VK_EXT_memory_budget enabled, and VMA created with its budget flag: the per-heap
        // usage/budget VMA reports is the OS's, not VMA's own estimate (#1342).
        [[nodiscard]] bool IsMemoryBudgetEnabled() const
        {
            return m_MemoryBudgetEnabled;
        }
        // HDR display output (#1353). The instance extension is what makes a
        // surface report its HDR10 / extended-sRGB colour spaces at all; the
        // device extension carries the HDR10 mastering metadata.
        [[nodiscard]] bool IsSwapchainColorspaceEnabled() const
        {
            return m_SwapchainColorspaceEnabled;
        }
        [[nodiscard]] bool IsHdrMetadataEnabled() const
        {
            return m_HdrMetadataEnabled;
        }
        // VK_KHR/EXT_calibrated_timestamps enabled: the spec then guarantees
        // every queue's vkCmdWriteTimestamp values share one device time
        // domain, so a compute-queue timestamp can be placed on the graphics
        // queue's frame axis (#1341). FALSE means that comparison is unverified.
        [[nodiscard]] bool DoQueueTimestampsShareOneDomain() const
        {
            return m_QueueTimestampsShareOneDomain;
        }
        // ENABLED on the logical device (not merely supported by the physical
        // one) — the facade's SupportsInt64ShaderAtomics must report what a
        // shader can actually use.
        [[nodiscard]] bool IsShaderBufferInt64AtomicsEnabled() const
        {
            return m_ShaderBufferInt64AtomicsEnabled;
        }
        // #691 (the virtual-geometry MDI-count path). All three
        // are enabled-when-supported, never contract rows:
        //  - drawIndirectCount gates vkCmdDrawIndexedIndirectCount (core 1.2,
        //    feature-gated) — MultiDrawElementsIndirectCountRaw drops without it.
        //  - multiDrawIndirect gates maxDrawCount > 1 on the same call
        //    (VUID-vkCmdDrawIndexedIndirectCount-maxDrawCount-02405).
        //  - shaderDrawParameters gates the SPIR-V DrawParameters capability
        //    (gl_DrawID / gl_BaseInstance in VirtualMeshGBuffer.glsl) — module
        //    creation fails validation without it.
        [[nodiscard]] bool IsDrawIndirectCountEnabled() const
        {
            return m_DrawIndirectCountEnabled;
        }
        // shaderSampledImageArrayNonUniformIndexing (Vulkan 1.2) gates the
        // SPIR-V SampledImageArrayNonUniformIndexing capability a shader
        // declares when it indexes the descriptor heap with nonuniformEXT
        // (ADR 0011 amendment (95)); module creation fails validation
        // without it, so the heap-indexing resolvers refuse when it is off.
        [[nodiscard]] bool IsSampledImageNonUniformIndexingEnabled() const
        {
            return m_SampledImageNonUniformIndexingEnabled;
        }
        [[nodiscard]] bool IsMultiDrawIndirectEnabled() const
        {
            return m_MultiDrawIndirectEnabled;
        }
        // drawIndirectFirstInstance (core feature, when supported): an indirect
        // command may start its instance stream past instance 0 (#1533).
        [[nodiscard]] bool IsDrawIndirectFirstInstanceEnabled() const
        {
            return m_DrawIndirectFirstInstanceEnabled;
        }
        // samplerAnisotropy (core feature) and the device's maxSamplerAnisotropy
        // limit: VulkanSamplerHeap::CreateInfoFromDesc enables anisotropy only
        // when the feature is on and clamps the requested degree to the limit.
        [[nodiscard]] bool IsSamplerAnisotropyEnabled() const
        {
            return m_SamplerAnisotropyEnabled;
        }
        [[nodiscard]] f32 GetMaxSamplerAnisotropy() const
        {
            return m_MaxSamplerAnisotropy;
        }
        [[nodiscard]] bool IsShaderDrawParametersEnabled() const
        {
            return m_ShaderDrawParametersEnabled;
        }
        // #691, ADR 0011 §5: VK_EXT_extended_dynamic_state3's three
        // blend states (enable/equation/write-mask) are enabled when the driver
        // has them. TRUE → the pipeline builder makes blend state dynamic;
        // FALSE → blend is baked into the PSO key (the fallback path the ADR
        // predicts never triggers on the NVIDIA/AMD desktop floor, but the
        // builder must still take the other branch — same rule as
        // IsBindlessSupported()).
        [[nodiscard]] bool IsDynamicBlendStateEnabled() const
        {
            return m_DynamicBlendStateEnabled;
        }
        // VK_EXT_mesh_shader (issue #813): OPTIONAL, enabled when the driver
        // supports BOTH taskShader and meshShader — never an ADR 0010 gate
        // row (requiring it would silently widen the capability contract).
        // TRUE → the facade's SupportsMeshShaders answers yes and
        // DrawMeshTasks records vkCmdDrawMeshTasksEXT; FALSE → mesh-pipeline
        // work is refused loudly upstream (refuse-or-degrade, decided
        // explicitly, never silent).
        [[nodiscard]] bool IsMeshShaderEnabled() const
        {
            return m_MeshShaderEnabled;
        }
        // The physical device's VK_EXT_mesh_shader limits, cached at Init via
        // the backend's one vkGetPhysicalDeviceProperties2 probe. Meaningful
        // only when the extension is present (all-zero otherwise) — gate on
        // IsMeshShaderEnabled before consuming the limits.
        [[nodiscard]] const VkPhysicalDeviceMeshShaderPropertiesEXT& GetMeshShaderProperties() const
        {
            return m_MeshShaderProperties;
        }

        // --- Hardware ray tracing (issue #978) ---------------------------
        // VK_KHR_acceleration_structure + VK_KHR_ray_query (+ the
        // VK_KHR_deferred_host_operations dependency): OPTIONAL, the same
        // Tier-2 rule as VK_EXT_mesh_shader above — never an ADR 0010 gate
        // row, because a device without ray tracing still satisfies the
        // contract and the renderer routes around it explicitly.
        //
        // TRUE means all four things hold, which is what makes this safe to
        // call rather than merely informative: the extensions are listed, the
        // feature bits came back VK_TRUE, vkCreateDevice accepted them, and
        // volk populated the entry points. The reason a FALSE answer is false
        // is carried separately by GetRayTracingUnsupportedReason so the
        // renderer can report it rather than silently disabling itself.
        [[nodiscard]] bool IsRayQueryEnabled() const
        {
            return m_RayQueryEnabled;
        }
        // VK_KHR_ray_tracing_pipeline: a strict superset requirement of the
        // above (an SBT path). Ray query alone is enough for this subsystem,
        // so this stays false on a device that offers acceleration structures
        // without pipelines, and only the SBT alignment properties depend on
        // it.
        [[nodiscard]] bool IsRayTracingPipelineEnabled() const
        {
            return m_RayTracingPipelineEnabled;
        }
        // Why IsRayQueryEnabled() is false. Meaningless (None) when it is
        // true. Stored as the neutral enum rather than a string so the
        // renderer's capability value and the log line cannot drift.
        [[nodiscard]] RayTracing::UnsupportedReason GetRayTracingUnsupportedReason() const
        {
            return m_RayTracingUnsupportedReason;
        }
        // AS alignment / scratch alignment / max geometry-instance-primitive
        // counts, and the SBT alignments when the pipeline extension is on.
        // Captured once at Init through the same vkGetPhysicalDeviceProperties2
        // probe as the mesh-shader limits; all-zero when RT is unavailable, so
        // gate on IsRayQueryEnabled before consuming a number.
        [[nodiscard]] const RayTracing::DeviceProperties& GetRayTracingProperties() const
        {
            return m_RayTracingProperties;
        }

        // --- Vulkan 1.4 core conveniences (issue #809) -------------------
        // These are FEATURES, not extensions, on the ADR 0010 floor: the
        // device already targets 1.4, so no extension name is added and no
        // capability-gate row widens. They are the synchronization2 class
        // though — core-promoted but still DEFAULT OFF at device creation —
        // so each is enabled from a vkGetPhysicalDeviceFeatures2 probe and
        // every use site gates on the flag rather than on the API version.

        // hostImageCopy: TRUE -> the load-time texture upload path writes
        // host memory straight into an optimally-tiled VkImage
        // (vkCopyMemoryToImage + vkTransitionImageLayout), with no staging
        // buffer and no queue submit — which is what removes the
        // one-shot-submit ordering hazard (amendment (72)) for asset loads.
        // FALSE -> every upload keeps the staging + one-shot path.
        [[nodiscard]] bool IsHostImageCopyEnabled() const
        {
            return m_HostImageCopyEnabled;
        }
        // Weighted-blended OIT can run: R32G32B32A32_SFLOAT carries
        // COLOR_ATTACHMENT_BLEND with optimal tiling (its accumulator, issue
        // #1468) AND independentBlend is enabled (its two targets blend with
        // different factors). Neither is mandatory; see
        // RendererAPI::SupportsWeightedBlendedOIT.
        [[nodiscard]] bool IsWeightedBlendedOITSupported() const
        {
            return m_WeightedBlendedOITSupported;
        }
        // maintenance5 and maintenance6 are deliberately NOT enabled: nothing
        // in the backend uses any of their relaxations, and a feature bit
        // nothing consumes is dead weight the validation layer still has to
        // reason about (the same rule the EDS3 and mesh-shader bits above
        // follow). maintenance5 was enabled until #1179 for exactly one
        // reason — vkCmdBindIndexBuffer2 could state an index bind's real
        // extent — and vkCmdBindIndexBuffer3KHR now carries that extent in its
        // address range unconditionally.

        // Per-format half of the host-image-copy gate: an image may only carry
        // VK_IMAGE_USAGE_HOST_TRANSFER_BIT when its format+tiling advertises
        // VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT
        // (VUID-VkImageCreateInfo-usage-10245), and that is a per-format
        // question no device-level flag answers. Optimal tiling only — the
        // texture classes create nothing else. Memoized; false whenever host
        // image copy is not enabled at all.
        [[nodiscard]] bool SupportsHostImageCopyForFormat(VkFormat format) const;

        // The layouts host image copy may READ FROM / WRITE TO on this driver.
        // Only VK_IMAGE_LAYOUT_GENERAL is guaranteed to be in both lists, so a
        // host path that wants to leave an image in SHADER_READ_ONLY_OPTIMAL
        // (or start one from it) has to ask. Membership is exact: the lists
        // enumerate supported layouts and carry no wildcard entry.
        [[nodiscard]] bool IsHostCopySrcLayoutSupported(VkImageLayout layout) const;
        [[nodiscard]] bool IsHostCopyDstLayoutSupported(VkImageLayout layout) const;
        // vkTransitionImageLayout's newLayout must be in pCopyDstLayouts —
        // VUID-VkHostImageLayoutTransitionInfo-newLayout-09057, checked
        // against the registry's validusage.json rather than assumed. It is
        // NOT "either list": a layout that only appears in pCopySrcLayouts is
        // not a legal transition target, and treating it as one is invalid
        // usage the validation layer would catch only on a driver whose two
        // lists differ.
        [[nodiscard]] bool IsHostTransitionTargetSupported(VkImageLayout layout) const
        {
            return IsHostCopyDstLayoutSupported(layout);
        }

        // VK_EXT_device_fault (enabled when the driver has it): after a
        // VK_ERROR_DEVICE_LOST, logs the driver's fault report — fault type
        // (page fault vs. hang) and the faulting GPU address — so a device
        // loss names its cause instead of just its VkResult. Safe to call
        // any time; no-ops when the extension is absent or no fault is
        // pending. (#691 — added to diagnose the foliage device
        // loss, kept as a permanent post-mortem instrument.)
        void LogDeviceFaultInfo() const;
        // Levers::VulkanPipelineStatistics (#1807): pipelines are created with
        // CAPTURE_STATISTICS, and CapturePipelineStatistics logs each
        // executable's driver statistics and keeps, per shader name, the
        // largest value each (executable, statistic) reached across that
        // shader's pipeline variants — on NVIDIA the local-memory (stack) size
        // that a device-lost scratch write points at. No-op when the lever is off.
        struct PipelineStatistic
        {
            FString Executable; ///< The driver's executable name, e.g. "FS".
            FString Name;       ///< The statistic, e.g. "Local Memory Size".
            u64 Value = 0;      ///< Integer and boolean statistics only; a negative INT64 reads 0.
        };
        [[nodiscard]] bool IsPipelineStatisticsEnabled() const
        {
            return m_PipelineStatisticsEnabled;
        }
        void CapturePipelineStatistics(VkPipeline pipeline, const std::string& shaderName);
        [[nodiscard]] TArray<PipelineStatistic> GetCapturedPipelineStatistics(const std::string& shaderName) const;
        // VK_NV_shader_sm_builtins' SM count and resident warps per SM, read
        // only while pipeline statistics are on; 0 when unknown.
        [[nodiscard]] u32 GetShaderSMCount() const
        {
            return m_ShaderSMCount;
        }
        [[nodiscard]] u32 GetShaderWarpsPerSM() const
        {
            return m_ShaderWarpsPerSM;
        }
        // The two halves of LogDeviceFaultInfo, each behind its own extension.
        void LogDeviceFaultRecords() const;
        // Resolve one device-fault address to the object that owned it, using the
        // VK_EXT_device_address_binding_report records (issue #1198). No-op unless
        // Levers::VulkanAddressBindingReport() enabled the extension.
        static void LogAddressOwners(u64 address, u64 precision);

        void LogQueueCheckpoints() const;
        // Write the resource heap to CrashReports/ for a post-mortem of the
        // driver's reserved-range descriptors (issue #1511).
        void DumpDescriptorHeapForFault() const;

        // Validation-error counter: the debug messenger increments this on
        // every ERROR-severity validation message. Tests assert it stays 0.
        // Always 0 outside OLO_DEBUG (no messenger exists there).
        static u64 GetValidationErrorCount();
        static void ResetValidationErrorCount();

        // Process-wide accessor for the live device (set by Init, cleared by
        // Shutdown). Null when no Vulkan device is up. Backend resource
        // classes (the VMA-backed transients) reach the allocator
        // through this.
        static VulkanDevice* Get();

        // Which bring-up this is: a process-wide count, new on every Init.
        // A VkDevice is a pointer the driver may hand out again once a
        // device is destroyed, so a process-wide singleton that cached
        // objects for "its" device compares this, never the handle (#2102).
        [[nodiscard]] u64 GetGeneration() const
        {
            return m_Generation;
        }

        // One immutable policy for uploads, descriptors, ImGui and graph barriers.
        [[nodiscard]] bool UsesUnifiedImageLayouts() const
        {
            return m_UnifiedImageLayoutsEnabled;
        }
        [[nodiscard]] VkImageLayout GetSampledImageLayout() const;

      private:
        // A bare-device test suite reuses this release order between cases.
        friend class Tests::VulkanDeviceTest;

        // Every process-wide singleton that holds objects of the live device
        // gives them up here, in the order ~VulkanContext needs (#2102).
        static void ReleaseProcessWideDeviceState();

        VkInstance m_Instance = VK_NULL_HANDLE;
        VkDebugUtilsMessengerEXT m_DebugMessenger = VK_NULL_HANDLE;
        VkPhysicalDevice m_PhysicalDevice = VK_NULL_HANDLE;
        VkDevice m_Device = VK_NULL_HANDLE;
        u64 m_Generation = 0; ///< GetGeneration(); 0 until the first Init succeeds.
        u32 m_QueueFamily = 0;
        VkQueue m_Queue = VK_NULL_HANDLE;
        VmaAllocator m_Allocator = VK_NULL_HANDLE;
        VkCommandPool m_CommandPool = VK_NULL_HANDLE;
        // #808. Committed only after vkCreateDevice accepted the second
        // VkDeviceQueueCreateInfo and its pool was created — the same
        // "describe the logical device, never the request" rule the ray
        // tracing flags follow.
        u32 m_AsyncComputeQueueFamily = 0;
        VkQueue m_AsyncComputeQueue = VK_NULL_HANDLE;
        VkCommandPool m_AsyncComputeCommandPool = VK_NULL_HANDLE;
        VulkanQueueSelection::AsyncComputeUnavailableReason m_AsyncComputeUnavailableReason =
            VulkanQueueSelection::AsyncComputeUnavailableReason::NoDevice;
        bool m_TessellationShaderEnabled = false;
        bool m_GeometryShaderEnabled = false;
        bool m_ShaderBufferInt64AtomicsEnabled = false;
        bool m_DynamicBlendStateEnabled = false;
        bool m_DrawIndirectCountEnabled = false;
        bool m_SampledImageNonUniformIndexingEnabled = false;
        bool m_MultiDrawIndirectEnabled = false;
        bool m_DrawIndirectFirstInstanceEnabled = false;
        bool m_SamplerAnisotropyEnabled = false;
        f32 m_MaxSamplerAnisotropy = 1.0f;
        bool m_ShaderDrawParametersEnabled = false;
        bool m_DeviceFaultEnabled = false;
        bool m_PipelineStatisticsEnabled = false;
        u32 m_ShaderSMCount = 0;
        u32 m_ShaderWarpsPerSM = 0;
        mutable std::mutex m_PipelineStatisticsMutex;
        std::unordered_map<std::string, TArray<PipelineStatistic>> m_CapturedPipelineStatistics;
        bool m_MemoryBudgetEnabled = false;
        bool m_SwapchainColorspaceEnabled = false;
        bool m_HdrMetadataEnabled = false;
        bool m_QueueTimestampsShareOneDomain = false;
        /// VK_NV_device_diagnostic_checkpoints: every pass drops a checkpoint into
        /// its command buffer, and a device loss reports the last one each queue
        /// reached — the one thing VK_EXT_device_fault's address records do not
        /// say (issue #1198).
        bool m_CheckpointsEnabled = false;
        bool m_MeshShaderEnabled = false;
        bool m_HostImageCopyEnabled = false;
        bool m_WeightedBlendedOITSupported = false;
        bool m_IndependentBlendEnabled = false;
        bool m_UnifiedImageLayoutsEnabled = false;
        // Host-image-copy layout lists, read once after device creation.
        std::vector<VkImageLayout> m_HostCopySrcLayouts;
        std::vector<VkImageLayout> m_HostCopyDstLayouts;
        // Logged, not branched on: the driver's answer to "does
        // VK_IMAGE_USAGE_HOST_TRANSFER_BIT change an image's memory type
        // requirements?". It is VK_FALSE on NVIDIA, which is why the usage
        // bit is kept off render-target-only textures at the texture class
        // (VulkanTexture2D's renderTargetOnly) rather than gated here —
        // gating the feature on this property disables it outright on the
        // hardware it was built for.
        bool m_HostCopyMemoryTypeNeutral = false;
        // SupportsHostImageCopyForFormat's memo. Mutable + locked because the
        // query is logically const and texture creation is not guaranteed to
        // stay on one thread (the asset loader is a thread pool).
        mutable std::mutex m_HostImageCopyFormatMutex;
        mutable std::unordered_map<VkFormat, bool> m_HostImageCopyFormatCache;
        // Cached at Init when VK_EXT_mesh_shader is present; all-zero
        // otherwise (see GetMeshShaderProperties).
        VkPhysicalDeviceMeshShaderPropertiesEXT m_MeshShaderProperties{};

        // Ray tracing (#978). Every one of these is committed AFTER
        // vkCreateDevice returns and AFTER volkLoadDevice has run, because
        // until both have happened the flags would describe a request rather
        // than the logical device (the m_HostImageCopyEnabled rule).
        bool m_RayQueryEnabled = false;
        bool m_RayTracingPipelineEnabled = false;
        RayTracing::UnsupportedReason m_RayTracingUnsupportedReason = RayTracing::UnsupportedReason::ExtensionMissing;
        RayTracing::DeviceProperties m_RayTracingProperties{};
    };

    // Two strings that own separate heap buffers and a scalar; nothing points
    // into a statistic, so TArray growth may relocate it.
    template<>
    struct TIsTriviallyRelocatable<VulkanDevice::PipelineStatistic>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(VulkanDevice::PipelineStatistic::Executable)>::Value &&
                                      TIsTriviallyRelocatable<decltype(VulkanDevice::PipelineStatistic::Name)>::Value &&
                                      TIsTriviallyRelocatable<decltype(VulkanDevice::PipelineStatistic::Value)>::Value;
    };
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
