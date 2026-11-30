#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/GraphicsContext.h"

#include <string_view>

#if OLO_WITH_VULKAN

struct GLFWwindow;

namespace OloEngine
{
    // All Vk handles live behind this in the .cpp: a Platform/<Backend>/ include
    // leaks exactly as much as glad/gl.h (rhi-abstraction-boundary.md §2), and
    // GraphicsContext.cpp — engine code — includes this header for the factory.
    struct VulkanContextData;
    struct DisplayCapabilities;
    struct DisplayOutputSelection;

    // #691 bring-up: instance / device / swapchain / per-frame sync, and a
    // SwapBuffers() that clears the backbuffer to a fixed colour and presents.
    // The window-independent half (instance, physical-device pick,
    // device, queue, VMA allocator, command pool) lives in VulkanDevice — this
    // class keeps the surface, swapchain, and frame-loop state.
    // Nothing else — no rendering, no descriptor heaps in use (device selection
    // gates on VK_EXT_descriptor_heap per ADR 0010, but the execution and pipeline layers are the first
    // consumers). Init() throws std::runtime_error to REFUSE initialisation when
    // the loader is absent or no device satisfies the capability contract; the
    // message names the missing capability and directs the user to --rhi=opengl.
    //
    // #1556 adds the WINDOWLESS mode (the OffscreenTarget constructor): no
    // GLFW window, no surface, no swapchain. A context-owned colour image
    // stands in for the acquired swapchain image, and SwapBuffers runs the
    // same frame bracket around it -- frame slot, fence wait, deferred
    // reclaim, frame callback, render-graph fence segments, async compute,
    // mid-frame flush, final submit -- minus the acquire and the present.
    // It is what lets the test binary run the whole Renderer3D pipeline on
    // Vulkan (--olo-rhi=vulkan) without a display.
    class VulkanContext : public GraphicsContext
    {
      public:
        // The windowless target's size. The image is fixed at Init: the
        // render graph's own targets are sized by Renderer3D::OnWindowResize,
        // and only FinalRenderPass ever writes this one.
        struct OffscreenTarget
        {
            u32 Width = 0;
            u32 Height = 0;
        };

        explicit VulkanContext(GLFWwindow* windowHandle);
        explicit VulkanContext(const OffscreenTarget& target);
        ~VulkanContext() override;

        // True for a context made with the OffscreenTarget constructor.
        [[nodiscard]] bool IsOffscreen() const
        {
            return m_WindowHandle == nullptr;
        }

        VulkanContext(const VulkanContext&) = delete;
        VulkanContext& operator=(const VulkanContext&) = delete;
        VulkanContext(VulkanContext&&) = delete;
        VulkanContext& operator=(VulkanContext&&) = delete;

        void Init() override;

        // Acquire → record (frame callback when set, clear fallback otherwise)
        // → present. Handles swapchain recreation on resize
        // (VK_ERROR_OUT_OF_DATE_KHR / suboptimal) and skips the frame entirely
        // while the framebuffer is 0-sized (minimised).
        void SwapBuffers() override;

        // The Stage 1.6b render seam (see GraphicsContext). The callback runs
        // inside the global VulkanRendererAPI recording bracket with the
        // acquired swapchain image published as an RHI::ResourceHandle.
        void SetFrameRenderCallback(FrameRenderCallback callback) override
        {
            m_FrameRenderCallback = std::move(callback);
        }

        // SwapBuffers owns acquire/record/submit/present here — one-off
        // presenters (the shader-warmup progress screen) must record through
        // an exchanged frame callback, not GL's immediate-then-swap shape.
        [[nodiscard]] bool DrivesFrameRendering() const override
        {
            return true;
        }

        [[nodiscard]] FrameRenderCallback ExchangeFrameRenderCallback(FrameRenderCallback callback) override
        {
            std::swap(m_FrameRenderCallback, callback);
            return callback;
        }

        // The live context, or null outside a --rhi=vulkan session — the
        // VulkanDevice::Get() pattern. Consumers: the mid-frame flush below.
        [[nodiscard]] static VulkanContext* Get()
        {
            return s_Instance;
        }

        // Renderer::Shutdown delegates its final census until context-owned
        // allocations are freed. Standalone contexts do not own that census.
        void RequestMemoryTrackerShutdown()
        {
            m_MemoryTrackerShutdownRequested = true;
        }

