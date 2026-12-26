// =============================================================================
// UnderwaterCausticsVisualTest.cpp
//
// Visual evidence (PNG) + driver-independent contracts for the underwater
// caustics (water-ocean.md §7.1) and submerged refraction
// distortion (§7.2 bullet 2) added on top of the shipped underwater-fog base.
//
// Both effects live in the tone-map underwater stage (PostProcess_ToneMap.glsl,
// gated on the camera being below the water surface). They're hard to unit-test
// at the pixel level across GPUs, so instead of a brittle golden RMSE this test
// uses A/B differentials that are true on any conformant driver:
//
//   * Caustics: render the seabed from a submerged top-down pose with caustics
//     ON, then again with intensity 0. Caustics are purely ADDITIVE light with a
//     high-frequency spatial pattern, so the ON frame's seabed band must be both
//     BRIGHTER (higher mean) and more TEXTURED (higher variance) than OFF.
//   * Refraction: render a submerged side view of a high-contrast edge with the
//     refraction wobble ON, then with strength 0. The wobble displaces the
//     scene-colour sample, so the two frames must DIFFER (RMSE above noise).
//
// Each pose is also captured to OloEditor/assets/tests/visual/UnderwaterFx_*.png
// for a human / the authoring agent to eyeball (the caustic web + chromatic
// wobble are obvious there). These are evidence, not golden references — the test
// never compares against them, so the write is gated behind --olo-golden-rebase
// to keep the committed PNGs churn-free on normal runs. The cheap CPU math
// contracts (offset bounds, pattern range, depth fade) live in WaterRenderingTest.cpp.
//
// Runs in the normal suite and in the --olo-rhi=vulkan process, and SKIPs cleanly
// (not fails) when no GL 4.6 context exists — same RendererAttachedTest mechanism as WaterVisualEvidenceTest.
//
// Classification: L8 / integration (full GL pipeline + RGBA8 readback + PNG).
// =============================================================================

