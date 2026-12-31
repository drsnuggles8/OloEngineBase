// OLO_TEST_LAYER: L6

// Headless 1920x1080 captures of KESTREL's pistes on the real start scene (#2206): a built run and a
// harder branch, open and closed, close up, from the height the player builds at and from across the
// valley, at noon and in the evening. The second test draws one with the game's own tool and HUD: a pointer
// inside this process clicks from the top station to the bottom one, drags a point, draws a line that
// nothing can repair and builds the good one with Enter.
//
// Run each in its own process with OLO_KESTREL_PISTE_VISUAL=gl or vulkan. No window is shown and the real
// mouse is not touched. The PNGs (KestrelPiste_<Backend>_<Path>_<View>.png) go to git-ignored
// OloEditor/assets/tests/visual/; look at them: the assertions only say that something was drawn where it belongs.
// OLO_KESTREL_PISTE_FILM=1 also writes every second frame of the drawing for a film.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelTrailLine.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/PisteMarks.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif
#include "OloEngine/Terrain/GroundMark.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        using namespace ConstructionFixture;

        struct View
        {
            const char* Name;
            glm::vec3 Eye;    // from the piste's middle, metres
            glm::vec3 Target; // from the piste's middle
        };
        // The three details of PisteMarks, and one look along the edge at skier height.
        constexpr std::array<View, 4> kViews{ {
            { "Close", { 40.0f, 60.0f, 95.0f }, { 0.0f, 0.0f, 0.0f } },
            { "Edge", { 12.0f, 3.5f, 60.0f }, { 4.0f, 0.0f, 10.0f } },
            { "Strategy", { 260.0f, 520.0f, 620.0f }, { 0.0f, 0.0f, 0.0f } },
            { "Valley", { 900.0f, 1700.0f, 2100.0f }, { 0.0f, 0.0f, 0.0f } },
        } };
    } // namespace

    TEST(KestrelPisteVisualEvidence, BuiltPistesAreMarkedFromEveryDistance)
    {
        const auto mode = Env::Get("OLO_KESTREL_PISTE_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_PISTE_VISUAL=gl or vulkan to capture the marked pistes";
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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL piste capture"));

        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        // The HUD's scripts do not run here, so its canvases would only show placeholders, and nothing
        // but this test moves the camera.
        TArray<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.Add(Entity{ entity, scene.Raw() });
        for (Entity canvas : canvases)
            scene->DestroyEntity(canvas);
        auto sites = scene->GetAllEntitiesWith<KestrelConstructionComponent>();
        ASSERT_NE(sites.begin(), sites.end()) << "KestrelStart.olo has no construction site";
        sites.get<KestrelConstructionComponent>(*sites.begin()).OpeningCapital = 1'000'000;
        scene->PinGameContent();
        // Midwinter, with the snow of the autumn before it: runs need it to open (#2169).
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
        auto& clock = Clock::Ensure(*scene);
        clock.Pacing.Speed = 0;
        clock.StepBudgetMicroseconds = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });

        // A clear, dry day whatever the seed brings: in fog the runs cannot be seen from afar, and
        // the pictures would compare fog with fog.
        {
            auto* weather = Weather::Find(*scene);
            ASSERT_NE(weather, nullptr);
            auto& today = weather->Today;
            for (auto* sky : { &today.Station, &today.Summit })
            {
                sky->TemperatureC = -8.0f;
                sky->PrecipitationMm = 0.0f;
                sky->CloudFraction = 0.05f;
                sky->RelativeHumidity = 0.5f;
                sky->WindMetresPerSecond = 2.0f;
            }
        }

        // First Descent's tow and blue run, and a black branch that leaves the run away from the tow and stays closed.
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const auto built = LiftTool::FindBuilt(*scene, C::Find(*scene)->Records[0].Id);
        ASSERT_TRUE(built);
        const auto run = FirstDescent::Run(*scene, *built);
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, PisteNetwork::kBuildTrail, run));
        const u64 pisteId = C::Find(*scene)->Records.Last().Id;
        PisteNetwork::TrailCommand branch;
        branch.Work = run.Work;
        branch.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_black");
        branch.From = C::Find(*scene)->Records.Last().Trail.FirstNode + 1;
        branch.Count = 3;
        branch.Points[0] = run.Points[1];
        branch.Points[1] = { run.Points[1].X - 6'000, run.Points[1].Z + 7'000 };
        branch.Points[2] = { run.Points[1].X - 8'000, run.Points[1].Z + 18'000 };
        std::fill_n(branch.WidthsCm.begin(), branch.Count, 1'400u);
        std::ranges::copy(std::string_view("Steep Larch"), branch.Name.begin());
        const auto quote = C::GetTrailPreview(*scene, branch);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        branch.QuotedCost = quote.Cost;
        branch.TerrainSource = quote.Required.TerrainSource;
        branch.ForestSource = quote.Required.ForestSource;
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, PisteNetwork::kBuildTrail, branch));
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ pisteId }));

        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        // What the runtime does when it opens a scene.
        SceneTransition::ApplySceneRenderSettings(*scene);

        const glm::vec2 middle(static_cast<f32>(run.Points[1].X) * 0.01f, (static_cast<f32>(run.Points[1].Z) + static_cast<f32>(run.Points[2].Z)) * 0.005f);
        const glm::vec3 centre(middle.x, C::GroundHeight(*scene, middle).value_or(0.0f), middle.y);
        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        const auto capture = [&](const View& view, const std::string& name, bool marks) -> std::vector<u8>
        {
            scene->SetRenderingEnabled(true);
            // Two images a frame: every mark this view needs is there after a few of them. The exposure takes longer.
            for (int i = 0; i < 90; ++i)
            {
                device.Frame([&]
                             {
                    auto& transform = camera.GetComponent<TransformComponent>();
                    transform.Translation = scene->AbsoluteToRebased(centre + view.Eye);
                    transform.SetRotation(glm::quatLookAt(glm::normalize(view.Target - view.Eye), glm::vec3(0, 1, 0)));
                    // The module's frame presentation needs a running application, which this process has not.
                    GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                    WinterLook::Present(*scene, 1.0f / 60.0f); // the simulation's snow on the ground
                    // The control: the same frame, lift and all, with the marks alone faded out.
                    for (const auto& [segment, entry] : GuestCrowd::MarkFrame(*scene)->BySegment)
                        for (u32 detail = 0; detail < PisteMarks::kDetails; ++detail)
                            (void)SetGroundMarkOpacity(*scene, entry.Ids[detail], marks ? entry.Opacity[detail] : 0.0f);
                    scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
            }
            scene->SetRenderingEnabled(false);
            const auto path = editorRoot / "assets" / "tests" / "visual" / ("KestrelPiste_" + backend + "_" + name + ".png");
            std::cout << "[Piste] " << path.string() << '\n';
            return CaptureUIComposite(path);
        };

        auto& settings = Renderer3D::GetRendererSettings();
        const std::array<std::pair<RenderingPath, const char*>, 3> paths{ { { RenderingPath::Forward, "Forward" }, { RenderingPath::ForwardPlus, "ForwardPlus" }, { RenderingPath::Deferred, "Deferred" } } };
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 12 * 3'600, 0));
        for (const auto& [path, pathName] : paths)
        {
            settings.Path = path;
            Renderer3D::ApplyRendererSettings();
            for (const View& view : kViews)
            {
                const auto shot = capture(view, std::string(pathName) + "_" + view.Name, true);
                const auto plain = capture(view, std::string(pathName) + "Off_" + view.Name, false);
                ASSERT_FALSE(shot.empty() || plain.empty());
                const u64 changed = DifferingPixels(shot, plain);
                std::cout << "[Piste] " << backend << " " << pathName << " " << view.Name << ": the marks change " << changed << " pixels\n";
                EXPECT_GT(changed, 2'000u) << pathName << " " << view.Name;
            }
        }
        // The evening: marks that tint the snow go dark with it.
        settings.Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 17 * 3'600 + 40 * 60, 0));
        ASSERT_FALSE(capture(kViews[2], "Forward_StrategyEvening", true).empty());

        const auto* marks = GuestCrowd::MarkFrame(*scene);
        ASSERT_NE(marks, nullptr);
        for (const auto& [segment, entry] : marks->BySegment)
            for (const auto image : entry.Images)
                EXPECT_NE(image, PisteMarks::World::Image::Failed) << "stretch " << segment;
    }

    TEST(KestrelPisteVisualEvidence, APisteIsDrawnWithAFewClicksAndBuiltWithEnter)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        const auto mode = Env::Get("OLO_KESTREL_PISTE_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_PISTE_VISUAL=gl or vulkan to capture the drawing of a piste";
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";
        const auto filmed = Env::Get("OLO_KESTREL_PISTE_FILM");
        const bool film = filmed && !filmed->empty() && *filmed != "0";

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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL piste drawing capture"));
        ASSERT_TRUE(StartScriptRuntimeOnce());

        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetIs3DModeEnabled(true);
        scene->SetRenderingEnabled(false);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        scene->PinGameContent();
        scene->OnRuntimeStart();
        struct StopRuntimeOnExit
        {
            Ref<Scene>& Target;
            ~StopRuntimeOnExit()
            {
                SyntheticInput::Reset();
                Input::DiscardPendingKeyPresses();
                Target->OnRuntimeStop();
            }
        } stopRuntime{ scene };
        SceneTransition::ApplySceneRenderSettings(*scene);
        auto& clock = *Clock::Find(*scene);
        clock.StepBudgetMicroseconds = 0;
        clock.Pacing.Speed = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        // By day, as a player draws it: the world begins at midnight.
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 10 * 3'600, 0));
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const auto built = LiftTool::FindBuilt(*scene, C::Find(*scene)->Records[0].Id);
        ASSERT_TRUE(built);
        const auto run = FirstDescent::Run(*scene, *built);

        scene->SetRenderingEnabled(true);
        u32 frames = 0;
        const auto save = [&](const std::string& name)
        {
            const auto path = editorRoot / "assets" / "tests" / "visual" / ("KestrelPiste_" + backend + "_" + name + ".png");
            std::cout << "[Piste] " << path.string() << '\n';
            return CaptureUIComposite(path);
        };
        const auto step = [&](u32 count)
        {
            for (u32 i = 0; i < count; ++i)
            {
                device.Frame([&]
                             {
                    GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                    WinterLook::Present(*scene, 1.0f / 60.0f); // the simulation's snow on the ground
                    scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                if (film && ++frames % 2 == 0)
                    (void)save(std::format("Film_{:04}", frames / 2));
            }
        };
        const auto press = [&](KeyCode key)
        {
            SyntheticInput::SetKey(key, true);
            Input::OnKeyAction(key, true);
            step(2);
            SyntheticInput::SetKey(key, false);
            Input::OnKeyAction(key, false);
            step(2);
        };
        glm::vec2 pointer(960.0f, 540.0f);
        const auto place = [&](const PisteNetwork::Point& point, glm::vec2 aside = {})
        {
            const glm::vec2 at = glm::vec2(static_cast<f32>(point.X), static_cast<f32>(point.Z)) * 0.01f + aside;
            return glm::vec3(at.x, C::GroundHeight(*scene, at).value_or(0.0f), at.y);
        };
        // The hand: about a quarter of a second to the next place.
        const auto moveTo = [&](const glm::vec3& where)
        {
            const auto pixel = PixelOf(*scene, where);
            ASSERT_TRUE(pixel) << "behind the camera";
            ASSERT_TRUE(pixel->x > 60.0f && pixel->x < 1'860.0f && pixel->y > 90.0f && pixel->y < 990.0f)
                << "the opening view does not show this place: " << pixel->x << ", " << pixel->y;
            const glm::vec2 from = pointer;
            for (u32 i = 1; i <= 15; ++i)
            {
                pointer = glm::mix(from, *pixel, glm::smoothstep(0.0f, 1.0f, static_cast<f32>(i) / 15.0f));
                SyntheticInput::SetMousePosition(pointer);
                step(1);
            }
            step(8); // the line follows
        };
        const auto button = [&](bool down)
        {
            SyntheticInput::SetMouseButton(Mouse::ButtonLeft, down);
            step(2);
        };
        const auto click = [&](const glm::vec3& where)
        {
            ASSERT_NO_FATAL_FAILURE(moveTo(where));
            button(true);
            button(false);
        };

        SyntheticInput::SetMousePosition(pointer);
        step(20);
        const auto before = save("Draw_0_Before");
        press(Key::T);
        const i32 records = C::Find(*scene)->Records.Num();

        // A line from one side of the tow to the other: its riders are in the way, and no bend repairs that.
        const auto top = run.Points[0], bottom = run.Points[run.Count - 1];
        const PisteNetwork::Point upper{ top.X + (bottom.X - top.X) / 3, top.Z + (bottom.Z - top.Z) / 3 }, lower{ top.X + 2 * (bottom.X - top.X) / 3, top.Z + 2 * (bottom.Z - top.Z) / 3 };
        ASSERT_NO_FATAL_FAILURE(moveTo(place(top)));
        (void)save("Draw_1_StationCaught");
        ASSERT_NO_FATAL_FAILURE(click(place(top)));
        ASSERT_NO_FATAL_FAILURE(click(place(upper, { 55.0f, 0.0f })));
        ASSERT_NO_FATAL_FAILURE(click(place(lower, { -55.0f, 0.0f })));
        ASSERT_NO_FATAL_FAILURE(moveTo(place(lower, { -80.0f, 20.0f })));
        const auto refused = save("Draw_2_Refused");
        press(Key::Enter);
        step(4);
        EXPECT_EQ(C::Find(*scene)->Records.Num(), records) << "what cannot be built is not built";
        press(Key::Escape);

        // First Descent's own run, click by click.
        press(Key::T);
        ASSERT_NO_FATAL_FAILURE(click(place(top)));
        for (u32 i = 1; i + 1 < run.Count; ++i)
        {
            ASSERT_NO_FATAL_FAILURE(moveTo(place(run.Points[i])));
            if (i == 1)
                (void)save("Draw_3_FollowsThePointer");
            ASSERT_NO_FATAL_FAILURE(click(place(run.Points[i])));
        }
        ASSERT_NO_FATAL_FAILURE(moveTo(place(bottom)));
        (void)save("Draw_4_BottomStationCaught");
        ASSERT_NO_FATAL_FAILURE(click(place(bottom)));
        step(10);
        const auto done = save("Draw_5_Finished");
        // A point of the finished line is dragged out and back in a little.
        ASSERT_NO_FATAL_FAILURE(moveTo(place(run.Points[1])));
        button(true);
        ASSERT_NO_FATAL_FAILURE(moveTo(place(run.Points[1], { 25.0f, 0.0f })));
        (void)save("Draw_6_Dragged");
        ASSERT_NO_FATAL_FAILURE(moveTo(place(run.Points[1], { 8.0f, 0.0f })));
        button(false);
        step(10);
        press(Key::Enter);
        step(30);
        const auto& site = *C::Find(*scene);
        ASSERT_EQ(site.Records.Num(), records + 1) << "Enter builds what the clicks drew";
        const auto& piste = site.Records.Last();
        EXPECT_EQ(piste.Trail.From, built->Top);
        EXPECT_EQ(piste.Trail.To, built->Bottom);
        EXPECT_TRUE(C::IsSmoothTrail(piste));
        ASSERT_NO_FATAL_FAILURE(moveTo(glm::vec3(place(lower, { 90.0f, 0.0f }))));
        step(20);
        const auto after = save("Draw_7_Built");
        ASSERT_FALSE(before.empty() || refused.empty() || done.empty() || after.empty());
        const u64 drawn = DifferingPixels(before, done), marked = DifferingPixels(before, after);
        std::cout << "[Piste] " << backend << ": the drawing changes " << drawn << " pixels, the built piste " << marked << '\n';
        EXPECT_GT(drawn, 8'000u);
        EXPECT_GT(marked, 4'000u);
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }

    // Visual evidence for #2287 (mouse-only piste finishing: Build/Cancel sign, disabled reason,
    // width grips + metre sign, 100/200/300% UI text, all four themes, near screen edge & messages,
    // and live click/grip/right-drag/Escape verification).
    // Run with OLO_KESTREL_PISTE_SIGN_VISUAL=gl or vulkan.
    TEST(KestrelPisteSignVisualEvidence, CapturesSignAndControlsAcrossThemesAndScales)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        const auto mode = Env::Get("OLO_KESTREL_PISTE_SIGN_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_PISTE_SIGN_VISUAL=gl or vulkan to capture the piste build sign";
        const bool vulkan = (*mode == "vulkan" || *mode == "Vulkan");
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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL piste sign capture"));
        ASSERT_TRUE(StartScriptRuntimeOnce());

        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetIs3DModeEnabled(true);
        scene->SetRenderingEnabled(false);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        for (const auto entity : scene->GetAllEntitiesWith<KestrelConstructionComponent>())
            Entity{ entity, scene.Raw() }.GetComponent<KestrelConstructionComponent>().OpeningCapital = 1'000'000;
        scene->PinGameContent();
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
        scene->OnRuntimeStart();
        struct StopRuntimeOnExit
        {
            Ref<Scene>& Target;
            ~StopRuntimeOnExit()
            {
                Accessibility::Reset();
                SyntheticInput::Reset();
                Input::DiscardPendingKeyPresses();
                Target->OnRuntimeStop();
            }
        } stopRuntime{ scene };
        SceneTransition::ApplySceneRenderSettings(*scene);
        auto& clock = *Clock::Find(*scene);
        clock.StepBudgetMicroseconds = 0;
        clock.Pacing.Speed = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 10 * 3'600, 0));
        if (auto* weather = Weather::Find(*scene))
        {
            for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
            {
                sky->TemperatureC = -8.0f;
                sky->PrecipitationMm = 0.0f;
                sky->CloudFraction = 0.05f;
                sky->RelativeHumidity = 0.5f;
                sky->WindMetresPerSecond = 2.0f;
            }
        }

        ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const auto built = LiftTool::FindBuilt(*scene, C::Find(*scene)->Records[0].Id);
        ASSERT_TRUE(built);
        const auto run = FirstDescent::Run(*scene, *built);

        ScriptClass themeChecks("Kestrel.UI", "ThemeChecks");
        MonoMethod* applyPreset = themeChecks.GetMethod("ApplyPreset", 1);
        ASSERT_NE(applyPreset, nullptr);

        scene->SetRenderingEnabled(true);
        const auto save = [&](const std::string& name)
        {
            const auto path = editorRoot / "assets" / "tests" / "visual" / ("KestrelPisteSign_" + backend + "_" + name + ".png");
            std::cout << "[PisteSign] " << path.string() << '\n';
            return CaptureUIComposite(path);
        };
        const auto step = [&](u32 count)
        {
            for (u32 i = 0; i < count; ++i)
            {
                device.Frame([&]
                             {
                    GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                    WinterLook::Present(*scene, 1.0f / 60.0f);
                    scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
            }
        };
        const auto setTheme = [&](i32 id)
        {
            void* arg = &id;
            bool threw = false;
            (void)themeChecks.InvokeMethod(nullptr, applyPreset, &arg, &threw);
            ASSERT_FALSE(threw);
            step(4);
        };
        const auto setTextScale = [&](f32 scale)
        {
            auto a = Accessibility::Get();
            a.UITextScale = scale;
            Accessibility::Set(a);
            step(4);
        };
        const auto press = [&](KeyCode key)
        {
            SyntheticInput::SetKey(key, true);
            Input::OnKeyAction(key, true);
            step(2);
            SyntheticInput::SetKey(key, false);
            Input::OnKeyAction(key, false);
            step(2);
        };
        const auto place = [&](const PisteNetwork::Point& point, glm::vec2 aside = {})
        {
            const glm::vec2 at = glm::vec2(static_cast<f32>(point.X), static_cast<f32>(point.Z)) * 0.01f + aside;
            return glm::vec3(at.x, C::GroundHeight(*scene, at).value_or(0.0f), at.y);
        };
        const auto clickPixel = [&](glm::vec2 px)
        {
            SyntheticInput::SetMousePosition(px);
            step(2);
            SyntheticInput::SetMouseButton(Mouse::ButtonLeft, true);
            step(2);
            SyntheticInput::SetMouseButton(Mouse::ButtonLeft, false);
            step(4);
        };
        const auto clickWorld = [&](const glm::vec3& where)
        {
            const auto pixel = PixelOf(*scene, where);
            ASSERT_TRUE(pixel) << "point behind camera";
            clickPixel(*pixel);
        };
        const auto isShown = [&](const char* tag)
        {
            Entity e = scene->FindEntityByName(tag);
            if (!e || !e.HasComponent<UIRectTransformComponent>())
                return false;
            return e.GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x < 50'000.0f;
        };
        const auto centerOf = [&](const char* tag) -> std::optional<glm::vec2>
        {
            Entity e = scene->FindEntityByName(tag);
            if (!e || !e.HasComponent<UIResolvedRectComponent>())
                return std::nullopt;
            const auto& r = e.GetComponent<UIResolvedRectComponent>();
            return r.m_Position + r.m_Size * 0.5f;
        };

        SyntheticInput::SetMousePosition({ 960.0f, 540.0f });
        setTheme(1); // Alpine Enamel
        setTextScale(1.0f);
        step(25);

        const auto top = run.Points[0], bottom = run.Points[run.Count - 1];
        const PisteNetwork::Point upper{ top.X + (bottom.X - top.X) / 3, top.Z + (bottom.Z - top.Z) / 3 };
        const PisteNetwork::Point lower{ top.X + 2 * (bottom.X - top.X) / 3, top.Z + 2 * (bottom.Z - top.Z) / 3 };

        // 1. One point only: Build disabled with reason plate beside it, Cancel enabled.
        press(Key::T);
        ASSERT_NO_FATAL_FAILURE(clickWorld(place(top)));
        step(6);
        EXPECT_TRUE(isShown("Trail Build Button"));
        EXPECT_TRUE(isShown("Trail Cancel Button"));
        EXPECT_TRUE(isShown("Trail Build Reason"));
        EXPECT_FALSE(scene->FindEntityByName("Trail Build Button").GetComponent<UIButtonComponent>().m_Interactable);
        ASSERT_FALSE(save("OnePoint").empty());

        // 2. Valid piste with width grips & metre sign across all four themes.
        // Place the two mid-slope points, then press F to finish at the bottom station
        // without clicking through the floating Build sign.
        for (u32 i = 1; i + 1 < run.Count; ++i)
            ASSERT_NO_FATAL_FAILURE(clickWorld(place(run.Points[i])));
        press(Key::F);
        step(6);
        // Select a middle point so the width grips and metre sign stand cleanly beside the piste.
        ASSERT_NO_FATAL_FAILURE(clickWorld(place(run.Points[1])));
        // Widen slightly with ] so the metre sign shows a non-default width (e.g. 20 m).
        for (int w = 0; w < 4; ++w)
            press(Key::RightBracket);
        step(10);
        EXPECT_TRUE(isShown("Trail Build Button"));
        EXPECT_TRUE(scene->FindEntityByName("Trail Build Button").GetComponent<UIButtonComponent>().m_Interactable);
        EXPECT_FALSE(isShown("Trail Build Reason"));
        EXPECT_TRUE(isShown("Trail Width Tag"));

        struct ThemeCase
        {
            i32 Id;
            const char* Name;
        };
        constexpr std::array<ThemeCase, 4> kThemes = { {
            { 0, "GlacierInstrument" },
            { 1, "AlpineEnamel" },
            { 2, "TimberAndBrass" },
            { 3, "MapAndNotebook" },
        } };
        for (const auto& t : kThemes)
        {
            setTheme(t.Id);
            ASSERT_FALSE(save(std::string("Valid_") + t.Name).empty());
        }

        // 3. Valid piste at 200% and 300% UI scale (Alpine Enamel).
        setTheme(1);
        setTextScale(2.0f);
        ASSERT_FALSE(save("Valid_Text200").empty());
        setTextScale(3.0f);
        ASSERT_FALSE(save("Valid_Text300").empty());
        setTextScale(1.0f);

        // 4. Sign near the screen edge: pan camera right with D so the last point moves to the left edge.
        SyntheticInput::SetKey(Key::D, true);
        step(35);
        SyntheticInput::SetKey(Key::D, false);
        step(8);
        ASSERT_FALSE(save("NearEdge").empty());
        // Pan back.
        SyntheticInput::SetKey(Key::A, true);
        step(35);
        SyntheticInput::SetKey(Key::A, false);
        step(8);

        // 5. Refused piste at 100%, 200%, 300% UI scale.
        press(Key::Escape);
        step(4);
        EXPECT_FALSE(isShown("Trail Build Button")) << "Escape cancels the trail tool and hides the sign";
        press(Key::T);
        ASSERT_NO_FATAL_FAILURE(clickWorld(place(top)));
        ASSERT_NO_FATAL_FAILURE(clickWorld(place(upper, { 55.0f, 0.0f })));
        ASSERT_NO_FATAL_FAILURE(clickWorld(place(lower, { -55.0f, 0.0f })));
        step(10);
        EXPECT_TRUE(isShown("Trail Build Button"));
        EXPECT_FALSE(scene->FindEntityByName("Trail Build Button").GetComponent<UIButtonComponent>().m_Interactable);
        EXPECT_TRUE(isShown("Trail Build Reason"));
        ASSERT_FALSE(save("Refused_Text100").empty());
        setTextScale(2.0f);
        ASSERT_FALSE(save("Refused_Text200").empty());
        setTextScale(3.0f);
        ASSERT_FALSE(save("Refused_Text300").empty());
        setTextScale(1.0f);

        // 6. Live interaction checks: right-drag keeps points, right-click deletes, clicking Build submits
        // without placing an extra point behind the button, and NearMessages captures the sign beside messages.
        press(Key::Escape);
        step(4);
        EXPECT_FALSE(isShown("Trail Build Button"));

        const i32 recordsBefore = C::Find(*scene)->Records.Num();
        const glm::vec3 freeA = place(run.Points[1]);
        const glm::vec3 freeB = place(run.Points[2]);
        press(Key::T);
        ASSERT_NO_FATAL_FAILURE(clickWorld(freeA));
        ASSERT_NO_FATAL_FAILURE(clickWorld(freeB));
        step(8);
        EXPECT_TRUE(scene->FindEntityByName("Trail Build Button").GetComponent<UIButtonComponent>().m_Interactable);

        // Right-drag turns camera and must NOT delete the second point.
        SyntheticInput::SetMousePosition({ 960.0f, 540.0f });
        step(2);
        SyntheticInput::SetMouseButton(Mouse::ButtonRight, true);
        step(2);
        SyntheticInput::SetMousePosition({ 1040.0f, 540.0f });
        step(4);
        SyntheticInput::SetMouseButton(Mouse::ButtonRight, false);
        step(6);
        EXPECT_TRUE(scene->FindEntityByName("Trail Build Button").GetComponent<UIButtonComponent>().m_Interactable)
            << "right-drag must turn the camera without deleting a point";

        // Right-click without drag on open snow deletes the last point -> back to 1 point -> Build disabled.
        SyntheticInput::SetMousePosition({ 300.0f, 540.0f });
        step(2);
        SyntheticInput::SetMouseButton(Mouse::ButtonRight, true);
        step(2);
        SyntheticInput::SetMouseButton(Mouse::ButtonRight, false);
        step(6);
        EXPECT_FALSE(scene->FindEntityByName("Trail Build Button").GetComponent<UIButtonComponent>().m_Interactable)
            << "right-click without drag deletes the last point";

        // Place second point again (non-station, so FitTrail adds no bends) and click Build on screen!
        ASSERT_NO_FATAL_FAILURE(clickWorld(freeB));
        step(8);
        EXPECT_TRUE(scene->FindEntityByName("Trail Build Button").GetComponent<UIButtonComponent>().m_Interactable)
            << scene->FindEntityByName("Trail Build Reason Text").GetComponent<UITextComponent>().m_Text;
        const auto buildCenter = centerOf("Trail Build Button");
        ASSERT_TRUE(buildCenter);
        // Click Build and capture the "Building..." plate while the command is in flight (cursor still on Build).
        SyntheticInput::SetMousePosition(*buildCenter);
        step(2);
        SyntheticInput::SetMouseButton(Mouse::ButtonLeft, true);
        step(2);
        SyntheticInput::SetMouseButton(Mouse::ButtonLeft, false);
        step(2);
        ASSERT_FALSE(save("Building").empty());
        step(27);
        ASSERT_EQ(C::Find(*scene)->Records.Num(), recordsBefore + 1) << "clicking Build submits the piste";
        EXPECT_EQ(C::Find(*scene)->Records.Last().Shape.Points.Num(), 2) << "clicking Build must not also set a point on the mountain";
        EXPECT_FALSE(isShown("Trail Build Button")) << "sign hides once the piste is built";

        // Building the piste added a message to HUD Feed; draw a new piste and pan so the last point sits
        // right in the upper-left message area, verifying the sign dodges HUD Feed.
        press(Key::T);
        ASSERT_NO_FATAL_FAILURE(clickWorld(place(top)));
        ASSERT_NO_FATAL_FAILURE(clickWorld(place(run.Points[1], { 40.0f, 0.0f })));
        SyntheticInput::SetKey(Key::D, true);
        SyntheticInput::SetKey(Key::S, true);
        step(16);
        SyntheticInput::SetKey(Key::D, false);
        SyntheticInput::SetKey(Key::S, false);
        step(10);
        ASSERT_FALSE(save("NearMessages").empty());

        press(Key::Escape);
        setTheme(1);
        setTextScale(1.0f);
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace Kestrel::Tests