        // #691: submit everything the frame has recorded so far and
        // WAIT for it, then re-enter the recording bracket on the reset
        // command buffer so the frame continues. This is what makes a
        // synchronous mid-frame readback (StorageBuffer::GetData between two
        // dispatches — the fluid solver's body-impulse coupling) read THIS
        // frame's data instead of last frame's: a one-shot submits before the
        // still-recording frame command buffer, in queue-submit order.
        //
        // Returns false (and does nothing) when there is nothing to flush or
        // flushing would be unsound: outside the SwapBuffers frame callback,
        // no live recording, an open occlusion query (a query span cannot
        // cross command buffers), or the backbuffer already written — the
        // acquire semaphore is a binary wait the FINAL submit owns, so a
        // flush containing swapchain-image work would need it first and rob
        // the real submit of it. Callers fall back to the one-shot path
        // (previous-frame data) on false; a full GPU stall on true is the
        // price GL always paid for glGetBufferSubData.
        [[nodiscard]] bool FlushFrameRecordingAndWait();
        // Test-only: the next `count` flushes fail before vkQueueSubmit2, as a
        // rejected submit would, so the discarded-recording path can be driven.
        static void SetFailNextFlushSubmitsForTesting(u32 count);
        [[nodiscard]] static u32 GetPendingFailNextFlushSubmitsForTesting();
        // Test-only: the next `count` accepted flushes report a failed fence
        // wait (VK_ERROR_OUT_OF_HOST_MEMORY) instead of waiting.
        static void SetFailNextFlushWaitsForTesting(u32 count);
        [[nodiscard]] static u32 GetPendingFailNextFlushWaitsForTesting();

        // Ends and submits the current render-graph producer segment without
        // waiting for the GPU, then opens a fresh command buffer for the
        // consumer segment. Staged RHI::GpuFence operations drain onto this
        // producer submit. Only the live SwapBuffers callback may use it;
        // headless device tests intentionally remain one-submit recordings.
        [[nodiscard]] bool SubmitRenderGraphFenceSegment();
        [[nodiscard]] bool CanSubmitRenderGraphFenceSegments() const;

        // --- Async compute batches (issue #808) ---------------------------
        // Begin PARKS the graphics command buffer — open, unsubmitted — and
        // moves recording onto a command buffer from the async compute
        // family's pool. Parking rather than submitting is what gives the
        // queue-family ownership RELEASE halves somewhere to be recorded: the
        // acquire half sits in the compute buffer, its release must sit in the
        // graphics one, and the graphics one has to reach the queue first.
        //
        // End mirrors the transfers back, then submits in the only order that
        // is correct: graphics segment (signalling timeline value N) → compute
        // segment (waiting N, signalling N+1) → a fresh graphics buffer whose
        // submit waits N+1. Returns whether a compute submission was made.
        //
        // Begin returns false — and the caller records the batch inline as
        // before — for every reason the split cannot happen: no compute queue
        // on this device, the lever off, outside the SwapBuffers callback, a
        // parallel-recording region in flight, an open occlusion query.
        // GetAsyncComputeDeclineReason names which; it is a string literal, so
        // the view never dangles.
        // The decline reason when the lever is unset (#1341): a decline by
        // design, which the renderer counts without warning. Compared by
        // address, so rewording it cannot turn the warning back on.
        static constexpr const char* kAsyncComputeNotOptedInReason =
            "not opted in: the graphics queue would wait for the whole batch, so crossing adds idle time without "
            "overlap (#1341); OLO_VK_ASYNC_COMPUTE=1 crosses";
        [[nodiscard]] bool BeginAsyncComputeSegment(u32 batchIndex);
        [[nodiscard]] bool EndAsyncComputeSegment(u32 batchIndex);
        [[nodiscard]] std::string_view GetAsyncComputeDeclineReason() const
        {
            return m_AsyncComputeDeclineReason;
        }
        [[nodiscard]] u32 GetAsyncComputeSubmitCountThisFrame() const
        {
            return m_AsyncComputeSubmitCountThisFrame;
        }
        [[nodiscard]] u32 GetRenderGraphFenceSegmentSubmitCountThisFrame() const
        {
            return m_RenderGraphFenceSegmentSubmitCountThisFrame;
        }
        [[nodiscard]] u32 GetRenderGraphTimelineSignalCountThisFrame() const
        {
            return m_RenderGraphTimelineSignalCountThisFrame;
        }
        [[nodiscard]] u32 GetRenderGraphTimelineWaitCountThisFrame() const
        {
            return m_RenderGraphTimelineWaitCountThisFrame;
        }

