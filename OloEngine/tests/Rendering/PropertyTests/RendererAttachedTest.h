#pragma once

// =============================================================================
// RendererAttachedTest — fixture for Functional tests that need to drive a
// real `Scene::OnUpdateRuntime` with the full Renderer3D pipeline attached.
//
// Complements `Functional::FunctionalTest`, which runs headless (no GL
// context, no Renderer::Init). When a test asks "does the editor render
// this scene's components correctly?", headless ticks aren't enough —
// rendering side-effects (mesh visible, light contributes, material
// override applied, etc.) only manifest when Renderer3D is actually
// executing draws.
//
// Lifecycle
// ---------
//   * `SetUpTestSuite` brings up `Renderer::Init(Renderer3D, nullptr)`
//     once per process. The 42-shader pipeline compile is ~25s on a
//     dev box but happens only on the first test in the suite.
//   * Per-test `SetUp` creates a fresh `Scene` with rendering DISABLED.
//     Subclasses override `BuildScene()` to add entities and, when they
//     want the full draw path to run, call `EnableRendering(w, h)`.
//   * Per-test `TearDown` clears the Scene and releases the groom pass's
//     streaming staging, queued, running or completed, and fails the test if any
//     staging is still reserved; the renderer stays initialised for the
//     next test.
//   * `Renderer::Shutdown()` runs once, after ALL tests in the process,
//     from the test `main()` (after RUN_ALL_TESTS) — while the shared GL
//     context is still current. (Doing it at process exit /
//     static-destruction time instead SIGSEGVs: `Renderer3D::s_Data` is a
//     static holding GL handles, and the GL context is gone by then.)
//
// Driving the real render path
// ----------------------------
//   Call `EnableRendering(w, h)` from `BuildScene()` to switch the Scene
//   into 3D mode, size the render-graph targets, and enable rendering.
//   `RunFrames` then drives the entire Renderer3D pipeline. The per-frame
//   tick is wrapped in a `GLStateGuard` (restore policy) so the full
//   pipeline leaves no global GL state behind — a render here cannot
//   corrupt the fixed-function / binding state seen by the next test in
//   the same process. After ticking, `ReadbackComposite()` returns the
//   final composited frame (the same `UIComposite` output the editor
//   viewport displays) for pixel assertions / PNG evidence.
//
// Why a separate fixture from `FunctionalTest`?
// ---------------------------------------------
//   The two axes intentionally diverge:
//     - `FunctionalTest` is *headless* (ADR 0002) — no GL context, faster,
//       parallelisable, runs on WSL. Used for cross-subsystem state
//       contracts (animation × physics × scripting × …).
//     - `RendererAttachedTest` requires a GPU, is much slower per-test,
//       and exists specifically for rendering-side-effect contracts.
//   Tests should pick the cheapest fixture that proves their contract.
//
// Skipping when no GPU available
// ------------------------------
//   Every test using this fixture must begin with `OLO_ENSURE_GPU_OR_SKIP()`.
//   On CI without a usable GL 4.6 context the test is SKIP'd (not failed).
//
// The Vulkan process (#1556)
// --------------------------
//   `OloEngine-Tests --olo-rhi=vulkan` runs this same fixture on Vulkan: the
//   process selects the RHI before any test, and SetUp brings the renderer up
//   on a windowless VulkanContext (TestRenderBackend.h) instead of the GL 4.6
//   context. Each RunFrames / RunEditorFrames tick is one frame of that
//   context's frame bracket, and fails on a Vulkan validation error or an
//   unimplemented-stub hit the way the GL tick fails on a GL error.
//   `ReadbackComposite` reads by RHI handle, so it works on both. A suite runs
//   there only once it overrides `RunsInVulkanProcess()` to return true --
//   readback by RHI handle, evidence named with TestRenderBackend::EvidenceName,
//   no GL call; every other suite skips with the reason. A ported suite's case
//   that is GL-only by nature `GTEST_SKIP()`s in the Vulkan process itself.
//   The Vulkan gate is the device gate: `--olo-require-vulkan` turns its
//   refusal into a failure.
// =============================================================================

#include "OloEnginePCH.h"

#include "RenderPropertyTest.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Core/Timestep.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Scene/Scene.h"

#include <gtest/gtest.h>

#include <functional>
#include <vector>

namespace OloEngine
{
    class EditorCamera;
}

