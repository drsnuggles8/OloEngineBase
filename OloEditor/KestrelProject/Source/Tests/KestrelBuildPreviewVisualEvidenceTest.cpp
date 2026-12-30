// OLO_TEST_LAYER: L6

// Placement preview of a building (ticket office) and a rope tow (#2287 item 3):
// real models in transparent grey when valid and transparent red when refused,
// across Forward, Forward+ and Deferred on OpenGL and Vulkan.
// Run in its own process with OLO_KESTREL_PREVIEW=vulkan or gl.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/build_preview/.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Presentation/BuildPreview.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <array>
#include <iostream>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        using namespace ConstructionFixture;

        constexpr int kWarmupFrames = 30;
        constexpr glm::vec2 kOfficeAt{ 366.0f, -1822.0f };
        constexpr glm::vec2 kTowBottom{ 322.0f, -1816.0f };
        constexpr glm::vec2 kTowTop{ 322.0f, -1960.0f };

        void OpenValley(Ref<Scene>& scene)
        {
            scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            TArray<Entity> canvases;
            for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
                canvases.Add(Entity{ entity, scene.Raw() });
            for (Entity canvas : canvases)
                scene->DestroyEntity(canvas);
            auto sites = scene->GetAllEntitiesWith<KestrelConstructionComponent>();
            ASSERT_NE(sites.begin(), sites.end());
            sites.get<KestrelConstructionComponent>(*sites.begin()).OpeningCapital = 10'000'000;
            scene->PinGameContent();
            auto& start = Clock::Ensure(*scene);
            start.StartYear = 1960;
            start.StartMonth = 1;
            scene->PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(*scene);
            clock.Pacing.Speed = 0;
            clock.StepBudgetMicroseconds = 0;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 11 * 3600, 0));
        }

        void ShowScene(Scene& scene)
        {
            scene.SetGridVisible(false);
            scene.SetWorldAxisHelperVisible(false);
            scene.SetLightGizmosVisible(false);
            scene.SetIs3DModeEnabled(true);
            scene.OnViewportResize(kCaptureWidth, kCaptureHeight);
            Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
            SceneTransition::ApplySceneRenderSettings(scene);
            scene.SetRenderingEnabled(true);
        }

        TEST(KestrelBuildPreviewVisualEvidence, BuildingAndRopeTowValidAndInvalid)
        {
            const auto mode = Env::Get("OLO_KESTREL_PREVIEW");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_PREVIEW=vulkan or gl to capture build previews";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";
            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL build preview"));

            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            ShowScene(*scene);

            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/build_preview";
            const std::string backend = vulkan ? "Vulkan" : "OpenGL";

            const auto ground = [&](glm::vec2 at)
            { return C::GroundHeight(*scene, at).value_or(0.0f); };
            const auto onGround = [&](glm::vec2 at, f32 above)
            { return glm::vec3(at.x, ground(at) + above, at.y); };

            const auto capture = [&](const std::string& label, const glm::vec3& eye, const glm::vec3& target, auto updatePreview)
            {
                for (int i = 0; i < kWarmupFrames; ++i)
                {
                    AssetManager::SyncWithAssetThread();
                    updatePreview();
                    device.Frame([&]()
                                 {
                        auto& transform = camera.GetComponent<TransformComponent>();
                        transform.Translation = scene->AbsoluteToRebased(eye);
                        transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), glm::vec3(0, 1, 0)));
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                }
                const auto file = directory / ("BuildPreview_" + label + "_" + backend + "_" +
                                               std::string(ToToken(Renderer3D::GetRendererSettings().Path)) + ".png");
                auto pixels = CaptureUIComposite(file);
                const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
                std::cout << "[BuildPreview] " << file.filename().string() << " mean_luminance=" << luminance << '\n';
                EXPECT_GT(luminance, 15.0) << label << " is black";
                EXPECT_LT(luminance, 250.0) << label << " is blown out";
            };

            const ContentRef officeRef = ContentRef::FromId("kestrel.building.ticket_office");
            const auto officeCmd = C::BuildingAt(officeRef, 0, kOfficeAt.x, kOfficeAt.y);
            const auto officeQuote = C::QuotePlacement(*scene, officeCmd);
            ASSERT_TRUE(officeQuote.Verdict.Accepted) << officeQuote.Verdict.Reason;
            const auto content = GameModuleHost::GetActiveContent();
            ASSERT_TRUE(content && content->Database);
            const auto officeSize = content->Database->Find("kestrel.building.ticket_office")->GetVec3("Size").value_or(glm::dvec3(10.0, 5.0, 8.0));
            const glm::vec3 officeBase{ kOfficeAt.x, officeQuote.CenterY - static_cast<f32>(officeSize.y) * 0.5f, kOfficeAt.y };
            const glm::vec3 officeEye = onGround(kOfficeAt + glm::vec2(14.0f, 18.0f), 4.5f);
            const glm::vec3 officeTarget = officeBase + glm::vec3(0.0f, 2.5f, 0.0f);

            const ContentRef towRef = ContentRef::FromId("kestrel.lift.rope_tow");
            const auto towCmd = Shaped(*scene, C::Kind::Lift, "kestrel.lift.rope_tow", { kTowBottom, kTowTop }, kLiftCorridor);
            const auto towQuote = C::QuotePlacement(*scene, towCmd);
            ASSERT_TRUE(towQuote.Verdict.Accepted && towQuote.Line.has_value()) << towQuote.Verdict.Reason;
            std::vector<BuildPreview::LiftSupport> towSupports;
            const f32 heading = static_cast<f32>(towQuote.Line->Heading());
            for (const auto& support : towQuote.Line->Supports)
            {
                const auto p = towQuote.Line->PointAt(support.Distance);
                towSupports.push_back({ { static_cast<f32>(p.x), static_cast<f32>(support.Ground), static_cast<f32>(p.y) },
                                        static_cast<f32>(support.Height),
                                        heading });
            }
            const glm::vec3 towEye = onGround(kTowBottom + glm::vec2(18.0f, 16.0f), 6.0f);
            const glm::vec3 towTarget = onGround(0.5f * (kTowBottom + kTowTop), 1.5f);

            for (const RenderingPath path : { RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred })
            {
                Renderer3D::GetRendererSettings().Path = path;
                Renderer3D::ApplyRendererSettings();

                capture("BuildingValid", officeEye, officeTarget, [&]()
                        { BuildPreview::ShowBuilding(*scene, officeRef, officeBase, 0.0f, true); });
                capture("BuildingInvalid", officeEye, officeTarget, [&]()
                        { BuildPreview::ShowBuilding(*scene, officeRef, officeBase, 0.0f, false); });
                BuildPreview::HideBuilding(*scene);

                capture("RopeTowValid", towEye, towTarget, [&]()
                        { BuildPreview::ShowLift(*scene, towRef, towSupports, true); });
                capture("RopeTowInvalid", towEye, towTarget, [&]()
                        { BuildPreview::ShowLift(*scene, towRef, towSupports, false); });
                BuildPreview::HideLift(*scene);
            }

            BuildPreview::Hide(*scene);
            BuildPreview::ClearCache();
        }
    } // namespace
} // namespace Kestrel::Tests
