// OLO_TEST_LAYER: L6

// Headless 1920x1080 pictures of the camera that follows somebody (issue #2370): in a chair, down the run and into
// the restaurant, from behind and through their eyes, the card, and a snowfall that stands still while the view
// turns. Run in its own process with OLO_KESTREL_FOLLOW_VISUAL=gl or vulkan, and OLO_KESTREL_FOLLOW_ONLY=Chair (or Tow,
// Skiing, Hut, Card) for a part of it. No window is shown. The PNGs
// (KestrelFollow_<Backend>_<Scene>_<View>_<n>.png) go to git-ignored OloEditor/assets/tests/visual/; look at them.

#include "OloEnginePCH.h"

#include "KestrelFollowTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Playtest/HiddenInterface.h"
#include "Kestrel/Presentation/WinterLook.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/SyntheticInput.h"

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <format>
#include <chrono>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace FC = FollowCamera;
    using Follow::View;

    TEST(KestrelFollowVisualEvidence, AChairARunAndAHutFromBehindAndThroughTheirEyes)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        const auto mode = Env::Get("OLO_KESTREL_FOLLOW_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_FOLLOW_VISUAL=gl or vulkan to capture the camera that follows somebody";
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";
        const std::filesystem::path editorRoot = ProjectDirectory().parent_path();
        struct RestoreCwd
        {
            std::filesystem::path Path = std::filesystem::current_path();
            ~RestoreCwd()
            {
                std::error_code ignored;
                std::filesystem::current_path(Path, ignored);
            }
        } restoreCwd;
        std::filesystem::current_path(editorRoot);

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL follow capture"));
        ASSERT_TRUE(StartScriptRuntimeOnce());
        FollowResort resort(/*running=*/true);
        resort.LoadsModels = true;
        auto& scene = *resort.Valley;
        scene.SetIs3DModeEnabled(true);
        scene.OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        std::cout << "[Follow] backend=" << backend << " path=" << ToToken(Renderer3D::GetRendererSettings().Path) << '\n';

        std::vector<f64> spent; // microseconds a frame
        const auto draw = [&](const u32 frames)
        {
            scene.SetRenderingEnabled(true);
            for (u32 i = 0; i < frames; ++i)
            {
                AssetManager::SyncWithAssetThread();
                device.Frame([&]
                             {
                    Construction::DrawBuildings(scene); // the game does it itself, a capture has no Application
                    GuestCrowd::Present(scene, kFollowFrame, true);
                    const auto began = std::chrono::steady_clock::now();
                    FC::PresentFrame(scene, kFollowFrame);
                    spent.push_back(std::chrono::duration<f64, std::micro>(std::chrono::steady_clock::now() - began).count());
                    WinterLook::Present(scene, kFollowFrame);
                    scene.OnUpdateRuntime(Timestep{ kFollowFrame }); });
            }
            scene.SetRenderingEnabled(false);
        };
        const auto capture = [&](const std::string& name)
        {
            const auto path = editorRoot / "assets" / "tests" / "visual" / std::format("KestrelFollow_{}_{}.png", backend, name);
            std::cout << "[Follow] " << path.string() << '\n';
            EXPECT_FALSE(CaptureUIComposite(path).empty()) << name;
        };
        // Without drawing, until somebody is as wanted.
        const auto find = [&](const std::function<bool(const FC::Target&, const Guests::Guest&)>& wanted)
        {
            std::optional<FC::Target> found;
            for (u32 i = 0; i < 20'000 && !found; ++i)
            {
                resort.Frame();
                found = FindDrawnGuest(scene, [&](const Guests::Guest& guest)
                                       { return wanted({ FC::Kind::Person, 0, guest.Id & ~Lifts::kGuestRiderBit }, guest); });
            }
            return found;
        };

        resort.SetSpeed(Clock::kWatchSpeed);
        for (u32 i = 0; i < 120; ++i)
            resort.Frame();
        HiddenInterface hidden;
        ASSERT_TRUE(hidden.Hide(scene));
        draw(60);

        struct Strip
        {
            std::string_view Name;
            u32 Apart; // frames between two pictures
            std::function<bool(const FC::Target&, const Guests::Guest&)> Who;
        };
        const auto rides = [&](const FC::Target& who, const bool seated)
        {
            const auto* ride = RideOf(scene, who);
            return ride && ride->Seated == seated && ride->FromTop < -120.0f;
        };
        const auto& restaurant = Construction::Find(scene)->Records.Last();
        // A few seconds from the wall.
        const auto toTheDoor = [&](const FC::Target& who, const Guests::Guest& guest)
        {
            const auto* member = DrawnMember(scene, who.Id);
            if (guest.Act != Guests::Activity::Resting || guest.Day.Facility != restaurant.Id || !member || Clock::Now(scene) > guest.Since + 300)
                return false;
            const glm::vec3 off = scene.RebasedToAbsolute(glm::vec3(member->Transform[3])) - restaurant.Center;
            return glm::length(glm::vec2(off.x, off.z)) < 0.5f * std::max(restaurant.Size.x, restaurant.Size.z) + 9.0f;
        };
        const std::array<Strip, 4> strips{ {
            { "Chair", 150, [&](const auto& who, const auto&)
              { return rides(who, true); } },
            { "Tow", 150, [&](const auto& who, const auto&)
              { return rides(who, false); } },
            { "Skiing", 100, [&](const auto&, const auto& guest)
              { return guest.Act == Guests::Activity::Skiing && Clock::Now(scene) < guest.Since + 15; } },
            { "Hut", 130, [&](const auto& who, const auto& guest)
              { return toTheDoor(who, guest); } },
        } };
        const auto only = Env::Get("OLO_KESTREL_FOLLOW_ONLY");
        const auto wanted = [&](const std::string_view name)
        { return !only || only->empty() || only->find(name) != std::string::npos; };
        for (const auto& strip : strips)
        {
            if (!wanted(strip.Name))
                continue;
            if (strip.Name == "Hut")
                resort.MakeHungry();
            for (const View view : { View::Behind, View::Eyes })
            {
                const std::string name = std::format("{}_{}", strip.Name, view == View::Behind ? "Behind" : "Eyes");
                const auto who = find(strip.Who);
                ASSERT_TRUE(who) << name;
                ASSERT_TRUE(FC::Start(scene, *who, view)) << name;
                draw(75);
                for (u32 i = 0; i < 6; ++i)
                {
                    capture(std::format("{}_{}", name, i));
                    draw(strip.Apart);
                }
                std::ranges::sort(spent);
                std::cout << std::format("[Follow] {}: {:.0f} us a frame, 99 % {:.0f}\n", name, spent[spent.size() / 2], spent[spent.size() * 99 / 100]);
                spent.clear();
                if (strip.Name != "Skiing" && strip.Name != "Hut")
                    EXPECT_EQ(FC::Followed(scene), *who) << name;
            }
        }

        if (!wanted("Card"))
            return;
        // The card, and the whole interface round it.
        const auto skier = find([](const auto&, const auto& guest)
                                { return guest.Act == Guests::Activity::Skiing; });
        ASSERT_TRUE(skier);
        ASSERT_TRUE(FC::Start(scene, *skier));
        draw(90);
        hidden.Show();
        draw(30);
        capture("Card");

        // A real click: the card opens, C follows, and a click on the card's button looks through their eyes.
        SyntheticInput::Reset();
        FC::Cut(scene);
        resort.SetSpeed(0);
        const auto* member = DrawnMember(scene, skier->Id);
        ASSERT_TRUE(member);
        const glm::vec3 at = scene.RebasedToAbsolute(glm::vec3(member->Transform[3])) + glm::vec3(0.0f, 0.9f, 0.0f);
        ASSERT_TRUE(StrategyCameraDriver::LookFrom(scene, scene.GetPrimaryCameraEntity().GetUUID(), resort.Camera().GetRig().GetSettings(),
                                                   scene.AbsoluteToRebased(at), 0.4f, 0.9f, 40.0f));
        draw(60);
        const auto click = [&](const glm::vec2& pixel)
        {
            SyntheticInput::SetMousePosition(pixel);
            draw(10);
            SyntheticInput::SetMouseButton(Mouse::ButtonLeft, true);
            draw(4);
            SyntheticInput::SetMouseButton(Mouse::ButtonLeft, false);
            draw(10);
        };
        const auto pixel = PixelOf(scene, at);
        ASSERT_TRUE(pixel);
        click(*pixel);
        capture("Clicked");
        EXPECT_EQ(FC::Followed(scene).What, FC::Kind::Nobody);
        const auto middleOf = [&](const char* widget)
        {
            const auto& rect = scene.FindEntityByName(widget).GetComponent<UIResolvedRectComponent>();
            return rect.m_Position + 0.5f * rect.m_Size;
        };
        click(middleOf("Follow Button"));
        EXPECT_EQ(FC::Followed(scene), *skier) << "the button follows whoever was clicked";
        click(middleOf("Follow Button"));
        EXPECT_EQ(FC::Shown(scene), View::Eyes);
        draw(60);
        capture("CardEyes");
        SyntheticInput::Reset();
        FC::Show(scene, View::Behind);
        ASSERT_TRUE(hidden.Hide(scene));

        // Snow in the air while the clock stands: it stays where it is while the player looks around.
        resort.SetSpeed(0);
        ScenePresentationOverride look = *scene.GetPresentationOverride();
        look.Weather = PictureSky{ .State = WeatherStateId::Snow, .CloudCoverage = 0.9f, .SunDimming = 0.5f, .Precipitation = 0.75f };
        ASSERT_TRUE(scene.SetPresentationOverride(look));
        draw(240);
        capture("Snowfall_0");
        // The player looks round meanwhile.
        for (const i32 picture : { 1, 2 })
        {
            const glm::quat before = scene.GetPresentationOverride()->Orientation;
            SyntheticInput::SetMousePosition({ 960.0f, 540.0f });
            draw(2);
            SyntheticInput::SetMouseButton(Mouse::ButtonRight, true);
            draw(2);
            SyntheticInput::SetMousePosition({ 1'110.0f, 540.0f });
            draw(8);
            SyntheticInput::SetMouseButton(Mouse::ButtonRight, false);
            draw(4);
            EXPECT_LT(std::abs(glm::dot(scene.GetPresentationOverride()->Orientation, before)), 0.9995f) << "the view turned";
            capture(std::format("Snowfall_{}", picture));
        }
        FC::Stop(scene);
        draw(60);
        capture("Ended");
        hidden.Show();

        // A click on a station with its queue opens the lift, whoever stands before it. With the Guests overlay on, so
        // does one on the people of the queue.
        const auto shown = [&](const char* widget)
        { return scene.FindEntityByName(widget).GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x < 50'000.0f; };
        const auto clickOn = [&](const glm::vec3& place)
        {
            SyntheticInput::Reset();
            ASSERT_TRUE(StrategyCameraDriver::LookFrom(scene, scene.GetPrimaryCameraEntity().GetUUID(), resort.Camera().GetRig().GetSettings(),
                                                       scene.AbsoluteToRebased(place), 0.4f, 0.7f, 150.0f));
            draw(60);
            const auto there = PixelOf(scene, place);
            ASSERT_TRUE(there);
            click(*there);
            draw(10);
        };
        const auto inQueue = [&]() -> std::optional<FC::Target>
        {
            return FindDrawnGuest(scene, [&](const Guests::Guest& each)
                                  { return each.Act == Guests::Activity::WithLift && !RideOf(scene, { FC::Kind::Person, 0, each.Id & ~Lifts::kGuestRiderBit }); });
        };
        resort.SetSpeed(1);
        for (u32 i = 0; i < 6'000 && !inQueue(); ++i)
            resort.Frame();
        const auto waits = inQueue();
        ASSERT_TRUE(waits) << "nobody queues";
        resort.SetSpeed(0);
        draw(4);
        const u64 lift = GuestCrowd::GuestShown(scene, Lifts::kGuestRiderBit | waits->Id)->Where;
        const auto& lines = *GuestCrowd::LiftFrame(scene);
        const glm::vec3 station = lines.Lines.at(lines.Records.at(lift)).Stations[0].Origin;
        const auto placeOf = [&]
        { return scene.RebasedToAbsolute(glm::vec3(DrawnMember(scene, waits->Id)->Transform[3])) + glm::vec3(0.0f, 0.9f, 0.0f); };
        EXPECT_FALSE(shown("Lift Panel")) << "control";
        ASSERT_NO_FATAL_FAILURE(clickOn(station + glm::vec3(0.0f, 1.5f, 0.0f)));
        capture("StationClicked");
        EXPECT_TRUE(shown("Lift Panel"));
        EXPECT_FALSE(shown("Follow Card"));
        click({ 960.0f, 200.0f });
        click(middleOf("Dock Guests"));
        draw(30);
        ASSERT_NO_FATAL_FAILURE(clickOn(placeOf()));
        capture("QueueClicked");
        EXPECT_TRUE(shown("Lift Panel")) << "the queue's mark";
        EXPECT_FALSE(shown("Follow Card"));
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace Kestrel::Tests
