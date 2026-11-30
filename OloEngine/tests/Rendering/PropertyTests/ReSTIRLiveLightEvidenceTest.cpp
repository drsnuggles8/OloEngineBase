// OLO_TEST_LAYER: integration
//
// =============================================================================
// ReSTIRLiveLightEvidenceTest.cpp — issue #1897.
//
// A ReSTIR frame must not depend on how many lights EARLIER scenes in the
// process had. GPU Scene's light slot table only grows: a scene's lights append
// past the slots an earlier scene's lights are still retiring from, so the slot
// count is the process's high-water mark. ReSTIR DI's candidate draw and ReSTIR
// GI's bounce-vertex NEE picked a light uniformly over that slot range, treating
// a dead slot as a rejected draw. After a many-light scene every draw was
// diluted by dead slots, and the reuse chain turned that into a visibly
// different image: a stronger, noisier, wider bounce. The DI+GI render-scale
// cell failed after the two virtual shadow map suites (32 slots for 4 lights).
// The tiers now draw from GPUScene::GetLiveLightSlots.
//
// The test is the negative control that found it, kept as the regression:
//   A   the DI+GI scene, captured from the start of a sampling sequence;
//   A'  the same capture again: what the renderer moves on its own;
//   B   the same capture after 60 short-lived lights grew the slot range to 64
//       and were destroyed again.
// B must sit within A-to-A' noise of A'. Before the fix the warm pool alone
// moved by 15-25 % of its pixels.
//
// Vulkan with hardware ray queries only: the tiers exist nowhere else.
// Evidence: OloEditor/assets/tests/visual/ReSTIRLiveLights_Vulkan_Deferred_{Before,AfterManyLights}.png.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/GPUScene/GPUScene.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Passes/ReSTIRDIPass.h"
#include "OloEngine/Renderer/Passes/ReSTIRGIPass.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <glm/glm.hpp>
#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kWidth = 640;
        constexpr u32 kHeight = 400;
        constexpr f32 kCaptureTime = 4.0f;
        // The temporal and spatial reuse rebuild after each sequence reset.
        constexpr u32 kSettleFrames = 16;
        // Lights the earlier "scene" adds and removes: more than the 32 slots
        // the two virtual shadow map suites left behind.
        constexpr u32 kTransientLights = 60;
        // A channel moved by more than this counts a pixel as moved.
        constexpr int kMovedThreshold = 8;

        // Mean absolute difference per RGB channel, 0-255.
        [[nodiscard]] f64 MeanAbsDiff(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            f64 sum = 0.0;
            sizet samples = 0;
            for (sizet i = 0; i + 3 < a.size() && i + 3 < b.size(); i += 4)
            {
                for (sizet c = 0; c < 3; ++c)
                    sum += std::abs(static_cast<f64>(a[i + c]) - static_cast<f64>(b[i + c]));
                samples += 3;
            }
            return samples > 0 ? sum / static_cast<f64>(samples) : 0.0;
        }

        [[nodiscard]] u32 PixelsMoved(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            u32 moved = 0;
            for (sizet i = 0; i + 3 < a.size() && i + 3 < b.size(); i += 4)
            {
                int worst = 0;
                for (sizet c = 0; c < 3; ++c)
                    worst = std::max(worst, std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])));
                if (worst > kMovedThreshold)
                    ++moved;
            }
            return moved;
        }
    } // namespace

    class ReSTIRLiveLightEvidenceTest : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        // The DI+GI render-scale cell's scene: a floor, two cubes, a sun, a
        // warm lamp, and two dim lamps that put ReSTIR DI over its
        // one-candidate budget.
        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            Scene& scene = GetScene();
            scene.SetLightGizmosVisible(false);
            scene.SetGridVisible(false);
            scene.SetWorldAxisHelperVisible(false);

            const auto addMesh = [&scene](const char* name, const glm::vec3& at, const glm::vec3& scale,
                                          const glm::vec3& color)
            {
                Entity e = scene.CreateEntity(name);
                auto& tc = e.GetComponent<TransformComponent>();
                tc.Translation = at;
                tc.Scale = scale;
                auto& mc = e.AddComponent<MeshComponent>();
                mc.m_Primitive = MeshPrimitive::Cube;
                if (const Ref<Mesh> mesh = MeshPrimitives::CreateCube())
                    mc.m_MeshSource = mesh->GetMeshSource();
                auto& mat = e.AddComponent<MaterialComponent>();
                mat.m_Material.SetBaseColorFactor(glm::vec4(color, 1.0f));
                mat.m_Material.SetMetallicFactor(0.0f);
                mat.m_Material.SetRoughnessFactor(0.9f);
            };
            addMesh("Floor", { 0.0f, -0.55f, 0.0f }, { 14.0f, 0.1f, 10.0f }, glm::vec3(0.35f));
            addMesh("RedCube", { -2.6f, 0.0f, -1.2f }, glm::vec3(1.0f), { 0.85f, 0.05f, 0.04f });
            addMesh("BlueCube", { 2.4f, 0.0f, 1.3f }, glm::vec3(1.0f), { 0.04f, 0.10f, 0.90f });

            Entity sun = scene.CreateEntity("Sun");
            auto& dl = sun.AddComponent<DirectionalLightComponent>();
            dl.m_Direction = glm::normalize(glm::vec3(-0.3f, -1.0f, -0.4f));
            dl.m_Color = glm::vec3(1.0f);
            dl.m_Intensity = 1.2f;

            Entity lamp = scene.CreateEntity("Lamp");
            lamp.GetComponent<TransformComponent>().Translation = { 1.2f, 0.3f, -2.0f };
            auto& pl = lamp.AddComponent<PointLightComponent>();
            pl.m_Color = { 1.0f, 0.55f, 0.15f };
            pl.m_Intensity = 25.0f;
            pl.m_Range = 2.5f;

            for (const glm::vec3& at : { glm::vec3(-6.0f, 2.0f, 14.0f), glm::vec3(6.0f, 2.0f, 14.0f) })
            {
                Entity extra = scene.CreateEntity("BudgetLamp");
                extra.GetComponent<TransformComponent>().Translation = at;
                auto& budget = extra.AddComponent<PointLightComponent>();
                budget.m_Color = glm::vec3(0.2f, 0.3f, 1.0f);
                budget.m_Intensity = 0.5f;
                budget.m_Range = 1.0f;
            }
        }

        [[nodiscard]] static EditorCamera Camera()
        {
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose({ 0.0f, 6.5f, 7.5f }, 0.0f, 0.72f);
            return camera;
        }

        // One capture from the start of a sampling sequence, so two captures
        // draw the same random numbers and differ only by what they sample.
        void Capture(std::vector<u8>& out)
        {
            Renderer3D::ResetFrameSequences();
            RunEditorFrames(Camera(), kSettleFrames);

            const ReSTIRDIPass* di = Renderer3D::GetReSTIRDIPass();
            ASSERT_NE(di, nullptr);
            ASSERT_TRUE(di->GetStats().Active) << "ReSTIR DI stood down: " << ToString(di->GetStats().Fallback);
            const ReSTIRGIPass* gi = Renderer3D::GetReSTIRGIPass();
            ASSERT_NE(gi, nullptr);
            ASSERT_TRUE(gi->GetStats().Active) << "ReSTIR GI stood down: " << ToString(gi->GetStats().Fallback);

            auto fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
            if (!fb)
                fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::ToneMapColor);
            ASSERT_TRUE(fb) << "No composited framebuffer";
            ReadbackRgba8(fb->GetColorAttachmentHandle(0), kWidth, kHeight, out);
            ASSERT_EQ(out.size(), static_cast<sizet>(kWidth) * kHeight * 4u);
        }

        // Readback rows are GL order (bottom first); the PNG is written top first.
        static void Save(const std::string& name, const std::vector<u8>& rgba)
        {
            const std::filesystem::path dir = std::filesystem::path("assets") / "tests" / "visual";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string path =
                (dir / (TestRenderBackend::EvidenceName("ReSTIRLiveLights") + name + ".png")).string();
            std::vector<u8> flipped(rgba.size());
            const sizet rowBytes = static_cast<sizet>(kWidth) * 4u;
            for (u32 row = 0; row < kHeight; ++row)
                std::copy_n(rgba.data() + static_cast<sizet>(row) * rowBytes, rowBytes,
                            flipped.data() + static_cast<sizet>(kHeight - 1u - row) * rowBytes);
            EXPECT_NE(::stbi_write_png(path.c_str(), static_cast<int>(kWidth), static_cast<int>(kHeight), 4,
                                       flipped.data(), static_cast<int>(rowBytes)),
                      0)
                << path;
        }
    };

    TEST_F(ReSTIRLiveLightEvidenceTest, LightsAnEarlierSceneHadDoNotChangeTheFrame)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (!TestRenderBackend::IsVulkanProcess() || !RenderCommand::SupportsRayTracing())
            GTEST_SKIP() << "ReSTIR DI and GI need --olo-rhi=vulkan and hardware ray queries";

        struct ScopedMockTime
        {
            explicit ScopedMockTime(f32 t)
            {
                Time::SetMockTime(t);
            }
            ~ScopedMockTime()
            {
                Time::ClearMockTime();
            }
            ScopedMockTime(const ScopedMockTime&) = delete;
            ScopedMockTime& operator=(const ScopedMockTime&) = delete;
        } const mockTime(kCaptureTime);

        auto& settings = Renderer3D::GetRendererSettings();
        settings.Path = RenderingPath::Deferred;
        settings.Deferred.MSAASampleCount = 1u;
        Renderer3D::ApplyRendererSettings();

        auto& postProcess = Renderer3D::GetPostProcessSettings();
        struct ScopedTiers
        {
            explicit ScopedTiers(PostProcessSettings& live)
                : Live(live), DI(live.ReSTIRDI), GI(live.ReSTIRGI)
            {
            }
            PostProcessSettings& Live;
            ReSTIRDISettings DI;
            ReSTIRGISettings GI;
            ~ScopedTiers()
            {
                Live.ReSTIRDI = DI;
                Live.ReSTIRGI = GI;
            }
            ScopedTiers(const ScopedTiers&) = delete;
            ScopedTiers& operator=(const ScopedTiers&) = delete;
        } const scopedTiers(postProcess);
        postProcess.ReSTIRDI.Enabled = true;
        // One candidate and no margin: the scene's three lamps engage it.
        postProcess.ReSTIRDI.InitialCandidates = 1u;
        postProcess.ReSTIRDI.EngagementMargin = 0u;
        postProcess.ReSTIRGI.Enabled = true;

        std::vector<u8> before;
        Capture(before);
        if (HasFatalFailure())
            return;
        std::vector<u8> control;
        Capture(control);
        if (HasFatalFailure())
            return;
        const GPUScene& gpuScene = Renderer3D::GetGPUScene();
        const auto liveLights = static_cast<u32>(gpuScene.GetLiveLightSlots().size());
        ASSERT_EQ(liveLights, 4u) << "sun, lamp and two budget lamps";

        // The earlier scene: many lights, live for a few frames, then gone.
        {
            std::vector<Entity> transient;
            for (u32 i = 0; i < kTransientLights; ++i)
            {
                Entity e = GetScene().CreateEntity("TransientLamp");
                e.GetComponent<TransformComponent>().Translation = { 100.0f + static_cast<f32>(i), 50.0f, 100.0f };
                auto& pl = e.AddComponent<PointLightComponent>();
                pl.m_Intensity = 0.01f;
                pl.m_Range = 0.5f;
                transient.push_back(e);
            }
            RunEditorFrames(Camera(), 3u);
            for (Entity& e : transient)
                GetScene().DestroyEntity(e);
            RunEditorFrames(Camera(), 5u);
        }
        // The premise: the slot range kept the transient lights' slots, and
        // only the scene's own lights are live.
        ASSERT_GE(gpuScene.GetLightSlotCount(), liveLights + kTransientLights);
        ASSERT_EQ(gpuScene.GetLiveLightSlots().size(), liveLights);

        std::vector<u8> after;
        Capture(after);
        if (HasFatalFailure())
            return;
        Save("Deferred_Before", before);
        Save("Deferred_AfterManyLights", after);

        const f64 noise = MeanAbsDiff(before, control);
        const f64 drift = MeanAbsDiff(control, after);
        const u32 noisePixels = PixelsMoved(before, control);
        const u32 driftPixels = PixelsMoved(control, after);
        std::cout << "[ReSTIRLiveLights] " << gpuScene.GetLightSlotCount() << " slots for " << liveLights
                  << " live lights: control mean |d| " << noise << " (" << noisePixels << " px), after mean |d| "
                  << drift << " (" << driftPixels << " px)\n";

        // Within twice the renderer's own capture-to-capture movement, with a
        // floor for a renderer that repeats a frame exactly.
        EXPECT_LE(drift, std::max(2.0 * noise, 0.05))
            << "the frame moved after an earlier scene's lights came and went";
        EXPECT_LE(driftPixels, std::max(2u * noisePixels, 50u));
    }
} // namespace OloEngine::Tests
