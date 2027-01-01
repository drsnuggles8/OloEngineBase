// OLO_TEST_LAYER: L6

// Headless 1920x1080 pictures of the camera that follows somebody (issue #2370): in a chair, down the run and into
// the restaurant, from behind and through their eyes, the card, and a snowfall that stands still while the view
// turns. Run in its own process with OLO_KESTREL_FOLLOW_VISUAL=gl or vulkan. No window is shown. The PNGs
// (KestrelFollow_<Backend>_<Scene>_<View>_<n>.png) go to git-ignored OloEditor/assets/tests/visual/; look at them.

#include "OloEnginePCH.h"

#include "KestrelFollowTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Playtest/HiddenInterface.h"
#include "Kestrel/Presentation/WinterLook.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/Environment.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <format>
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
        auto& scene = *resort.Valley;
        scene.SetIs3DModeEnabled(true);
        scene.OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        std::cout << "[Follow] backend=" << backend << " path=" << ToToken(Renderer3D::GetRendererSettings().Path) << '\n';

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
                    FC::PresentFrame(scene, kFollowFrame);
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
        const u64 restaurant = Construction::Find(scene)->Records.Last().Id;
        const auto toTheDoor = [&](const Guests::Guest& guest)
        { return guest.Act == Guests::Activity::Resting && guest.Day.Facility == restaurant; };
        const std::array<Strip, 4> strips{ {
            { "Chair", 150, [&](const auto& who, const auto&)
              { return rides(who, true); } },
            { "Tow", 150, [&](const auto& who, const auto&)
              { return rides(who, false); } },
            { "Skiing", 100, [&](const auto&, const auto& guest)
              { return guest.Act == Guests::Activity::Skiing && Clock::Now(scene) < guest.Since + 15; } },
            { "Hut", 130, [&](const auto&, const auto& guest)
              { return toTheDoor(guest); } },
        } };
        for (const auto& strip : strips)
        {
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
                if (strip.Name != "Skiing" && strip.Name != "Hut")
                    EXPECT_EQ(FC::Followed(scene), *who) << name;
            }
        }

        // The card, and the whole interface round it.
        const auto skier = find([](const auto&, const auto& guest)
                                { return guest.Act == Guests::Activity::Skiing; });
        ASSERT_TRUE(skier);
        ASSERT_TRUE(FC::Start(scene, *skier));
        draw(90);
        hidden.Show();
        draw(30);
        capture("Card");
        ASSERT_TRUE(hidden.Hide(scene));

        // Snow in the air while the clock stands: it stays where it is while the player looks around.
        resort.SetSpeed(0);
        ScenePresentationOverride look = *scene.GetPresentationOverride();
        look.Weather = PictureSky{ .State = WeatherStateId::Snow, .CloudCoverage = 0.9f, .SunDimming = 0.5f, .Precipitation = 0.75f };
        ASSERT_TRUE(scene.SetPresentationOverride(look));
        draw(240);
        capture("Snowfall_0");
        draw(1);
        capture("Snowfall_1");
        draw(60);
        capture("Snowfall_2");
        FC::Stop(scene);
        draw(60);
        capture("Ended");
        hidden.Show();
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace Kestrel::Tests
