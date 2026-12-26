// OLO_TEST_LAYER: L8
// =============================================================================
// TimeOfDaySkyEvidenceTest.cpp — a time-of-day sky lights the frame without
// steps at a fast clock (issue #1993).
//
// THE BUG. The time-of-day sky rebaked its cubemap and IBL at whole steps of
// the rebake quantum and showed each bake until the next. At KESTREL's speed 4
// (3600x) a 30-minute quantum was a lighting step every half second, twice a
// second through twilight: the sky and every IBL-lit surface jumped while the
// directional light moved smoothly.
//
// WHAT THIS PINS, per rendering path. The clock crosses dusk at 3600x: one game
// minute per 60 Hz frame, mock wall time advancing with it, from 17:00 to
// 19:30 on day 80 at 47 N. Every frame is read back. Through dusk the ground
// and sky darken by tens of 8-bit levels, so a step shows as one frame whose
// change dwarfs its neighbours'. The contract: the largest frame-to-frame change
// of the ground and of the sky is under four times the mean change, and the
// sky bakes at most once per SkyKeyframeSchedule::kMinRealSecondsBetweenBakes
// while the GPU blend runs between them.
//
// Evidence: OloEditor/assets/tests/visual/TimeOfDaySky_<Backend>_<Path>_<hhmm>.png
// at 17:00, 18:15 and 19:30. Runs in the --olo-rhi=vulkan process too.
//
// Classification: L8 (full pipeline through the real Scene render path,
// readback + PNG). SKIPs cleanly without a GPU context.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Atmosphere/SkyKeyframeSchedule.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/TimeOfDaySky.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kSize = 192;
        constexpr f32 kFrameSeconds = 1.0f / 60.0f;
        constexpr f32 kStartHour = 17.0f;
        constexpr u32 kFrames = 150; // one game minute each: 17:00 to 19:30
        constexpr f32 kMockStart = 10.0f;

        [[nodiscard]] const char* PathName(RenderingPath path)
        {
            switch (path)
            {
                case RenderingPath::Forward:
                    return "Forward";
                case RenderingPath::ForwardPlus:
                    return "ForwardPlus";
                case RenderingPath::Deferred:
                    return "Deferred";
                default:
                    return "Other";
            }
        }

        // Rows arrive bottom-up; the PNG is written top-down.
        void WriteEvidence(const std::string& name, const std::vector<u8>& rgba)
        {
            const std::filesystem::path dir = std::filesystem::path("assets") / "tests" / "visual";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string file = (dir / (name + ".png")).string();
            const sizet rowBytes = static_cast<sizet>(kSize) * 4u;
            std::vector<u8> topDown(rgba.size());
            for (u32 y = 0; y < kSize; ++y)
                std::copy_n(rgba.data() + static_cast<sizet>(kSize - 1u - y) * rowBytes, rowBytes,
                            topDown.data() + static_cast<sizet>(y) * rowBytes);
            EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kSize), static_cast<int>(kSize), 4, topDown.data(),
                                       static_cast<int>(rowBytes)),
                      0)
                << "could not write " << file;
        }

        // Mean of the three channels over rows [y0, y1) of a bottom-up frame.
        [[nodiscard]] f64 MeanLevel(const std::vector<u8>& rgba, u32 y0, u32 y1)
        {
            f64 sum = 0.0;
            for (u32 y = y0; y < y1; ++y)
                for (u32 x = 0; x < kSize; ++x)
                {
                    const sizet at = (static_cast<sizet>(y) * kSize + x) * 4u;
                    sum += static_cast<f64>(rgba[at]) + rgba[at + 1] + rgba[at + 2];
                }
            return sum / (3.0 * static_cast<f64>(y1 - y0) * kSize);
        }

        struct StepStats
        {
            f64 Max = 0.0;
            f64 Mean = 0.0;
            u32 MaxFrame = 0;
        };

        [[nodiscard]] StepStats Steps(const std::vector<f64>& series)
        {
            StepStats stats;
            for (sizet i = 1; i < series.size(); ++i)
            {
                const f64 d = std::abs(series[i] - series[i - 1]);
                stats.Mean += d;
                if (d > stats.Max)
                {
                    stats.Max = d;
                    stats.MaxFrame = static_cast<u32>(i);
                }
            }
            stats.Mean /= static_cast<f64>(std::max<sizet>(series.size() - 1, 1));
            return stats;
        }
    } // namespace

    class TimeOfDaySkyEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void TearDown() override
        {
            Time::ClearMockTime();
            RendererAttachedTest::TearDown();
        }

        void BuildScene() override
        {
            EnableRendering(kSize, kSize);

            auto& rs = Renderer3D::GetRendererSettings();
            rs.Path = GetParam();
            rs.ShowGrid = false;
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.AutoExposureEnabled = false;
            pp.Exposure = 1.0f;
            Renderer3D::ApplyRendererSettings();

            // Level with the horizon, looking west, where the sun sets: the
            // upper half is sky, the lower half lit ground.
            Entity camera = GetScene().CreateEntity("Camera");
            auto& ct = camera.GetComponent<TransformComponent>();
            ct.Translation = { 0.0f, 2.0f, 0.0f };
            ct.SetRotationEuler(glm::vec3(0.0f, glm::radians(90.0f), 0.0f));
            auto& cam = camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetPerspective(glm::radians(70.0f), 0.05f, 4000.0f);
            cam.Camera.SetViewportSize(kSize, kSize);

            Entity sun = GetScene().CreateEntity("Sun");
            sun.AddComponent<DirectionalLightComponent>().m_CastShadows = false;
            auto& sky = sun.AddComponent<ProceduralSkyComponent>();
            sky.m_CubemapResolution = 64;
            auto& tod = sun.AddComponent<TimeOfDayComponent>();
            tod.m_Paused = true; // the test moves the clock itself, one game minute a frame
            tod.m_DayOfYear = 80;
            tod.m_LatitudeDegrees = 47.0f;
            tod.m_TimeOfDayHours = kStartHour;
            tod.m_RebakeQuantumGameMinutes = 10.0f;
            m_Sun = sun;

            Entity ground = GetScene().CreateEntity("Ground");
            auto& gt = ground.GetComponent<TransformComponent>();
            gt.Scale = { 400.0f, 1.0f, 400.0f };
            auto& mc = ground.AddComponent<MeshComponent>();
            mc.m_Primitive = MeshPrimitive::Plane;
            if (Ref<Mesh> plane = MeshPrimitives::CreatePlane())
                mc.m_MeshSource = plane->GetMeshSource();
            auto& mat = ground.AddComponent<MaterialComponent>();
            mat.m_Material.SetBaseColorFactor(glm::vec4(0.8f, 0.8f, 0.82f, 1.0f)); // snow-ish, so the IBL shows
        }

        Entity m_Sun;
    };

    TEST_P(TimeOfDaySkyEvidence, DuskAtSpeedFourHasNoLightingStepAndBakesAtTheRealTimeFloor)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string name = TestRenderBackend::EvidenceName("TimeOfDaySky") + PathName(GetParam());
        auto& tod = m_Sun.GetComponent<TimeOfDayComponent>();

        // Settle at the start time: first bake, shader and pipeline warm-up.
        Time::SetMockTime(kMockStart);
        RunFrames(4, kFrameSeconds);

        std::vector<f64> ground;
        std::vector<f64> sky;
        std::vector<u8> rgba;
        for (u32 frame = 0; frame <= kFrames; ++frame)
        {
            tod.m_TimeOfDayHours = kStartHour + static_cast<f32>(frame) / 60.0f;
            Time::SetMockTime(kMockStart + 1.0f + static_cast<f32>(frame) * kFrameSeconds);
            RunFrames(1, kFrameSeconds);
            u32 w = 0, h = 0;
            ASSERT_TRUE(ReadbackComposite(rgba, w, h)) << "no composited frame at frame " << frame;
            ASSERT_EQ(w, kSize);
            ASSERT_EQ(h, kSize);
            ground.push_back(MeanLevel(rgba, kSize / 20u, kSize * 2u / 5u));
            sky.push_back(MeanLevel(rgba, kSize * 3u / 5u, kSize * 19u / 20u));
            if (frame == 0 || frame == 75 || frame == kFrames)
            {
                const u32 minutes = static_cast<u32>(kStartHour * 60.0f) + frame;
                WriteEvidence(std::format("{}_{:02}{:02}", name, minutes / 60u, minutes % 60u), rgba);
            }
        }

        const StepStats groundSteps = Steps(ground);
        const StepStats skySteps = Steps(sky);
        std::cout << "[TimeOfDaySky] " << name << " ground " << ground.front() << " -> " << ground.back()
                  << " (max step " << groundSteps.Max << " at frame " << groundSteps.MaxFrame << ", mean " << groundSteps.Mean
                  << "); sky " << sky.front() << " -> " << sky.back() << " (max step " << skySteps.Max << " at frame "
                  << skySteps.MaxFrame << ", mean " << skySteps.Mean << ")\n";

        // The window crosses dusk: both regions darken clearly, or the
        // sequence measured nothing.
        EXPECT_GT(ground.front() - ground.back(), 15.0) << "the ground did not darken through dusk";
        EXPECT_GT(sky.front() - sky.back(), 15.0) << "the sky did not darken through dusk";

        // No step: a held bake released at a keyframe moves a region by the
        // whole span's change in one frame, ten or more times the mean.
        EXPECT_LT(groundSteps.Max, 4.0 * groundSteps.Mean + 1.0) << "a lighting step on the ground at frame " << groundSteps.MaxFrame;
        EXPECT_LT(skySteps.Max, 4.0 * skySteps.Mean + 1.0) << "a lighting step in the sky at frame " << skySteps.MaxFrame;

        // At most one bake per real-time floor (2.5 real seconds here), plus the
        // first and the restart the jump from settling may cause.
        const TimeOfDaySky* timeline = m_Sun.GetComponent<ProceduralSkyComponent>().m_TimeOfDaySky.Find();
        ASSERT_NE(timeline, nullptr);
        const f64 realSeconds = kFrames * static_cast<f64>(kFrameSeconds);
        EXPECT_LE(static_cast<f64>(timeline->GetBakeCount()), realSeconds / SkyKeyframeSchedule::kMinRealSecondsBetweenBakes + 3.0);
        EXPECT_GE(timeline->GetBlendCount(), kFrames / 3u) << "the frames between keyframes were not blended";
        // A quarter of a degree of sun a frame is more than an eye overlooks: every
        // frame shows its own sky (issue #2190).
        EXPECT_GE(timeline->GetPictureCount(), kFrames * 9u / 10u) << "the picture fell behind the clock";
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, TimeOfDaySkyEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });
} // namespace OloEngine::Tests
