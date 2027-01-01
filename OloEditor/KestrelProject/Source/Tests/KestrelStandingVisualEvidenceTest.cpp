// OLO_TEST_LAYER: L6

// Headless 1920x1080 captures of where people stand and wait, on a copy of the owner's playtest save of 31 December:
// the longest queue from above and from beside, the road by the lift, the top of the lift and the ski school's class.
// Run in its own process with OLO_KESTREL_STANDING_VISUAL=gl or vulkan; OLO_KESTREL_STANDING_SAVE names another save. No window is shown. The PNGs go to git-ignored
// OloEditor/assets/tests/visual/standing/; look at them. The assertions only say that the frame is not empty.

#include "OloEnginePCH.h"

#include "KestrelGuestFlowTestSupport.h"
#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/Presentation/ValleyVisuals.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    TEST(KestrelStandingVisualEvidence, QueuesBreaksAndLessonsInTheOwnersResort)
    {
        const auto mode = Env::Get("OLO_KESTREL_STANDING_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_STANDING_VISUAL=gl or vulkan to capture where people stand";
        const bool vulkan = *mode == "vulkan";
        const auto save = RepositoryRoot() / Env::Get("OLO_KESTREL_STANDING_SAVE").value_or("build-cached/review/night/evidence/Saves/save_resort-1_1.olosave");
        if (!std::filesystem::exists(save))
            GTEST_SKIP() << "owner playtest save not present";
        const auto copy = FreshTempDir("standing-visual") / "copy.olosave";
        std::filesystem::copy_file(save, copy, std::filesystem::copy_options::overwrite_existing);
        std::vector<u8> payload;
        ASSERT_TRUE(SaveGameFile::ReadPayload(copy, payload));

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL where people stand"));
        ResetWaterSystems();
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        // The game's scene first, as the game does: how snow on the ground looks is the scene's and not in a save, and
        // without it the ground is bare grass in January.
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->PinGameContent();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, payload));
        // The HUD's scripts do not run here, so its canvases would only show placeholders.
        std::vector<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.push_back(Entity{ entity, scene.Raw() });
        for (Entity canvas : canvases)
            scene->DestroyEntity(canvas);
        auto& clock = Clock::Ensure(*scene);
        clock.StepBudgetMicroseconds = 0;
        clock.Pacing.Speed = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });

        // The save is of the morning: on until the longest queue is long, a little after ten.
        const u64 minutes = std::stoull(Env::Get("OLO_KESTREL_STANDING_MINUTES").value_or("90"));
        const u64 when = Clock::Now(*scene) / 60 * 60 + minutes * 60;
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 }));
        for (u32 i = 0; i < 40'000 && Clock::Now(*scene) < when; ++i)
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        ASSERT_EQ(Clock::Now(*scene), when);

        scene->SetGridVisible(false);
        scene->SetWorldAxisHelperVisible(false);
        scene->SetLightGizmosVisible(false);
        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));

        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        const auto frame = [&](const glm::vec3& eye, const glm::vec3& target, f32 step)
        {
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(eye);
            transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), glm::vec3(0, 1, 0)));
            Construction::DrawBuildings(*scene); // the game does it itself, a capture has no Application
            GuestCrowd::Present(*scene, step, true);
            WinterLook::Present(*scene, step);
            if (const auto* lifts = GuestCrowd::LiftFrame(*scene))
            {
                for (const auto& [id, cable] : lifts->Lines)
                {
                    if (auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(cable.Symbol)))
                    {
                        entity->GetComponent<UIImageComponent>().m_IconName.clear();
                        entity->GetComponent<UIImageComponent>().m_Color.a = 0.0f;
                        entity->GetComponent<UIPanelComponent>() = {};
                        entity->GetComponent<UIPanelComponent>().m_BackgroundColor.a = 0.0f;
                    }
                }
            }
            scene->OnUpdateRuntime(Timestep{ step });
        };
        const auto ground = [&](const glm::vec3& at)
        { return glm::vec3(at.x, Construction::GroundHeight(*scene, { at.x, at.z }).value_or(at.y), at.z); };
        frame(glm::vec3(0.0f, 2'000.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 0.1f);
        const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/standing";
        const auto shoot = [&](const std::string& name, const glm::vec3& eye, const glm::vec3& target)
        {
            scene->SetRenderingEnabled(true);
            for (int i = 0; i < 60; ++i)
                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                     { frame(eye, target, 1.0f / 60.0f); }));
            scene->SetRenderingEnabled(false);
            const auto file = directory / (name + (vulkan ? "_Vulkan.png" : "_OpenGL.png"));
            const auto pixels = CaptureUIComposite(file);
            ASSERT_FALSE(pixels.empty());
            std::cout << "[Standing] " << file.string() << " at second " << Clock::Now(*scene) << "\n";
            EXPECT_GT(MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight), 20.0) << name << " is black";
        };

        const auto* lifts = GuestCrowd::LiftFrame(*scene);
        ASSERT_TRUE(lifts && !lifts->Lines.empty());
        std::vector<u64> order;
        for (const auto& [id, line] : lifts->Lines)
            order.push_back(id);
        std::ranges::sort(order, [&](u64 a, u64 b)
                          { return lifts->Lines.at(a).Queue > lifts->Lines.at(b).Queue; });
        for (sizet rank = 0; rank < std::min<sizet>(order.size(), 3); ++rank)
        {
            const auto& line = lifts->Lines.at(order[rank]);
            std::cout << "[Standing] lift " << rank << ": " << line.Queue << " wait, cramped " << line.Bottom.Cramped << ", lanes " << line.Bottom.Queue.Count << "\n";
            const glm::vec3 foot = line.Stations[0].Origin, top = line.Stations[1].Origin;
            const glm::vec3 up(std::sin(line.Yaw), 0.0f, std::cos(line.Yaw)), side(up.z, 0.0f, -up.x);
            // By the station, so that two builds with different queues have the same picture.
            const glm::vec3 middle = ground(foot - 22.0f * up);
            const auto tag = std::to_string(rank);
            ASSERT_NO_FATAL_FAILURE(shoot("Above" + tag, middle - 26.0f * up + 14.0f * side + glm::vec3(0.0f, 34.0f, 0.0f), middle));
            const glm::vec3 beside = ground(middle + 24.0f * side - 8.0f * up) + glm::vec3(0.0f, 5.0f, 0.0f);
            ASSERT_NO_FATAL_FAILURE(shoot("Beside" + tag, beside, middle + glm::vec3(0.0f, 1.0f, 0.0f)));
            const glm::vec3 high = ground(top - 10.0f * up + 30.0f * side) + glm::vec3(0.0f, 16.0f, 0.0f);
            ASSERT_NO_FATAL_FAILURE(shoot("Top" + tag, high, top + glm::vec3(0.0f, 1.0f, 0.0f)));
            ASSERT_NO_FATAL_FAILURE(shoot("Wide" + tag, foot - 60.0f * up + glm::vec3(0.0f, 110.0f, 0.0f), foot));
        }
        // Who is beside or on the road in those pictures, and why: whoever crosses it may be there, whoever waits may not.
        TArray<LiftBoarding::KeepOut> keepOut;
        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(*scene, valley);
        ValleyVisuals::CollectKeepOuts(*scene, valley, keepOut);
        for (const auto& body : GuestCrowd::Members(*scene))
        {
            for (const auto& member : body)
            {
                const glm::vec3 at = scene->RebasedToAbsolute(glm::vec3(member.Transform[3]));
                const auto* guest = GuestCrowd::GuestShown(*scene, Lifts::kGuestRiderBit | member.StableID);
                if (guest && std::ranges::any_of(keepOut, [&](const auto& one)
                                                 { return one.Road && one.Contains({ at.x, at.z }, 2.0f); }))
                    std::cout << "[Standing] by the road: guest " << member.StableID << " act " << static_cast<u32>(guest->Act) << " since "
                              << guest->Since << " until " << guest->WakeAt << " at " << at.x << ", " << at.z << "\n";
            }
        }
        for (const auto& school : SkiSchool::SchoolsOf(*scene))
            ASSERT_NO_FATAL_FAILURE(shoot("School" + std::to_string(school.Id), school.Center + glm::vec3(40.0f, 38.0f, 40.0f), school.Center));
        // The class wherever it is.
        glm::vec3 pupils(0.0f);
        f32 count = 0.0f;
        for (const auto& body : GuestCrowd::Members(*scene))
        {
            for (const auto& member : body)
            {
                const auto* guest = GuestCrowd::GuestShown(*scene, Lifts::kGuestRiderBit | member.StableID);
                if (guest && guest->Act == Guests::Activity::Learning && count < 8.0f)
                {
                    pupils += scene->RebasedToAbsolute(glm::vec3(member.Transform[3]));
                    count += 1.0f;
                }
            }
        }
        if (count > 0.0f)
            ASSERT_NO_FATAL_FAILURE(shoot("Class", pupils / count + glm::vec3(16.0f, 14.0f, 16.0f), pupils / count));
    }
} // namespace Kestrel::Tests