        // Swapchain facts the ImGui renderer backend needs at Init (#691):
        // imgui_impl_vulkan bakes the swapchain color format into
        // its pipeline (dynamic rendering) and sizes its per-frame buffers
        // from the image counts. Plain u32s — this header deliberately leaks
        // no Vk types (see the VulkanContextData note above); the format is
        // the VkFormat value, cast back by the Platform-side consumer. All
        // three return 0 while no swapchain exists (minimised).
        [[nodiscard]] u32 GetSwapchainImageCount() const;
        [[nodiscard]] u32 GetSwapchainMinImageCount() const;
        // The format the ENGINE renders the backbuffer in. In an HDR output
        // mode (#1353) that is the RGBA16F composition image, not the
        // presentable image, whose own format GetPresentFormat returns.
        [[nodiscard]] u32 GetSwapchainColorFormat() const;
        [[nodiscard]] u32 GetPresentFormat() const;
        // A presentable image as an RHI handle: what the display is sent. The
        // windowless target's image 0 ends each frame TransferRead, so a test
        // reads the display-encoded frame back through it (#1353).
        [[nodiscard]] RHI::ResourceHandle GetPresentImageHandle(u32 index = 0) const;

        // The fixed bring-up clear colour (classic XNA cornflower blue — instantly
        // recognisable as "a cleared backbuffer", and nothing the GL editor draws).
        static constexpr f32 kClearColor[4] = { 0.392f, 0.584f, 0.929f, 1.0f };

        // Present pacing (#1533): FIFO with vsync on; with it off, MAILBOX
        // where the surface offers it (unthrottled, never tearing), else
        // IMMEDIATE, else FIFO. Recorded here and applied by recreating the
        // swapchain at the top of the next SwapBuffers, never mid-frame: the
        // editor's panels -- the vsync checkbox among them -- draw INSIDE the
        // frame recording SwapBuffers owns.
        void SetVSync(bool enabled) override;

      private:
        void CreateSwapchain();
        void DestroySwapchain();
        void RecreateSwapchain();
        // The windowless mode's stand-in for CreateSwapchain/DestroySwapchain:
        // one image, published through the same SwapchainImages/Views/Handles
        // slots so SwapBuffers indexes it exactly like an acquired image.
        void CreateOffscreenTarget();
        void DestroyOffscreenTarget();

        // --- HDR display output (#1353) -------------------------------------
        // True when the swapchain must be recreated for the display output: a
        // display change, or a preference that now resolves to another mode.
        // A luminance-only change is republished in place and returns false.
        [[nodiscard]] bool DisplayOutputNeedsRecreate();
        // Records the selection, sets the engine's backbuffer format, makes the
        // composition image for an HDR mode, and publishes to DisplayOutput.
        void ApplyDisplayOutput(const DisplayOutputSelection& selection, const DisplayCapabilities& caps);
        // vkSetHdrMetadataEXT for an HDR swapchain, where the device offers it.
        void ApplyHdrMetadata();
        void CreateCompositionTarget();
        void DestroyCompositionTarget();
        // Composition -> the published backbuffer (the acquired image). False,
        // recording nothing, while DisplayEncode.glsl is not Ready.
        [[nodiscard]] bool RecordDisplayEncode();
        /// Creates the display encode's shader and declares its draw to the
        /// pipeline precache; idempotent, called at the start of every frame
        /// of an HDR mode and by the encode itself.
        void PrepareDisplayEncode();

        GLFWwindow* m_WindowHandle;
        OffscreenTarget m_OffscreenTarget{};
        Scope<VulkanContextData> m_Data;
        FrameRenderCallback m_FrameRenderCallback;
        /// Re-entrancy latch — see the nested-present guard in SwapBuffers.
        bool m_InSwapBuffers = false;
        bool m_MemoryTrackerShutdownRequested = false;
        /// The vsync the window asked for, and whether the swapchain was made
        /// with another (SetVSync).
        bool m_VSync = true;
        bool m_PresentModeDirty = false;
        u32 m_RenderGraphFenceSegmentSubmitCountThisFrame = 0;
        u32 m_RenderGraphTimelineSignalCountThisFrame = 0;
        u32 m_RenderGraphTimelineWaitCountThisFrame = 0;
        // --- Async compute (issue #808) --------------------------------
        /// True between BeginAsyncComputeSegment and EndAsyncComputeSegment.
        bool m_AsyncComputeSegmentOpen = false;
        /// Why the last Begin declined. A string literal — never allocated.
        std::string_view m_AsyncComputeDeclineReason;
        u32 m_AsyncComputeSubmitCountThisFrame = 0;

        inline static VulkanContext* s_Instance = nullptr;
    };
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
