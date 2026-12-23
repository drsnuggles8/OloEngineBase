#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Templates/Function.h"
#include "OloEngine/Core/FramePacer.h"
#include "OloEngine/Core/LayerStack.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Core/Timestep.h"
#include "OloEngine/Core/WindowMode.h"
#include "OloEngine/Events/Event.h"
#include "OloEngine/Events/ApplicationEvent.h"
#include "OloEngine/Renderer/RendererTypes.h"

#include <memory>
#include <string_view>

#ifndef OLO_HEADLESS
#include "OloEngine/Core/Window.h"
#include "OloEngine/ImGui/ImGuiLayer.h"
#include "OloEngine/Renderer/Renderer.h"
#else
// Minimal forward declarations for headless translation units.
// The class layout is unchanged — only heavy #includes are skipped.
namespace OloEngine
{
    class Window;
    class ImGuiLayer;
} // namespace OloEngine
#endif

int main(int argc, char** argv);

namespace OloEngine
{
    struct ApplicationCommandLineArgs
    {
        int Count = 0;
        char** Args = nullptr;

        const char* operator[](const int index) const
        {
            OLO_CORE_ASSERT(index < Count);
            return Args[index];
        }

        // True if `flag` appears among the arguments (argv[0] / program name is
        // skipped). Used to detect mode-switch flags like `--smoke-test`.
        [[nodiscard]] bool Contains(std::string_view flag) const
        {
            for (int i = 1; i < Count; ++i)
            {
                if (Args[i] != nullptr && flag == Args[i])
                {
                    return true;
                }
            }
            return false;
        }
    };

    // Number of update ticks a `--smoke-test` launch runs before it auto-closes
    // with EXIT_SUCCESS. A handful of ticks proves the main loop actually
    // advances past construction while keeping the CI launch check fast.
    inline constexpr u32 SmokeTestTickCount = 3;

    struct ApplicationSpecification
    {
        std::string Name = "OloEngine Application";
        std::string WorkingDirectory;
        ApplicationCommandLineArgs CommandLineArgs;
        RendererType PreferredRenderer = RendererType::Renderer2D;
        bool IsHeadless = false;
        bool IsEditor = false;
        // How the window is created (issue #1759). OloRuntime sets these from the player's
        // settings so a fullscreen game never opens as a window first; the editor keeps the
        // windowed default.
        WindowMode InitialWindowMode = WindowMode::Windowed;
        u32 InitialWindowWidth = 1280;
        u32 InitialWindowHeight = 720;
        // The video mode an ExclusiveFullscreen start asks for (WindowProps::FullscreenMode):
        // a zero size is the desktop's mode.
        VideoMode InitialFullscreenMode{};
        u32 HeadlessTickRate = 60; // Hz — only used when IsHeadless == true

        // When > 0, the app runs in launch-smoke-test mode: it performs full
        // startup (DLL load, subsystem init), runs this many ticks, then closes
        // cleanly (EXIT_SUCCESS). 0 = normal run with no auto-close. See the
        // `--smoke-test` handling in each app's CreateApplication.
        u32 SmokeTestTickLimit = 0;
        bool HideWindow = false; // Noninteractive tools that still need a graphics context.
        // The F3 debug overlay and the F4 performance window. OloRuntime turns them off in a
        // packaged game unless --debug-overlays asks for them.
        bool DebugOverlays = true;

        // Debug editors opt in by default. Runtime, server and direct test hosts
        // leave the agent off unless --mono-debug was explicitly supplied.
        [[nodiscard]] bool ShouldEnableMonoDebugging() const;
    };

    class Application
    {
      public:
        explicit Application(ApplicationSpecification specification);
        virtual ~Application();

        void OnEvent(Event& e);

        void PushLayer(std::unique_ptr<Layer> layer);
        void PushOverlay(std::unique_ptr<Layer> layer);
        void PopLayer(Layer* layer);
        void PopOverlay(Layer* layer);

        // Called on the game thread. Run the job at the start of the next
        // rendered frame, inside the graphics recording bracket on Vulkan.
        void EnqueueFrameWork(TFunction<void()> work);

        [[nodiscard("Store this!")]] Window& GetWindow()
        {
            return *m_Window;
        }

        // True while the window is minimized. Load-bearing well beyond bookkeeping:
        // Run() skips the ENTIRE layer OnUpdate / OnImGuiRender / render block while
        // this is set, so nothing that lives in a layer tick advances — no frame
        // counter, no queued-work drain, no redraw. Anything reporting on whether the
        // application is making progress has to consult it (issue #607).
        //
        // Named "IsIconified" rather than "IsMinimized" on purpose: <winuser.h>
        // defines IsMinimized as a MACRO, which Platform/Windows/PostWindowsApi.h
        // already has to #undef. A method by that name would be silently rewritten in
        // any TU that included the Windows headers without that cleanup.
        [[nodiscard("Store this!")]] bool IsIconified() const noexcept
        {
            return m_Minimized;
        }

