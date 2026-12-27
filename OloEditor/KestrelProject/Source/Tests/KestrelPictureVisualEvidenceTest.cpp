// OLO_TEST_LAYER: L6

// Pictures and a film of KESTREL's own mountain as picture mode makes them (issue #2183), and its
// panel in every theme. Run in its own process with OLO_KESTREL_PICTURE_VISUAL=gl or vulkan.
// Windowless (KestrelVisualCapture.h): nothing appears on screen, no window size or display mode
// is touched. Everything goes to git-ignored OloEditor/assets/tests/visual/KestrelPicture_<Backend>/:
//
//   KESTREL-0001.png ...  the pictures, saved by the mode itself: the screen's size, twice and four
//                         times that, with blur, and in the evening with snowfall
//   View_*.png            the frames the player saw for the same views (no panel)
//   Panel_<Theme>_<Tab>.png
//   Flight_00.png ...     a flight, twelve frames: that the mode flies it. How it moves is judged
//                         in the film of the same views, scripts/film/plans/kestrel-picture-flight.json
//   FullLift_Game.png, FullLift_Picture.png
//                         the film's valley at its first lift with guests waiting: the game shows its
//                         sign over the station, the picture of the same view does not
//   FullLift_Hidden.png   the running game there with its interface hidden (F10, #2347)
//
// Asserts what a number can: sizes, that a picture is the view, that the panel is on the screen
// and not in the picture, that the four-times picture made small is the picture, and that the
// state digest is the same afterwards. Look at the pictures.

#include "OloEnginePCH.h"

