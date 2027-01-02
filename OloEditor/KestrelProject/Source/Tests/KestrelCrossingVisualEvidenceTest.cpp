// OLO_TEST_LAYER: L6

// Guests on foot from a lift or the end of a piste to the next one, on a copy of a save: nobody jumps, and pictures of
// one on the way. OLO_KESTREL_CROSSING=vulkan, gl or dry (no card, no pictures), OLO_KESTREL_CROSSING_SAVE=<file>.
// Run in its own process. Writes PNGs into git-ignored OloEditor/assets/tests/visual/crossing/.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        using namespace ConstructionFixture;
        namespace G = Guests;

        constexpr u64 kDay = 24 * 3'600;
    } // namespace

    TEST(KestrelCrossingVisualEvidence, GuestsWalkFromOneLiftToTheNext)
    {
        const auto mode = Env::Get("OLO_KESTREL_CROSSING"), source = Env::Get("OLO_KESTREL_CROSSING_SAVE");
        if (!mode || mode->empty() || !source)
            GTEST_SKIP() << "Set OLO_KESTREL_CROSSING=vulkan, gl or dry and OLO_KESTREL_CROSSING_SAVE to a save";
        ASSERT_TRUE(*mode == "vulkan" || *mode == "gl" || *mode == "dry") << *mode;
        const bool vulkan = *mode == "vulkan", dry = *mode == "dry";

        const auto copy = FreshTempDir("crossing-save") / "copy.olosave";
        std::filesystem::copy_file(*source, copy);
        std::vector<u8> bytes;
        ASSERT_TRUE(SaveGameFile::ReadPayload(copy, bytes));

        VisualCaptureDevice device;
        if (!dry)
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL guests between two lifts"));

        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        scene->PinGameContent();
        scene->PrepareNewGameWorld({});
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, bytes));
        // The HUD's scripts do not run here, so its canvases would only show placeholders.
        TArray<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.Add(Entity{ entity, scene.Raw() });
        for (Entity canvas : canvases)
            scene->DestroyEntity(canvas);
        auto& clock = Clock::Ensure(*scene);
        clock.Pacing.Speed = 0;
        clock.StepBudgetMicroseconds = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });

        // A clear morning with lifts running.
        bool clear = false;
        for (u64 day = Clock::Now(*scene) / kDay + 1, last = day + 40; day < last && !clear; ++day)
        {
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, day * kDay + 11 * 3'600, 0));
            const glm::vec2 stop = glm::vec2(static_cast<f32>(Arrival::Places::kStop.X), static_cast<f32>(Arrival::Places::kStop.Z)) * 0.01f;
            const auto sky = Weather::Sample(*scene, { stop.x, 0.0f, stop.y });
            ASSERT_TRUE(sky);
            clear = sky->CloudFraction < 0.25f && Climate::Kind(*sky) == Climate::Precipitation::None;
        }
        ASSERT_TRUE(clear) << "no clear morning in 40 days";

        scene->SetGridVisible(false);
        scene->SetWorldAxisHelperVisible(false);
        scene->SetLightGizmosVisible(false);
        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        if (!dry)
        {
            Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
            SceneTransition::ApplySceneRenderSettings(*scene);
            scene->SetRenderingEnabled(true);
        }
        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        glm::vec3 eye = scene->RebasedToAbsolute(camera.GetComponent<TransformComponent>().Translation), target = eye + glm::vec3(0.0f, -0.5f, 1.0f);
        const auto present = [&](f32 step)
        {
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(eye);
            transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), glm::vec3(0, 1, 0)));
            GuestCrowd::Present(*scene, step, true);
            WinterLook::Present(*scene, step);
            scene->OnUpdateRuntime(Timestep{ step });
        };
        const auto frame = [&](f32 step)
        {
            if (dry)
                present(step);
            else
                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                     { present(step); }));
        };
        const auto drawn = [&](u64 guest) -> std::optional<glm::mat4>
        {
            for (const auto& body : GuestCrowd::Members(*scene))
            {
                for (const auto& member : body)
                {
                    if (member.StableID == (guest & ~Lifts::kGuestRiderBit))
                        return member.Transform;
                }
            }
            return std::nullopt;
        };
        const auto onGround = [&](glm::vec2 at)
        { return glm::vec3(at.x, Construction::GroundHeight(*scene, at).value_or(0.0f), at.y); };
        const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/crossing";
        const auto shoot = [&](const std::string& name)
        {
            for (int i = 0; i < 60; ++i)
                ASSERT_NO_FATAL_FAILURE(frame(1.0f / 60.0f));
            const auto file = directory / (name + (vulkan ? "_Vulkan.png" : "_OpenGL.png"));
            const auto pixels = CaptureUIComposite(file);
            ASSERT_FALSE(pixels.empty()) << name;
            const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
            std::cout << "[Crossing] " << file.string() << " mean_luminance=" << luminance << '\n';
            EXPECT_GT(luminance, 20.0) << name << " is black";
            EXPECT_LT(luminance, 250.0) << name << " is blown out";
        };

        const auto placeOf = [&](u64 node) -> const PisteNetwork::Point&
        { return PisteNetwork::Find(*scene)->GetNodes().at(node).Position; };
        // One who carries the skis, and one who steps across with them on.
        for (const bool steps : { false, true })
        {
            std::optional<G::Guest> chosen;
            for (u32 minute = 0; minute < 240 && !chosen; ++minute)
            {
                scene->SetRenderingEnabled(false);
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) / 60 * 60 + 60, 0));
                scene->SetRenderingEnabled(!dry);
                for (const auto& guest : G::Find(*scene)->Present)
                {
                    if (guest.About != G::Errand::Across)
                        continue;
                    const auto &from = placeOf(guest.Where), &to = placeOf(guest.Destination);
                    const f64 metres = std::hypot(static_cast<f64>(to.X - from.X), static_cast<f64>(to.Z - from.Z)) / 100.0;
                    // Hardly begun, so nearly the whole way can be seen: the few steps take half a minute, the way with the skis
                    // on the shoulder two or three.
                    if (!chosen && guest.Act == G::Activity::Walking && guest.About == G::Errand::Across && (metres <= static_cast<f64>(G::Tuning::kShuffleMetres)) == steps &&
                        guest.Since + (steps ? 3 : 20) >= Clock::Now(*scene))
                        chosen = guest;
                }
            }
            const std::string name = steps ? "Steps" : "Carries";
            if (!chosen)
            {
                ADD_FAILURE() << name << ": nobody in four hours, so nothing is shown";
                continue;
            }
            const u64 from = Clock::Now(*scene);
            const auto &leaves = placeOf(chosen->Where), &comes = placeOf(chosen->Destination);
            const glm::vec2 way = glm::vec2(static_cast<f32>(comes.X - leaves.X), static_cast<f32>(comes.Z - leaves.Z)) * 0.01f;
            std::cout << std::format("[Crossing] {}: guest {} {:.0f} m in {} s\n", name, chosen->Id, glm::length(way), chosen->WakeAt - chosen->Since);
            // The shown sun follows a jump of the clock at its own pace: until it is there, every picture is too dark.
            for (u32 i = 0; i < 2'000 && clock.Rate.SolarHandoff; ++i)
                ASSERT_NO_FATAL_FAILURE(frame(1.0f / 60.0f));
            EXPECT_FALSE(clock.Rate.SolarHandoff);
            std::optional<glm::vec3> last;
            f32 fastest = 0.0f, covered = 0.0f;
            u32 missing = 0, inLift = 0;
            sizet shot = 0;
            constexpr std::array kShares{ 0.08, 0.35, 0.6, 0.95 };
            const auto until = static_cast<f64>(chosen->WakeAt);
            for (f64 now = static_cast<f64>(from); now < until; now += 0.1)
            {
                // Between two steps of the simulation, as in the running game.
                clock.Pacing.LastRunningSpeed = Clock::kWatchSpeed;
                clock.State.Now = static_cast<u64>(now);
                clock.Pacing.OwedMicroseconds = static_cast<u64>((now - std::floor(now)) * 1'000'000.0);
                ASSERT_NO_FATAL_FAILURE(frame(0.1f));
                const auto body = drawn(chosen->Id);
                if (!body)
                {
                    ++missing;
                    last.reset();
                    continue;
                }
                const glm::vec3 at = scene->RebasedToAbsolute(glm::vec3((*body)[3]));
                if (last)
                {
                    const f32 speed = glm::distance(glm::vec2(at.x, at.z), glm::vec2(last->x, last->z)) / 0.1f;
                    if (speed > 2.0f)
                        std::cout << std::format("[Crossing] {:.1f} s after setting off: {:.1f} m/s\n", now - static_cast<f64>(chosen->Since), speed);
                    fastest = std::max(fastest, speed);
                    covered += 0.1f * speed;
                }
                last = at;
                // Not through what is built at a lift.
                const auto* lifts = GuestCrowd::LiftFrame(*scene);
                ASSERT_NE(lifts, nullptr);
                for (const auto& [id, line] : lifts->Lines)
                {
                    for (u32 end = 0; end < 2; ++end)
                    {
                        const glm::vec3 offset = at - line.Stations[end].Origin;
                        const glm::vec4& box = end == 0 ? line.Bottom.Footprint : line.Top.Footprint;
                        const f32 c = std::cos(line.Yaw), s = std::sin(line.Yaw);
                        const glm::vec2 here(offset.x * c - offset.z * s, offset.x * s + offset.z * c);
                        inLift += here.x > box.x && here.y > box.y && here.x < box.z && here.y < box.w ? 1u : 0u;
                    }
                }
                if (!dry && shot < kShares.size() && now - static_cast<f64>(chosen->Since) >= kShares[shot] * (until - static_cast<f64>(chosen->Since)))
                {
                    const glm::vec2 side = glm::normalize(glm::vec2(-way.y, way.x) + 0.4f * way);
                    target = at + glm::vec3(0.0f, 0.6f, 0.0f);
                    eye = onGround(glm::vec2(at.x, at.z) + 6.5f * side) + glm::vec3(0.0f, 2.2f, 0.0f);
                    ASSERT_NO_FATAL_FAILURE(shoot(std::format("{}_{}", name, shot)));
                    if (shot == 1)
                    {
                        target = at;
                        eye = at + 60.0f * glm::vec3(0.0f, std::sin(0.7f), std::cos(0.7f));
                        ASSERT_NO_FATAL_FAILURE(shoot(name + "_Strategy60m"));
                    }
                    ++shot;
                }
            }
            std::cout << std::format("[Crossing] {}: {:.0f} m as drawn, at most {:.1f} m/s, not drawn for {} pictures\n", name, covered, fastest, missing);
            clock.State.Now = from; // the simulation goes on from where it was
            clock.Pacing.OwedMicroseconds = 0;
            EXPECT_EQ(missing, 0u) << name;
            EXPECT_GT(covered, 0.5f * glm::length(way)) << name << ": stands still";
            ASSERT_TRUE(last) << name;
            EXPECT_LT(glm::distance(glm::vec2(last->x, last->z), glm::vec2(static_cast<f32>(comes.X), static_cast<f32>(comes.Z)) * 0.01f), 15.0f) << name << ": does not arrive";
            EXPECT_EQ(inLift, 0u) << name << ": through a lift's station";
            EXPECT_LT(fastest, 4.0f) << name << ": somebody jumps";
        }
    }
} // namespace Kestrel::Tests
