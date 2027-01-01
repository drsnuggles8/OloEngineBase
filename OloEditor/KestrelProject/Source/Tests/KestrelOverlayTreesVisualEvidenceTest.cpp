// OLO_TEST_LAYER: L6

// Trees under the five map overlays (#2282): the first slope in its forest at 3840x2160 and the High
// preset, from a camera that stands and from one that moves, with every overlay on and off. The owner's
// playtest of 25 December 2026 showed trees that flickered while the Quality overlay was on.
//
// Runs hidden, in its own process, with OLO_KESTREL_OVERLAY_TREES_VISUAL=gl or vulkan. The PNGs
// (KestrelOverlayTrees_<Backend>_<Overlay>_<View>_<Off|Before|On>.png) go to git-ignored
// OloEditor/assets/tests/visual/; look at them. OLO_KESTREL_OVERLAY_TREES_FILM=1 also writes the middle
// 1920x1080 pixels of a moving camera under Quality as numbered frames (..._Film_<Before|After>_%04d.png).
//
// Asserted: an overlay changes hardly more of the trees than two frames without one differ by, standing and at
// every step of the moving camera, and the overlay is on the ground between the trees. "Before" is the same decal without the overlay's
// tag, which the renderer then draws like any other decal, as it did before #2282: it must paint the trees.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/PlantEntityID.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;

        constexpr u32 kWidth = 3840;
        constexpr u32 kHeight = 2160;

        struct OverlayCase
        {
            Overlays::Kind Kind;
            const char* Name;
            bool CoversEverything; // else only the runs and queues
        };
        constexpr std::array<OverlayCase, 5> kOverlays{ { { Overlays::Kind::Slope, "Slope", true },
                                                          { Overlays::Kind::RunDifficulty, "Runs", false },
                                                          { Overlays::Kind::SnowDepth, "Depth", true },
                                                          { Overlays::Kind::SnowQuality, "Quality", false },
                                                          { Overlays::Kind::Guests, "Guests", false } } };

        // Whose pixel each one is, rows top-down like ReadUIComposite's.
        std::vector<i32> ReadEntityIDs()
        {
            const auto target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            EXPECT_TRUE(target);
            if (!target || target->GetSpecification().Width != kWidth || target->GetSpecification().Height != kHeight)
            {
                ADD_FAILURE() << "no scene picture at the frame's own size";
                return {};
            }
            std::vector<i32> ids(static_cast<sizet>(kWidth) * kHeight);
            if (!RenderCommand::ReadTextureImage(target->GetColorAttachmentHandle(1), 0, RHI::Format::R32Int, ids.size() * sizeof(i32), ids.data()))
            {
                ADD_FAILURE() << "the entity IDs could not be read";
                return {};
            }
            if (RHI::RenderTargetRowsAreBottomUp())
            {
                for (u32 y = 0; y < kHeight / 2; ++y)
                    std::swap_ranges(ids.data() + static_cast<sizet>(kWidth) * y, ids.data() + static_cast<sizet>(kWidth) * (y + 1),
                                     ids.data() + static_cast<sizet>(kWidth) * (kHeight - 1 - y));
            }
            return ids;
        }

        struct Changed
        {
            u64 Trees = 0, TreesChanged = 0;
            u64 TreesUnsteady = 0; // changed between two frames without an overlay
            u64 Ground = 0, GroundChanged = 0;
        };

        // The pixels of trees and of ground, and how many differ by more than 8 between two frames.
        // Only pixels whose eight neighbours are of the same kind: anti-aliasing mixes the rest.
        Changed Compare(const std::vector<u8>& off, const std::vector<u8>& on, const std::vector<i32>& ids, i32 terrain)
        {
            Changed result;
            const i32 plants = PlantEntityID(terrain);
            for (u32 y = 1; y + 1 < kHeight; ++y)
            {
                for (u32 x = 1; x + 1 < kWidth; ++x)
                {
                    const sizet at = static_cast<sizet>(y) * kWidth + x;
                    const i32 id = ids[at];
                    if (id != plants && id != terrain)
                        continue;
                    bool inside = true;
                    for (i32 dy = -1; inside && dy <= 1; ++dy)
                        for (i32 dx = -1; inside && dx <= 1; ++dx)
                            inside = ids[at + static_cast<sizet>(static_cast<i64>(dy) * kWidth + dx)] == id;
                    if (!inside)
                        continue;
                    int most = 0;
                    for (sizet c = 0; c < 3; ++c)
                        most = std::max(most, std::abs(static_cast<int>(on[at * 4 + c]) - static_cast<int>(off[at * 4 + c])));
                    ++(id == plants ? result.Trees : result.Ground);
                    if (most > 8)
                        ++(id == plants ? result.TreesChanged : result.GroundChanged);
                }
            }
            return result;
        }

        glm::vec2 NearestOnRun(glm::vec2 at)
        {
            glm::vec2 nearest = FirstDescent::Metres(FirstDescent::kRun[0]);
            for (sizet i = 0; i + 1 < FirstDescent::kRun.size(); ++i)
            {
                const glm::vec2 from = FirstDescent::Metres(FirstDescent::kRun[i]);
                const glm::vec2 along = FirstDescent::Metres(FirstDescent::kRun[i + 1]) - from;
                const glm::vec2 point = from + along * std::clamp(glm::dot(at - from, along) / std::max(glm::dot(along, along), 1.0f), 0.0f, 1.0f);
                if (glm::distance(at, point) < glm::distance(at, nearest))
                    nearest = point;
            }
            return nearest;
        }

        // Where the forest comes closest to the run within 150 m of `focus`: its nearest tree with at least
        // eight others within 15 m. Looked for, because the forest changes from version to version.
        std::optional<glm::vec2> FindForestEdge(const Scene& scene, const FoliageRenderer& forest, glm::vec2 focus)
        {
            struct Tree
            {
                glm::vec2 At;
                f32 ToRun;
            };
            std::vector<Tree> trees;
            const auto& registry = forest.GetInstanceRegistry();
            for (const auto& plant : registry.GetRecords())
            {
                if (plant.m_LocalBounds.Max.y - plant.m_LocalBounds.Min.y < 6.0f)
                    continue; // a shrub or a sapling
                const glm::vec3 position = scene.RebasedToAbsolute(glm::vec3(registry.GetTerrainTransform() * glm::vec4(plant.m_Position, 1.0f)));
                const glm::vec2 at(position.x, position.z);
                if (glm::distance(at, focus) < 150.0f)
                    trees.push_back({ at, glm::distance(at, NearestOnRun(at)) });
            }
            std::ranges::sort(trees, {}, &Tree::ToRun);
            for (const Tree& tree : trees)
            {
                if (std::ranges::count_if(trees, [&](const Tree& other)
                                          { return glm::distance(other.At, tree.At) < 15.0f; }) > 8)
                    return tree.At;
            }
            return std::nullopt;
        }
    } // namespace

    TEST(KestrelOverlayTreesVisualEvidence, TreesKeepTheirPictureUnderEveryOverlay)
    {
        const auto mode = Env::Get("OLO_KESTREL_OVERLAY_TREES_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_OVERLAY_TREES_VISUAL=gl or vulkan to capture the trees under the map overlays";
        ASSERT_TRUE(*mode == "gl" || *mode == "vulkan") << *mode;
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";
        const bool film = Env::Get("OLO_KESTREL_OVERLAY_TREES_FILM").value_or("") == "1";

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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL overlay trees capture", kWidth, kHeight));

        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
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
        const auto tick = [&](f32 dt = 1.0f / 60.0f)
        { scene->OnUpdateRuntime(Timestep{ dt }); };
        const auto render = [&](u32 frames, f32 dt = 1.0f / 60.0f)
        {
            scene->SetRenderingEnabled(true);
            for (u32 i = 0; i < frames; ++i)
                device.Frame([&]
                             {
                                 WinterLook::Present(*scene, dt); // the simulation's snow on the ground
                                 tick(dt); });
            scene->SetRenderingEnabled(false);
        };
        const auto apply = [&](std::string_view command, const auto& payload)
        {
            const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            tick();
            const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        };
        const auto runUntil = [&](u64 second)
        {
            apply(Clock::kAdvanceToCommand, AdvanceToCommand{ second, 0, 0 });
            for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < second; ++i)
                tick();
            ASSERT_EQ(Clock::Now(*scene), second);
        };

        // A tow, its piste and guests on it: the Runs and Guests overlays draw nothing without them.
        tick();
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 liftId = Construction::Find(*scene)->Records[0].Id;
        const auto built = LiftTool::FindBuilt(*scene, liftId);
        ASSERT_TRUE(built);
        ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built)));
        const u64 pisteId = Construction::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ liftId }));
        ASSERT_NO_FATAL_FAILURE(runUntil(FirstDescent::kMorning));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ liftId }));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ pisteId }));
        Guests::DemandArrivalBatch crowd;
        crowd.AccessNode = built->Bottom;
        crowd.Tier = 2;
        crowd.Count = 260;
        crowd.DayPassPrice = 1;
        crowd.WindowFrom = Clock::Now(*scene) + 600;
        crowd.WindowTo = crowd.WindowFrom + 3'600;
        ASSERT_GT(Guests::AdmitDemandVisitors(*scene, Simulation::Rng(*scene, RngDomain::Guests), crowd).Admitted, 200u);
        ASSERT_NO_FATAL_FAILURE(runUntil(10 * 3'600 + 30 * 60));
        for (u32 i = 0; i < 64; ++i)
            tick(0.25f); // the shown sun catches up with the calendar's hour

        SceneTransition::ApplyQualityTier(GetPresetSettings(QualityPreset::High));
        // What an overlay may change beyond its own pixels: the exposure of the frame and its glow.
        auto& post = Renderer3D::GetPostProcessSettings();
        post.AutoExposureEnabled = false;
        post.BloomEnabled = false;

        Entity terrain = *scene->TryGetEntityWithUUID(OloEngine::UUID(FirstDescent::kParcel));
        ASSERT_TRUE(terrain.HasComponent<FoliageComponent>());
        const i32 terrainId = static_cast<i32>(std::to_underlying(static_cast<entt::entity>(terrain)));
        const auto groundAt = [&](glm::vec2 xz) -> f32
        {
            const auto& surface = terrain.GetComponent<TerrainComponent>();
            if (!surface.m_TerrainData)
                return FirstDescent::kOverlook.y - 100.0f; // until the first frame has loaded the terrain
            const glm::vec3 origin = scene->RebasedToAbsolute(terrain.GetComponent<TransformComponent>().Translation);
            const glm::vec2 at = (xz - glm::vec2(origin.x, origin.z)) / glm::vec2(surface.m_WorldSizeX, surface.m_WorldSizeZ);
            return origin.y + surface.m_TerrainData->GetHeightAt(at.x, at.y) * surface.m_HeightScale;
        };
        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        const auto look = [&](glm::vec2 focus, f32 distance)
        {
            constexpr f32 kPitch = 0.75f;
            const glm::vec3 target(focus.x, groundAt(focus) + 2.0f, focus.y);
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(target + distance * glm::vec3(0.0f, std::sin(kPitch), std::cos(kPitch)));
            transform.SetRotationEuler({ -kPitch, 0.0f, 0.0f });
        };

        const auto directory = editorRoot / "assets" / "tests" / "visual";
        const auto fileOf = [&](const std::string& name)
        { return directory / std::format("KestrelOverlayTrees_{}_{}.png", backend, name); };
        const auto hide = [&]
        { HideTerrainOverlay(*scene, terrain); };
        // As TerrainOverlay.Show does it for the game (ScriptGlue).
        const auto show = [&](const OverlayCase& overlay)
        {
            Overlays::Description description;
            TerrainOverlayField field;
            u64 covered = 0;
            std::string reason;
            ASSERT_TRUE(Overlays::Describe(*scene, overlay.Kind, description, reason)) << reason;
            ASSERT_TRUE(Overlays::BuildField(*scene, overlay.Kind, field, covered, reason)) << reason;
            ASSERT_EQ(covered, FirstDescent::kParcel);
            const auto crop = CropTerrainOverlay(field);
            TerrainOverlayPresentation presentation;
            presentation.Region = crop.Region;
            ASSERT_TRUE(ShowTerrainOverlay(*scene, terrain, BakeTerrainOverlay(field, description.Legend, crop.Settings), presentation));
        };
        // The shown overlay as an ordinary decal, which covers trees too, or as the overlay again.
        const auto drawAsBefore = [&](bool before)
        {
            const std::string overlay = "Terrain Data Overlay", ordinary = "Ordinary decal"; // the engine's tag, and any other
            for (const OloEngine::UUID child : terrain.Children())
            {
                auto entity = scene->TryGetEntityWithUUID(child);
                if (!entity || !entity->HasComponent<DecalComponent>())
                    continue;
                if (auto& tag = entity->GetComponent<TagComponent>().Tag; tag == (before ? overlay : ordinary))
                {
                    tag = before ? ordinary : overlay;
                    return;
                }
            }
            FAIL() << "no overlay to change";
        };
        // One view without and with the overlay, in the same instant: nothing moves between the two.
        const auto measure = [&](const OverlayCase& overlay, const std::string& name, bool save) -> Changed
        {
            hide();
            render(3, 0.0f);
            const auto off = CaptureUIComposite(save ? fileOf(name + "_Off") : std::filesystem::path{}, kWidth, kHeight);
            const auto ids = ReadEntityIDs();
            render(3, 0.0f);
            const auto still = ReadUIComposite(kWidth, kHeight);
            show(overlay);
            if (save)
            {
                drawAsBefore(true);
                render(3, 0.0f);
                const auto before = CaptureUIComposite(fileOf(name + "_Before"), kWidth, kHeight);
                drawAsBefore(false);
                if (off.empty() || before.empty() || ids.empty())
                    return {};
                const Changed old = Compare(off, before, ids, terrainId);
                std::cout << std::format("[OverlayTrees] {} {} before #2282: {} of {} tree pixels changed\n", backend, name, old.TreesChanged, old.Trees);
                if (overlay.CoversEverything)
                {
                    EXPECT_GT(old.TreesChanged, old.Trees * 3 / 4) << name << ": the control does not paint the trees";
                }
            }
            render(3, 0.0f);
            const auto on = CaptureUIComposite(save ? fileOf(name + "_On") : std::filesystem::path{}, kWidth, kHeight);
            if (off.empty() || still.empty() || on.empty() || ids.empty())
                return {};
            Changed result = Compare(off, on, ids, terrainId);
            result.TreesUnsteady = Compare(off, still, ids, terrainId).TreesChanged;
            return result;
        };
        const auto expectTreesUntouched = [&](const Changed& changed, const OverlayCase& overlay, const std::string& view, u64 leastTrees = 50'000)
        {
            std::cout << std::format("[OverlayTrees] {} {} {}: {} of {} tree pixels changed ({} without any overlay), {} of {} ground pixels\n", backend, overlay.Name, view,
                                     changed.TreesChanged, changed.Trees, changed.TreesUnsteady, changed.GroundChanged, changed.Ground);
            // Not fatal: the other views still say whether an overlay paints their trees.
            EXPECT_GT(changed.Trees, leastTrees) << overlay.Name << " " << view << ": no forest in the frame, or its pixels do not say whose they are";
            if (changed.Trees <= leastTrees)
                return;
            if (overlay.CoversEverything)
            {
                EXPECT_GT(changed.GroundChanged, changed.Ground * 8 / 10) << "control: the overlay is on the ground";
            }
            else
            {
                EXPECT_GT(changed.GroundChanged, 5'000u) << "control: the overlay is on the run";
            }
            // What two frames without an overlay differ by and a five-hundredth more, but never over one in a
            // hundred: the control above paints nine in ten.
            EXPECT_LT(changed.TreesChanged, std::min(changed.TreesUnsteady + changed.Trees / 500, changed.Trees / 100)) << overlay.Name << " paints the trees";
        };

        // The upper part of the first run, with the forest beside it.
        const glm::vec2 focus = glm::mix(FirstDescent::Metres(FirstDescent::kRun[1]), FirstDescent::Metres(FirstDescent::kRun[2]), 0.35f);
        look(focus, 300.0f);
        render(60);
        auto& foliage = terrain.GetComponent<FoliageComponent>();
        ASSERT_TRUE(foliage.m_Renderer);
        // The cut piste is taken out of the forest on a worker thread, many minutes of work in a Debug build on a busy machine.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(60);
        while ((foliage.m_NeedsRebuild || foliage.m_Renderer->IsRebuilding()) && std::chrono::steady_clock::now() < deadline)
        {
            render(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        ASSERT_FALSE(foliage.m_NeedsRebuild || foliage.m_Renderer->IsRebuilding()) << "the forest never settled";

        // Close up a fixed point may show no tree at all, so the near view goes to the edge of the forest. A
        // third of the way back to the run keeps the run in the picture, for the overlays that colour only runs.
        const auto edge = FindForestEdge(*scene, *foliage.m_Renderer, focus);
        EXPECT_TRUE(edge) << "no group of trees within 150 m of the first run";
        const glm::vec2 nearFocus = edge ? glm::mix(*edge, NearestOnRun(*edge), 0.33f) : focus;
        std::cout << std::format("[OverlayTrees] near view at {:.0f}, {:.0f}; the forest stands {:.0f} m from the run\n", nearFocus.x, nearFocus.y,
                                 edge ? glm::distance(*edge, NearestOnRun(*edge)) : -1.0f);

        struct View
        {
            const char* Name;
            f32 Metres;
            glm::vec2 Focus;
            u64 LeastTrees; // pixels; one fir fills about 40,000 of them close up
        };
        const std::array<View, 3> views{ { { "Near", 90.0f, nearFocus, 10'000 }, { "Middle", 250.0f, focus, 50'000 }, { "Strategy", 600.0f, focus, 50'000 } } };
        for (const auto& view : views)
        {
            look(view.Focus, view.Metres);
            render(30); // the terrain's tiles and textures for this view
            for (const auto& overlay : kOverlays)
                ASSERT_NO_FATAL_FAILURE(expectTreesUntouched(measure(overlay, std::format("{}_{}", overlay.Name, view.Name), true), overlay, view.Name, view.LeastTrees));
        }

        // A camera that moves, with the wind: every step is a new set of leaves under each pixel.
        constexpr u32 kSteps = 8;
        for (const auto& overlay : kOverlays)
        {
            Changed all;
            for (u32 step = 0; step < kSteps; ++step)
            {
                look(focus + static_cast<f32>(step) * glm::vec2(0.63f, 0.41f), 250.0f - 1.7f * static_cast<f32>(step));
                render(1);
                const Changed changed = measure(overlay, "", false);
                all.Trees += changed.Trees;
                all.TreesChanged += changed.TreesChanged;
                all.TreesUnsteady += changed.TreesUnsteady;
                all.Ground += changed.Ground;
                all.GroundChanged += changed.GroundChanged;
            }
            ASSERT_NO_FATAL_FAILURE(expectTreesUntouched(all, overlay, "Moving"));
        }

        // The other rendering paths draw the same overlay: Quality, one view each.
        const RenderingPath authored = scene->GetRenderingPath();
        const auto& quality = kOverlays[3];
        for (const RenderingPath path : { RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred })
        {
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
            look(focus, 250.0f);
            render(30);
            const auto name = std::format("{}{}", ToToken(path), path == authored ? "Authored" : "");
            ASSERT_NO_FATAL_FAILURE(expectTreesUntouched(measure(quality, std::format("Quality_{}", name), true), quality, name));
        }
        Renderer3D::GetRendererSettings().Path = authored;
        Renderer3D::ApplyRendererSettings();

        if (film)
        {
            std::filesystem::create_directories(directory);
            for (const bool before : { true, false })
            {
                ASSERT_NO_FATAL_FAILURE(show(quality));
                if (before)
                    ASSERT_NO_FATAL_FAILURE(drawAsBefore(true));
                look(focus, 250.0f);
                render(30);
                for (u32 i = 0; i < 150; ++i)
                {
                    const f32 at = static_cast<f32>(i) / 30.0f;
                    look(focus + at * glm::vec2(6.0f, 4.0f), 250.0f - 12.0f * at);
                    render(1, 1.0f / 30.0f);
                    const auto pixels = ReadUIComposite(kWidth, kHeight);
                    ASSERT_FALSE(pixels.empty());
                    const u8* first = pixels.data() + (static_cast<sizet>(kHeight / 4) * kWidth + kWidth / 4) * 4;
                    const auto file = directory / std::format("KestrelOverlayTrees_{}_Film_{}_{:04}.png", backend, before ? "Before" : "After", i);
                    ASSERT_NE(stbi_write_png(file.string().c_str(), static_cast<int>(kWidth / 2), static_cast<int>(kHeight / 2), 4, first,
                                             static_cast<int>(kWidth * 4)),
                              0);
                }
                if (before)
                    ASSERT_NO_FATAL_FAILURE(drawAsBefore(false));
                hide();
            }
        }
    }
} // namespace Kestrel::Tests