        [[nodiscard("Store this!")]] static Application& Get()
        {
            return *s_Instance;
        }

        [[nodiscard("Store this!")]] static Application* TryGet()
        {
            return s_Instance;
        }

        void Close();
        void CancelClose();
        // Loading checkpoints can run inside a render pass. Handle close
        // immediately, but defer graph resize to the next frame boundary.
        [[nodiscard]] bool PumpLoadingEvents();
        [[nodiscard]] bool IsRecordingFrame() const
        {
            return m_FrameLayersInProgress;
        }
        [[nodiscard]] bool IsRunning() const
        {
            return m_Running;
        }

        // Close because the app cannot do what it was started to do (the project
        // it was pointed at cannot be opened, issue #1731). Logs `reason` as an
        // error, writes it to stderr, and makes the process exit with
        // EXIT_FAILURE, so a launcher or a CI step sees the failure instead of a
        // clean exit that did nothing. Never blocks on a dialog
        // (Core/Interactivity.h).
        void CloseWithFailure(std::string_view reason);

        // EXIT_SUCCESS unless CloseWithFailure was called. Read by main().
        [[nodiscard("Store this!")]] int GetExitCode() const
        {
            return m_ExitCode;
        }

        [[nodiscard("Store this!")]] ImGuiLayer* GetImGuiLayer()
        {
            return m_ImGuiLayer;
        }

        [[nodiscard("Store this!")]] const ApplicationSpecification& GetSpecification() const
        {
            return m_Specification;
        }

        [[nodiscard("Store this!")]] bool IsHeadless() const
        {
            return m_Specification.IsHeadless;
        }

        // True if this app was launched in `--smoke-test` mode (auto-closes
        // after SmokeTestTickLimit ticks). See main() in EntryPoint.h.
        [[nodiscard("Store this!")]] bool IsSmokeTest() const
        {
            return m_Specification.SmokeTestTickLimit > 0;
        }

        // True only when a smoke test is active AND the run loop has completed
        // the configured number of ticks. If the app closed earlier (e.g. a
        // layer aborted startup), this is false and main() reports the launch as
        // failed. The explicit SmokeTestTickLimit > 0 check means this is safe to
        // call in any mode — it never reports "passed" for a normal (non-smoke)
        // run, where the limit is 0.
        [[nodiscard("Store this!")]] bool SmokeTestPassed() const
        {
            return m_Specification.SmokeTestTickLimit > 0 &&
                   m_SmokeTestTicksCompleted >= m_Specification.SmokeTestTickLimit;
        }

        [[nodiscard("Store this!")]] static const std::filesystem::path& GetStartupWorkingDirectory()
        {
            return s_StartupWorkingDirectory;
        }

        [[nodiscard("Store this!")]] f32 GetTimeScale() const
        {
            return m_TimeScale;
        }

        // Canonical simulation timestep, in seconds. The deterministic windowed
        // loop advances gameplay + physics in discrete steps of this size via a
        // frame-delta accumulator (Scene::OnUpdateRuntimeFixed), so a run is
        // frame-rate-independent and reproducible (issue #452); rendering still
        // happens once per displayed frame. 60 Hz matches JoltScene's internal
        // fixed step and the Functional-test harness default.
        [[nodiscard("Store this!")]] f32 GetFixedTimeStep() const
        {
            return m_FixedTimeStep;
        }

        // Seed for the deterministic gameplay RNG stream (the game-thread
        // RandomUtils generator). Stored here and applied by Scene::OnRuntimeStart
        // at every Play / runtime launch, so the same seed plus the same inputs
        // reproduce a run. The default is a fixed constant, so runs are
        // deterministic out of the box; set a per-session seed for roguelike-style
        // variety. Takes effect at the next OnRuntimeStart (it does not re-seed
        // mid-run — the RNG is thread_local, so an eager seed would only touch the
        // calling thread).
        void SetRandomSeed(u64 seed);
        // Golden-ratio-derived constant; an arbitrary but fixed default so runs
        // are reproducible without an explicit SetRandomSeed call. Public: a
        // scene started with no Application (a renderer-attached test, a tool)
        // runs on this seed too.
        static constexpr u64 kDefaultRandomSeed = 0x9E3779B97F4A7C15ULL;
        [[nodiscard("Store this!")]] u64 GetRandomSeed() const
        {
            return m_RandomSeed;
        }

        [[nodiscard("Store this!")]] f32 GetUnscaledDeltaTime() const
        {
            return m_UnscaledDeltaTime;
        }