#include "OloEnginePCH.h"
#include "../../TestOptions.h"

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <glad/gl.h>
#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr u32 kWidth = 960;
        constexpr u32 kHeight = 540;

        // Freeze the wave/caustic/refraction clock so each capture is a
        // deterministic frame (the effects animate off Time::GetTime()).
        constexpr f32 kCaptureTime = 8.0f;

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
        };

        // Mean + variance of luma (0..255 units) over a rectangular band of an
        // RGBA8 (row 0 == top) buffer. Variance is the caustic "texture" signal.
        struct BandStats
        {
            f64 Mean = 0.0;
            f64 Variance = 0.0;
        };

        [[nodiscard]] BandStats LumaBandStats(const std::vector<u8>& px, u32 x0, u32 x1, u32 y0, u32 y1)
        {
            f64 sum = 0.0;
            f64 sumSq = 0.0;
            u64 n = 0;
            for (u32 y = y0; y < y1; ++y)
            {
                for (u32 x = x0; x < x1; ++x)
                {
                    const std::size_t idx = (static_cast<std::size_t>(y) * kWidth + x) * 4u;
                    const f64 luma = 0.299 * px[idx + 0] + 0.587 * px[idx + 1] + 0.114 * px[idx + 2];
                    sum += luma;
                    sumSq += luma * luma;
                    ++n;
                }
            }
            BandStats s;
            if (n > 0)
            {
                s.Mean = sum / static_cast<f64>(n);
                s.Variance = sumSq / static_cast<f64>(n) - s.Mean * s.Mean;
                if (s.Variance < 0.0)
                    s.Variance = 0.0; // guard tiny negative from float error
            }
            return s;
        }

        [[nodiscard]] bool GoldenRebaseRequested()
        {
            return OloEngine::Tests::Options().GoldenRebase;
        }

        // Mean RGB RMSE (0..255) over a rectangular band of two equal-size buffers.
        [[nodiscard]] f64 BandRmse(const std::vector<u8>& a, const std::vector<u8>& b, u32 x0, u32 x1, u32 y0, u32 y1)
        {
            if (a.size() != b.size() || a.empty())
                return 0.0;
            f64 sumSq = 0.0;
            u64 n = 0;
            for (u32 y = y0; y < y1; ++y)
            {
                for (u32 x = x0; x < x1; ++x)
                {
                    const std::size_t idx = (static_cast<std::size_t>(y) * kWidth + x) * 4u;
                    for (int c = 0; c < 3; ++c)
                    {
                        const f64 d = static_cast<f64>(a[idx + c]) - static_cast<f64>(b[idx + c]);
                        sumSq += d * d;
                        ++n;
                    }
                }
            }
            return n ? std::sqrt(sumSq / static_cast<f64>(n)) : 0.0;
        }
    } // namespace

    class UnderwaterCausticsVisualTest : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        Entity m_Ocean;
        Entity m_Sun;

        void BuildScene() override
        {
            Scene& scene = GetScene();
            EnableRendering(kWidth, kHeight);

            // Sun pointing mostly straight down so caustics (faded by the sun's
            // overhead factor) read at full strength.
            {
                m_Sun = scene.CreateEntity("Sun");
                auto& tc = m_Sun.GetComponent<TransformComponent>();
                tc.Translation = { 0.0f, 30.0f, 0.0f };
                auto& dl = m_Sun.AddComponent<DirectionalLightComponent>();
                dl.m_Direction = glm::normalize(glm::vec3(-0.15f, -0.95f, -0.2f));
                dl.m_Color = glm::vec3(1.0f, 0.97f, 0.92f);
                dl.m_Intensity = 1.6f;
            }

            // Ocean at y = 0 with caustics + refraction tuned for visibility.
            {
                m_Ocean = scene.CreateEntity("Ocean");
                auto& wc = m_Ocean.AddComponent<WaterComponent>();
                wc.m_WorldSizeX = 200.0f;
                wc.m_WorldSizeZ = 200.0f;
                wc.m_GridResolutionX = 96;
                wc.m_GridResolutionZ = 96;
                wc.m_WaveAmplitude = 0.4f;
                wc.m_RenderFromBelow = true;
                wc.m_UnderwaterFogColor = glm::vec3(0.04f, 0.16f, 0.26f);
                wc.m_UnderwaterFogDensity = 0.04f; // light fog so the seabed stays readable
                // Caustics — strong & coarse so the filaments are unmistakable.
                wc.m_CausticsIntensity = 2.0f;
                wc.m_CausticsScale = 0.5f;
                wc.m_CausticsSpeed = 0.6f;
                wc.m_CausticsMaxDepth = 30.0f;
                wc.m_CausticsColor = glm::vec3(0.75f, 0.9f, 1.0f);
                // Refraction — a clearly visible wobble + chromatic split.
                wc.m_UnderwaterRefractionStrength = 0.03f;
                wc.m_UnderwaterRefractionScale = 16.0f;
                wc.m_UnderwaterRefractionSpeed = 1.2f;
                wc.m_UnderwaterChromaticStrength = 0.5f;
                // God rays off by default so the caustic/refraction A/B contracts
                // above are unaffected; the god-ray cases enable them explicitly.
                wc.m_GodRayIntensity = 0.0f;
            }

            auto addPrimitive = [&scene](const char* name, MeshPrimitive prim, const glm::vec3& pos,
                                         const glm::vec3& scale, const glm::vec3& albedo)
            {
                Entity e = scene.CreateEntity(name);
                auto& tc = e.GetComponent<TransformComponent>();
                tc.Translation = pos;
                tc.Scale = scale;
                auto& mc = e.AddComponent<MeshComponent>();
                mc.m_Primitive = prim;
                Ref<Mesh> mesh = (prim == MeshPrimitive::Plane) ? MeshPrimitives::CreatePlane()
                                                                : MeshPrimitives::CreateCube();
                if (mesh)
                    mc.m_MeshSource = mesh->GetMeshSource();
                auto& mat = e.AddComponent<MaterialComponent>();
                mat.m_Material.SetBaseColorFactor(glm::vec4(albedo, 1.0f));
            };

            // Mid-dark grey seabed 12 m down: flat + uniform so the additive
            // caustic light is the dominant source of brightness/texture, with
            // plenty of headroom before the tone-mapper saturates.
            addPrimitive("Seafloor", MeshPrimitive::Plane, { 0.0f, -12.0f, 0.0f }, { 80.0f, 1.0f, 80.0f },
                         { 0.28f, 0.28f, 0.30f });
            // A pillar breaking the surface — its sharp vertical edges are the
            // high-contrast feature the refraction wobble displaces.
            addPrimitive("Pillar", MeshPrimitive::Cube, { 3.0f, -6.0f, 4.0f }, { 1.2f, 16.0f, 1.2f },
                         { 0.9f, 0.25f, 0.15f });
        }

        // Render one pose through the full editor pipeline and read back the final
        // composited (post tone-map / underwater) frame, flipped so row 0 == top.
        // Always writes a PNG for human inspection.
        void Capture(const std::string& poseName, const glm::vec3& position, f32 yaw, f32 pitch,
                     std::vector<u8>& outPixels)
        {
            EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose(position, yaw, pitch);
            RunEditorFrames(camera, 2);

            auto fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
            if (!fb)
                fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::ToneMapColor);
            if (!fb)
                fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            ASSERT_TRUE(fb) << "No composited framebuffer for pose '" << poseName << "'";

            ReadbackRgba8(fb->GetColorAttachmentHandle(0), kWidth, kHeight, outPixels);
            ASSERT_EQ(outPixels.size(), static_cast<std::size_t>(kWidth) * kHeight * 4u);

            // Flip vertically (GL origin is bottom-left) so row 0 is the top.
            const std::size_t rowBytes = static_cast<std::size_t>(kWidth) * 4u;
            std::vector<u8> tmp(rowBytes);
            for (u32 y = 0; y < kHeight / 2u; ++y)
            {
                u8* top = outPixels.data() + static_cast<std::size_t>(y) * rowBytes;
                u8* bot = outPixels.data() + static_cast<std::size_t>(kHeight - 1u - y) * rowBytes;
                std::memcpy(tmp.data(), top, rowBytes);
                std::memcpy(top, bot, rowBytes);
                std::memcpy(bot, tmp.data(), rowBytes);
            }

            // Refresh the committed evidence PNG only when explicitly rebasing, so
            // a normal GPU run leaves the tracked images untouched (no working-tree
            // churn). The A/B contracts below run every time regardless.
            if (GoldenRebaseRequested())
            {
                const fs::path dir = fs::path("assets") / "tests" / "visual";
                std::error_code ec;
                fs::create_directories(dir, ec);
                const std::string path = (dir / (std::string("UnderwaterFx_") + (TestRenderBackend::IsVulkanProcess() ? "Vulkan_" : "") + poseName + ".png")).string();
                ::stbi_write_png(path.c_str(), static_cast<int>(kWidth), static_cast<int>(kHeight), 4,
                                 outPixels.data(), static_cast<int>(kWidth) * 4);
            }
        }

        [[nodiscard]] WaterComponent& Water()
        {
            return m_Ocean.GetComponent<WaterComponent>();
        }

        [[nodiscard]] DirectionalLightComponent& Sun()
        {
            return m_Sun.GetComponent<DirectionalLightComponent>();
        }
    };

    // Caustics add high-frequency ADDITIVE light to upward-facing submerged
    // geometry: ON must be brighter AND more textured than OFF on the seabed.
    TEST_F(UnderwaterCausticsVisualTest, CausticsBrightenAndTextureTheSeabed)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime scopedMockTime(kCaptureTime);

        // Submerged, looking down at the seabed. Refraction off so the only
        // difference between the two captures is the caustic light.
        const glm::vec3 eye(0.0f, -3.0f, 6.0f);
        constexpr f32 yaw = 0.0f;
        constexpr f32 pitch = 1.15f; // tilt well down onto the floor

        Water().m_UnderwaterRefractionStrength = 0.0f;

        // Central band of pure seabed (avoid the pillar on the right).
        const u32 x0 = kWidth / 8u;
        const u32 x1 = (kWidth * 7u) / 16u;
        const u32 y0 = kHeight / 3u;
        const u32 y1 = (kHeight * 5u) / 6u;

        Water().m_CausticsIntensity = 2.0f;
        std::vector<u8> on;
        Capture("Caustics_On", eye, yaw, pitch, on);
        if (::testing::Test::HasFatalFailure())
            return;
        const BandStats statsOn = LumaBandStats(on, x0, x1, y0, y1);

        Water().m_CausticsIntensity = 0.0f;
        std::vector<u8> off;
        Capture("Caustics_Off", eye, yaw, pitch, off);
        if (::testing::Test::HasFatalFailure())
            return;
        const BandStats statsOff = LumaBandStats(off, x0, x1, y0, y1);

        // Both frames must actually render the seabed (not black).
        EXPECT_GT(statsOff.Mean, 4.0) << "Seabed band rendered (near-)black with caustics off";

        // Additive light → brighter mean with caustics on.
        EXPECT_GT(statsOn.Mean, statsOff.Mean + 1.0)
            << "Caustics did not brighten the seabed (meanOn=" << statsOn.Mean
            << " meanOff=" << statsOff.Mean << "). See UnderwaterFx_Caustics_On/Off.png";

        // High-frequency pattern → more spatial variance with caustics on.
        EXPECT_GT(statsOn.Variance, statsOff.Variance * 1.15 + 1.0)
            << "Caustics added no visible texture (varOn=" << statsOn.Variance
            << " varOff=" << statsOff.Variance << "). See UnderwaterFx_Caustics_On/Off.png";
    }

    // The submerged refraction wobble displaces the scene-colour sample, so a
    // frame with it ON must differ from the same frame with strength 0.
    TEST_F(UnderwaterCausticsVisualTest, RefractionDistortsTheSubmergedImage)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime scopedMockTime(kCaptureTime);

        // Submerged, looking across at the pillar's vertical edges. Caustics off
        // so the only difference between captures is the refraction wobble.
        const glm::vec3 eye(0.0f, -3.5f, 14.0f);
        constexpr f32 yaw = 0.0f;
        constexpr f32 pitch = 0.06f;

        Water().m_CausticsIntensity = 0.0f;

        Water().m_UnderwaterRefractionStrength = 0.03f;
        Water().m_UnderwaterChromaticStrength = 0.5f;
        std::vector<u8> on;
        Capture("Refraction_On", eye, yaw, pitch, on);
        if (::testing::Test::HasFatalFailure())
            return;

        Water().m_UnderwaterRefractionStrength = 0.0f;
        std::vector<u8> off;
        Capture("Refraction_Off", eye, yaw, pitch, off);
        if (::testing::Test::HasFatalFailure())
            return;

        // Sanity: the frame is not black.
        const BandStats whole = LumaBandStats(off, 0u, kWidth, 0u, kHeight);
        EXPECT_GT(whole.Mean, 4.0) << "Submerged frame rendered (near-)black";

        // The wobble displaces pixels across the full frame; measure over the
        // central region where the pillar edge + seabed contrast live.
        const f64 rmse = BandRmse(on, off, kWidth / 4u, (kWidth * 3u) / 4u, kHeight / 4u, (kHeight * 3u) / 4u);
        EXPECT_GT(rmse, 2.0) << "Refraction wobble produced no visible distortion (RMSE " << rmse
                             << "). See UnderwaterFx_Refraction_On/Off.png";
    }

    // The wobble and the shafts are the look of an eye that is UNDER the surface.
    // The scene raises the underwater flag from a wave's reach above it (two
    // metres), so the per-pixel fog can follow a crest across the lens; a
    // full-screen effect gated on that flag alone bends the whole frame for any
    // camera that is merely low over the sea. Found sailing close to Drift's boat:
    // every frame taken from under two metres came out wavy with coloured edges.
    //
    // Same two A/B toggles as the submerged cases, from one metre ABOVE the water:
    // neither may move a pixel.
    TEST_F(UnderwaterCausticsVisualTest, AnEyeAboveTheSurfaceSeesNoUnderwaterLens)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime scopedMockTime(kCaptureTime);

        Sun().m_Direction = glm::vec3(0.0f, -1.0f, 0.0f); // overhead, as the god-ray cases have it
        Water().m_CausticsIntensity = 0.0f;

        // Above the surface, looking across at the pillar where it breaks it and
        // tilted up enough to put the sun's vanishing point in front of the eye.
        const glm::vec3 eye(0.0f, 1.0f, 14.0f);
        constexpr f32 yaw = 0.0f;
        constexpr f32 pitch = -0.35f;

        Water().m_UnderwaterRefractionStrength = 0.03f;
        Water().m_UnderwaterChromaticStrength = 0.5f;
        Water().m_GodRayIntensity = 1.6f;
        Water().m_GodRayDecay = 0.95f;
        Water().m_GodRayDensity = 1.0f;
        Water().m_GodRayWeight = 1.0f;
        Water().m_GodRaySamples = 48u;
        std::vector<u8> on;
        Capture("AboveSurface_LensOn", eye, yaw, pitch, on);
        if (::testing::Test::HasFatalFailure())
            return;

        Water().m_UnderwaterRefractionStrength = 0.0f;
        Water().m_GodRayIntensity = 0.0f;
        std::vector<u8> off;
        Capture("AboveSurface_LensOff", eye, yaw, pitch, off);
        if (::testing::Test::HasFatalFailure())
            return;

        const BandStats whole = LumaBandStats(off, 0u, kWidth, 0u, kHeight);
        EXPECT_GT(whole.Mean, 4.0) << "Above-water frame rendered (near-)black";

        const f64 rmse = BandRmse(on, off, 0u, kWidth, 0u, kHeight);
        EXPECT_LT(rmse, 0.25) << "The underwater wobble or shafts reached a camera 1 m above the surface (RMSE "
                              << rmse << "). See UnderwaterFx_AboveSurface_LensOn/Off.png";
    }

    // The fog is the third thing the underwater flag switches on, and unlike the
    // wobble it is per pixel: it fogs the length of each view ray that lies under
    // the surface. For an eye in the air looking DOWN at the sea that is every ray
    // through the surface, all the way to the seabed, so the fog replaced the
    // water shader's own reflection and depth tint with its one colour: the sea
    // went flat from horizon to hull the moment a camera came inside the flag's
    // reach (two metres), and came back when it left. Found taking low frames of
    // Drift's boat.
    //
    // From one metre above the surface, a fog nobody could miss (dense, magenta)
    // and no fog at all must be the same frame; from under it they must not be.
    TEST_F(UnderwaterCausticsVisualTest, AnEyeAboveTheSurfaceSeesTheSeaAsTheWaterPassDrewIt)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime scopedMockTime(kCaptureTime);

        Water().m_CausticsIntensity = 0.0f;
        Water().m_UnderwaterRefractionStrength = 0.0f;
        Water().m_UnderwaterFogColor = glm::vec3(1.0f, 0.0f, 1.0f);

        // Looking across the open sea and a little down, the pillar in view.
        const glm::vec3 above(0.0f, 1.0f, 14.0f);
        const glm::vec3 below(0.0f, -3.5f, 14.0f);
        constexpr f32 yaw = 0.0f;
        constexpr f32 pitch = 0.12f;

        Water().m_UnderwaterFogDensity = 0.5f;
        std::vector<u8> aboveFogged;
        Capture("AboveSurface_FogOn", above, yaw, pitch, aboveFogged);
        if (::testing::Test::HasFatalFailure())
            return;
        std::vector<u8> belowFogged;
        Capture("BelowSurface_FogOn", below, yaw, pitch, belowFogged);
        if (::testing::Test::HasFatalFailure())
            return;

        Water().m_UnderwaterFogDensity = 0.0f;
        std::vector<u8> aboveClear;
        Capture("AboveSurface_FogOff", above, yaw, pitch, aboveClear);
        if (::testing::Test::HasFatalFailure())
            return;
        std::vector<u8> belowClear;
        Capture("BelowSurface_FogOff", below, yaw, pitch, belowClear);
        if (::testing::Test::HasFatalFailure())
            return;

        const BandStats whole = LumaBandStats(aboveClear, 0u, kWidth, 0u, kHeight);
        EXPECT_GT(whole.Mean, 4.0) << "Above-water frame rendered (near-)black";

        const f64 fromAbove = BandRmse(aboveFogged, aboveClear, 0u, kWidth, 0u, kHeight);
        EXPECT_LT(fromAbove, 1.0) << "The underwater fog was laid over the sea seen from 1 m above it (RMSE " << fromAbove
                                  << "). See UnderwaterFx_AboveSurface_FogOn/Off.png";

        // The control: the same toggle is the whole look of a submerged frame.
        const f64 fromBelow = BandRmse(belowFogged, belowClear, 0u, kWidth, 0u, kHeight);
        EXPECT_GT(fromBelow, 20.0) << "The fog no longer reaches a submerged eye (RMSE " << fromBelow
                                   << "). See UnderwaterFx_BelowSurface_FogOn/Off.png";
    }

    // God rays (§3.3) are an ADDITIVE screen-space radial blur toward the sun's
    // on-screen position: looking up toward the surface with the sun overhead, the
    // ON frame must be brighter than the same frame with intensity 0. Sun forced
    // straight down so its vanishing point lands in the upper frame.
    TEST_F(UnderwaterCausticsVisualTest, GodRaysBrightenWhenLookingTowardSun)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime scopedMockTime(kCaptureTime);

        Sun().m_Direction = glm::vec3(0.0f, -1.0f, 0.0f); // straight down → sun overhead
        Water().m_CausticsIntensity = 0.0f;               // isolate the shafts
        Water().m_UnderwaterRefractionStrength = 0.0f;

        // Submerged, tilted steeply UP toward the surface (negative pitch) so the
        // sun's screen-space vanishing point is in frame and in front of the eye.
        const glm::vec3 eye(0.0f, -4.0f, 3.0f);
        constexpr f32 yaw = 0.0f;
        constexpr f32 pitch = -1.1f; // look up ~63°

        // Strong shafts so the additive delta clears RGBA8 quantisation noise.
        Water().m_GodRayIntensity = 1.6f;
        Water().m_GodRayDecay = 0.95f;
        Water().m_GodRayDensity = 1.0f;
        Water().m_GodRayWeight = 1.0f;
        Water().m_GodRaySamples = 48u;
        std::vector<u8> on;
        Capture("GodRays_On", eye, yaw, pitch, on);
        if (::testing::Test::HasFatalFailure())
            return;

        Water().m_GodRayIntensity = 0.0f;
        std::vector<u8> off;
        Capture("GodRays_Off", eye, yaw, pitch, off);
        if (::testing::Test::HasFatalFailure())
            return;

        const BandStats statsOn = LumaBandStats(on, 0u, kWidth, 0u, kHeight);
        const BandStats statsOff = LumaBandStats(off, 0u, kWidth, 0u, kHeight);

        // There must be something lit to scatter (not an all-black up-view).
        EXPECT_GT(statsOff.Mean, 4.0) << "Up-looking frame rendered (near-)black — nothing for god rays to scatter";

        // Additive in-scatter → the whole frame is brighter with shafts on.
        EXPECT_GT(statsOn.Mean, statsOff.Mean + 1.0)
            << "God rays did not brighten the submerged frame (meanOn=" << statsOn.Mean
            << " meanOff=" << statsOff.Mean << "). See UnderwaterFx_GodRays_On/Off.png";
    }

    // God rays must read as discrete SHAFTS, not a uniform glow. The effect is an
    // OCCLUSION radial blur (it marches the depth buffer toward the sun, accumulating
    // where the path is open water), so the textbook setup is: the submerged camera
    // looking up at the open water toward the sun, with a row of dark vertical
    // occluder bars across the gaze. Light streams through the gaps between the bars
    // and is blocked behind them → shafts. Contract: the ADDED light (On minus Off)
    // must be spatially structured along x (alternating bright/dark columns) — a
    // uniform glow would add the same amount everywhere and fail the column variance.
    TEST_F(UnderwaterCausticsVisualTest, GodRaysFormVisibleShaftsThroughOccluders)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime scopedMockTime(kCaptureTime);

        Scene& scene = GetScene();

        // Submerged camera tilted up toward the open water; sun aligned to that gaze
        // so its screen-space vanishing point lands in the open region above the bars.
        const glm::vec3 eye(0.0f, -5.0f, 8.0f);
        constexpr f32 yaw = 0.0f;
        constexpr f32 pitch = -0.5f; // look up ~29°
        const glm::vec3 forward = glm::normalize(glm::vec3(0.0f, std::sin(0.5f), -std::cos(0.5f)));
        Sun().m_Direction = -forward; // sun sits where the camera looks
        Sun().m_Intensity = 2.0f;

        // A row of dark vertical occluder bars across the gaze toward the sun: the
        // open gaps between them let shafts through, their silhouettes cast the gaps.
        for (int i = 0; i < 5; ++i)
        {
            Entity bar = scene.CreateEntity("GodRayBar");
            auto& tc = bar.GetComponent<TransformComponent>();
            tc.Translation = { -4.0f + 2.0f * static_cast<f32>(i), -1.0f, 0.0f };
            tc.Scale = { 0.6f, 10.0f, 0.6f };
            auto& mc = bar.AddComponent<MeshComponent>();
            mc.m_Primitive = MeshPrimitive::Cube;
            if (Ref<Mesh> mesh = MeshPrimitives::CreateCube())
                mc.m_MeshSource = mesh->GetMeshSource();
            auto& mat = bar.AddComponent<MaterialComponent>();
            mat.m_Material.SetBaseColorFactor(glm::vec4(0.02f, 0.02f, 0.02f, 1.0f));
        }

        Water().m_CausticsIntensity = 0.0f;
        Water().m_UnderwaterRefractionStrength = 0.0f;
        Water().m_UnderwaterFogDensity = 0.02f; // light fog so the shafts stay crisp
        // Bounded params: openness is [0,1], so weight*intensity is the peak shaft
        // brightness (well under the tone-map's white point — no blow-out).
        Water().m_GodRayIntensity = 1.6f;
        Water().m_GodRayDecay = 0.95f;
        Water().m_GodRayDensity = 1.0f;
        Water().m_GodRayWeight = 1.0f;
        Water().m_GodRaySamples = 48u;

        std::vector<u8> on;
        Capture("GodRays_Shafts_On", eye, yaw, pitch, on);
        if (::testing::Test::HasFatalFailure())
            return;

        Water().m_GodRayIntensity = 0.0f;
        std::vector<u8> off;
        Capture("GodRays_Shafts_Off", eye, yaw, pitch, off);
        if (::testing::Test::HasFatalFailure())
            return;

        // Band spanning the bars/shaft region (upper-middle of the frame).
        const u32 y0 = kHeight / 5u;
        const u32 y1 = (kHeight * 3u) / 5u;

        // Additive in-scatter → brighter overall with shafts on.
        const BandStats statsOn = LumaBandStats(on, 0u, kWidth, y0, y1);
        const BandStats statsOff = LumaBandStats(off, 0u, kWidth, y0, y1);
        EXPECT_GT(statsOff.Mean, 4.0) << "Scene rendered (near-)black — nothing visible to form shafts against";
        EXPECT_GT(statsOn.Mean, statsOff.Mean + 2.0)
            << "God rays added no light (meanOn=" << statsOn.Mean << " meanOff=" << statsOff.Mean << ")";

        // "Shafts not glow": the ADDED light (On-Off) must vary across columns. Build
        // per-column means of the On-Off luma difference, then take their variance.
        std::vector<f64> colDiff(kWidth, 0.0);
        for (u32 x = 0; x < kWidth; ++x)
        {
            f64 sum = 0.0;
            for (u32 y = y0; y < y1; ++y)
            {
                const std::size_t idx = (static_cast<std::size_t>(y) * kWidth + x) * 4u;
                auto luma = [&](const std::vector<u8>& p)
                { return 0.299 * p[idx + 0] + 0.587 * p[idx + 1] + 0.114 * p[idx + 2]; };
                sum += luma(on) - luma(off);
            }
            colDiff[x] = sum / static_cast<f64>(y1 - y0);
        }
        f64 mean = 0.0;
        for (f64 v : colDiff)
            mean += v;
        mean /= static_cast<f64>(kWidth);
        f64 var = 0.0;
        for (f64 v : colDiff)
            var += (v - mean) * (v - mean);
        var /= static_cast<f64>(kWidth);
        const f64 stddev = std::sqrt(var);
        // A uniform glow would give near-zero column-to-column spread; real shafts
        // make the per-column added brightness swing substantially.
        EXPECT_GT(stddev, 3.0) << "Added light is a uniform glow, not shafts (column stddev=" << stddev
                               << ", mean added=" << mean << "). See UnderwaterFx_GodRays_Shafts_On/Off.png";
    }

    // The shafts must be GATED on the sun being in front of the camera: looking
    // DOWN (away from the overhead sun) the sun's vanishing point is behind the
    // camera, so toggling god-ray intensity must make no difference at all.
    TEST_F(UnderwaterCausticsVisualTest, GodRaysVanishWhenSunBehindCamera)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime scopedMockTime(kCaptureTime);

        Sun().m_Direction = glm::vec3(0.0f, -1.0f, 0.0f); // sun straight overhead
        Water().m_CausticsIntensity = 0.0f;
        Water().m_UnderwaterRefractionStrength = 0.0f;

        // Submerged, tilted DOWN onto the seabed: the overhead sun is behind us.
        const glm::vec3 eye(0.0f, -4.0f, 6.0f);
        constexpr f32 yaw = 0.0f;
        constexpr f32 pitch = 1.15f; // look down

        Water().m_GodRayIntensity = 1.6f;
        Water().m_GodRayWeight = 1.0f;
        Water().m_GodRaySamples = 48u;
        std::vector<u8> on;
        Capture("GodRays_BehindOn", eye, yaw, pitch, on);
        if (::testing::Test::HasFatalFailure())
            return;

        Water().m_GodRayIntensity = 0.0f;
        std::vector<u8> off;
        Capture("GodRays_BehindOff", eye, yaw, pitch, off);
        if (::testing::Test::HasFatalFailure())
            return;

        // The shader skips the march entirely (sun-in-front flag is 0), so the two
        // frames are identical apart from float/raster noise.
        const f64 rmse = BandRmse(on, off, 0u, kWidth, 0u, kHeight);
        EXPECT_LT(rmse, 1.0) << "God rays leaked with the sun behind the camera (RMSE " << rmse
                             << "). See UnderwaterFx_GodRays_Behind*.png";
    }
} // namespace OloEngine::Tests
