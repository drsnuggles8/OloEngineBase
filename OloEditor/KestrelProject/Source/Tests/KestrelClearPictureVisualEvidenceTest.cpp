// OLO_TEST_LAYER: L6

// The player's picture is clear (#2204): nothing out of focus, no flake across the screen, no
// see-through tree, no dark blotch on ground that lies in even shade.
//
// The first three tests are plain checks of the scenes and presets. The last one renders, hidden, at
// 3840x2160, and runs in its own process with OLO_KESTREL_CLEAR_PICTURE_VISUAL=gl or vulkan. Its three
// parts can be run one at a time with OLO_KESTREL_CLEAR_PICTURE_PART=pictures, trees or blotches. The
// PNGs (KestrelClearPicture_<Backend>_...) go to git-ignored OloEditor/assets/tests/visual/; look at them.
//
//   pictures  strategy distance, 50 m and 10 m, clear and snowing, every preset, _After and _Before.
//             "Before" is the build of the owner's playtest: Ultra with depth of field, motion blur and
//             colour fringes, flakes on the lens, the dithered tree fade.
//   trees     a camera that backs away from 60 m to past the trees' view distance, over every distance a
//             tree fades at, as numbered frames of the middle 1920x1080 pixels, both ways. Over bare
//             ground: against snow every outline is single-pixel grain to the hole count. Join them with
//             ffmpeg -framerate 30 -i KestrelClearPicture_OpenGL_Trees_After_%04d.png trees.mp4
//   blotches  the place of the playtest's pictures through a January day, and then every suspect
//             switched off in turn at OLO_KESTREL_CLEAR_PICTURE_HOUR (15.75): shadows, soft shadows,
//             cloud shadows, ambient occlusion, trees, the snow layer.
//
// For the blotches as they were, put the older include/TerrainDepthTess_EvaluationStage.glsl in place and
// also set OLO_KESTREL_CLEAR_PICTURE_BASELINE=1: the pictures are then named _Base and nothing is asserted.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/UserSettings.h"
#include "OloEngine/Precipitation/ScreenSpacePrecipitation.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <glm/gtc/constants.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;

        constexpr u32 kWidth = 3840;
        constexpr u32 kHeight = 2160;
        constexpr std::array<const char*, 3> kGameScenes{ "KestrelShell.olo", "KestrelStart.olo", "KestrelStress.olo" };
        constexpr std::array<QualityPreset, 4> kPresets{ QualityPreset::Low, QualityPreset::Medium, QualityPreset::High, QualityPreset::Ultra };

        // The lift of the playtest's pictures stood about here: its foot, and the slope at its top.
        constexpr glm::vec2 kLiftFoot{ 341.0f, -1791.0f };
        constexpr glm::vec2 kLiftTop{ 461.0f, -2266.0f };
        constexpr f32 kPitch = 1.0f; // the strategy camera's opening tilt

        Ref<Scene> LoadScene(const char* file)
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            if (!SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / file))
                return nullptr;
            return scene;
        }

        f64 Luminance(const std::vector<u8>& pixels, u32 x, u32 y)
        {
            const sizet at = (static_cast<sizet>(y) * kWidth + x) * 4;
            return 0.2126 * pixels[at] + 0.7152 * pixels[at + 1] + 0.0722 * pixels[at + 2];
        }

        // Mean luminance step between horizontal neighbours in the middle of the frame. Blur takes it away.
        f64 Detail(const std::vector<u8>& pixels)
        {
            f64 sum = 0.0;
            u64 count = 0;
            for (u32 y = kHeight / 4; y < 3 * kHeight / 4; y += 2)
            {
                for (u32 x = kWidth / 4; x < 3 * kWidth / 4; ++x, ++count)
                    sum += std::abs(Luminance(pixels, x + 1, y) - Luminance(pixels, x, y));
            }
            return sum / static_cast<f64>(count);
        }

        // The share of pixels, in the middle 1920x1080, that stand out from BOTH neighbours along a row
        // and along a column, the same way: single-pixel holes and grains, which is what a dithered fade
        // is made of and a branch is not.
        f64 Speckle(const std::vector<u8>& pixels)
        {
            constexpr f64 kStep = 10.0;
            u64 speckles = 0;
            u64 count = 0;
            for (u32 y = kHeight / 4; y < 3 * kHeight / 4; ++y)
            {
                for (u32 x = kWidth / 4; x < 3 * kWidth / 4; ++x, ++count)
                {
                    const f64 here = Luminance(pixels, x, y);
                    const std::array<f64, 4> steps{ here - Luminance(pixels, x - 1, y), here - Luminance(pixels, x + 1, y),
                                                    here - Luminance(pixels, x, y - 1), here - Luminance(pixels, x, y + 1) };
                    const bool brighter = std::ranges::all_of(steps, [](f64 step)
                                                              { return step > kStep; });
                    const bool darker = std::ranges::all_of(steps, [](f64 step)
                                                            { return step < -kStep; });
                    speckles += (brighter || darker) ? 1u : 0u;
                }
            }
            return static_cast<f64>(speckles) / static_cast<f64>(count);
        }

        // The share of the frame, in 32 x 32 tiles, that direct light reaches: brighter than the same
        // frame without the light of sun and moon. Every pixel counts: a few of them say more about where
        // a twig was in each frame than about the light.
        f64 DirectlyLit(const std::vector<u8>& frame, const std::vector<u8>& unlit)
        {
            constexpr u32 kTile = 32;
            constexpr f64 kStep = 1.5;
            u32 lit = 0;
            u32 count = 0;
            for (u32 ty = 0; ty + kTile <= kHeight; ty += kTile)
            {
                for (u32 tx = 0; tx + kTile <= kWidth; tx += kTile, ++count)
                {
                    f64 gain = 0.0;
                    for (u32 y = ty; y < ty + kTile; ++y)
                    {
                        for (u32 x = tx; x < tx + kTile; ++x)
                            gain += Luminance(frame, x, y) - Luminance(unlit, x, y);
                    }
                    lit += gain / static_cast<f64>(kTile * kTile) > kStep ? 1u : 0u;
                }
            }
            return static_cast<f64>(lit) / static_cast<f64>(count);
        }
    } // namespace

    TEST(KestrelClearPicture, NoPresetBlursAnyScreenOfTheGame)
    {
        for (const char* file : kGameScenes)
        {
            const auto scene = LoadScene(file);
            ASSERT_TRUE(scene) << file;
            for (const auto preset : kPresets)
            {
                // What the Settings screen applies when the player picks the preset.
                UserGraphicsSettings choice;
                choice.SelectPreset(preset);
                PostProcessSettings post = scene->GetPostProcessSettings();
                CopyTierPPFields(choice.Resolve(), post);
                EXPECT_FALSE(post.DOFEnabled) << file << ", " << QualityPresetToString(preset);
                EXPECT_FALSE(post.MotionBlurEnabled) << file << ", " << QualityPresetToString(preset);
                EXPECT_FALSE(post.ChromaticAberrationEnabled) << file << ", " << QualityPresetToString(preset);
            }
        }
    }

    TEST(KestrelClearPicture, NoSceneOfTheGameHasALensThatGetsWet)
    {
        for (const char* file : kGameScenes)
        {
            const auto scene = LoadScene(file);
            ASSERT_TRUE(scene) << file;
            EXPECT_FALSE(scene->GetPrecipitationSettings().LensImpactsEnabled) << file;
            EXPECT_FALSE(scene->GetPrecipitationSettings().ScreenStreaksEnabled) << file;
        }
    }

    // Without a temporal resolve a dithered fade is a screen door, so every tree layer has to ask for
    // the solid one. If the game ever turns temporal anti-aliasing on, look at the trees again.
    TEST(KestrelClearPicture, EveryTreeFadesWithoutHoles)
    {
        for (const auto& [file, trees] : { std::pair{ "KestrelStart.olo", 4u }, std::pair{ "KestrelStress.olo", 3u } })
        {
            const auto scene = LoadScene(file);
            ASSERT_TRUE(scene) << file;
            EXPECT_FALSE(scene->GetPostProcessSettings().TAAEnabled) << file;
            u32 layers = 0;
            for (const auto entity : scene->GetAllEntitiesWith<FoliageComponent>())
            {
                for (const auto& layer : scene->GetAllEntitiesWith<FoliageComponent>().get<FoliageComponent>(entity).m_Layers)
                {
                    if (!layer.MeshPath.Contains("Conifers"))
                        continue; // rock keeps its dither (#2166); grass and heath end at the feet of a near camera
                    EXPECT_TRUE(layer.LodSolidFade) << file << ": " << layer.Name.ToView();
                    ++layers;
                }
            }
            EXPECT_EQ(layers, trees) << file;
        }
    }

    TEST(KestrelClearPictureVisualEvidence, ThePicturesTheTreeFilmAndTheBlotches)
    {
        const auto mode = Env::Get("OLO_KESTREL_CLEAR_PICTURE_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_CLEAR_PICTURE_VISUAL=gl or vulkan to capture the player's picture at 3840x2160";
        ASSERT_TRUE(*mode == "gl" || *mode == "vulkan") << *mode;
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";
        const std::string part = Env::Get("OLO_KESTREL_CLEAR_PICTURE_PART").value_or("");
        const auto wants = [&](std::string_view name)
        { return part.empty() || part == name; };
        const bool baseline = Env::Get("OLO_KESTREL_CLEAR_PICTURE_BASELINE").value_or("") == "1";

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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL clear picture capture", kWidth, kHeight));

        auto scene = LoadScene("KestrelStart.olo");
        ASSERT_TRUE(scene);
        // The test moves the camera itself, and the HUD would cover the view.
        for (const auto entity : scene->GetAllEntitiesWith<ScriptComponent>())
            scene->GetAllEntitiesWith<ScriptComponent>().get<ScriptComponent>(entity).ClassName.clear();
        std::vector<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.emplace_back(entity, scene.get());
        for (Entity canvas : canvases)
            canvas.RemoveComponent<UICanvasComponent>();
        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kWidth, kHeight);
        Renderer3D::OnWindowResize(kWidth, kHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        scene->PinGameContent();
        // The playtest's winter: 1 January, with the snow since October. A new game starts in November now.
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
        scene->OnRuntimeStart();
        struct StopRuntimeOnExit
        {
            Ref<Scene>& Target;
            ~StopRuntimeOnExit()
            {
                Target->OnRuntimeStop();
            }
        } stopRuntime{ scene };

        auto* clock = Clock::Find(*scene);
        ASSERT_NE(clock, nullptr);
        clock->StepBudgetMicroseconds = 0;
        clock->Pacing.Speed = 0;
        const auto tick = [&](u32 frames, f32 dt = 1.0f / 60.0f)
        {
            for (u32 i = 0; i < frames; ++i)
                scene->OnUpdateRuntime(Timestep{ dt });
        };
        // The game module's frame hook puts the snowpack on the ground; it needs a running application, which a
        // test has not, so every rendered frame presents it here. Without it the winter was drawn as bare grass.
        bool presentWinter = true;
        // Between pictures the clock stands still so that the hour holds. A standing clock holds the weather too
        // (#2281), and the pictures are of a game that runs: the snow falls and lands on the lens as it does there.
        // At the slowest speed a minute of the day goes by in a second of pictures.
        const auto render = [&](u32 frames, u32 speed = 1)
        {
            scene->SetRenderingEnabled(true);
            clock->Pacing.Speed = speed;
            for (u32 i = 0; i < frames; ++i)
                device.Frame([&]
                             {
                                 if (presentWinter)
                                     Kestrel::WinterLook::Present(*scene, 1.0f / 60.0f);
                                 tick(1); });
            clock->Pacing.Speed = 0;
            scene->SetRenderingEnabled(false);
        };
        const auto advanceTo = [&](u64 when)
        {
            ASSERT_TRUE(scene->GetGameState().Commands.Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 }).Accepted);
            for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < when; ++i)
                tick(1);
            ASSERT_EQ(Clock::Now(*scene), when);
            tick(64, 0.25f); // the shown sun catches up with the calendar's hour
        };

        const auto terrains = scene->GetAllEntitiesWith<TransformComponent, TerrainComponent, FoliageComponent>();
        ASSERT_NE(terrains.begin(), terrains.end());
        const auto massif = *terrains.begin();
        auto& foliage = terrains.get<FoliageComponent>(massif);
        const auto groundAt = [&](glm::vec2 xz) -> f32
        {
            const auto& terrain = terrains.get<TerrainComponent>(massif);
            if (!terrain.m_TerrainData)
                return 150.0f; // the valley floor, until the first frame has loaded the terrain
            const glm::vec3 origin = scene->RebasedToAbsolute(terrains.get<TransformComponent>(massif).Translation);
            const glm::vec2 at = (xz - glm::vec2(origin.x, origin.z)) / glm::vec2(terrain.m_WorldSizeX, terrain.m_WorldSizeZ);
            return origin.y + terrain.m_TerrainData->GetHeightAt(at.x, at.y) * terrain.m_HeightScale;
        };

        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        const auto look = [&](glm::vec2 focus, f32 distance, f32 pitch = kPitch)
        {
            const glm::vec3 target(focus.x, groundAt(focus) + 2.0f, focus.y);
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(target + distance * glm::vec3(0.0f, std::sin(pitch), std::cos(pitch)));
            transform.SetRotationEuler({ -pitch, 0.0f, 0.0f });
        };

        const auto directory = editorRoot / "assets" / "tests" / "visual";
        const auto save = [&](const std::string& name)
        {
            return CaptureUIComposite(directory / std::format("KestrelClearPicture_{}_{}.png", backend, name), kWidth, kHeight);
        };
        const auto read = []
        { return CaptureUIComposite({}, kWidth, kHeight); };
        const auto saveMiddle = [&](const std::string& name, const std::vector<u8>& pixels)
        {
            std::filesystem::create_directories(directory);
            const u8* first = pixels.data() + (static_cast<sizet>(kHeight / 4) * kWidth + kWidth / 4) * 4;
            EXPECT_NE(stbi_write_png((directory / std::format("KestrelClearPicture_{}_{}.png", backend, name)).string().c_str(),
                                     static_cast<int>(kWidth / 2), static_cast<int>(kHeight / 2), 4, first, static_cast<int>(kWidth * 4)),
                      0);
        };
        const auto setWeather = [&](bool snowing)
        {
            auto& today = Weather::Find(*scene)->Today;
            for (auto* conditions : { &today.Station, &today.Summit })
            {
                conditions->TemperatureC = -8.0f;
                conditions->PrecipitationMm = snowing ? 24.0f : 0.0f;
                conditions->CloudFraction = snowing ? 1.0f : 0.15f;
            }
            today.PrecipitationStartHour = 0;
            today.PrecipitationHours = 24;
            tick(240); // past the director's 2.5 s transition
        };

        // The layers the scene draws with the solid fade: the trees, not its rock and its grass.
        std::vector<i32> treeLayers;
        for (i32 i = 0; i < foliage.m_Layers.Num(); ++i)
        {
            if (foliage.m_Layers[i].LodSolidFade)
                treeLayers.push_back(i);
        }
        ASSERT_FALSE(treeLayers.empty());

        // The two states of the game that are compared. The blotches' "before" is a shader (see above).
        const auto setClear = [&](bool clear)
        {
            for (const i32 i : treeLayers)
                foliage.m_Layers[i].LodSolidFade = clear;
            foliage.m_NeedsRebuild = true;
            render(4); // the forest is planted again on a worker thread
            for (u32 i = 0; i < 2'000 && (foliage.m_NeedsRebuild || foliage.m_Renderer->IsRebuilding()); ++i)
                render(1);
            EXPECT_FALSE(foliage.m_NeedsRebuild || foliage.m_Renderer->IsRebuilding()) << "the forest never settled";
            auto& precipitation = scene->GetPrecipitationSettings();
            precipitation.LensImpactsEnabled = !clear;
            precipitation.ScreenStreaksEnabled = !clear;
        };
        const auto applyPreset = [&](QualityPreset preset, bool clear)
        {
            auto tier = GetPresetSettings(preset);
            if (!clear && preset == QualityPreset::Ultra)
            {
                tier.DOFEnabled = true;
                tier.MotionBlurEnabled = true;
                tier.ChromaticAberrationEnabled = true;
            }
            SceneTransition::ApplyQualityTier(tier);
        };

        ASSERT_NO_FATAL_FAILURE(advanceTo(10 * 3'600 + 30 * 60));
        setWeather(false);
        look(kLiftFoot, 300.0f);
        render(60); // the sky, the terrain's textures and the forest settle
        ASSERT_TRUE(terrains.get<TerrainComponent>(massif).m_TerrainData);

        // The place with the most trees in a 60 m view around the lift: what the trees change there.
        glm::vec2 forest = kLiftFoot;
        if (wants("pictures") || wants("trees"))
        {
            std::vector<glm::vec2> places;
            for (const f32 radius : { 140.0f, 200.0f, 260.0f, 320.0f })
            {
                for (u32 i = 0; i < 8; ++i)
                {
                    const f32 angle = glm::two_pi<f32>() * static_cast<f32>(i) / 8.0f;
                    places.push_back(kLiftFoot + radius * glm::vec2(std::cos(angle), std::sin(angle)));
                }
            }
            u64 most = 0;
            for (const glm::vec2 place : places)
            {
                look(place, 60.0f);
                render(4);
                const auto with = read();
                foliage.m_Enabled = false;
                render(2);
                const auto without = read();
                foliage.m_Enabled = true;
                if (const u64 trees = DifferingPixels(with, without); trees > most)
                {
                    most = trees;
                    forest = place;
                }
            }
            std::cout << std::format("[ClearPicture] {} forest at ({:.0f}, {:.0f}): {} of {} pixels are trees\n", backend, forest.x, forest.y, most,
                                     kWidth * kHeight);
            ASSERT_GT(most, static_cast<u64>(kWidth) * kHeight / 10) << "no forest near the lift";
        }

        if (wants("pictures"))
        {
            struct Distance
            {
                const char* Name;
                f32 Metres;
            };
            constexpr std::array<Distance, 3> kDistances{ { { "Strategy", 450.0f }, { "50m", 50.0f }, { "10m", 10.0f } } };
            std::array<f64, 2> ultraDetail{};
            std::array<u32, 2> flakes{};
            for (const bool clear : { true, false })
            {
                setClear(clear);
                render(60);
                for (const bool snowing : { false, true })
                {
                    setWeather(snowing);
                    for (const auto preset : kPresets)
                    {
                        applyPreset(preset, clear);
                        for (const auto& distance : kDistances)
                        {
                            look(forest, distance.Metres);
                            render(snowing ? 90 : 24); // long enough for a flake to land
                            const auto pixels = save(std::format("{}_{}_{}_{}", snowing ? "Snow" : "Clear", distance.Name, QualityPresetToString(preset),
                                                                 clear ? "After" : "Before"));
                            ASSERT_FALSE(pixels.empty());
                            const f64 detail = Detail(pixels);
                            const u32 landed = ScreenSpacePrecipitation::GetActiveLensImpactCount();
                            std::cout << std::format("[ClearPicture] {} {} {} {} {}: detail {:.3f}, {} flakes on the lens\n", backend,
                                                     clear ? "after" : "before", snowing ? "snow" : "clear", distance.Name, QualityPresetToString(preset), detail,
                                                     landed);
                            flakes[clear ? 0 : 1] += landed;
                            if (!snowing && preset == QualityPreset::Ultra)
                                ultraDetail[clear ? 0 : 1] += detail;
                        }
                    }
                }
            }
            EXPECT_EQ(flakes[0], 0u);
            EXPECT_GT(flakes[1], 0u) << "the control has no flake on the lens either: this proves nothing";
            EXPECT_GT(ultraDetail[0], 1.15 * ultraDetail[1]) << "Ultra is as blurred as it was";
            setWeather(false);
        }

        if (wants("trees"))
        {
            applyPreset(QualityPreset::High, true);
            // Holes are counted over bare ground. Against snow every outline of a tree and every gap between
            // two is a step of more than the count's threshold, so the count rose from 0.02 % to 0.3 % of the
            // pixels in both fades alike and measured the snow instead of the fade.
            presentWinter = false;
            const Ref<SnowSurfaceMap> snowCover = scene->GetSnowSurface();
            scene->SetSnowSurface(nullptr);
            constexpr u32 kFrames = 240;
            // Every distance comes from the scene's own trees, so the film follows them when they change.
            const auto tree = foliage.m_Layers[treeLayers.front()];
            constexpr f32 kNearest = 60.0f;
            const f32 farthest = 1.05f * tree.ViewDistance;
            ASSERT_LT(kNearest, tree.MeshFadeStartDistance);
            struct Range
            {
                const char* Name;
                f32 From;
                f32 To;
                std::array<f64, 2> Speckles{};
                std::array<u32, 2> Frames{};
            };
            std::array<Range, 3> ranges{ { { "mesh to card", tree.MeshFadeStartDistance, tree.MeshViewDistance },
                                           { "thinning", tree.DensityLodStartDistance, tree.FadeStartDistance },
                                           { "far end", tree.FadeStartDistance, tree.ViewDistance } } };
            for (const bool clear : { true, false })
            {
                setClear(clear);
                look(forest, kNearest);
                render(60);
                for (u32 frame = 0; frame < kFrames; ++frame)
                {
                    const f32 distance = kNearest * std::pow(farthest / kNearest, static_cast<f32>(frame) / static_cast<f32>(kFrames - 1));
                    look(forest, distance);
                    render(1);
                    const auto pixels = read();
                    ASSERT_FALSE(pixels.empty());
                    saveMiddle(std::format("Trees_{}_{:04}", clear ? "After" : "Before", frame), pixels);
                    for (auto& range : ranges)
                    {
                        if (distance < range.From || distance > range.To)
                            continue;
                        range.Speckles[clear ? 0 : 1] += Speckle(pixels);
                        ++range.Frames[clear ? 0 : 1];
                    }
                }
                // Standing still, where the dither was as visible as in motion.
                for (const auto& range : ranges)
                {
                    const f32 distance = 0.5f * (range.From + range.To);
                    look(forest, distance);
                    render(16);
                    (void)save(std::format("TreesStill_{:04.0f}m_{}", distance, clear ? "After" : "Before"));
                }
            }
            for (const auto& range : ranges)
            {
                ASSERT_GT(range.Frames[0], 0u) << range.Name;
                const f64 after = range.Speckles[0] / range.Frames[0];
                const f64 before = range.Speckles[1] / range.Frames[1];
                std::cout << std::format("[ClearPicture] {} trees, {} ({:.0f} to {:.0f} m): {:.3f} % single-pixel holes and grains, {:.3f} % with the dither\n",
                                         backend, range.Name, range.From, range.To, 100.0 * after, 100.0 * before);
                // Where the old fade left almost no holes either, there is nothing to halve. In the thinning
                // the few plants fading out at any distance are a few pixels across, so both films show only
                // grain there (0.03 % of the pixels, the dither's included). Such a range must stay that solid.
                constexpr f64 kSolid = 0.001;
                if (before < kSolid)
                    EXPECT_LT(after, kSolid) << range.Name << ": holes where the old fade had none";
                else
                    EXPECT_LT(after, 0.6 * before) << range.Name << ": the trees are still see-through";
            }
            setClear(true);
            scene->SetSnowSurface(snowCover);
            presentWinter = true;
        }

        if (!wants("blotches"))
            return;

        // The owner's preset and the slope at the top of the owner's lift, seen from about 145 m.
        applyPreset(QualityPreset::Ultra, true);
        const char* suffix = baseline ? "_Base" : "";
        constexpr f32 kViewDistance = 145.0f;
        auto suns = scene->GetAllEntitiesWith<DirectionalLightComponent, TimeOfDayComponent>();
        ASSERT_NE(suns.begin(), suns.end());
        Entity sun{ *suns.begin(), scene.get() };
        // Looked up at every use: shootUnlit takes the component away and puts it back.
        const auto light = [&sun]() -> DirectionalLightComponent&
        { return sun.GetComponent<DirectionalLightComponent>(); };
        const auto& sky = sun.GetComponent<TimeOfDayComponent>();
        // Frames that are compared are of one moment: in a pause trees, clouds and their shadows stand still
        // (#2281). In running weather the trees move between the two, and that was counted as light (#2324).
        constexpr u32 kPause = 0;
        const auto shoot = [&](const std::string& name)
        {
            render(24);
            render(24, kPause);
            return save(name + suffix);
        };
        // The same view without the directional light that stands for sun and moon: only the light of the
        // sky. A sun of no strength would not do, it leaves no sky either (#2190).
        const auto shootUnlit = [&](const std::string& name)
        {
            const DirectionalLightComponent kept = light();
            sun.RemoveComponent<DirectionalLightComponent>();
            render(24, kPause);
            auto pixels = save(name + "_Unlit" + suffix);
            sun.AddComponent<DirectionalLightComponent>(kept);
            return pixels;
        };
        // How much of the ground in view the mountains really shade from the light that lit the frame
        // (the sun, or the moon at night), from the height map alone. The light is read before the unlit
        // frame, which takes the light away and puts it back.
        const auto trulyShaded = [&](const glm::vec3& lightDirection)
        {
            const glm::vec3 toLight = -glm::normalize(lightDirection);
            if (toLight.y <= 0.0f)
                return 1.0f;
            u32 shaded = 0;
            u32 count = 0;
            for (f32 dz = -45.0f; dz <= 45.0f; dz += 7.5f)
            {
                for (f32 dx = -80.0f; dx <= 80.0f; dx += 7.5f, ++count)
                {
                    const glm::vec2 from = kLiftTop + glm::vec2(dx, dz);
                    const f32 start = groundAt(from) + 0.5f;
                    bool blocked = false;
                    for (f32 along = 5.0f; along < 9'000.0f && !blocked; along *= 1.03f)
                    {
                        const glm::vec2 at = from + along * glm::vec2(toLight.x, toLight.z);
                        if (std::abs(at.x) > 4'990.0f || std::abs(at.y) > 4'990.0f)
                            break;
                        blocked = groundAt(at) > start + along * toLight.y;
                    }
                    shaded += blocked ? 1u : 0u;
                }
            }
            return static_cast<f32>(shaded) / static_cast<f32>(count);
        };

        const f64 switchHour = std::stod(Env::Get("OLO_KESTREL_CLEAR_PICTURE_HOUR").value_or("15.75"));
        std::vector<f64> hours{ 11.0, 12.5, 14.0, 15.0, 15.5, 16.0, 16.25, 18.0, 21.0 };
        hours.push_back(switchHour);
        std::ranges::sort(hours);
        hours.erase(std::ranges::unique(hours, [](f64 a, f64 b)
                                        { return std::abs(a - b) < 1.0e-3; })
                        .begin(),
                    hours.end());
        u32 evenlyShaded = 0;
        for (const f64 hour : hours)
        {
            const auto when = static_cast<u64>(std::lround(hour * 3'600.0));
            if (when > Clock::Now(*scene))
                ASSERT_NO_FATAL_FAILURE(advanceTo(when));
            look(kLiftTop, kViewDistance);
            render(24);
            const auto name = std::format("Blotches_{:05.2f}h", hour);
            const auto frame = shoot(name);
            const glm::vec3 litDirection = light().m_Direction;
            const f32 litStrength = light().m_Intensity;
            // The time of day points the light away from the sun or the moon, whichever gives more.
            const bool moonLit = glm::length(litDirection + sky.m_SunDirection) > 1.0e-3f;
            // The same frame again: what the measure finds here is not light.
            render(24, kPause);
            const auto again = read();
            const auto unlit = shootUnlit(name);
            ASSERT_FALSE(frame.empty() || again.empty() || unlit.empty());
            const f64 control = std::max(DirectlyLit(again, frame), DirectlyLit(frame, again));
            const f64 lit = DirectlyLit(frame, unlit);
            const f32 shaded = trulyShaded(litDirection);
            std::cout << std::format("[ClearPicture] {} {:05.2f} h: sun {:.1f} degrees high, {} light strength {:.3f}; the mountains shade {:.0f} % of the ground, "
                                     "direct light reaches {:.0f} % of the picture\n",
                                     backend, hour, sky.m_SunElevationDegrees, moonLit ? "moon" : "sun", litStrength, 100.0f * shaded, 100.0 * lit);
            if (!baseline)
                EXPECT_LT(control, 0.002) << hour << " h: something moves between two frames of a pause, so no difference means light";
            if (shaded > 0.99f)
            {
                ++evenlyShaded;
                // Treetops leave the shade earlier than the ground they stand on, so say what the ground alone gets.
                foliage.m_Enabled = false;
                const auto bare = shoot(name + "_Bare");
                const auto bareUnlit = shootUnlit(name + "_Bare");
                foliage.m_Enabled = true;
                ASSERT_FALSE(bare.empty() || bareUnlit.empty());
                std::cout << std::format("[ClearPicture] {} {:05.2f} h, all of it in the shade: control {:.2f} %, direct light reaches {:.2f} %, without trees {:.2f} %\n",
                                         backend, hour, 100.0 * control, 100.0 * lit, 100.0 * DirectlyLit(bare, bareUnlit));
                if (!baseline)
                    EXPECT_LT(lit, 0.02) << hour << " h: light on ground that lies behind a mountain";
            }

            if (std::abs(hour - switchHour) > 1.0e-3)
                continue;
            // Every suspect off, one at a time. What a switch changes, it causes.
            const auto without = [&](const char* suspect, const std::function<void()>& off, const std::function<void()>& on)
            {
                off();
                const auto pixels = shoot(name + "_Without" + suspect);
                const auto dark = shootUnlit(name + "_Without" + suspect);
                on();
                ASSERT_FALSE(pixels.empty() || dark.empty());
                std::cout << std::format("[ClearPicture] {} {:05.2f} h without {}: {:.1f} % of the pixels change, direct light reaches {:.0f} %\n", backend, hour,
                                         suspect, 100.0 * static_cast<f64>(DifferingPixels(frame, pixels)) / (static_cast<f64>(kWidth) * kHeight),
                                         100.0 * DirectlyLit(pixels, dark));
            };
            const auto tier = [&](const std::function<void(QualityTieringSettings&)>& change)
            {
                auto settings = GetPresetSettings(QualityPreset::Ultra);
                change(settings);
                SceneTransition::ApplyQualityTier(settings);
            };
            const auto ultra = [&]
            { applyPreset(QualityPreset::Ultra, true); };
            auto clouds = scene->GetAllEntitiesWith<CloudscapeComponent>();
            ASSERT_NE(clouds.begin(), clouds.end());
            auto& deck = clouds.get<CloudscapeComponent>(*clouds.begin());
            auto& snowLayer = scene->GetSnowSettings();
            const bool snowLayerOn = snowLayer.Enabled;

            ASSERT_NO_FATAL_FAILURE(without("Shadows", [&]
                                            { light().m_CastShadows = false; }, [&]
                                            { light().m_CastShadows = true; }));
            ASSERT_NO_FATAL_FAILURE(without("SoftShadows", [&]
                                            { tier([](QualityTieringSettings& s)
                                                   { s.SoftShadows = false; }); }, ultra));
            ASSERT_NO_FATAL_FAILURE(without("CloudShadows", [&]
                                            { deck.m_CastCloudShadows = false; }, [&]
                                            { deck.m_CastCloudShadows = true; }));
            ASSERT_NO_FATAL_FAILURE(without("AmbientOcclusion", [&]
                                            { tier([](QualityTieringSettings& s)
                                                   { s.AO = AOTechnique::None; }); }, ultra));
            ASSERT_NO_FATAL_FAILURE(without("Trees", [&]
                                            { foliage.m_Enabled = false; }, [&]
                                            { foliage.m_Enabled = true; }));
            ASSERT_NO_FATAL_FAILURE(without("SnowLayer", [&]
                                            { snowLayer.Enabled = Renderer3D::GetSnowSettings().Enabled = false; }, [&]
                                            { snowLayer.Enabled = Renderer3D::GetSnowSettings().Enabled = snowLayerOn; }));
            // What is left with all of them off is the ground's own normals and materials.
            ASSERT_NO_FATAL_FAILURE(without("AnyOfThem", [&]
                                            {
                                                light().m_CastShadows = false;
                                                deck.m_CastCloudShadows = false;
                                                foliage.m_Enabled = false;
                                                tier([](QualityTieringSettings& s)
                                                     { s.AO = AOTechnique::None; }); }, [&]
                                            {
                                                light().m_CastShadows = true;
                                                deck.m_CastCloudShadows = true;
                                                foliage.m_Enabled = true;
                                                ultra(); }));
        }
        EXPECT_GT(evenlyShaded, 0u) << "the mountains never shade the whole view: no hour of this day can show the blotches";
    }
} // namespace Kestrel::Tests