        // Frame-rate limiter (issue #456). 0 disables the cap; any positive value
        // is the target FPS the windowed loop paces itself to (off / 60 / 120 /
        // 144 / custom). Composes with vsync — the limiter only sleeps for time
        // vsync didn't already consume, so it never double-throttles.
        void SetFrameRateCap(u32 fps)
        {
            m_FramePacer.SetTargetFPS(fps);
        }
        [[nodiscard("Store this!")]] u32 GetFrameRateCap() const
        {
            return m_FramePacer.GetTargetFPS();
        }

        // EMA smoothing weight for the frame delta handed to layers, in (0, 1].
        // 1.0 (default) disables smoothing; smaller values smooth more heavily.
        void SetFrameTimeSmoothing(f32 alpha)
        {
            m_FramePacer.SetSmoothingFactor(alpha);
        }
        [[nodiscard("Store this!")]] f32 GetFrameTimeSmoothing() const
        {
            return m_FramePacer.GetSmoothingFactor();
        }

        // The EMA-smoothed frame delta (seconds), unscaled by time scale. Equals
        // the raw delta when smoothing is disabled. This is the value the loop
        // feeds to Layer::OnUpdate (after clamping + time scale).
        [[nodiscard("Store this!")]] f32 GetSmoothedDeltaTime() const
        {
            return m_FramePacer.GetSmoothedDelta();
        }

        [[nodiscard("Store this!")]] PerformanceProfiler* GetPerformanceProfiler()
        {
            return &m_PerformanceProfiler;
        }

        [[nodiscard("Store this!")]] const std::unordered_map<std::string, PerFrameData>& GetProfilerPreviousFrameData() const
        {
            return m_PerformanceProfiler.GetPreviousFrameData();
        }
        void SetTimeScale(f32 scale)
        {
            if (!std::isfinite(scale))
            {
                scale = 1.0f;
            }
            m_TimeScale = std::max(0.0f, scale);
        }

        // Keep the window responsive during long-running init tasks (e.g. shader compilation).
        // Safe to call even if no window exists yet.
        static void KeepWindowAlive();

        // Call during loading to poll events and show progress in the title bar.
        static void ReportLoadingProgress(u32 current, u32 total, std::string_view label);

      private:
        void Run();
        void RunHeadless();
        bool OnWindowClose(WindowCloseEvent const& e);
        bool OnWindowResize(WindowResizeEvent const& e);

        // The frame's layer work — layer OnUpdate (which is where the render
        // graph executes) plus the ImGui phase. On GL this runs inline in
        // Run(); on a backend that owns frame recording (Vulkan) it runs
        // INSIDE the swap path's command-buffer bracket, driven by
        // GraphicsContext::SetFrameRenderCallback (#691). Returns
        // false when the frame was declined (minimized / zero-area / no
        // renderer), which is the seam's "fall back to the clear frame".
        bool RenderFrameLayers(Timestep timestep);

      private:
        ApplicationSpecification m_Specification;
        Scope<Window> m_Window;
        ImGuiLayer* m_ImGuiLayer = nullptr;
        bool m_Running = true;
        int m_ExitCode = 0; // EXIT_SUCCESS; see CloseWithFailure
        bool m_Minimized = false;
        LayerStack m_LayerStack;
        TArray<TFunction<void()>> m_FrameWork;
        static constexpr f32 s_MaxTimestep = 0.25f;
        f32 m_LastFrameTime = 0.0f;
        f32 m_TimeScale = 1.0f;
        f32 m_UnscaledDeltaTime = 0.0f;
        f32 m_FixedTimeStep = 1.0f / 60.0f;
        u64 m_RandomSeed = kDefaultRandomSeed;
        u32 m_SmokeTestTicksCompleted = 0; // see SmokeTestTickLimit / IsSmokeTest
        // True when the graphics context records the frame itself and the
        // layer work has been handed to its frame-render callback (Vulkan).
        bool m_BackendDrivesFrameRendering = false;
        // Re-entrancy latch for RenderFrameLayers — see its definition.
        bool m_FrameLayersInProgress = false;
        bool m_PumpingLoad = false;
        bool m_DeferredLoadResize = false;
        // False until Run() begins. The frame-render callback must decline
        // every swap before that: the engine PRESENTS during startup (the
        // shader-warmup progress screen swaps once per compiled shader, from
        // inside a layer's OnAttach), and driving the layer stack from there
        // would run OnUpdate on layers that are still attaching.
        bool m_FrameLoopStarted = false;
        // The timestep the pending callback should use — set just before
        // SwapBuffers, consumed inside it. Same thread, no lifetime concern.
        Timestep m_PendingFrameTimestep{ 0.0f };
        FramePacer m_FramePacer; // frame-rate cap + delta smoothing (#456)
        PerformanceProfiler m_PerformanceProfiler;

      private:
        static Application* s_Instance;
        static std::filesystem::path s_StartupWorkingDirectory;
        friend int ::main(int argc, char** argv);
    };

    // To be defined in CLIENT
    Application* CreateApplication(ApplicationCommandLineArgs args);

} // namespace OloEngine
