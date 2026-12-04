// OLO_TEST_LAYER: L8
// =============================================================================
// DynamicRenderScaleEvidenceTest.cpp — the dynamic render scale on every
// raster path (issue #1537).
//
// Renderer3D::SetRenderScale keeps every display-sized target and draws the
// frame into its [0, render) corner. Deferred used to write its G-Buffer at
// full size and read every screen-space input through [0, 1] UVs, so the
// corner held a quarter of a full-size frame. This renders one scene on
// {Forward, Forward+, Deferred, Deferred MSAA 4} at scales {1.0, 0.75, 0.5}
// and measures, in the rendered corner, three subjects against the same
// path's scale-1.0 frame: a red cube and a blue cube (geometry framing), and
// the warm pool a point light throws on the floor (the light-cluster lookup,
// which maps a fragment to its cluster through the rendered extent). Each
// must sit at native * scale with native * scale^2 of the area.
//
// Two more Deferred cells run the hybrid tiers (issue #1823): ReSTIR DI with
// GI, and ReSTIR DI with PT. DI owns the point light when it engages, so the
// pool is lit at the shading points DI reconstructs from the G-Buffer; a
// reconstruction from texture uv as if it were frame uv puts the pool where
// the full frame had it. Those cells need --olo-rhi=vulkan and hardware ray
// queries, and fail unless every requested tier reports itself active.
//
// A green virtual-geometry sphere (issue #1822) sits beside the cubes. It
// draws only on Deferred, through VirtualGeometryPass's own raster chain, and
// is measured there like the cubes. A second test checks the cluster cut: the
// cull sizes its projected error and its hardware/software split by the
// pixels it draws, so the cut at scale 0.5 with a 1 px threshold must equal
// the native cut at 2 px, cluster for cluster.
//
// Evidence: OloEditor/assets/tests/visual/DynamicRenderScale_<Backend>_<Path>_Scale<NN>.png,
// the rendered corner, top row first. Runs in the Vulkan process too
// (RunsInVulkanProcess), so each cell has a GL and a Vulkan artefact.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"
#include "TestTempDir.h"
#include "Rendering/VirtualMeshFixtures.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Project/Project.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/Passes/ReSTIRDIPass.h"
#include "OloEngine/Renderer/Passes/ReSTIRGIPass.h"
#include "OloEngine/Renderer/Passes/ReSTIRPTPass.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <glm/glm.hpp>
#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr u32 kWidth = 640;
        constexpr u32 kHeight = 400;
        constexpr f32 kCaptureTime = 4.0f;
        constexpr u32 kSettleFrames = 3;
        constexpr u32 kPixelFloor = 60;
        // The hybrid tiers resample over frames; this many let the temporal
        // reuse converge after the scale change drops their history.
        constexpr u32 kHybridSettleFrames = 16;

        struct ScaleCase
        {
            RenderingPath Path;
            u32 DeferredSamples;
            const char* Name;
            bool ReSTIRDI = false;
            bool ReSTIRGI = false;
            bool ReSTIRPT = false;

            [[nodiscard]] bool Hybrid() const
            {
                return ReSTIRDI || ReSTIRGI || ReSTIRPT;
            }
        };

        struct Blob
        {
            u32 Count = 0;
            f64 X = 0.0;
            f64 Y = 0.0;
        };

        // The rendered corner, top row first.
        struct Frame
        {
            u32 Width = 0;
            u32 Height = 0;
            std::vector<u8> Rgba;
        };

        [[nodiscard]] bool IsRed(const u8* p)
        {
            return p[0] > 70 && p[0] > 2 * p[1] && p[0] > 2 * p[2];
        }
        [[nodiscard]] bool IsBlue(const u8* p)
        {
            return p[2] > 70 && p[2] > 2 * p[0] && p[2] > p[1] + 30;
        }
        // The virtual sphere. The warm pool fails it on red, the grey floor on
        // the margins.
        [[nodiscard]] bool IsGreen(const u8* p)
        {
            return p[1] > 70 && p[1] > 2 * p[0] && p[1] > p[2] + 30;
        }
        // The point light's warm pool on the grey floor, (198, 176, 133) at its
        // centre: bright, warm, green close to red. The red cube fails the
        // green test, the blue cube and the grey floor the warmth tests.
        [[nodiscard]] bool IsWarmPool(const u8* p)
        {
            return p[0] > 140 && p[0] > p[2] + 30 && p[1] > p[2] + 15 && p[1] * 10 > p[0] * 7;
        }

        template<typename Pred>
        [[nodiscard]] Blob Measure(const Frame& f, Pred pred)
        {
            Blob b;
            f64 sx = 0.0;
            f64 sy = 0.0;
            for (u32 y = 0; y < f.Height; ++y)
            {
                for (u32 x = 0; x < f.Width; ++x)
                {
                    if (pred(&f.Rgba[(static_cast<sizet>(y) * f.Width + x) * 4u]))
                    {
                        ++b.Count;
                        sx += x;
                        sy += y;
                    }
                }
            }
            if (b.Count > 0)
            {
                b.X = sx / b.Count;
                b.Y = sy / b.Count;
            }
            return b;
        }

        // A subject at native * scale: near the scaled centroid and inside a
        // band around the scaled area (UpscaleFramingEvidenceTest's rule).
        [[nodiscard]] std::string CompareScaled(const char* name, const Blob& native, const Blob& got, f64 scale)
        {
            std::string failures;
            const f64 expectedCount = static_cast<f64>(native.Count) * scale * scale;
            const f64 ratio = static_cast<f64>(got.Count) / std::max(expectedCount, 1.0);
            if (got.Count == 0u || ratio < 0.70 || ratio > 1.35)
            {
                failures += std::string(name) + ": " + std::to_string(got.Count) + " px, expected about " +
                            std::to_string(expectedCount) + "\n";
            }
            const f64 expectedX = ((native.X + 0.5) * scale) - 0.5;
            const f64 expectedY = ((native.Y + 0.5) * scale) - 0.5;
            const f64 moved = std::hypot(got.X - expectedX, got.Y - expectedY);
            if (moved > 1.5 + (1.0 / scale))
            {
                failures += std::string(name) + ": centroid (" + std::to_string(got.X) + ", " + std::to_string(got.Y) +
                            ") vs expected (" + std::to_string(expectedX) + ", " + std::to_string(expectedY) +
                            "), off by " + std::to_string(moved) + " px\n";
            }
            return failures;
        }

        struct ScopedRenderScale
        {
            explicit ScopedRenderScale(f32 scale)
                : m_Saved(Renderer3D::GetRenderScale())
            {
                Renderer3D::SetRenderScale(scale);
            }
            ~ScopedRenderScale()
            {
                Renderer3D::SetRenderScale(m_Saved);
            }
            ScopedRenderScale(const ScopedRenderScale&) = delete;
            ScopedRenderScale& operator=(const ScopedRenderScale&) = delete;

          private:
            f32 m_Saved;
        };

        // AssetManager::AddMemoryOnlyAsset needs an active project; mount a
        // throwaway one, as VirtualGeometryVisualEvidenceTest does.
        void EnsureAssetProject()
        {
            if (Project::GetActive() && Project::HasAssetManager())
                return;
            std::error_code ec;
            const fs::path projectDir = TempDir("project");
            fs::create_directories(projectDir / "Assets", ec);
            ASSERT_FALSE(ec) << "failed to create temp project dir";
            {
                std::ofstream proj(projectDir / "Evidence.oloproj");
                proj << "Project:\n"
                        "  Name: DynamicRenderScaleEvidence\n"
                        "  StartScene: \"\"\n"
                        "  AssetDirectory: \"Assets\"\n"
                        "  ScriptModulePath: \"\"\n";
            }
            ASSERT_TRUE(Project::Load(projectDir / "Evidence.oloproj"));
            auto assetManager = Ref<EditorAssetManager>::Create();
            assetManager->Initialize(false);
            Project::SetAssetManager(assetManager);
        }
    } // namespace

    class DynamicRenderScaleEvidenceTest : public RendererAttachedTest, public ::testing::WithParamInterface<ScaleCase>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnsureAssetProject();
            ASSERT_FALSE(HasFatalFailure());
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
            // Off-centre on purpose: a frame drawn at the wrong scale moves an
            // off-centre subject a long way.
            addMesh("RedCube", { -2.6f, 0.0f, -1.2f }, glm::vec3(1.0f), { 0.85f, 0.05f, 0.04f });
            addMesh("BlueCube", { 2.4f, 0.0f, 1.3f }, glm::vec3(1.0f), { 0.04f, 0.10f, 0.90f });

            if (DrawsVirtualGeometry())
            {
                // Front-left, clear of both cubes and the pool. Dense enough
                // (20,480 triangles) that a 1 px and a 2 px error threshold cut
                // its cluster DAG differently at this distance.
                const AssetHandle handle = AssetManager::AddMemoryOnlyAsset(VirtualMeshFixtures::MakeIcosphereMesh(5));
                m_VirtualSphere = scene.CreateEntity("VirtualSphere");
                auto& tc = m_VirtualSphere.GetComponent<TransformComponent>();
                tc.Translation = { -2.3f, 0.1f, 2.1f };
                tc.Scale = glm::vec3(0.6f);
                auto& vm = m_VirtualSphere.AddComponent<VirtualMeshComponent>();
                vm.m_MeshSource = handle;
                vm.m_ErrorThresholdPixels = 1.0f;
                auto& mat = m_VirtualSphere.AddComponent<MaterialComponent>();
                mat.m_Material.SetBaseColorFactor(glm::vec4(0.05f, 0.75f, 0.10f, 1.0f));
                mat.m_Material.SetMetallicFactor(0.0f);
                mat.m_Material.SetRoughnessFactor(0.9f);
            }

            {
                Entity sun = scene.CreateEntity("Sun");
                auto& dl = sun.AddComponent<DirectionalLightComponent>();
                dl.m_Direction = glm::normalize(glm::vec3(-0.3f, -1.0f, -0.4f));
                dl.m_Color = glm::vec3(1.0f);
                dl.m_Intensity = 1.2f;
            }
            {
                // The warm pool: a short-range point light low over an empty
                // stretch of floor, off-centre the other way.
                Entity lamp = scene.CreateEntity("Lamp");
                lamp.GetComponent<TransformComponent>().Translation = { 1.2f, 0.3f, -2.0f };
                auto& pl = lamp.AddComponent<PointLightComponent>();
                pl.m_Color = { 1.0f, 0.55f, 0.15f };
                pl.m_Intensity = 25.0f;
                pl.m_Range = 2.5f;
            }
            if (GetParam().ReSTIRDI)
            {
                // ReSTIR DI engages only when the emitters outnumber its
                // per-pixel candidates; the test runs it at one candidate, so
                // two dim lamps behind the camera make the pool's lamp one of
                // three. Out of range of everything the camera sees.
                for (const glm::vec3& at : { glm::vec3(-6.0f, 2.0f, 14.0f), glm::vec3(6.0f, 2.0f, 14.0f) })
                {
                    Entity extra = scene.CreateEntity("BudgetLamp");
                    extra.GetComponent<TransformComponent>().Translation = at;
                    auto& pl = extra.AddComponent<PointLightComponent>();
                    pl.m_Color = glm::vec3(0.2f, 0.3f, 1.0f);
                    pl.m_Intensity = 0.5f;
                    pl.m_Range = 1.0f;
                }
            }
        }

        [[nodiscard]] static EditorCamera Camera()
        {
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose({ 0.0f, 6.5f, 7.5f }, 0.0f, 0.72f);
            return camera;
        }

        // Renders at the current scale and returns the rendered corner of the
        // composited frame, top row first. The corner is texel (0, 0) on both
        // backends, the bottom-left of the image on GL and the top-left on
        // Vulkan (RHI::RenderTargetRowsAreBottomUp); the readback returns GL
        // row order on both, so on Vulkan the corner is its last rows.
        void Capture(f32 scale, Frame& out)
        {
            const EditorCamera camera = Camera();
            RunEditorFrames(camera, GetParam().Hybrid() ? kHybridSettleFrames : kSettleFrames);
            ExpectRequestedTiersActive(scale);
            if (HasFatalFailure())
                return;
            auto fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
            if (!fb)
                fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::ToneMapColor);
            ASSERT_TRUE(fb) << "No composited framebuffer";
            ASSERT_EQ(fb->GetSpecification().Width, kWidth) << "the dynamic scale must not reallocate the target";
            std::vector<u8> full;
            ReadbackRgba8(fb->GetColorAttachmentHandle(0), kWidth, kHeight, full);
            ASSERT_EQ(full.size(), static_cast<sizet>(kWidth) * kHeight * 4u);

            out.Width = static_cast<u32>(std::floor(static_cast<f32>(kWidth) * scale));
            out.Height = static_cast<u32>(std::floor(static_cast<f32>(kHeight) * scale));
            out.Rgba.assign(static_cast<sizet>(out.Width) * out.Height * 4u, 0u);
            const u32 firstRow = RHI::RenderTargetRowsAreBottomUp() ? 0u : kHeight - out.Height;
            for (u32 row = 0; row < out.Height; ++row)
            {
                const u8* src = full.data() + (static_cast<sizet>(firstRow + row) * kWidth * 4u);
                u8* dst = out.Rgba.data() + (static_cast<sizet>(out.Height - 1u - row) * out.Width * 4u);
                std::memcpy(dst, src, static_cast<sizet>(out.Width) * 4u);
            }
        }

        // A comparison against a stood-down tier measures the raster loop
        // twice, so every requested tier must have run the captured frame.
        static void ExpectRequestedTiersActive(f32 scale)
        {
            const ScaleCase& param = GetParam();
            const std::string at = " at scale " + std::to_string(scale);
            if (param.ReSTIRDI)
            {
                const ReSTIRDIPass* pass = Renderer3D::GetReSTIRDIPass();
                ASSERT_NE(pass, nullptr);
                ASSERT_TRUE(pass->GetStats().Active)
                    << "ReSTIR DI stood down" << at << ": " << ToString(pass->GetStats().Fallback);
            }
            if (param.ReSTIRGI)
            {
                const ReSTIRGIPass* pass = Renderer3D::GetReSTIRGIPass();
                ASSERT_NE(pass, nullptr);
                ASSERT_TRUE(pass->GetStats().Active)
                    << "ReSTIR GI stood down" << at << ": " << ToString(pass->GetStats().Fallback);
            }
            if (param.ReSTIRPT)
            {
                const ReSTIRPTPass* pass = Renderer3D::GetReSTIRPTPass();
                ASSERT_NE(pass, nullptr);
                ASSERT_TRUE(pass->GetStats().Active)
                    << "ReSTIR PT stood down" << at << ": " << pass->GetStats().FallbackReason;
                // Active says nothing about reuse: the captured frame must
                // reuse temporal history, which the scale change dropped and
                // the settle frames rebuilt.
                ASSERT_TRUE(pass->GetStats().HistoryValid) << "ReSTIR PT reused no temporal history" << at;
            }
        }

        // Virtual geometry draws only on Deferred (Scene's VirtualMeshComponent
        // loop never runs off it), so only those cells carry and measure the
        // sphere: elsewhere it would only mark the GPU scene's coverage
        // incomplete. The DI+GI cell carries it too, so ReSTIR GI's bounce rays
        // trace its ray-tracing proxy. It was left out while that cell lit
        // unstably after the virtual shadow map suites (#1897): the tiers drew
        // lights over a slot range those suites had grown, and now draw from
        // GPU Scene's live light list. The DI+PT cell still leaves it out: a
        // virtual mesh drawn with the software rasterizer (Auto, at one
        // sample) reports GPUSceneUnsupportedCategory::SoftwareRaster, and
        // ReSTIR PT stands down on incomplete GPU Scene coverage.
        [[nodiscard]] static bool DrawsVirtualGeometry()
        {
            return GetParam().Path == RenderingPath::Deferred && !GetParam().ReSTIRPT;
        }

        Entity m_VirtualSphere;

        static void Save(const std::string& cell, const Frame& f)
        {
            const fs::path dir = fs::path("assets") / "tests" / "visual";
            std::error_code ec;
            fs::create_directories(dir, ec);
            const std::string path = (dir / (cell + ".png")).string();
            EXPECT_NE(::stbi_write_png(path.c_str(), static_cast<int>(f.Width), static_cast<int>(f.Height), 4,
                                       f.Rgba.data(), static_cast<int>(f.Width) * 4),
                      0)
                << path;
        }
    };

    TEST_P(DynamicRenderScaleEvidenceTest, EveryPathKeepsItsFramingAndLightingAtSubScale)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const ScaleCase& param = GetParam();
        if (param.DeferredSamples > 1u && param.DeferredSamples > Renderer3D::GetMaxMSAASamples())
            GTEST_SKIP() << "The device cannot render " << param.DeferredSamples << " samples";
        if (param.Hybrid() && (!TestRenderBackend::IsVulkanProcess() || !RenderCommand::SupportsRayTracing()))
            GTEST_SKIP() << "The hybrid tiers need --olo-rhi=vulkan and hardware ray queries";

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
        settings.Path = param.Path;
        settings.Deferred.MSAASampleCount = param.DeferredSamples;
        Renderer3D::ApplyRendererSettings();

        auto& postProcess = Renderer3D::GetPostProcessSettings();
        struct ScopedTiers
        {
            explicit ScopedTiers(PostProcessSettings& live)
                : Live(live), DI(live.ReSTIRDI), GI(live.ReSTIRGI), PT(live.ReSTIRPT)
            {
            }
            PostProcessSettings& Live;
            ReSTIRDISettings DI;
            ReSTIRGISettings GI;
            ReSTIRPTSettings PT;
            ~ScopedTiers()
            {
                Live.ReSTIRDI = DI;
                Live.ReSTIRGI = GI;
                Live.ReSTIRPT = PT;
            }
            ScopedTiers(const ScopedTiers&) = delete;
            ScopedTiers& operator=(const ScopedTiers&) = delete;
        } const scopedTiers(postProcess);
        if (param.ReSTIRDI)
        {
            postProcess.ReSTIRDI.Enabled = true;
            // One candidate and no margin: three lamps engage it (BuildScene).
            postProcess.ReSTIRDI.InitialCandidates = 1u;
            postProcess.ReSTIRDI.EngagementMargin = 0u;
        }
        postProcess.ReSTIRGI.Enabled = param.ReSTIRGI;
        postProcess.ReSTIRPT.Enabled = param.ReSTIRPT;

        const std::string cellBase = TestRenderBackend::EvidenceName("DynamicRenderScale") + param.Name;

        Frame native;
        {
            const ScopedRenderScale scale(1.0f);
            Capture(1.0f, native);
            if (HasFatalFailure())
                return;
        }
        Save(cellBase + "_Scale100", native);
        const Blob nativeRed = Measure(native, IsRed);
        const Blob nativeBlue = Measure(native, IsBlue);
        const Blob nativePool = Measure(native, IsWarmPool);
        const Blob nativeGreen = Measure(native, IsGreen);
        std::cout << "[DynamicRenderScale] " << cellBase << "_Scale100: red " << nativeRed.Count << "px@(" << nativeRed.X
                  << "," << nativeRed.Y << "), blue " << nativeBlue.Count << "px@(" << nativeBlue.X << "," << nativeBlue.Y
                  << "), pool " << nativePool.Count << "px@(" << nativePool.X << "," << nativePool.Y << "), virtual "
                  << nativeGreen.Count << "px@(" << nativeGreen.X << "," << nativeGreen.Y << ")\n";
        ASSERT_GE(nativeRed.Count, kPixelFloor) << "native red cube";
        ASSERT_GE(nativeBlue.Count, kPixelFloor) << "native blue cube";
        ASSERT_GE(nativePool.Count, kPixelFloor) << "native point-light pool";
        if (DrawsVirtualGeometry())
        {
            ASSERT_GE(nativeGreen.Count, kPixelFloor) << "native virtual sphere";
        }

        for (const f32 s : { 0.75f, 0.5f })
        {
            const std::string cell = cellBase + "_Scale" + std::to_string(static_cast<int>(std::lround(s * 100.0f)));
            SCOPED_TRACE(cell);
            Frame got;
            {
                const ScopedRenderScale scale(s);
                Capture(s, got);
                if (HasFatalFailure())
                    return;
            }
            Save(cell, got);
            const Blob red = Measure(got, IsRed);
            const Blob blue = Measure(got, IsBlue);
            const Blob pool = Measure(got, IsWarmPool);
            const Blob green = Measure(got, IsGreen);
            std::cout << "[DynamicRenderScale] " << cell << " (" << got.Width << "x" << got.Height << "): red "
                      << red.Count << "px@(" << red.X << "," << red.Y << "), blue " << blue.Count << "px@(" << blue.X
                      << "," << blue.Y << "), pool " << pool.Count << "px@(" << pool.X << "," << pool.Y << "), virtual "
                      << green.Count << "px@(" << green.X << "," << green.Y << ")\n";
            const f64 scale = static_cast<f64>(got.Width) / static_cast<f64>(kWidth);
            EXPECT_EQ(CompareScaled("red cube", nativeRed, red, scale), "");
            EXPECT_EQ(CompareScaled("blue cube", nativeBlue, blue, scale), "");
            EXPECT_EQ(CompareScaled("point-light pool", nativePool, pool, scale), "");
            if (DrawsVirtualGeometry())
                EXPECT_EQ(CompareScaled("virtual sphere", nativeGreen, green, scale), "");
        }
    }

    // The cluster cut under the scale (issue #1822). The cull's projected
    // error and its hardware/software split are pixel measures, and at scale s
    // the frame has s times the pixels per axis, so a threshold t at scale s
    // selects exactly what t / s selects natively. 0.5 and 2.0 are exact in
    // binary, so the comparisons inside the cull are bit-identical and the
    // counts must match exactly. The native 1 px cut must differ from the
    // native 2 px cut, or the equality would hold for a cull that ignored the
    // scale. The cut is a cull measure, not a path one, so it is measured once,
    // in the plain Deferred cell: its own suite, so no cell skips by design and
    // the lavapipe gate's every-case-executes rule holds (#1939).
    class DynamicRenderScaleClusterCutTest : public DynamicRenderScaleEvidenceTest
    {
    };

    TEST_P(DynamicRenderScaleClusterCutTest, VirtualGeometryCutsItsClustersForTheRenderedPixels)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        auto& settings = Renderer3D::GetRendererSettings();
        settings.Path = RenderingPath::Deferred;
        settings.Deferred.MSAASampleCount = 1u;
        Renderer3D::ApplyRendererSettings();

        auto& registry = VirtualMeshRegistry::Get();
        struct ScopedRaster
        {
            explicit ScopedRaster(VirtualMeshRegistry& r)
                : Registry(r), Mode(r.GetSwRasterMode()), Threshold(r.GetSwRasterThresholdPixels())
            {
            }
            VirtualMeshRegistry& Registry;
            VirtualSwRasterMode Mode;
            f32 Threshold;
            ~ScopedRaster()
            {
                Registry.SetSwRasterMode(Mode);
                Registry.SetSwRasterThresholdPixels(Threshold);
            }
            ScopedRaster(const ScopedRaster&) = delete;
            ScopedRaster& operator=(const ScopedRaster&) = delete;
        } const scopedRaster(registry);
        registry.SetSwRasterMode(VirtualSwRasterMode::Auto);
        const f32 swThreshold = scopedRaster.Threshold > 0.0f ? scopedRaster.Threshold : 32.0f;

        const auto cutAt = [&](f32 scale, f32 errorPixels, f32 swPixels)
        {
            const ScopedRenderScale scoped(scale);
            m_VirtualSphere.GetComponent<VirtualMeshComponent>().m_ErrorThresholdPixels = errorPixels;
            registry.SetSwRasterThresholdPixels(swPixels);
            RunEditorFrames(Camera(), kSettleFrames + 3u);
            const VirtualCullStats stats = registry.ReadFrameCullStats();
            std::cout << "[DynamicRenderScale] virtual cut at scale " << scale << ", error " << errorPixels
                      << " px, sw " << swPixels << " px: selected " << stats.CutSelected << ", hardware "
                      << stats.HardwareDraws << ", software " << stats.SoftwareRasterized << "\n";
            return stats;
        };

        const VirtualCullStats scaled = cutAt(0.5f, 1.0f, swThreshold);
        const VirtualCullStats nativeEquivalent = cutAt(1.0f, 2.0f, swThreshold * 2.0f);
        const VirtualCullStats nativeSame = cutAt(1.0f, 1.0f, swThreshold);

        ASSERT_GT(nativeEquivalent.CutSelected, 0u) << "the sphere selected no clusters";
        ASSERT_NE(nativeSame.CutSelected, nativeEquivalent.CutSelected)
            << "the 1 px and 2 px cuts agree natively, so this pose cannot tell a scaled cull from an unscaled one";
        EXPECT_EQ(scaled.CutSelected, nativeEquivalent.CutSelected) << "the LOD cut ignored the render scale";
        EXPECT_EQ(scaled.HardwareDraws, nativeEquivalent.HardwareDraws) << "the hardware/software split ignored it";
        EXPECT_EQ(scaled.SoftwareRasterized, nativeEquivalent.SoftwareRasterized)
            << "the hardware/software split ignored it";
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, DynamicRenderScaleEvidenceTest,
                             ::testing::Values(ScaleCase{ RenderingPath::Forward, 1u, "Forward" },
                                               ScaleCase{ RenderingPath::ForwardPlus, 1u, "ForwardPlus" },
                                               ScaleCase{ RenderingPath::Deferred, 1u, "Deferred" },
                                               ScaleCase{ RenderingPath::Deferred, 4u, "Deferred4x" },
                                               ScaleCase{ RenderingPath::Deferred, 1u, "DeferredReSTIRDIGI", true, true, false },
                                               ScaleCase{ RenderingPath::Deferred, 1u, "DeferredReSTIRDIPT", true, false, true }),
                             [](const auto& info)
                             { return info.param.Name; });

    INSTANTIATE_TEST_SUITE_P(PlainDeferred, DynamicRenderScaleClusterCutTest,
                             ::testing::Values(ScaleCase{ RenderingPath::Deferred, 1u, "Deferred" }),
                             [](const auto& info)
                             { return info.param.Name; });
} // namespace OloEngine::Tests