namespace OloEngine::Tests
{
    class RendererAttachedTest : public ::testing::Test
    {
      public:
        // One-time per process: bring up Renderer3D + all 42 production
        // shaders. Idempotent across test-suite invocations because
        // `Renderer::Init` is itself idempotent (handled by ShaderWarmup /
        // Renderer3D's lazy-init guards).
        static void SetUpTestSuite();

        // Tear down the renderer when the test suite finishes. The GL
        // context from RenderPropertyFixture stays alive for the lifetime
        // of the process.
        static void TearDownTestSuite();

        // Is FSR2 usable in this process? Asked through the same factory the
        // pass uses, so the answer cannot disagree with what the pipeline
        // decides. Not a compile-time check: a Windows GL build can still fail
        // at context creation, and Linux never builds FSR2 (cmake/fsr2.cmake).
        [[nodiscard]] static bool TemporalUpscalerUsable();

      protected:
        void SetUp() override;
        void TearDown() override;

        /// Whether this suite runs in the --olo-rhi=vulkan process (#1556). A
        /// suite opts in once its readback goes by RHI handle, its evidence
        /// names carry the backend and it issues no GL call; every other suite
        /// skips there with the reason, so an unported GL call never runs
        /// without a GL context.
        [[nodiscard]] virtual bool RunsInVulkanProcess() const
        {
            return false;
        }

        /// Construct entities. Called once per test, after the Scene is
        /// created and configured for runtime + rendering.
        virtual void BuildScene() = 0;

        /// Tick `count` frames at `dtSeconds` per frame. Each tick is a
        /// full `Scene::OnUpdateRuntime` call, which (with rendering
        /// enabled) drives the entire Renderer3D pipeline. Each tick is
        /// wrapped in a `GLStateGuard` (restore policy) and its GL error
        /// queue is drained afterward, so the render leaves no global GL
        /// state — bindings OR pending errors — behind for the next test
        /// (issue #485). Like `RunEditorFrames`, it does not return while a
        /// foliage regeneration it started is still in flight.
        void RunFrames(u32 count, f32 dtSeconds = 1.0f / 60.0f);

        /// `RunFrames` without the wait: returns after exactly `count` ticks
        /// even with a foliage regeneration in flight. For a test that watches
        /// a staged rebuild through the runtime tick.
        void RunFramesInFlight(u32 count, f32 dtSeconds = 1.0f / 60.0f);

        /// Tick `count` frames through the EDITOR render path
        /// (`Scene::OnUpdateEditor` with the supplied posed `EditorCamera`)
        /// instead of the runtime primary camera. Mirrors `RunFrames`: each
        /// tick is wrapped in a `GLStateGuard` (restore policy) when rendering
        /// is enabled, so a full-pipeline render here leaves no global GL state
        /// behind for the next GPU test in the same process. Use this for
        /// visual tests that need an explicit fly-camera pose — multi-angle
        /// screenshot evidence, etc. — which the single runtime
        /// `CameraComponent` path cannot express.
        ///
        /// A foliage regeneration in flight after the frames is published
        /// before it returns, however many extra frames that takes: with the
        /// task workers running it is asynchronous, and a fixed frame count
        /// made a test's result depend on which suite ran before it. The extra
        /// frames exist only while a rebuild is in flight, when the fixed count
        /// would have read the replaced layers. To watch a rebuild in flight,
        /// use `RunEditorFramesOn`.
        void RunEditorFrames(const EditorCamera& camera, u32 count, f32 dtSeconds = 1.0f / 60.0f);

        /// `RunEditorFrames` for a scene other than the fixture's own, through
        /// the same guarded tick. The caller owns `scene` and has put it into
        /// 3D rendering mode. For a test that changes which scene the renderer
        /// draws between frames (scene ownership, issue #1349).
        void RunEditorFramesOn(Scene& scene, const EditorCamera& camera, u32 count, f32 dtSeconds = 1.0f / 60.0f);

        /// Run GPU work a test issues outside a scene tick -- a compute dispatch
        /// or a recorded upload that production makes inside the frame (e.g.
        /// SnowAccumulationSystem::Update) -- with the tick's hygiene. Inline
        /// on GL; one frame of the windowless context in the Vulkan process,
        /// where work recorded outside the frame bracket is dropped (#1556).
        void RunInFrame(const std::function<void()>& work);