#ifdef OLO_PLATFORM_WINDOWS
#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Playtest/HiddenInterface.h"
#include "Kestrel/Playtest/MenuTheme.h"
#include "Kestrel/Playtest/PictureScreen.h"
#include "Kestrel/Playtest/StyledMenu.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <stb_image/stb_image.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        namespace P = Picture;

        const Menu::Ui* s_PictureScreens = nullptr;
        void DrawPictureScreens(const u32 width, const u32 height)
        {
            if (s_PictureScreens)
                s_PictureScreens->Render(width, height);
        }

        struct Image
        {
            u32 Width = 0;
            u32 Height = 0;
            std::vector<u8> Rgba;
        };

        Image Load(const std::filesystem::path& file)
        {
            std::ifstream in(file, std::ios::binary);
            const std::string bytes{ std::istreambuf_iterator<char>(in), {} };
            int width = 0;
            int height = 0;
            int channels = 0;
            Image image;
            if (stbi_uc* read = ::stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size()), &width, &height, &channels, 4))
            {
                image.Width = static_cast<u32>(width);
                image.Height = static_cast<u32>(height);
                image.Rgba.assign(read, read + static_cast<sizet>(width) * static_cast<sizet>(height) * 4);
                ::stbi_image_free(read);
            }
            return image;
        }

        // `by` x `by` pixels as one.
        std::vector<u8> Shrink(const Image& image, const u32 by)
        {
            const u32 width = image.Width / by;
            const u32 height = image.Height / by;
            std::vector<u8> out(static_cast<sizet>(width) * height * 4);
            for (u32 y = 0; y < height; ++y)
                for (u32 x = 0; x < width; ++x)
                    for (u32 c = 0; c < 4; ++c)
                    {
                        u32 sum = 0;
                        for (u32 j = 0; j < by; ++j)
                            for (u32 i = 0; i < by; ++i)
                                sum += image.Rgba[(static_cast<sizet>(y * by + j) * image.Width + x * by + i) * 4 + c];
                        out[(static_cast<sizet>(y) * width + x) * 4 + c] = static_cast<u8>(sum / (by * by));
                    }
            return out;
        }

        // The mean of the most a channel moves, over the pixels that are snow in `screen` (every channel above 180):
        // where the forest's difference at the screen's size does not reach. Exposure 5 % off gives 11, a shift of
        // three pixels 4.5. 255 when nothing is snow or the sizes differ.
        f64 SnowDifference(const std::vector<u8>& screen, const std::vector<u8>& other)
        {
            if (screen.size() != other.size() || screen.empty())
                return 255.0;
            u64 sum = 0;
            u64 count = 0;
            for (sizet i = 0; i + 3 < screen.size(); i += 4)
            {
                if (std::min({ screen[i], screen[i + 1], screen[i + 2] }) <= 180)
                    continue;
                int most = 0;
                for (sizet c = 0; c < 3; ++c)
                    most = std::max(most, std::abs(static_cast<int>(screen[i + c]) - static_cast<int>(other[i + c])));
                sum += static_cast<u64>(most);
                ++count;
            }
            return count == 0 ? 255.0 : static_cast<f64>(sum) / static_cast<f64>(count);
        }

        // Pixels of the lifts' waiting sign's yellow (1.0, 0.76, 0.28): the snow is white, the
        // forest green and dark.
        u64 SignYellow(const std::vector<u8>& rgba)
        {
            u64 count = 0;
            for (sizet i = 0; i + 3 < rgba.size(); i += 4)
                count += rgba[i] > 215 && rgba[i + 1] > 150 && rgba[i + 1] < 225 && rgba[i + 2] < 120 && rgba[i] - rgba[i + 2] > 110 ? 1u : 0u;
            return count;
        }

        f64 MeanDifference(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            if (a.size() != b.size() || a.empty())
                return 255.0;
            u64 sum = 0;
            for (sizet i = 0; i < a.size(); ++i)
                sum += i % 4 == 3 ? 0u : static_cast<u64>(std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])));
            return static_cast<f64>(sum) / (static_cast<f64>(a.size()) * 0.75);
        }
    } // namespace

    // No sign of the game in a picture (#2183): the film's valley with guests waiting at its first
    // lift, which the game marks with a yellow sign over the station.
    // The share of pixels whose colour differs by more than 8 of 255 between two frames of the
    // same view: a map overlay changes most of the ground, even as faint as a picture's exposure
    // leaves it (half the pixels or more), and the guests moving between them about 1 %.
    [[nodiscard]] f64 Changed(const std::vector<u8>& a, const std::vector<u8>& b)
    {
        EXPECT_EQ(a.size(), b.size());
        u64 count = 0;
        for (sizet i = 0; i + 3 < std::min(a.size(), b.size()); i += 4)
        {
            i32 most = 0;
            for (sizet c = 0; c < 3; ++c)
                most = std::max(most, std::abs(static_cast<i32>(a[i + c]) - static_cast<i32>(b[i + c])));
            count += most > 8 ? 1u : 0u;
        }
        return a.empty() ? 1.0 : static_cast<f64>(count) / static_cast<f64>(a.size() / 4);
    }

    TEST(KestrelPictureVisualEvidence, APictureAtTheFullLiftHasNoSignOfTheGame)
    {
        const auto wanted = Env::Get("OLO_KESTREL_PICTURE_VISUAL");
        if (!wanted || wanted->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_PICTURE_VISUAL=gl or vulkan to take picture mode's pictures";
        const bool vulkan = *wanted == "vulkan";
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
        const auto out = editorRoot / "assets" / "tests" / "visual" / ("KestrelPicture_" + backend);
        const auto pictures = out / "FullLift";
        std::error_code ignored;
        std::filesystem::remove_all(pictures, ignored);
        std::filesystem::create_directories(pictures);

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL picture at the full lift"));
        const auto fixtures = ProjectDirectory() / "Fixtures";
        const auto document = [&fixtures](const char* name)
        {
            std::ifstream input(fixtures / name);
            return nlohmann::json::parse(input);
        };
        nlohmann::json configuration;
        for (const auto& entry : document("cp1-first-descent-speeds.json").at("configurations"))
            if (entry.value("id", "") == "first-descent-speed1")
                configuration = entry;
        ASSERT_FALSE(configuration.is_null());
        const GameModuleHost::ScopedFixedHostTime fixedTime;
        auto scene = PrepareGameFixtureScene(document("cp1-first-descent.json"), configuration, 42);
        struct StopOnExit
        {
            Scene& Target;
            ~StopOnExit()
            {
                Target.OnRuntimeStop();
            }
        } stopOnExit{ *scene };
        // The HUD's scripts do not run here, so its panels would stand empty over the valley: they
        // go, and the signs the game puts over the world are all of its interface that is left.
        TArray<Entity> panels;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            panels.Add(Entity{ entity, scene.Raw() });
        for (Entity panel : panels)
            panel.RemoveComponent<UICanvasComponent>();
        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        scene->SetRenderingEnabled(true);
        Clock::Find(*scene)->StepBudgetMicroseconds = 0;

        // Over the bottom station of the first lift (3545, -2805), looking down at it.
        const auto over = [&scene](const f32 x, const f32 metres, const f32 z)
        {
            const auto ground = Construction::GroundHeight(*scene, { x, z });
            EXPECT_TRUE(ground) << x << ", " << z << " is off the map";
            return glm::vec3(x, ground.value_or(0.0f) + metres, z);
        };
        Entity eye = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(eye);
        const auto view = CameraPath::LookingAt(over(3'600.0f, 90.0f, -2'690.0f), over(3'545.0f, 0.0f, -2'805.0f));
        const auto place = [&]
        {
            eye.GetComponent<TransformComponent>().Translation = scene->AbsoluteToRebased(view.Position);
            eye.GetComponent<TransformComponent>().SetRotation(CameraPath::Orientation(view));
        };
        place();
        PictureScreen screen;
        auto& mode = screen.Mode();
        const auto frames = [&](const u32 count)
        {
            for (u32 i = 0; i < count; ++i)
            {
                device.Frame([&]
                             { scene->OnUpdateRuntimeFixed(Timestep{ 1.0f / 60.0f }, 1.0f / 60.0f); });
                if (screen.IsActive())
                {
                    mode.Update({}, 1.0f / 60.0f);
                    if (mode.NeedsBetweenFrames())
                        mode.BetweenFrames();
                }
                else
                    place();
            }
        };
        // The guests come and wait, and the trees and the light settle.
        frames(400);
        const auto game = CaptureUIComposite(pictures / "FullLift_Game.png");
        ASSERT_TRUE(screen.Enter(*scene, { pictures, pictures / "places.json" }));
        frames(20);
        mode.TakePicture();
        for (u32 i = 0; i < 4'000 && mode.IsTakingPicture(); ++i)
            frames(1);
        ASSERT_FALSE(mode.IsTakingPicture());
        mode.FinishWriting();
        ASSERT_FALSE(mode.LastMessage().Caution) << mode.LastMessage().Text.ToView();
        const auto picture = Load(pictures / "KESTREL-0001.png");
        ASSERT_EQ(picture.Width, kCaptureWidth);
        std::filesystem::copy_file(pictures / "KESTREL-0001.png", pictures / "FullLift_Picture.png", std::filesystem::copy_options::overwrite_existing, ignored);
        screen.Leave();

        const u64 inTheGame = SignYellow(game);
        const u64 inThePicture = SignYellow(picture.Rgba);
        std::cout << std::format("[KestrelPicture] {} full lift: sign yellow {} pixels in the game, {} in the picture\n", backend, inTheGame, inThePicture);
        EXPECT_GE(inTheGame, 40u) << "the control: the game shows its sign over the full lift";
        EXPECT_LE(inThePicture, inTheGame / 10) << "the sign is in the picture";

        // A map overlay the player chose stays out of a picture, and is on the ground as before
        // afterwards (#2183, #2347): the snow depth, and the slope the legend explains.
        for (const auto& [kind, name] : { std::pair{ Overlays::Kind::SnowDepth, "SnowDepth" }, std::pair{ Overlays::Kind::Slope, "Slope" } })
        {
            Overlays::Description description;
            TerrainOverlayField field;
            u64 terrainId = 0;
            std::string reason;
            ASSERT_TRUE(Overlays::Describe(*scene, kind, description, reason)) << reason;
            ASSERT_TRUE(Overlays::BuildField(*scene, kind, field, terrainId, reason)) << reason;
            const auto terrain = scene->TryGetEntityWithUUID(OloEngine::UUID(terrainId));
            ASSERT_TRUE(terrain);
            ASSERT_TRUE(ShowTerrainOverlay(*scene, *terrain, BakeTerrainOverlay(field, description.Legend)));
            frames(60);
            const auto shown = CaptureUIComposite(pictures / std::format("Overlay_{}_Game.png", name));
            std::filesystem::remove(pictures / "KESTREL-0001.png", ignored);
            ASSERT_TRUE(screen.Enter(*scene, { pictures, pictures / "places.json" }));
            frames(20);
            mode.TakePicture();
            for (u32 i = 0; i < 4'000 && mode.IsTakingPicture(); ++i)
                frames(1);
            ASSERT_FALSE(mode.IsTakingPicture());
            mode.FinishWriting();
            ASSERT_FALSE(mode.LastMessage().Caution) << mode.LastMessage().Text.ToView();
            const auto overlaid = Load(pictures / "KESTREL-0001.png");
            ASSERT_EQ(overlaid.Width, kCaptureWidth);
            std::filesystem::copy_file(pictures / "KESTREL-0001.png", pictures / std::format("Overlay_{}_Picture.png", name), std::filesystem::copy_options::overwrite_existing,
                                       ignored);
            screen.Leave();
            frames(60);
            const auto again = CaptureUIComposite(pictures / std::format("Overlay_{}_Again.png", name));
            EXPECT_TRUE(IsTerrainOverlayShown(*scene, *terrain)) << name << " is gone after the picture";
            HideTerrainOverlay(*scene, *terrain);

            const f64 inGame = Changed(shown, game);
            const f64 inPicture = Changed(overlaid.Rgba, picture.Rgba);
            const f64 afterwards = Changed(again, shown);
            std::cout << std::format("[KestrelPicture] {} {} overlay: changes {:.2f} % of the game's frame and {:.2f} % of the picture; afterwards {:.2f} % differ from "
                                     "before it\n",
                                     backend, name, 100.0 * inGame, 100.0 * inPicture, 100.0 * afterwards);
            EXPECT_GT(inGame, 0.2) << "the control: the game shows " << name << " on the ground";
            // The guests move between any two of these frames: the same overlay 60 frames apart
            // differs in about 0.7 % of the pixels. A twentieth of the overlay's own change is left.
            EXPECT_LT(inPicture, inGame / 20.0) << name << " is on the ground in the picture";
            EXPECT_LT(afterwards, inGame / 20.0) << name << " is not as before after the picture";
        }

        // The game runs on without it, and with it again.
        HiddenInterface hidden;
        ASSERT_TRUE(hidden.Hide(*scene));
        frames(20);
        const u64 whileHidden = SignYellow(CaptureUIComposite(pictures / "FullLift_Hidden.png"));
        hidden.Show();
        frames(20);
        const u64 again = SignYellow(CaptureUIComposite(pictures / "FullLift_Again.png"));
        std::cout << std::format("[KestrelPicture] {} full lift: sign yellow {} pixels while hidden, {} afterwards\n", backend, whileHidden, again);
        EXPECT_LE(whileHidden, inTheGame / 10) << "the sign is over the running game";
        EXPECT_GE(again, inTheGame / 2) << "the sign did not come back";
    }

    TEST(KestrelPictureVisualEvidence, PicturesPanelAndFlightOfTheValley)
    {
        const auto wanted = Env::Get("OLO_KESTREL_PICTURE_VISUAL");
        if (!wanted || wanted->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_PICTURE_VISUAL=gl or vulkan to take picture mode's pictures";
        const bool vulkan = *wanted == "vulkan";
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
        const auto out = editorRoot / "assets" / "tests" / "visual" / ("KestrelPicture_" + backend);
        // This run's pictures are numbered from 1. Only files this test writes are removed.
        std::error_code error;
        for (std::filesystem::directory_iterator entry(out, error), end; !error && entry != end; entry.increment(error))
        {
            const auto name = entry->path().filename().string();
            if (name.ends_with(".png") && (name.starts_with("KESTREL-") || name.starts_with("View_") || name.starts_with("Panel_") || name.starts_with("Flight_")))
            {
                std::error_code ignored;
                std::filesystem::remove(entry->path(), ignored);
            }
        }

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL picture mode capture"));

        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        // The HUD's scripts do not run here; the scene's canvases stay, so that a picture shows
        // whether the mode hides them.
        for (const auto entity : scene->GetAllEntitiesWith<ScriptComponent>())
            scene->GetAllEntitiesWith<ScriptComponent>().get<ScriptComponent>(entity).ClassName.clear();
        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        Menu::Ui ui;
        ASSERT_TRUE(ui.LoadFonts());
        s_PictureScreens = &ui;
        scene->SetUIOverlay(&DrawPictureScreens);
        scene->PinGameContent();
        // Midwinter, with the snow of the autumn before it: the view a player takes pictures of.
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
        scene->OnRuntimeStart();
        struct StopOnExit
        {
            Scene& Target;
            ~StopOnExit()
            {
                Target.OnRuntimeStop();
                s_PictureScreens = nullptr;
            }
        } stopOnExit{ *scene };
        const GameModuleHost::ScopedFixedHostTime fixedTime;

        auto* clock = Clock::Find(*scene);
        ASSERT_NE(clock, nullptr);
        clock->StepBudgetMicroseconds = 0;
        clock->Pacing.Speed = 0;
        constexpr u64 kMorning = 10 * 3'600 + 30 * 60;
        ASSERT_TRUE(scene->GetGameState().Commands.Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ kMorning, 0, 0 }).Accepted);
        scene->SetRenderingEnabled(false);
        for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < kMorning; ++i)
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        ASSERT_EQ(Clock::Now(*scene), kMorning);
        for (u32 i = 0; i < 64; ++i)
            scene->OnUpdateRuntime(Timestep{ 0.25f });
        scene->SetRenderingEnabled(true);

        // The opening view, as the game shows it.
        Entity eye = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(eye);
        // Absolute metres, so many above the ground there. The resort's first lift begins at 3545, -2805.
        const auto over = [&scene](const f32 x, const f32 metres, const f32 z)
        {
            const auto ground = Construction::GroundHeight(*scene, { x, z });
            EXPECT_TRUE(ground) << x << ", " << z << " is off the map";
            return glm::vec3(x, ground.value_or(0.0f) + metres, z);
        };
        const auto opening = CameraPath::LookingAt(over(3'565.0f, 200.0f, -2'629.0f), over(3'565.0f, 0.0f, -2'925.0f));
        eye.GetComponent<TransformComponent>().Translation = scene->AbsoluteToRebased(opening.Position);
        eye.GetComponent<TransformComponent>().SetRotation(CameraPath::Orientation(opening));

        const auto digest = StateDigest::Compute(*scene).ToString();
        PictureScreen screen;
        ASSERT_TRUE(screen.Enter(*scene, { out, out / "places.json" }));
        auto& mode = screen.Mode();
        const Menu::Theme* theme = nullptr;
        // As the shell runs a frame: draw, then the mode, then what waits for the time between.
        const auto frames = [&](const u32 count, const f32 seconds = 1.0f / 60.0f)
        {
            for (u32 i = 0; i < count; ++i)
            {
                device.Frame([&]
                             {
                    ui.Begin(kCaptureWidth, kCaptureHeight, theme ? *theme : Menu::Themes()[0], /*input=*/false, { -1.0f, -1.0f });
                    if (theme)
                        screen.Draw(ui);
                    ui.End();
                    scene->OnUpdateRuntimeFixed(Timestep{ 1.0f / 60.0f }, 1.0f / 60.0f); });
                mode.Update({}, seconds);
                if (mode.NeedsBetweenFrames())
                    mode.BetweenFrames();
            }
        };
        u32 taken = 0;
        const auto take = [&](const std::string& what)
        {
            mode.TakePicture();
            for (u32 i = 0; i < 4'000 && mode.IsTakingPicture(); ++i)
                frames(1);
            EXPECT_FALSE(mode.IsTakingPicture());
            mode.FinishWriting();
            EXPECT_FALSE(mode.LastMessage().Caution) << what << ": " << mode.LastMessage().Text.ToView();
            ++taken;
            const auto file = out / std::format("KESTREL-{:04}.png", taken);
            const auto image = Load(file);
            std::cout << std::format("[KestrelPicture] {} {}: {} is {} x {}\n", backend, what, file.filename().string(), image.Width, image.Height);
            return image;
        };

        // ── The same view at three sizes ──
        frames(40);
        const auto view = CaptureUIComposite(out / "View_Morning.png");
        const auto one = take("the morning at the screen's size");
        ASSERT_EQ(one.Width, kCaptureWidth);
        ASSERT_EQ(one.Height, kCaptureHeight);
        const f64 same = MeanDifference(view, one.Rgba);
        mode.Choices().Scale = 2;
        const auto two = take("twice the size");
        ASSERT_EQ(two.Width, 2 * kCaptureWidth);
        mode.Choices().Scale = 4;
        const auto four = take("four times the size");
        ASSERT_EQ(four.Width, 4 * kCaptureWidth);
        ASSERT_EQ(four.Height, 4 * kCaptureHeight);
        // A larger picture is the same picture, only finer. It is compared with the twice-sized one, not the screen's: at
        // the screen's size the valley's forest is drawn differently from any larger size (x1 against x4 made small: 11 to
        // 12 on both backends; x2 against x4: 4.8), its trees evenly brighter; not the mesh levels and not the ambient occlusion. The picture at the screen's
        // size equals the view (`same`); the forest's difference is the renderer's at 1080 rows, printed for the record.
        const f64 smaller = MeanDifference(Shrink(two, 2), Shrink(four, 4));
        const f64 againstScreen = MeanDifference(one.Rgba, Shrink(four, 4));
        // And both larger ones are the screen's picture where it is snow: same exposure, camera and place (2.0 here).
        const f64 snowTwo = SnowDifference(one.Rgba, Shrink(two, 2));
        const f64 snowFour = SnowDifference(one.Rgba, Shrink(four, 4));
        std::cout << std::format("[KestrelPicture] {}: the picture against the view {:.2f}, four times the size against twice the size {:.2f}, "
                                 "against the screen's {:.2f}; on the snow twice {:.2f}, four times {:.2f} (levels of 255)\n",
                                 backend, same, smaller, againstScreen, snowTwo, snowFour);
        EXPECT_LT(same, 2.0);
        EXPECT_LT(smaller, 6.0);
        EXPECT_LT(snowTwo, 4.0) << "twice the size is the screen's picture where it is snow";
        EXPECT_LT(snowFour, 4.0) << "four times the size is the screen's picture where it is snow";
        mode.Choices().Scale = 1;

        // ── Blur, and an evening with snowfall ──
        mode.Choices().BlurStrength = 8;
        mode.FocusOnMiddle();
        frames(20);
        (void)CaptureUIComposite(out / "View_Blur.png");
        const auto blurred = take("blur in front and behind");
        // A picture that failed is empty, which counts as very different.
        ASSERT_EQ(blurred.Rgba.size(), one.Rgba.size());
        EXPECT_GT(MeanDifference(one.Rgba, blurred.Rgba), 0.2);
        mode.Choices().Blur = false;
        mode.Choices().OwnTime = true;
        mode.Choices().QuarterHour = 16 * 4;
        mode.Choices().Sky = P::Weather::Snowfall;
        // Snow needs time to fall into the view, and the sky to be baked.
        frames(240);
        (void)CaptureUIComposite(out / "View_EveningSnow.png");
        const auto evening = take("four in the afternoon, snowing");
        ASSERT_EQ(evening.Rgba.size(), one.Rgba.size());
        EXPECT_GT(MeanDifference(one.Rgba, evening.Rgba), 3.0);
        mode.Choices().OwnTime = false;
        mode.Choices().Sky = P::Weather::AsItIs;
        frames(120);
        const auto after = CaptureUIComposite(out / "View_MorningAgain.png");
        std::cout << std::format("[KestrelPicture] {}: the morning again against the first {:.2f}\n", backend, MeanDifference(view, after));
        EXPECT_LT(MeanDifference(view, after), 3.0) << "the picture's light ends with it";

        // ── The panel ──
        {
            // On the right, and nowhere else: the same view with and without it.
            screen.Show(PictureScreen::Tab::Picture);
            theme = &Menu::Themes()[0];
            frames(4);
            const auto panel = CaptureUIComposite(out / "Panel_OverTheMorning.png");
            const auto apart = [&](const u32 x0, const u32 x1)
            {
                u64 count = 0;
                for (u32 y = 40; y < 440; ++y)
                    for (u32 x = x0; x < x1; ++x)
                    {
                        const sizet pixel = (static_cast<sizet>(y) * kCaptureWidth + x) * 4;
                        int most = 0;
                        for (sizet c = 0; c < 3; ++c)
                            most = std::max(most, std::abs(static_cast<int>(panel[pixel + c]) - static_cast<int>(after[pixel + c])));
                        count += most > 12 ? 1u : 0u;
                    }
                return static_cast<f64>(count) / (400.0 * static_cast<f64>(x1 - x0));
            };
            ASSERT_EQ(panel.size(), after.size());
            EXPECT_GT(apart(1'400, 1'880), 0.7);
            EXPECT_LT(apart(40, 1'300), 0.05);
        }
        for (const auto& shown : Menu::Themes())
        {
            theme = &shown;
            std::string name;
            for (const char c : shown.DisplayName)
            {
                if (std::isalnum(static_cast<unsigned char>(c)))
                    name += c;
            }
            for (const auto& [tab, label] : { std::pair{ PictureScreen::Tab::Picture, "Picture" }, std::pair{ PictureScreen::Tab::Light, "Light" },
                                              std::pair{ PictureScreen::Tab::Film, "Film" }, std::pair{ PictureScreen::Tab::Places, "Places" } })
            {
                screen.Show(tab);
                mode.Choices().Blur = mode.Choices().OwnTime = true;
                frames(4);
                (void)CaptureUIComposite(out / std::format("Panel_{}_{}.png", name, label));
                mode.Choices().Blur = mode.Choices().OwnTime = false;
            }
        }
        const auto beside = take("with the panel on the screen");
        EXPECT_LT(MeanDifference(one.Rgba, beside.Rgba), 3.0) << "the panel is not in the picture";
        theme = nullptr;

        // ── A flight up the valley: the first and last views, and one between ──
        for (const auto& [from, at] : { std::pair{ over(3'565, 200, -2'489), over(3'565, 0, -2'925) },
                                        std::pair{ over(3'903, 150, -2'189), over(3'503, 0, -1'389) },
                                        std::pair{ over(3'503, 200, -1'289), over(3'203, 0, -189) } })
        {
            CameraPath::Point point;
            point.At = CameraPath::LookingAt(from, at);
            mode.View().Place(point);
            ASSERT_TRUE(mode.AddFlightPoint());
        }
        mode.Choices().FlightSeconds = 20;
        ASSERT_TRUE(mode.StartFlight());
        constexpr u32 kShots = 12;
        glm::vec3 last = mode.View().Get().At.Position;
        f32 travelled = 0.0f;
        for (u32 shot = 0; shot < kShots; ++shot)
        {
            const f32 step = (20.0f + 2.0f * P::Mode::kHoldSeconds - 0.5f) / (kShots * 12.0f);
            frames(12, step);
            const auto now = mode.View().Get().At.Position;
            travelled += glm::distance(now, last);
            last = now;
            EXPECT_EQ(mode.CurrentShot(), P::Shot::Flight);
            (void)CaptureUIComposite(out / std::format("Flight_{:02}.png", shot));
        }
        std::cout << std::format("[KestrelPicture] {}: the flight went {:.0f} m\n", backend, travelled);
        EXPECT_GT(travelled, 800.0f);
        screen.Leave();
        EXPECT_EQ(StateDigest::Compute(*scene).ToString(), digest);
    }
} // namespace Kestrel::Tests
#endif // OLO_PLATFORM_WINDOWS