        /// Opt the Scene into the full 3D draw path. Call from `BuildScene()`.
        /// Enables 3D mode, sizes the camera + the Renderer3D render-graph
        /// targets to `width`x`height`, and flips `SetRenderingEnabled(true)`.
        /// After this, `RunFrames` drives the entire pipeline and
        /// `ReadbackComposite()` can read the result back.
        void EnableRendering(u32 width = 256, u32 height = 256);

        /// Resize the render target AFTER `EnableRendering` already brought the
        /// scene into 3D mode — the runtime analogue of the editor's MCP
        /// viewport-override resize block in `EditorLayer::OnUpdate`. Re-sizes
        /// the Scene's viewport-driven cameras and the Renderer3D render-graph
        /// targets, so the next `RunFrames`/`RunEditorFrames` tick — and
        /// `ReadbackComposite()` afterward — produce a composite framebuffer at
        /// the new dimensions. Used to back `McpHeadlessHost::Hooks::SetViewportSize`
        /// (`olo_viewport_set_size`, issue #316 follow-on).
        void ResizeRenderTarget(u32 width, u32 height);

        /// Read back the final composited frame (the render graph's
        /// `UIComposite` RT0 — the same image the editor viewport shows)
        /// into a tightly-packed RGBA8 buffer. Returns false if rendering
        /// was never enabled or the composite framebuffer is unavailable.
        /// `outWidth`/`outHeight` receive the render target dimensions.
        [[nodiscard]] bool ReadbackComposite(std::vector<u8>& outRgba, u32& outWidth, u32& outHeight);

        [[nodiscard]] Scene& GetScene()
        {
            return *m_Scene;
        }
        [[nodiscard]] const Scene& GetScene() const
        {
            return *m_Scene;
        }
        [[nodiscard]] Ref<Scene> GetSceneRef() const
        {
            return m_Scene;
        }
        /// Make `scene` the one `RunFrames` / `RunEditorFrames` / `ResizeRenderTarget`
        /// drive: what a host does when it activates another scene (the lifecycle
        /// soak, #1796). The caller has put it into 3D rendering mode at
        /// `RenderWidth()` x `RenderHeight()`. Null is allowed only on the way out.
        void SetScene(Ref<Scene> scene)
        {
            m_Scene = std::move(scene);
        }
        [[nodiscard]] u32 RenderWidth() const
        {
            return m_RenderWidth;
        }
        [[nodiscard]] u32 RenderHeight() const
        {
            return m_RenderHeight;
        }

        // Default viewport that the renderer renders into. Subclasses
        // can call `SetViewport(w, h)` from `BuildScene` before any tick.
        void SetViewport(u32 width, u32 height);

        // Runs every deferred GPU release now: waits for the device, then runs
        // the FrameResourceManager deletion queue (OpenGL objects) and, in the
        // --olo-rhi=vulkan process, the Vulkan deferred reclaim. TearDown calls
        // it once the test's world is gone (#2108). Not for use inside a frame.
        static void DrainRetiredGpuResources();

      private:
        Ref<Scene> m_Scene;
        bool m_RenderingEnabled = false;
        u32 m_RenderWidth = 0;
        u32 m_RenderHeight = 0;

        // Per-test snapshot of the renderer CONFIGURATION, restored in
        // TearDown, so a test that reconfigures the renderer cannot leak the
        // change into later tests in the same process. A leaked path renders
        // every later visual test through the wrong pipeline, and a leaked PCSS
        // softens every golden shadow after it (FoliageWind / FoliageInteraction,
        // SSIM 0.95 against 0.985), all while GLStateGuard's raw-GL restore
        // reports nothing wrong. The scene-published settings (fog #1533, rain
        // #1502, wind, snow, water) are not snapshotted: they live in
        // RendererSceneState and SetUp and TearDown drop them with
        // Renderer3D::ResetSceneState (#1689).
        // RendererAttachedIsolation.EveryProcessWideSettingsStructIsRestored
        // fails when a configuration accessor is added without a field here.
        struct ProcessWideSettings
        {
            RendererSettings Renderer{};
            PostProcessSettings PostProcess{};
            ShadowSettings Shadow{}; // lives on the ShadowMap, not on Renderer3D
        };
        ProcessWideSettings m_SavedSettings{};

        // TestRenderBackend::CallsDroppedOutsideAFrame() when SetUp reached
        // BuildScene; TearDown fails the test if it has grown (see there).
        u64 m_CallsDroppedAtSetUp = 0;
        bool m_CallsDroppedArmed = false;
        bool m_SettingsSnapshotted = false;
    };
} // namespace OloEngine::Tests
