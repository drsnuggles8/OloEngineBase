// OLO_TEST_LAYER: L6

// Run this test in its own process with OLO_LIFT_BENCH=gl or vulkan.
// OLO_LIFT_CAPTURE=1 takes the operational sequence instead of measuring.
// The owner machine decides the budget. A developer GPU only reports a trend.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetManager/RuntimeAssetManager.h"
#include "OloEngine/Asset/AssetPackBuilder.h"
#include "OloEngine/Asset/AssetRegistry.h"
#include "OloEngine/Asset/PlaceholderAsset.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/GBuffer.h"
#include "OloEngine/Renderer/GraphicsContext.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Passes/SceneRenderPass.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Task/Scheduler.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <stb_image/stb_image_write.h>

#if OLO_WITH_VULKAN
#include "../../../../OloEngine/tests/Rendering/VulkanTestSupport.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <typeinfo>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        using namespace ConstructionFixture;
        constexpr u32 kWidth = 1920;
        constexpr u32 kHeight = 1080;
        constexpr u32 kLines = 10;
        constexpr f32 kLeft = 50;
        constexpr f32 kBack = 20;
        constexpr f32 kStepZ = 23;
        constexpr f32 kFront = kBack + kStepZ * (kLines - 1);
        constexpr u64 kStart = 9 * 3600;

        // A private renderer lifetime. Only the requested benchmark process
        // initializes a context. Release every model before the device.
        struct Device
        {
#if OLO_WITH_VULKAN
            // Destroy the context and its assets before restoring the facade.
            using Selection = OloEngine::Tests::ScopedVulkanRenderCommandSelection;
            std::optional<Selection> Backend;

            void SelectVulkan()
            {
                ASSERT_EQ(RendererAPI::GetAPI(), RendererAPI::API::OpenGL);
                Backend.emplace(Selection::BeforeFirstContext{});
            }
#endif
            GLFWwindow* Window = nullptr;
            Scope<GraphicsContext> Context;
            Ref<EditorAssetManager> Assets;
            Ref<RuntimeAssetManager> Cooked;
            bool Started = false;

            void Start(bool vulkan)
            {
                if (vulkan)
                {
#if OLO_WITH_VULKAN
                    ASSERT_NO_FATAL_FAILURE(SelectVulkan());
                    Context = GraphicsContext::CreateWindowless(kWidth, kHeight);
#else
                    FAIL() << "Vulkan benchmark requested in a build without Vulkan";
#endif
                }
                else
                {
                    ASSERT_TRUE(glfwInit());
                    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
                    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
                    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
                    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
                    Window = glfwCreateWindow(1, 1, "KESTREL lift benchmark", nullptr, nullptr);
                    ASSERT_NE(Window, nullptr);
                    Context = GraphicsContext::Create(Window);
                }
                ASSERT_TRUE(Context);
                Context->Init();
                Renderer::Init(RendererType::Renderer3D);
                Started = true;
                LowLevelTasks::FScheduler::Get().StartWorkers();
                Renderer3D::ResetSceneState();
                Assets = Ref<EditorAssetManager>::Create();
                Assets->InitializeReadOnly();
                Project::SetAssetManager(Assets);
            }

            // A second capture process can exercise exactly the same scene
            // against a real pack. Check the identities before rendering so
            // neither a loose fallback nor a placeholder counts as a pass.
            void Cook()
            {
                AssetRegistry published;
                ASSERT_TRUE(published.Deserialize(ProjectDirectory() / "AssetRegistry.oar"));
                AssetRegistry selected;
                for (const auto handle : published.GetAssetHandlesOfType(AssetType::ContentDefinitions))
                    ASSERT_TRUE(selected.AddAsset(published.GetMetadata(handle)));
                for (const auto handle : published.GetAssetHandlesOfType(AssetType::MeshSource))
                {
                    const auto metadata = published.GetMetadata(handle);
                    const auto file = std::filesystem::path(metadata.FilePath).generic_string();
                    // What LiftVisuals opens: supports, carriers and the two stations of every type.
                    constexpr std::array<std::string_view, 6> drawn{ "Tower.gltf", "Post.gltf", "Carrier.gltf", "Station.gltf", "Drive.gltf", "Return.gltf" };
                    if (file.starts_with("Assets/Models/Lifts/") && std::ranges::any_of(drawn, [&](std::string_view part)
                                                                                        { return file.ends_with(part); }))
                        ASSERT_TRUE(selected.AddAsset(metadata));
                }
                const auto models = selected.GetAssetHandlesOfType(AssetType::MeshSource);
                ASSERT_EQ(models.size(), 7u + 8u);
                AssetPackBuilder::BuildSettings settings;
                settings.m_OutputPath = FreshTempDir("Lifts") / "Lifts.olopack";
                settings.m_IncludeScriptModule = false;
                settings.m_IncludeLocalizationFiles = false;
                std::atomic<f32> progress = 0.0f;
                const auto built = AssetPackBuilder::BuildFromRegistry(selected, settings, progress);
                ASSERT_TRUE(built.m_Success) << built.m_ErrorMessage;
                Cooked = Ref<RuntimeAssetManager>::Create(false);
                ASSERT_TRUE(Cooked->LoadAssetPack(settings.m_OutputPath));
                Project::SetAssetManager(Cooked);
                for (const auto handle : models)
                {
                    const auto asset = Cooked->GetAsset(handle);
                    ASSERT_TRUE(asset);
                    ASSERT_EQ(asset->GetAssetType(), AssetType::MeshSource);
                    const auto model = asset.As<MeshSource>();
                    ASSERT_TRUE(model);
                    ASSERT_EQ(static_cast<u64>(model->GetHandle()), static_cast<u64>(handle));
                    ASSERT_FALSE(model->GetVertices().IsEmpty());
                    std::cout << "[LiftPack] handle=" << static_cast<u64>(handle) << " vertices=" << model->GetVertices().Num() << '\n';
                }
            }

            ~Device()
            {
                if (Cooked)
                {
                    Cooked->Shutdown();
                    Project::SetAssetManager(Assets);
                    Cooked.Reset();
                }
                if (Assets)
                {
                    Assets->UnloadLoadedAssets();
                    Assets->Shutdown();
                    Project::RestoreActive(Project::GetActive(), nullptr);
                    Assets.Reset();
                }
                if (Started)
                {
                    LowLevelTasks::FScheduler::Get().StopWorkers();
                    Renderer::Shutdown();
                }
                Context.reset();
                if (Window)
                {
                    glfwDestroyWindow(Window);
                    glfwTerminate();
                }
            }

            // Vulkan owns the recording bracket. A callback which did not
            // complete must fail, even if the context caught the exception.
            template<typename F>
            void Frame(F&& draw)
            {
                if (!Context->DrivesFrameRendering())
                    return draw();
                bool completed = false;
                Context->SetFrameRenderCallback([&](const GraphicsContext::FrameRenderTarget&)
                                                {
                    draw();
                    completed = true;
                    return true; });
                Context->SwapBuffers();
                Context->SetFrameRenderCallback({});
                ASSERT_TRUE(completed);
            }
        };

        // Build through the player's command. No synthetic construction
        // records, hidden carrier cap, or per-view copy of the simulation.
        void BuildLines(Scene& scene, f32 length, bool capture, std::string_view type = "kestrel.lift.double_chair", f32 corridor = kLiftCorridor)
        {
            scene.SetRenderingEnabled(false);
            scene.PinGameContent();
            auto terrain = scene.CreateEntityWithUUID(OloEngine::UUID(kTerrainId), "Parcel");
            auto& surface = terrain.AddComponent<TerrainComponent>();
            surface.m_WorldSizeX = surface.m_WorldSizeZ = 2048.0f;
            auto& site = scene.CreateEntityWithUUID(OloEngine::UUID(kSiteId), "Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 10'000'000;
            auto& start = Clock::Ensure(scene);
            start.StartYear = 1960;
            start.StartMonth = 1;
            start.StartDay = 6;
            scene.PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(scene);
            clock.Pacing.Speed = 0;
            clock.State.Now = 0;
            clock.DriveTimeOfDay = false;
            clock.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto content = GameModuleHost::GetActiveContent();
            ASSERT_TRUE(content && content->Database);
            for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift", "kestrel.tech.double_chairlift" })
            {
                const auto* definition = content->Database->Find(tech);
                ASSERT_NE(definition, nullptr);
                ASSERT_NO_FATAL_FAILURE(Apply(scene, Research::kResearchCommand,
                                              Research::ResearchCommand{ ContentRef::FromId(tech), definition->GetInteger("ResearchCost").value() }));
            }
            ASSERT_NO_FATAL_FAILURE(Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 }));
            std::array<u64, kLines> records{};
            for (u32 i = 0; i < kLines; ++i)
            {
                const f32 z = kBack + kStepZ * static_cast<f32>(i);
                auto command = Shaped(scene, C::Kind::Lift, type, { { kLeft, z }, { kLeft + length, z } }, corridor);
                command.Uses = C::QuotePlacement(scene, command).Required;
                ASSERT_NO_FATAL_FAILURE(Apply(scene, LiftTool::kBuildCommand, command));
                records[i] = C::Find(scene)->Records.Last().Id;
                ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kTest, C::ObjectCommand{ records[i] }));
            }
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, site.TestDurationSeconds, 0));
            for (const u64 record : records)
                ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ record }));
            ASSERT_NO_FATAL_FAILURE(Apply(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ kStart, 0, 0 }));
            for (u32 step = 0; step < kStart / 60 && Clock::Now(scene) < kStart; ++step)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene), kStart);
            ASSERT_NE(Lifts::Find(scene), nullptr);
            ASSERT_EQ(Lifts::Find(scene)->Operated.Num(), static_cast<i32>(kLines));
            for (const auto& lift : Lifts::Find(scene)->Operated)
                ASSERT_EQ(Lifts::StatusOf(scene, lift).State, Lifts::LiftState::Running);
            if (capture)
            {
                // Give the foreground line a queue of expert fixture skiers.
                // The actual dispatch listener decides who boards. No guest
                // assets or crowd work enter the incremental lift timings.
                const u64 segment = Lifts::Find(scene)->Operated.Last().Id;
                const auto* network = PisteNetwork::Find(scene);
                ASSERT_NE(network, nullptr);
                const u64 station = network->GetGraph().Segments.at(segment).From;
                auto& guests = Guests::Ensure(scene);
                for (u32 i = 0; i < 24; ++i)
                {
                    Guests::Guest guest;
                    guest.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
                    guest.Home = station;
                    guest.Since = kStart;
                    guest.StaminaSeconds = 3600;
                    guest.Skill = 1000;
                    guest.Mood = 1000;
                    guest.Act = Guests::Activity::WithLift;
                    guest.Where = segment;
                    ASSERT_TRUE(Lifts::Join(scene, segment, guest.Id, Lifts::Skill::Expert));
                    guests.Present.Add(guest);
                    ++guests.ArrivedToday;
                }
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, kStart + 60, 0));
                ASSERT_GT(Lifts::Find(scene)->Operated.Last().OnLine(), 0u);
            }
        }

        void EnableView(Scene& scene)
        {
            auto& sun = scene.CreateEntity("Sun").AddComponent<DirectionalLightComponent>();
            sun.m_Direction = glm::normalize(glm::vec3(0.15f, -0.75f, -1.0f));
            sun.m_Intensity = 2.0f;
            scene.SetGridVisible(false);
            scene.SetWorldAxisHelperVisible(false);
            scene.SetLightGizmosVisible(false);
            scene.SetIs3DModeEnabled(true);
            scene.OnViewportResize(kWidth, kHeight);
            Renderer3D::OnWindowResize(kWidth, kHeight);
            scene.SetRenderingEnabled(true);
        }

        TArray<u64> AllOwners(const LiftVisuals::World& world)
        {
            TArray<u64> owners(world.SharedOwners);
            for (const auto& [id, line] : world.Lines)
                owners.Append(line.Owners);
            return owners;
        }

        TEST(LiftVisualBenchmark, TenLinesKeepEveryPartAndAllButTheirRopesCastShadows)
        {
            auto scene = Scene::Create();
            ASSERT_NO_FATAL_FAILURE(BuildLines(*scene, 600.0f, false));
            LiftVisuals::World world;
            LiftVisuals::Present(*scene, world, kStart, false);
            ASSERT_EQ(world.Lines.size(), kLines);
            std::map<std::string, std::pair<i32, i32>> counts;
            for (const u64 owner : AllOwners(world))
            {
                auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(owner));
                ASSERT_TRUE(entity);
                auto& batch = entity->GetComponent<InstancedMeshComponent>();
                // These are chairlifts: their chairs and towers too, or a rider in the air has a shadow without a chair.
                const auto& name = entity->GetName();
                EXPECT_EQ(batch.CastShadows, name.starts_with("Lift station") || name == "Lift tower" || name == "Lift carriers") << name;
                auto& [groups, members] = counts[entity->GetName()];
                ++groups;
                members += batch.Instances.Num();
                for (i32 i = 0; i < batch.Instances.Num(); ++i)
                    EXPECT_EQ(batch.Instances[i].StableID, static_cast<u64>(i + 1));
            }
            for (const auto& [part, count] : counts)
                std::cout << "[LiftLayout] " << part << " batches=" << count.first << " instances=" << count.second << '\n';
            i32 carriers = 0;
            i32 cables = 0;            // of a line: the piece round its wheels, then one a span
            std::map<f64, i32> towers; // by height: each is a mesh of its own
            for (const auto& [id, line] : world.Lines)
            {
                carriers += line.Grips.Num();
                EXPECT_EQ(line.Cables, line.Layout.Supports.Num());
                cables += line.Layout.Supports.Num();
                for (i32 i = 1; i + 1 < line.Layout.Supports.Num(); ++i)
                    ++towers[line.Layout.Supports[i].Height];
            }
            EXPECT_GE(carriers, 600);
            EXPECT_GE(world.Lines.begin()->second.Layout.TowerCount(), 2u);
            EXPECT_EQ(counts["Lift carriers"], std::make_pair(1, carriers));
            EXPECT_EQ(counts["Lift tower"], std::make_pair(static_cast<i32>(towers.size()), 10 * static_cast<i32>(world.Lines.begin()->second.Layout.TowerCount())));
            // Without meshes every station is one piece and one wheel, two kinds of station in all.
            EXPECT_EQ(counts["Lift station"], std::make_pair(2, 20));
            EXPECT_EQ(counts["Lift station wheel"], std::make_pair(2, 20));
            EXPECT_EQ(counts["Lift rope"], std::make_pair(cables, cables));
            const auto owners = world.SharedOwners;
            ASSERT_FALSE(owners.IsEmpty());
            const auto carrier = scene->TryGetEntityWithUUID(OloEngine::UUID(world.Lines.begin()->second.Moving));
            ASSERT_TRUE(carrier);
            const auto before = carrier->GetComponent<InstancedMeshComponent>().Instances;
            ASSERT_EQ(before.Num(), carriers);
            LiftVisuals::Present(*scene, world, kStart + 0.1, false);
            ASSERT_EQ(world.SharedOwners, owners);
            const glm::vec3 shift(-200, 12, 400);
            scene->RebaseOrigin(shift);
            for (const auto& [id, line] : world.Lines)
            {
                ASSERT_EQ(line.Grips.Num(), carriers / static_cast<i32>(kLines));
                auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(line.Moving));
                ASSERT_TRUE(entity);
                const auto& instances = entity->GetComponent<InstancedMeshComponent>().Instances;
                EXPECT_TRUE(entity->GetComponent<InstancedMeshComponent>().UseGPUSceneHistory);
                ASSERT_GE(line.FirstCarrier, 0);
                ASSERT_LE(line.FirstCarrier + line.Grips.Num(), instances.Num());
                for (i32 i = 0; i < line.Grips.Num(); ++i)
                {
                    const auto& member = instances[line.FirstCarrier + i];
                    EXPECT_LT(glm::distance(member.Transform[3], line.Grips[i][3] + glm::vec4(shift, 0)), 1e-4f);
                    EXPECT_EQ(member.StableID, before[line.FirstCarrier + i].StableID);
                }
            }
            scene->DestroyEntity(*scene->TryGetEntityWithUUID(OloEngine::UUID(owners[0])));
            LiftVisuals::Present(*scene, world, kStart + 0.2, false);
            for (const auto owner : owners)
                EXPECT_FALSE(scene->TryGetEntityWithUUID(OloEngine::UUID(owner)));
        }

        constexpr std::string_view kSingleChair = "kestrel.lift.single_chair";
        constexpr f32 kSingleChairCorridor = 3.0f; // LiftTypes.olocontent, CorridorHalfWidthMetres

        TEST(LiftVisualBenchmark, SingleChairLinesShareTheirTowerAndCarrierBatches)
        {
            auto scene = Scene::Create();
            ASSERT_NO_FATAL_FAILURE(BuildLines(*scene, 600.0f, false, kSingleChair, kSingleChairCorridor));
            LiftVisuals::World world;
            LiftVisuals::Present(*scene, world, kStart, false);
            ASSERT_EQ(world.Lines.size(), kLines);
            i32 carriers = 0;
            for (const auto& [id, line] : world.Lines)
                carriers += line.Grips.Num();
            std::map<std::string, std::pair<i32, i32>> counts;
            for (const u64 owner : AllOwners(world))
            {
                auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(owner));
                ASSERT_TRUE(entity);
                auto& [groups, members] = counts[entity->GetName()];
                ++groups;
                members += entity->GetComponent<InstancedMeshComponent>().Instances.Num();
            }
            EXPECT_GT(carriers, 0);
            EXPECT_EQ(counts["Lift carriers"], std::make_pair(1, carriers));
            EXPECT_GE(counts["Lift tower"].second, static_cast<i32>(kLines));
            EXPECT_LT(counts["Lift tower"].first, static_cast<i32>(kLines));
        }

        // The composited frame, top row first.
        void ReadPixels(std::vector<u8>& pixels)
        {
            const auto target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
            ASSERT_TRUE(target);
            ASSERT_EQ(target->GetSpecification().Width, kWidth);
            ASSERT_EQ(target->GetSpecification().Height, kHeight);
            constexpr u32 row = kWidth * 4;
            pixels.resize(row * kHeight);
            ASSERT_TRUE(RenderCommand::ReadTextureImage(target->GetColorAttachmentHandle(0), 0, RHI::Format::RGBA8UNorm, pixels.size(), pixels.data()));
            if (RHI::RenderTargetRowsAreBottomUp())
            {
                for (u32 y = 0; y < kHeight / 2; ++y)
                    std::swap_ranges(pixels.data() + row * y, pixels.data() + row * (y + 1), pixels.data() + row * (kHeight - 1 - y));
            }
        }

        void SavePixels(const std::filesystem::path& file, const std::vector<u8>& pixels)
        {
            constexpr u32 row = kWidth * 4;
            ASSERT_EQ(pixels.size(), static_cast<sizet>(row) * kHeight);
            ASSERT_NE(stbi_write_png(file.string().c_str(), kWidth, kHeight, 4, pixels.data(), row), 0);
        }

        void Capture(const std::filesystem::path& file)
        {
            std::vector<u8> pixels;
            ASSERT_NO_FATAL_FAILURE(ReadPixels(pixels));
            ASSERT_NO_FATAL_FAILURE(SavePixels(file, pixels));
        }

        // Pixels whose colour differs visibly between two frames.
        u32 ChangedPixels(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            u32 count = 0;
            for (sizet i = 0; i + 3 < a.size() && i + 3 < b.size(); i += 4)
                count += std::abs(a[i] - b[i]) + std::abs(a[i + 1] - b[i + 1]) + std::abs(a[i + 2] - b[i + 2]) > 24;
            return count;
        }

        // Hide every renderable on the runtime owners, including the screen-space symbols.
        // On both arms the same scene has the same simulation and camera.
        struct DrawToggle
        {
            struct SymbolToggle
            {
                UIImageComponent* Image = nullptr;
                UIPanelComponent* Panel = nullptr;
                glm::vec4 SavedColor{ 0.0f };
                UIPanelComponent SavedPanel;
            };
            std::vector<std::pair<InstancedMeshComponent*, TArray<InstanceData>>> Batches;
            std::vector<SymbolToggle> Symbols;
            // Every triangle there is to draw, from the models themselves and the engineered lines.
            static void CountTriangles(const LiftVisuals::World& world, EditorAssetManager& files, u64& triangles)
            {
                const auto model = [&](const char* name) -> u64
                {
                    const auto handle = files.GetAssetHandleFromFilePath(std::string("Assets/Models/Lifts/DoubleChair/DoubleChair") + name + ".gltf");
                    const auto mesh = AssetManager::GetAsset<MeshSource>(handle);
                    EXPECT_TRUE(mesh) << name;
                    return mesh ? static_cast<u64>(mesh->GetIndices().Num()) / 3 : 0;
                };
                const u64 carrier = model("Carrier"), tower = model("Tower"), stations = model("ValleyStation") + model("TopStation");
                constexpr u64 box = 12;
                triangles = 0;
                for (const auto& [id, line] : world.Lines)
                {
                    triangles += static_cast<u64>(line.Grips.Num()) * carrier + line.Layout.TowerCount() * tower + stations;
                    triangles += static_cast<u64>(line.Rope.Points().Num() - 1) * box; // a chord each
                }
            }

            void Bind(Scene& scene, const LiftVisuals::World& world, EditorAssetManager& files, std::string_view part = "all")
            {
                u64 triangles = 0;
                std::map<std::string, u32> groups;
                for (const u64 owner : AllOwners(world))
                {
                    auto entity = scene.TryGetEntityWithUUID(OloEngine::UUID(owner));
                    ASSERT_TRUE(entity);
                    if (part != "all" && entity->GetName() != part)
                        continue;
                    if (entity->HasComponent<InstancedMeshComponent>())
                    {
                        auto& group = entity->GetComponent<InstancedMeshComponent>();
                        ASSERT_TRUE(group.MeshSource);
                        ASSERT_FALSE(group.Instances.IsEmpty());
                        ASSERT_EQ(group.MeshSource->GetSubmeshes().Num(), 1);
                        ASSERT_TRUE(group.MeshSource->IsBuilt());
                        ASSERT_EQ(group.CastShadows, entity->GetName().starts_with("Lift station")) << entity->GetName();
                        ++groups[entity->GetName()];
                        triangles += static_cast<u64>(group.MeshSource->GetSubmeshes()[0].m_IndexCount / 3) * group.Instances.Num();
                        Batches.emplace_back(&group, TArray<InstanceData>{});
                    }
                    else
                    {
                        ASSERT_TRUE(entity->HasComponent<UIImageComponent>());
                        ASSERT_TRUE(entity->HasComponent<UIPanelComponent>());
                        SymbolToggle toggle{ &entity->GetComponent<UIImageComponent>(), &entity->GetComponent<UIPanelComponent>() };
                        toggle.SavedPanel.m_BackgroundColor.a = 0.0f;
                        Symbols.push_back(std::move(toggle));
                    }
                }
                ASSERT_FALSE(Batches.empty() && Symbols.empty());
                if (part == "all")
                {
                    u64 expected = 0;
                    ASSERT_NO_FATAL_FAILURE(CountTriangles(world, files, expected));
                    ASSERT_EQ(triangles, expected);
                    ASSERT_EQ(Symbols.size(), kLines);
                    // One batch a mesh, however many lines: a tower height, a material of a station.
                    std::set<f64> heights;
                    std::set<u64> wheels;
                    sizet cables = 0;
                    for (const auto& [id, line] : world.Lines)
                    {
                        cables += static_cast<sizet>(line.Layout.Supports.Num());
                        for (i32 i = 1; i + 1 < line.Layout.Supports.Num(); ++i)
                            heights.insert(line.Layout.Supports[i].Height);
                        for (const auto& station : line.Stations)
                        {
                            ASSERT_FALSE(station.Wheel.IsEmpty());
                            for (const auto& wheel : station.Wheel)
                                wheels.insert(wheel.Owner);
                        }
                    }
                    ASSERT_EQ(groups["Lift rope"], cables);
                    ASSERT_EQ(groups["Lift carriers"], 1u);
                    ASSERT_EQ(groups["Lift tower"], heights.size());
                    ASSERT_EQ(groups["Lift station wheel"], wheels.size());
                    ASSERT_GT(groups["Lift station"], 2u);
                }
            }
            void Flip()
            {
                for (auto& [batch, other] : Batches)
                {
                    std::swap(batch->Instances, other);
                    batch->InvalidateMergedCache();
                }
                for (auto& symbol : Symbols)
                {
                    std::swap(symbol.Image->m_Color, symbol.SavedColor);
                    std::swap(*symbol.Panel, symbol.SavedPanel);
                }
            }
        };

        // GL submits immediately. Keep the queue busy *before* the first
        // timestamp, then prove the entire frame reached the GL server before
        // that timestamp retired (ARB_timer_query, section 5.4). A late CPU
        // submission invalidates both arms. Vulkan records both timestamps
        // in the frame command buffer, so it needs no artificial queue.
        struct FrameTimer
        {
            FrameTimer() = default;
            FrameTimer(const FrameTimer&) = delete;
            FrameTimer& operator=(const FrameTimer&) = delete;

            std::array<RHI::ResourceHandle, 2> Stamps{};
            std::array<RHI::ResourceHandle, 2> Scratch{};
            static constexpr u64 kBytes = 32 * 1024 * 1024;
            u32 Copies = 0;

            void Init(bool openGL)
            {
                RenderCommand::CreateQueries(RHI::QueryType::Timestamp, Stamps);
                if (!openGL)
                    return;
                for (auto& buffer : Scratch)
                {
                    buffer = RenderCommand::CreateBufferHandle();
                    ASSERT_TRUE(buffer.IsValid());
                    RenderCommand::AllocateBufferStorage(buffer, kBytes, RHI::MemoryResidency::DeviceLocal);
                    RenderCommand::ClearBufferUInt(buffer, 0);
                }
                Copies = 16;
            }

            ~FrameTimer()
            {
                for (const auto buffer : Scratch)
                    if (buffer.IsValid())
                        RenderCommand::DeleteBuffer(buffer);
                RenderCommand::DeleteQueries(Stamps);
            }

            bool Begin() const
            {
                for (u32 i = 0; i < Copies; ++i)
                    RenderCommand::CopyBufferSubData(Scratch[i % 2], Scratch[1 - i % 2], 0, 0, kBytes);
                const bool stamped = RenderCommand::WriteTimestamp(Stamps[0]);
                if (!stamped || Copies == 0)
                    return stamped;

                // A timestamp observes prior work but does not stop independent
                // draws overlapping the copies. Order both arms behind the
                // start query on the server, leaving the client free to submit.
                const GLsync ready = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
                if (!ready)
                    return false;
                glWaitSync(ready, 0, GL_TIMEOUT_IGNORED);
                glDeleteSync(ready);
                return true;
            }

            struct Result
            {
                f64 Milliseconds = 0;
                u64 LeadNs = 0;
            };

            static Result Interval(u64 begin, u64 end, u64 submitted, bool openGL)
            {
                if (end <= begin || (openGL && (submitted == 0 || submitted >= begin)))
                    return {};
                return { static_cast<f64>(end - begin) * 1e-6, openGL ? begin - submitted : 0 };
            }
        };

        TEST(LiftVisualBenchmark, RejectsFramesStillSubmittingWhenTheGLTimerStarted)
        {
            EXPECT_LE(FrameTimer::Interval(100, 500, 300, true).Milliseconds, 0.0);
            EXPECT_LE(FrameTimer::Interval(100, 500, 100, true).Milliseconds, 0.0);
            EXPECT_LE(FrameTimer::Interval(100, 500, 0, true).Milliseconds, 0.0);
            const auto queued = FrameTimer::Interval(100, 500, 80, true);
            EXPECT_EQ(queued.LeadNs, 20u);
            EXPECT_NEAR(queued.Milliseconds, 0.0004, 1e-10);
            EXPECT_NEAR(FrameTimer::Interval(100, 500, 0, false).Milliseconds, queued.Milliseconds, 1e-10);
        }

        struct TimingBlock
        {
            u32 First;
            u32 Count;
            bool Visible;

            void Begin(Scene& scene, LiftVisuals::World& world, bool loadModels) const
            {
                // Rewind to the drive start, even for the second half. Starting
                // at First would restart the damped swing partway through.
                LiftVisuals::Present(scene, world, kStart, loadModels);
                if (First > 0)
                    LiftVisuals::Present(scene, world, kStart + First / 60.0, loadModels);
            }
        };

        // Reverse the order for the second half to balance clock drift.
        constexpr std::array<TimingBlock, 4> TimingBlocks(u32 pairs)
        {
            const u32 half = pairs / 2;
            return { TimingBlock{ 0, half, true }, TimingBlock{ 0, half, false },
                     TimingBlock{ half, pairs - half, false }, TimingBlock{ half, pairs - half, true } };
        }

        TEST(LiftVisualBenchmark, SteadyBlocksMeasureEachInstantOncePerArmInBothOrders)
        {
            for (const u32 pairs : { 16u, 120u, 121u })
            {
                std::vector<std::array<u32, 2>> seen(pairs);
                u32 sample = 0;
                for (const auto& block : TimingBlocks(pairs))
                {
                    for (u32 i = 0; i < block.Count; ++i)
                    {
                        auto& order = seen.at(block.First + i)[block.Visible ? 0 : 1];
                        ASSERT_EQ(order, 0u);
                        order = ++sample;
                    }
                }
                for (u32 i = 0; i < pairs; ++i)
                {
                    ASSERT_GT(seen[i][0], 0u);
                    ASSERT_GT(seen[i][1], 0u);
                    EXPECT_EQ(seen[i][0] < seen[i][1], i < pairs / 2);
                }
            }
        }

        TEST(LiftVisualBenchmark, SecondHalfKeepsTheUninterruptedDrivePhase)
        {
            auto scene = Scene::Create();
            ASSERT_NO_FATAL_FAILURE(BuildLines(*scene, 600.0f, false));
            LiftVisuals::World world;
            LiftVisuals::Present(*scene, world, kStart, false);
            for (u32 frame = 1; frame <= 84; ++frame)
                LiftVisuals::Present(*scene, world, kStart + frame / 60.0, false);
            ASSERT_EQ(world.Lines.size(), kLines);
            const auto id = world.Lines.begin()->first;
            ASSERT_FALSE(world.Lines.at(id).Grips.IsEmpty());
            const auto expected = world.Lines.at(id).Grips[0];
            for (const auto& block : TimingBlocks(120))
            {
                block.Begin(*scene, world, false);
                for (u32 i = 0; i < (block.First == 0 ? 84u : 25u); ++i)
                    LiftVisuals::Present(*scene, world, kStart + (block.First + i) / 60.0, false);
                if (block.First == 0)
                    continue;
                const auto& line = world.Lines.at(id);
                ASSERT_FALSE(line.Grips.IsEmpty());
                EXPECT_NEAR(line.Displayed - line.Started, 1.4, 1e-8);
                for (i32 axis = 0; axis < 4; ++axis)
                    EXPECT_LT(glm::distance(line.Grips[0][axis], expected[axis]), 1e-4f);
            }
        }

        struct LiftRun
        {
            LiftRun(Device& gpu, Scene& view)
                : GPU(gpu), View(view)
            {
            }

            Device& GPU;
            Scene& View;
            LiftVisuals::World World;
            const LiftVisuals::World* Sample = &World;
            bool WithGuests = false;
            EditorCamera Camera{ 45.0f, static_cast<f32>(kWidth) / kHeight, 0.1f, 1600.0f };
            std::filesystem::path Directory;
            std::string Name;
            f32 Length = 0.0f;

            void Configure(RenderingPath path)
            {
                auto& settings = Renderer3D::GetRendererSettings();
                settings.Path = path;
                settings.ShowGrid = false;
                settings.Deferred.MSAASampleCount = 1;
                auto& post = Renderer3D::GetPostProcessSettings();
                post.Upscale = UpscaleMode::Off;
                post.AutoExposureEnabled = false;
                post.Exposure = 1;
                post.TAAEnabled = false;
                Renderer3D::ApplyRendererSettings();
                Camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
                Overview();
            }

            void Overview()
            {
                Camera.Focus({ kLeft + 0.5f * Length, 5, (kFront + kBack) * 0.5f }, 530.0f, 0.0f, 1.15f);
            }

            void Draw()
            {
                View.OnUpdateEditor(Timestep{ 1.0f / 60.0f }, Camera);
            }

            void Show(f64 elapsed)
            {
                GPU.Frame([&]()
                          {
                    if (WithGuests)
                    {
                        Clock::Ensure(View).Pacing.OwedMicroseconds = static_cast<u64>(elapsed * 1'000'000);
                        GuestCrowd::Present(View, 0.0f, true);
                        Sample = GuestCrowd::LiftFrame(View);
                        ASSERT_NE(Sample, nullptr);
                        ASSERT_FALSE(Sample->Riders.empty());
                    }
                    else
                        LiftVisuals::Present(View, World, kStart + elapsed, true);
                    Draw(); });
            }

            void CheckFraming()
            {
                ASSERT_EQ(Sample->Lines.size(), kLines);
                const auto projection = Camera.GetViewProjection();
                u32 count = 0;
                for (const auto& [id, line] : Sample->Lines)
                {
                    ASSERT_FALSE(line.Grips.IsEmpty());
                    ASSERT_EQ(line.Status.State, Lifts::LiftState::Running);
                    // A station that did not come out of the pack would leave a hole, not an error.
                    for (const auto& station : line.Stations)
                        ASSERT_FALSE(station.Wheel.IsEmpty());
                    auto entity = View.TryGetEntityWithUUID(OloEngine::UUID(line.Moving));
                    ASSERT_TRUE(entity);
                    const auto& instances = entity->GetComponent<InstancedMeshComponent>().Instances;
                    ASSERT_GE(line.FirstCarrier, 0);
                    ASSERT_LE(line.FirstCarrier + line.Grips.Num(), instances.Num());
                    for (i32 i = 0; i < line.Grips.Num(); ++i)
                    {
                        const auto& member = instances[line.FirstCarrier + i];
                        const auto clip = projection * member.Transform[3];
                        ASSERT_GT(clip.w, 0.0f);
                        ASSERT_LT(std::abs(clip.x), clip.w * 0.99f);
                        ASSERT_LT(std::abs(clip.y), clip.w * 0.99f);
                        ++count;
                    }
                }
                for (const u64 owner : Sample->SharedOwners)
                {
                    auto entity = View.TryGetEntityWithUUID(OloEngine::UUID(owner));
                    ASSERT_TRUE(entity);
                    const auto& batch = entity->GetComponent<InstancedMeshComponent>();
                    ASSERT_TRUE(batch.MeshSource) << entity->GetName();
                    ASSERT_FALSE(batch.MeshSource->GetIndices().IsEmpty()) << entity->GetName();
                }
                std::cout << "[LiftBenchmark] " << Name << " 1920x1080 native, " << Sample->Lines.size() << " lines, " << count
                          << " carrier origins in frame, " << Length << " m per line\n";
            }

            void Closure(u32 mask)
            {
                View.SetRenderingEnabled(false);
                for (const auto& [id, line] : Sample->Lines)
                    ASSERT_NO_FATAL_FAILURE(Apply(View, C::kSetClosures, C::ClosuresCommand{ id, mask, 0 }));
                View.SetRenderingEnabled(true);
            }

            void CheckCarrierMotion(u64 owner, u64 grip, glm::vec4 expected)
            {
                bool found = false;
                for (u32 i = 0; const auto* link = Renderer3D::GetGPUSceneDrawLink(i); ++i)
                {
                    if (link->m_InstanceKey.m_EntityId != owner || link->m_InstanceKey.m_InstanceId != grip)
                        continue;
                    ASSERT_TRUE(link->m_Resolved);
                    const auto motion = link->m_CurrentTransform[3] - link->m_PreviousTransform[3];
                    EXPECT_LT(glm::distance(motion, expected), 1e-3f);
                    found = true;
                }
                EXPECT_TRUE(found);
            }

            // Look at the same paused world from two cameras in one frame,
            // then move the origin while the carriers and guests are live.
            void CheckViews()
            {
                const auto digest = StateDigest::Compute(View);
                const auto secondary = Renderer3D::CreateView({ kWidth, kHeight, "Station" });
                ASSERT_FALSE(secondary.IsMain());
                EditorCamera station = Camera;
                station.Focus({ kLeft + 3, 3.5f, kFront }, 17.0f, 0.5f, 0.31f);
                View.RequestAdditionalView({ secondary, glm::inverse(station.GetViewMatrix()), station.GetProjection(), 0.1f, 1600.0f });
                Show(0);
                const auto main = Renderer3D::GetViewInfo(kMainRenderView);
                const auto other = Renderer3D::GetViewInfo(secondary);
                EXPECT_EQ(other.FramesRendered, 1u);
                EXPECT_EQ(other.LastRenderedFrameSerial, main.LastRenderedFrameSerial);
                {
                    Renderer3D::ScopedView active(secondary);
                    Capture(Directory / ("Lift_" + Name + "_SecondView.png"));
                }
                Renderer3D::DestroyView(secondary);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
                ASSERT_NO_FATAL_FAILURE(Capture(Directory / ("Lift_" + Name + "_MainView.png")));

                const glm::vec3 shift(-256, 0, 128);
                View.RebaseOrigin(shift);
                Camera.Focus(glm::vec3(kLeft + 0.5f * Length, 5, (kFront + kBack) * 0.5f) + shift, 530.0f, 0.0f, 1.15f);
                ASSERT_NO_FATAL_FAILURE(Show(0));
                ASSERT_NO_FATAL_FAILURE(CheckFraming());
                // This paused carrier changed world coordinates, not pose.
                // Verify history on the committed record the draw reads.
                const auto record = Sample->Lines.begin()->first;
                const auto& line = Sample->Lines.at(record);
                const auto owner = line.Moving;
                const auto grip = static_cast<u64>(line.FirstCarrier) + 1;
                const auto before = line.Grips[0][3];
                ASSERT_NO_FATAL_FAILURE(CheckCarrierMotion(owner, grip, glm::vec4(0)));
                ASSERT_NO_FATAL_FAILURE(Capture(Directory / ("Lift_" + Name + "_Rebased.png")));
                // Move on the return rebase. Grips are absolute, so their
                // delta excludes the shift and cannot pass with lost history.
                View.RebaseOrigin(-shift);
                Overview();
                ASSERT_NO_FATAL_FAILURE(Show(1));
                const auto& moved = Sample->Lines.at(record);
                ASSERT_EQ(moved.Moving, owner);
                ASSERT_EQ(static_cast<u64>(moved.FirstCarrier) + 1, grip);
                ASSERT_FALSE(moved.Grips.IsEmpty());
                const auto delta = moved.Grips[0][3] - before;
                ASSERT_GT(glm::length(delta), 0.1f);
                ASSERT_NO_FATAL_FAILURE(CheckCarrierMotion(owner, grip, delta));
                ASSERT_NO_FATAL_FAILURE(Show(0));
                EXPECT_EQ(StateDigest::Compute(View), digest);
                std::cout << "[LiftViews] " << Name << " main=" << main.LastRenderedFrameSerial << " station=" << other.LastRenderedFrameSerial
                          << " digest=" << digest.ToString() << '\n';
            }

            void CheckRestore(const char* state)
            {
                const auto digest = StateDigest::Compute(View);
                auto restored = Scene::Create();
                restored->SetRenderingEnabled(false);
                ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(View)));
                ASSERT_EQ(StateDigest::Compute(*restored), digest);
                ASSERT_EQ(GuestCrowd::LiftFrame(*restored), nullptr);
                restored->SetIs3DModeEnabled(true);
                restored->OnViewportResize(kWidth, kHeight);
                restored->SetRenderingEnabled(true);
                LiftRun resumed{ GPU, *restored };
                resumed.WithGuests = true;
                resumed.Camera = Camera;
                ASSERT_NO_FATAL_FAILURE(resumed.Show(0));
                ASSERT_NO_FATAL_FAILURE(resumed.Show(0));
                ASSERT_EQ(resumed.Sample->Lines.size(), Sample->Lines.size());
                for (const auto& [id, line] : Sample->Lines)
                {
                    const auto& copy = resumed.Sample->Lines.at(id);
                    EXPECT_EQ(copy.Status.State, line.Status.State);
                    EXPECT_EQ(copy.Status.Cause, line.Status.Cause);
                    EXPECT_EQ(copy.Grips.Num(), line.Grips.Num());
                    EXPECT_TRUE(restored->TryGetEntityWithUUID(OloEngine::UUID(copy.Moving)));
                }
                EXPECT_EQ(StateDigest::Compute(*restored), digest);
                ASSERT_NO_FATAL_FAILURE(Capture(Directory / ("Lift_" + Name + "_Restore_" + state + ".png")));
                std::cout << "[LiftRestore] " << Name << " " << state << " digest=" << digest.ToString()
                          << " riders=" << resumed.Sample->Riders.size() << '\n';
            }

            void Sequence()
            {
                static constexpr std::array names{ "Start", "Running", "Closed", "Held", "Restart" };
                std::map<u64, glm::vec4> previous;
                std::map<u64, f64> travel;
                for (u32 step = 0; step < names.size(); ++step)
                {
                    if (step == 2 || step == 4)
                        ASSERT_NO_FATAL_FAILURE(Closure(step == 2 ? static_cast<u32>(C::Safety) : 0u));
                    const bool held = step == 2 || step == 3;
                    const auto shot = [&](const char* angle)
                    {
                        const auto digest = StateDigest::Compute(View);
                        ASSERT_NO_FATAL_FAILURE(Show(step));
                        ASSERT_NO_FATAL_FAILURE(Show(step));
                        EXPECT_EQ(StateDigest::Compute(View), digest);
                        ASSERT_NO_FATAL_FAILURE(Capture(Directory / ("Lift_" + Name + "_" + angle + "_" + names[step] + ".png")));
                    };
                    Overview();
                    ASSERT_NO_FATAL_FAILURE(shot("Overview"));
                    Camera.Focus({ kLeft + 3, 3.5f, kFront }, 17.0f, 0.5f, 0.31f);
                    ASSERT_NO_FATAL_FAILURE(shot("Station"));
                    // A closed lift has its symbol over the station, inside the view and clear of the
                    // others', also after Closure() ran OnUpdateRuntime between editor frames.
                    if (held)
                    {
                        const u64 frontRecord = C::Find(View)->Records.Last().Id;
                        bool frontShown = false;
                        for (i32 a = 0; a < Sample->PlacedSymbols.Num(); ++a)
                        {
                            const auto& slot = Sample->PlacedSymbols[a];
                            EXPECT_EQ(slot.Shown, LiftVisuals::Attention::Closed) << Name << " " << names[step];
                            const auto symbol = View.TryGetEntityWithUUID(OloEngine::UUID(slot.Entity));
                            ASSERT_TRUE(symbol && symbol->HasComponent<UIResolvedRectComponent>());
                            EXPECT_GT(symbol->GetComponent<UIPanelComponent>().m_BackgroundColor.a, 0.5f) << Name << " " << names[step];
                            if (slot.Record == frontRecord)
                            {
                                frontShown = true;
                                EXPECT_GE(slot.Min.x, 0.0f) << Name << " " << names[step];
                                EXPECT_GE(slot.Min.y, 0.0f) << Name << " " << names[step];
                                EXPECT_LE(slot.Max.x, static_cast<f32>(kWidth)) << Name << " " << names[step];
                                EXPECT_LE(slot.Max.y, static_cast<f32>(kHeight)) << Name << " " << names[step];
                            }
                            for (i32 b = 0; b < a; ++b)
                            {
                                const auto& other = Sample->PlacedSymbols[b];
                                EXPECT_FALSE(slot.Min.x < other.Max.x && other.Min.x < slot.Max.x && slot.Min.y < other.Max.y && other.Min.y < slot.Max.y)
                                    << Name << " " << names[step] << " symbol " << a << " vs " << b;
                            }
                        }
                        EXPECT_TRUE(frontShown) << Name << " " << names[step];
                    }
                    Camera.Focus({ kLeft + 65, 6, kFront }, 45.0f, 0.0f, 0.12f);
                    ASSERT_NO_FATAL_FAILURE(shot("Side"));
                    if (step == 0 || step == 3)
                        ASSERT_NO_FATAL_FAILURE(CheckRestore(names[step]));
                    for (const auto& [id, line] : Sample->Lines)
                    {
                        ASSERT_EQ(line.Status.State, held ? Lifts::LiftState::Stopped : Lifts::LiftState::Running);
                        const auto position = line.Grips[0][3];
                        if (step > 0)
                            EXPECT_NEAR(line.Travel - travel.at(id), held ? 0.0 : line.Machine.RopeSpeedMm * 0.001, 1e-6);
                        travel[id] = line.Travel;
                        if (held)
                        {
                            EXPECT_EQ(line.Status.Cause, Lifts::StopCause::TemporaryClosure);
                            EXPECT_LT(glm::distance(position, previous.at(id)), 1e-4f);
                        }
                        else if (step > 0)
                            EXPECT_GT(glm::distance(position, previous.at(id)), 0.1f);
                        previous[id] = position;
                        std::cout << "[LiftCapture] " << Name << " " << names[step] << " second=" << line.Displayed << " record=" << id
                                  << " cause=" << Lifts::Describe(line.Status.Cause) << " mps=" << (held ? 0.0 : line.Machine.RopeSpeedMm * 0.001)
                                  << " queue=" << line.Queue << " on=" << line.Occupied << " travel=" << line.Travel
                                  << " grip=" << position.x << "," << position.y << "," << position.z << '\n';
                    }
                }
            }

            void TimeDraw(const FrameTimer& timer, FrameTimer::Result& result)
            {
                bool valid = false;
                GLint64 submitted = 0;
                GPU.Frame([&]()
                          {
                    const bool start = timer.Begin();
                    Draw();
                    valid = RenderCommand::WriteTimestamp(timer.Stamps[1]) && start;
                    if (timer.Copies > 0)
                    {
                        glFlush();
                        glGetInteger64v(GL_TIMESTAMP, &submitted);
                    } });
                ASSERT_TRUE(valid);
                RenderCommand::WaitForDeviceIdle();
                u64 begin = 0;
                u64 end = 0;
                ASSERT_TRUE(RenderCommand::TryGetQueryResultU64(timer.Stamps[0], begin));
                ASSERT_TRUE(RenderCommand::TryGetQueryResultU64(timer.Stamps[1], end));
                ASSERT_GT(end, begin);
                if (timer.Copies > 0)
                {
                    ASSERT_GT(submitted, 0);
                }
                result = FrameTimer::Interval(begin, end, static_cast<u64>(submitted), timer.Copies > 0);
            }

            // Estimate geometric overdraw at the overview, outside timing.
            // Count front-facing triangle hits before depth testing at pixel
            // centres. Excludes terrain, text, MSAA and GPU fill conventions.
            void Coverage(const DrawToggle& selection, std::string_view part) const
            {
                std::vector<u32> hits(kWidth * kHeight);
                const auto edge = [](glm::vec2 a, glm::vec2 b, glm::vec2 p)
                { return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x); };
                for (const auto& entry : selection.Batches)
                {
                    const auto& mesh = *entry.first->MeshSource;
                    const auto& indices = mesh.GetIndices();
                    std::vector<glm::vec2> points;
                    for (const auto& member : entry.first->Instances)
                    {
                        const auto mvp = Camera.GetViewProjection() * member.Transform;
                        points.clear();
                        for (const auto& vertex : mesh.GetVertices())
                        {
                            const auto p = mvp * glm::vec4(vertex.Position, 1);
                            ASSERT_GT(p.w, 0.0f);
                            points.push_back((glm::vec2(p) / p.w + 1.0f) * glm::vec2(kWidth, kHeight) * 0.5f);
                        }
                        for (i32 i = 0; i + 2 < indices.Num(); i += 3)
                        {
                            const auto a = points.at(indices[i]);
                            const auto b = points.at(indices[i + 1]);
                            const auto c = points.at(indices[i + 2]);
                            if (edge(a, b, c) <= 0.0f)
                                continue;
                            const auto low = glm::ivec2(glm::clamp(glm::min(a, glm::min(b, c)), glm::vec2(0), glm::vec2(kWidth, kHeight)));
                            const auto high = glm::ivec2(glm::clamp(glm::max(a, glm::max(b, c)), glm::vec2(0), glm::vec2(kWidth - 1, kHeight - 1)));
                            for (i32 y = low.y; y <= high.y; ++y)
                                for (i32 x = low.x; x <= high.x; ++x)
                                {
                                    const glm::vec2 p(x + 0.5f, y + 0.5f);
                                    if (edge(a, b, p) >= 0 && edge(b, c, p) >= 0 && edge(c, a, p) >= 0)
                                        ++hits[y * kWidth + x];
                                }
                        }
                    }
                }
                u32 covered = 0;
                u64 samples = 0;
                for (const auto n : hits)
                {
                    covered += n > 0;
                    samples += n;
                }
                std::cout << "[LiftCoverage] " << Name << " " << part << " covered=" << covered << " hits=" << samples << '\n';
            }

            // The pool resolves a previous frame at BeginFrame. Buffer each
            // diagnostic block so a late GL submission cannot leave orphan rows.
            struct ProfileLog
            {
                std::ostringstream Frames, Passes;
                u64 Pending = 0;

                void Resolve()
                {
                    if (!Pending)
                        return;
                    const auto sample = GPUPassTimerPool::GetInstance().GetLastFrameTimings();
                    ASSERT_EQ(sample.FrameNumber, Pending);
                    ASSERT_FALSE(sample.IsStale());
                    ASSERT_FALSE(sample.Passes.IsEmpty());
                    for (const auto& pass : sample.Passes)
                    {
                        Passes << Pending << ",\"" << pass.Name.ToView() << "\"," << pass.IsSubPass << ','
                               << static_cast<int>(pass.Queue) << ',' << pass.Sample.IsValid() << ',';
                        if (pass.Sample.IsValid())
                            Passes << pass.Sample.GpuMs;
                        Passes << '\n';
                    }
                    Pending = 0;
                }

                void Record(std::string_view part, u32 pair, bool visible, FrameTimer::Result result)
                {
                    const auto& profiler = RendererProfiler::GetInstance();
                    Pending = GPUPassTimerPool::GetInstance().GetCurrentFrameNumber();
                    ASSERT_NE(Pending, 0u);
                    const auto& draws = profiler.GetInstancedDrawRecords();
                    u64 triangles = 0;
                    for (const auto& draw : draws)
                        triangles += static_cast<u64>(draw.m_IndexCount / 3) * draw.m_InstanceCount;
                    const auto& stats = Renderer3D::GetGPUSceneStats();
                    Frames << Pending << ',' << part << ',' << pair << ',' << visible << ',' << result.Milliseconds
                           << ',' << result.LeadNs << ',' << profiler.GetCurrentFrameData().m_DrawCalls << ',' << draws.Num() << ',' << triangles << ','
                           << stats.m_Instances.m_Live << ',' << stats.m_UploadBytes << '\n';
                }
            };

            using Pair = std::array<FrameTimer::Result, 2>;

            // GPU Scene retires unstaged records. Run each arm continuously
            // and discard the transition plus warmup. Pair by machine instant.
            void TimeBlocks(FrameTimer& timer, u32 warmup, std::vector<Pair>& times, std::string_view part, ProfileLog* log)
            {
                bool needCoverage = log != nullptr;
                for (;;)
                {
                    if (log)
                        *log = ProfileLog{};
                    bool late = false;
                    for (const auto& block : TimingBlocks(static_cast<u32>(times.size())))
                    {
                        if (late)
                            break;
                        // Rewinding rebuilds transient owners. Bind only afterwards.
                        block.Begin(View, World, true);
                        DrawToggle toggle;
                        ASSERT_NO_FATAL_FAILURE(toggle.Bind(View, World, *GPU.Assets, part));
                        const bool visible = block.Visible;
                        if (needCoverage && !toggle.Batches.empty())
                        {
                            ASSERT_NO_FATAL_FAILURE(Coverage(toggle, part));
                            needCoverage = false;
                        }
                        for (u32 i = 0; i < warmup + block.Count; ++i)
                        {
                            LiftVisuals::Present(View, World, kStart + (block.First + i) / 60.0, true);
                            if (!visible)
                                toggle.Flip();
                            FrameTimer::Result result;
                            if (log)
                                RendererProfiler::GetInstance().SetRecordInstancedDraws(true);
                            TimeDraw(timer, result);
                            if (log)
                                RendererProfiler::GetInstance().SetRecordInstancedDraws(false);
                            // Restore for Present, without submitting a visible frame.
                            if (!visible)
                                toggle.Flip();
                            ASSERT_FALSE(::testing::Test::HasFatalFailure());
                            if (log)
                                ASSERT_NO_FATAL_FAILURE(log->Resolve());
                            if (!log && block.First == 0 && i + 1 == warmup)
                                ASSERT_NO_FATAL_FAILURE(Capture(Directory / ((visible ? "Lift_" : "LiftOff_") + Name + "_Overview_Warm.png")));
                            // TimeDraw already checked both queries. Only retained
                            // samples need a positive GL submission lead.
                            if (i < warmup)
                                continue;
                            if (result.Milliseconds <= 0.0)
                            {
                                late = true;
                                break;
                            }
                            const u32 pair = block.First + i - warmup;
                            times[pair][visible ? 0 : 1] = result;
                            if (log)
                                ASSERT_NO_FATAL_FAILURE(log->Record(part, pair, visible, result));
                        }
                    }
                    if (!late)
                        break;
                    std::cout << "[LiftBenchmark] " << Name << " late GL submission, retry all blocks, copies=" << timer.Copies << '\n';
                    ASSERT_GT(timer.Copies, 0u);
                    ASSERT_LT(timer.Copies, 512u) << "Cannot isolate GPU time from CPU submission";
                    timer.Copies *= 2;
                }
                if (log)
                {
                    GPU.Frame([&]()
                              { Draw(); });
                    ASSERT_NO_FATAL_FAILURE(log->Resolve());
                }
            }

            // Keep component controls and draw recording out of acceptance.
            void Profile()
            {
                FrameTimer timer;
                ASSERT_NO_FATAL_FAILURE(timer.Init(GPU.Window != nullptr));
                std::ofstream frames(Directory / ("Frames_" + Name + ".csv"));
                std::ofstream passes(Directory / ("Passes_" + Name + ".csv"));
                ASSERT_TRUE(frames && passes);
                frames << "frame,part,pair,on,total_ms,lead_ns,draws,instanced_draws,triangles,live_instances,upload_bytes\n";
                passes << "frame,pass,subpass,queue,valid,gpu_ms\n";
                for (const std::string_view part : { "all", "Lift rope", "Lift tower", "Lift carriers", "Lift station", "Lift station wheel", "Lift station sign" })
                {
                    ProfileLog log;
                    std::vector<Pair> times(16);
                    ASSERT_NO_FATAL_FAILURE(TimeBlocks(timer, 4, times, part, &log));
                    frames << log.Frames.view();
                    passes << log.Passes.view();
                }
                ASSERT_TRUE(frames.flush() && passes.flush());
            }

            void Measure(u32 warmup, u32 pairs)
            {
                const auto digest = StateDigest::Compute(View);
                FrameTimer timer;
                ASSERT_NO_FATAL_FAILURE(timer.Init(GPU.Window != nullptr));
                std::vector<Pair> times(pairs);
                ASSERT_NO_FATAL_FAILURE(TimeBlocks(timer, warmup, times, "all", nullptr));
                std::ofstream out(Directory / ("Lift_" + Name + ".csv"));
                ASSERT_TRUE(out);
                out << "pair,on_ms,off_ms,delta_ms,gl_copies,on_lead_ns,off_lead_ns\n";
                std::vector<f64> on, off, delta;
                for (u32 i = 0; i < pairs; ++i)
                {
                    const auto& [visible, hidden] = times[i];
                    on.push_back(visible.Milliseconds);
                    off.push_back(hidden.Milliseconds);
                    delta.push_back(on.back() - off.back());
                    out << i << ',' << on.back() << ',' << off.back() << ',' << delta.back() << ','
                        << timer.Copies << ',' << visible.LeadNs << ',' << hidden.LeadNs << '\n';
                }
                out.flush();
                ASSERT_TRUE(out);
                ASSERT_EQ(StateDigest::Compute(View), digest);
                ASSERT_NO_FATAL_FAILURE(CheckFraming());
                const auto report = [&](const char* series, std::vector<f64>& values)
                {
                    std::sort(values.begin(), values.end());
                    const sizet n = values.size();
                    const auto median = 0.5 * (values[n / 2] + values[(n - 1) / 2]);
                    const auto p95 = values[(95 * n + 99) / 100 - 1];
                    std::cout << "[LiftBenchmark] " << Name << " " << series << " n=" << n
                              << " median_ms=" << median << " p95_ms=" << p95 << '\n';
                };
                report("on", on);
                report("off", off);
                report("delta", delta);
            }
        };

#if OLO_WITH_VULKAN
        TEST(LiftVisualBenchmark, RestoresTheFacadeEvenBeforeContextCreation)
        {
            const auto api = RendererAPI::GetAPI();
            const auto facade = []() -> const std::type_info&
            {
                const auto& current = RenderCommand::GetRendererAPI();
                return typeid(current);
            };
            const auto& original = facade();
            {
                Device gpu;
                ASSERT_NO_FATAL_FAILURE(gpu.SelectVulkan());
                EXPECT_EQ(RendererAPI::GetAPI(), RendererAPI::API::Vulkan);
                EXPECT_NE(facade(), original);
            }
            EXPECT_EQ(RendererAPI::GetAPI(), api);
            EXPECT_EQ(facade(), original);
        }
#endif

        std::filesystem::path EvidenceDirectory(const std::optional<std::string>& output, bool cooked)
        {
            if (output)
                return *output;
            return std::filesystem::path("assets/tests/visual") / (cooked ? "cooked" : "loose");
        }

        TEST(LiftVisualBenchmark, SeparatesAssetSourcesUnlessGivenAnOutputDirectory)
        {
            EXPECT_NE(EvidenceDirectory(std::nullopt, true), EvidenceDirectory(std::nullopt, false));
            for (const bool cooked : { false, true })
                EXPECT_EQ(EvidenceDirectory("custom", cooked), std::filesystem::path("custom"));
        }

        TEST(LiftVisualBenchmark, TenToolBuiltLines)
        {
            const auto backend = Env::Get("OLO_LIFT_BENCH");
            if (!backend)
                GTEST_SKIP() << "Opt in on a reserved GPU with OLO_LIFT_BENCH=gl or vulkan";
            ASSERT_TRUE(*backend == "gl" || *backend == "vulkan");
            const bool capture = Env::IsTruthy("OLO_LIFT_CAPTURE");
            const bool cooked = Env::IsTruthy("OLO_LIFT_COOKED");
            const auto directory = EvidenceDirectory(Env::Get("OLO_LIFT_OUTPUT"), cooked);
            std::filesystem::create_directories(directory);
            std::ifstream input(ProjectDirectory() / "Fixtures/ten-lifts.json");
            ASSERT_TRUE(input);
            const auto fixture = nlohmann::json::parse(input);
            ASSERT_EQ(fixture.at("lines").get<u32>(), kLines);
            const auto length = fixture.at("metres").get<f32>();
            ASSERT_TRUE(std::isfinite(length));
            ASSERT_FLOAT_EQ(length, 600.0f);
            const auto warmup = fixture.at("warmup_pairs").get<u32>();
            const auto samples = fixture.at("sample_pairs").get<u32>();
            ASSERT_TRUE(warmup >= 10 && warmup <= 120 && samples >= 100 && samples <= 600);

            Device gpu;
            ASSERT_FALSE(Project::HasAssetManager());
            ASSERT_NO_FATAL_FAILURE(gpu.Start(*backend == "vulkan"));
            if (cooked)
                ASSERT_NO_FATAL_FAILURE(gpu.Cook());
            auto scene = Scene::Create();
            ASSERT_NO_FATAL_FAILURE(BuildLines(*scene, length, capture));
            EnableView(*scene);
            LiftRun run{ gpu, *scene };
            run.WithGuests = capture;
            run.Directory = directory;
            run.Length = length;
            for (const auto path : { RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred })
            {
                run.Name = *backend + "_" + std::string(ToToken(path));
                run.Configure(path);
                ASSERT_NO_FATAL_FAILURE(run.Show(0.0));
                ASSERT_NO_FATAL_FAILURE(run.CheckFraming());
                if (capture)
                {
                    // The Play inspector can remove only the icon, leaving
                    // the station entity alive. Repair it at the same instant.
                    const u64 record = C::Find(*scene)->Records.Last().Id;
                    const auto& line = run.Sample->Lines.at(record);
                    auto symbol = scene->TryGetEntityWithUUID(OloEngine::UUID(line.Symbol));
                    ASSERT_TRUE(symbol);
                    ASSERT_TRUE(symbol->HasComponent<UIImageComponent>());
                    symbol->RemoveComponent<UIImageComponent>();
                    const auto travel = line.Travel;
                    ASSERT_NO_FATAL_FAILURE(run.Show(0.0));
                    const auto& repaired = run.Sample->Lines.at(record);
                    const auto replacement = scene->TryGetEntityWithUUID(OloEngine::UUID(repaired.Symbol));
                    ASSERT_TRUE(replacement);
                    ASSERT_TRUE(replacement->HasComponent<UIImageComponent>());
                    EXPECT_NEAR(repaired.Travel, travel, 1e-6);
                    ASSERT_NO_FATAL_FAILURE(run.CheckViews());
                    ASSERT_NO_FATAL_FAILURE(run.Sequence());
                    if (path == RenderingPath::Deferred)
                    {
                        // Verify chairlift bullwheel/rim/deck geometry and labels under 4x Deferred MSAA.
                        auto& settings = Renderer3D::GetRendererSettings();
                        const u32 settingLimit = Renderer3D::GetMaxMSAASamples();
                        const u32 framebufferLimit = std::max(1u, RenderCommand::GetMaxFramebufferSamples());
                        const u32 limit = settingLimit ? std::min(settingLimit, framebufferLimit) : framebufferLimit;
                        ASSERT_GE(limit, 4u) << "Deferred 4x MSAA required for chairlift station verification";
                        settings.Deferred.MSAASampleCount = 4u;
                        Renderer3D::ApplyRendererSettings();
                        run.Camera.Focus({ kLeft + 3, 3.5f, kFront }, 17.0f, 0.5f, 0.31f);
                        ASSERT_NO_FATAL_FAILURE(run.Show(4.0));
                        ASSERT_NO_FATAL_FAILURE(run.Show(4.0));
                        const auto& res = Renderer3D::GetUpscaleResolution();
                        ASSERT_TRUE(res.Latched);
                        ASSERT_EQ(res.SceneSampleCount, 4u);
                        const auto* geomPass = static_cast<SceneRenderPass*>(Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
                        ASSERT_TRUE(geomPass && geomPass->GetGBuffer());
                        ASSERT_EQ(geomPass->GetGBuffer()->GetSampleCount(), 4u);
                        ASSERT_NO_FATAL_FAILURE(Capture(directory / ("Lift_" + run.Name + "_MSAA4x_Station.png")));
                        settings.Deferred.MSAASampleCount = 1u;
                        Renderer3D::ApplyRendererSettings();
                    }
                }
                else
                {
                    ASSERT_NO_FATAL_FAILURE(run.Measure(warmup, samples));
                    if (Env::IsTruthy("OLO_LIFT_PROFILE"))
                        ASSERT_NO_FATAL_FAILURE(run.Profile());
                }
            }
        }

        // What people at built stations cost on the CPU with 20,000 guests (#2175, #2182), headless:
        // ten double chairs built with the player's commands, their queues full of guests, the
        // stations near the camera (everybody's way is worked out) and, as the control, far from it.
        // At speed 1 and at the watch speed, on the running clock, so the forecasts move and the watch
        // speed looks ahead again at every tick. GuestCrowdCost.* has no built line and measures none
        // of this. Opt in on a quiet machine with OLO_KESTREL_GUEST_CROWD_COST=1, in Release.
        TEST(LiftVisualBenchmark, TwentyThousandGuestsAtBuiltStations)
        {
            if (!Env::Get("OLO_KESTREL_GUEST_CROWD_COST"))
                GTEST_SKIP() << "timing run; set OLO_KESTREL_GUEST_CROWD_COST=1 on a quiet machine";
            constexpr u32 kEach = 2'400;
            constexpr f32 kFrame = 1.0f / 60.0f;
            constexpr u32 kFrames = 240;
            auto scene = Scene::Create();
            ASSERT_NO_FATAL_FAILURE(BuildLines(*scene, 600.0f, false));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Lifts::kSetLoadingDisruptionCommand, Lifts::LoadingDisruptionCommand{ 1, 0 }));
            auto& guests = Guests::Ensure(*scene);
            const auto& graph = PisteNetwork::Find(*scene)->GetGraph();
            for (const auto& lift : Lifts::Find(*scene)->Operated)
            {
                for (u32 i = 0; i < kEach; ++i)
                {
                    Guests::Guest guest;
                    guest.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
                    guest.Home = graph.Segments.at(lift.Id).From;
                    guest.Since = kStart;
                    guest.StaminaSeconds = 3'600;
                    guest.Skill = static_cast<u16>(100 + 300 * (i % 3));
                    guest.Mood = 1'000;
                    guest.Act = Guests::Activity::WithLift;
                    guest.Where = lift.Id;
                    ASSERT_TRUE(Lifts::Join(*scene, lift.Id, guest.Id, static_cast<Lifts::Skill>(i % 3)));
                    guests.MoodSum += guest.Mood;
                    guests.Present.Add(guest);
                    ++guests.ArrivedToday;
                }
            }
            guests.Active[static_cast<u32>(Guests::Activity::WithLift)] += kLines * kEach;
            ++guests.Revision;
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, kStart + 300, 0)); // riders on every part of the lines

            scene->OnViewportResize(kWidth, kHeight);
            auto camera = scene->CreateEntity("Camera");
            auto& lens = camera.AddComponent<CameraComponent>();
            lens.Primary = true;
            lens.Camera.SetPerspective(glm::radians(45.0f), 0.1f, 20'000.0f);
            const auto report = [&](const std::string& name, std::vector<f64> values)
            {
                ASSERT_FALSE(values.empty()) << name;
                std::sort(values.begin(), values.end());
                std::cout << "[StationCost] " << name << " n=" << values.size() << " min_ms=" << values.front() << " median_ms=" << values[values.size() / 2]
                          << " p95_ms=" << values[values.size() * 95 / 100] << " max_ms=" << values.back() << '\n';
            };
            const auto timed = [](const auto& work)
            {
                const auto start = std::chrono::steady_clock::now();
                work();
                return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
            };
            for (const u32 speed : { 1u, Clock::kWatchSpeed })
            {
                for (const bool closeBy : { true, false })
                {
                    camera.GetComponent<TransformComponent>().Translation = { kLeft - 10.0f, 2.0f, closeBy ? 0.5f * (kBack + kFront) : 5'000.0f };
                    ASSERT_NO_FATAL_FAILURE(Apply(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 }));
                    // One simulated second a frame at either speed: four ticks go by.
                    const f32 step = speed == 1 ? kFrame : 1.0f;
                    std::vector<f64> frames, looks;
                    for (u32 i = 0; i < kFrames; ++i)
                    {
                        scene->OnUpdateRuntime(Timestep{ step });
                        const u32 runs = GuestCrowd::LookAheadRuns(*scene);
                        const f64 cost = timed([&]()
                                               { GuestCrowd::Present(*scene, step, false); });
                        // The first frames build the lines and grow the arrays.
                        if (i >= 5)
                            (GuestCrowd::LookAheadRuns(*scene) != runs ? looks : frames).push_back(cost);
                    }
                    ASSERT_NO_FATAL_FAILURE(Apply(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }));
                    sizet drawn = 0;
                    for (const auto& body : GuestCrowd::Members(*scene))
                        drawn += body.size();
                    EXPECT_GE(drawn, 20'000u);
                    u32 worked = 0;
                    for (const auto& [id, line] : GuestCrowd::LiftFrame(*scene)->Lines)
                    {
                        EXPECT_EQ(line.Near, closeBy);
                        worked += static_cast<u32>(line.Leaving.Num());
                    }
                    EXPECT_EQ(worked > 0, closeBy) << "the stations' own work is in the figures, and only near them";
                    const std::string name = std::string(speed == 1 ? "speed 1, " : "watched, ") + (closeBy ? "near" : "far");
                    std::cout << "[StationCost] " << name << " drawn=" << drawn << " leaving=" << worked << '\n';
                    ASSERT_NO_FATAL_FAILURE(report(name, frames));
                    EXPECT_TRUE(!looks.empty() || speed == 1) << "the watch speed looks ahead at every tick; speed 1 too, but not in every span of frames";
                    if (!looks.empty())
                        ASSERT_NO_FATAL_FAILURE(report(name + ", frames that look ahead", looks));
                }
            }
            // The look ahead by itself, once a real minute at the watch speed.
            std::vector<f64> looks;
            for (u32 i = 0; i < 12; ++i)
            {
                LookAhead::State ahead;
                looks.push_back(timed([&]()
                                      { LookAhead::Refresh(*scene, ahead); }));
                ASSERT_EQ(ahead.Runs, 1u);
            }
            ASSERT_NO_FATAL_FAILURE(report("one look ahead", looks));
        }

        struct TrimLift
        {
            const char* Name;
            std::string_view Type;
            f32 Corridor;     // LiftTypes.olocontent, CorridorHalfWidthMetres
            u32 CarrierParts; // batches one carrier is drawn from
        };
        constexpr std::array<TrimLift, 3> kTrimLifts{ {
            { "TBar", "kestrel.lift.t_bar", 3.0f, 3 }, // drum, cable and T
            { "SingleChair", kSingleChair, kSingleChairCorridor, 1 },
            { "DoubleChair", "kestrel.lift.double_chair", kLiftCorridor, 1 },
        } };

        // #2147, #2150: a tower or carrier built from one trim sheet keeps that sheet's material in
        // the game. The control is the same frame with the material taken away. Cooked, the
        // model and its material come from the pack, but a map is read from its loose file while
        // that exists; KestrelArtPackDelivery proves the packed maps with the sources deleted.
        TEST(LiftVisualBenchmark, LiftsDrawTheirTrimSheet)
        {
            const auto backend = Env::Get("OLO_LIFT_BENCH");
            if (!backend)
                GTEST_SKIP() << "Opt in on a reserved GPU with OLO_LIFT_BENCH=gl or vulkan";
            ASSERT_TRUE(*backend == "gl" || *backend == "vulkan");
            const bool cooked = Env::IsTruthy("OLO_LIFT_COOKED");
            const auto directory = EvidenceDirectory(Env::Get("OLO_LIFT_OUTPUT"), cooked);
            std::filesystem::create_directories(directory);

            Device gpu;
            ASSERT_NO_FATAL_FAILURE(gpu.Start(*backend == "vulkan"));
            if (cooked)
                ASSERT_NO_FATAL_FAILURE(gpu.Cook());
            struct Cell
            {
                RenderingPath Path;
                u32 Samples;
            };
            for (const auto& lift : kTrimLifts)
            {
                SCOPED_TRACE(lift.Name);
                auto scene = Scene::Create();
                // With guests on the front line, so the pictures show how a rider fits the carrier.
                ASSERT_NO_FATAL_FAILURE(BuildLines(*scene, 600.0f, true, lift.Type, lift.Corridor));
                EnableView(*scene);
                LiftRun run{ gpu, *scene };
                run.WithGuests = true;
                run.Length = 600.0f;
                constexpr f64 instant = 45.0; // riders are passing the first tower
                for (const auto [path, samples] : { Cell{ RenderingPath::Forward, 1 }, Cell{ RenderingPath::ForwardPlus, 1 },
                                                    Cell{ RenderingPath::Deferred, 1 }, Cell{ RenderingPath::Deferred, 4 } })
                {
                    run.Name = std::string(lift.Name) + "_" + *backend + "_" + std::string(ToToken(path)) + (samples > 1 ? "_MSAA4x" : "");
                    SCOPED_TRACE(run.Name);
                    run.Configure(path);
                    Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = samples;
                    Renderer3D::ApplyRendererSettings();
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    const u64 record = C::Find(*scene)->Records.Last().Id;
                    const auto& line = run.Sample->Lines.at(record);
                    ASSERT_GE(line.Layout.Supports.Num(), 3);
                    const f32 tower = kLeft + static_cast<f32>(line.Layout.Supports[1].Distance);
                    run.Camera.Focus({ tower, 6, kFront }, 26.0f, 0.4f, 0.12f);
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    if (samples > 1)
                        ASSERT_EQ(Renderer3D::GetUpscaleResolution().SceneSampleCount, samples);

                    std::vector<std::pair<InstancedMeshComponent*, Ref<Material>>> painted;
                    std::map<std::string, u32> parts;
                    for (const u64 owner : AllOwners(*run.Sample))
                    {
                        auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(owner));
                        ASSERT_TRUE(entity);
                        if (entity->GetName() != "Lift tower" && entity->GetName() != "Lift carriers")
                            continue;
                        SCOPED_TRACE(entity->GetName());
                        auto& batch = entity->GetComponent<InstancedMeshComponent>();
                        ASSERT_TRUE(batch.MeshSource);
                        ASSERT_TRUE(batch.OverrideMaterial);
                        for (const auto& map : { batch.OverrideMaterial->GetAlbedoMap(), batch.OverrideMaterial->GetNormalMap(),
                                                 batch.OverrideMaterial->GetMetallicRoughnessMap() })
                        {
                            ASSERT_TRUE(map && map->IsLoaded());
                            EXPECT_FALSE(PlaceholderAssetManager::IsPlaceholderAsset(map));
                            EXPECT_GT(map->GetWidth(), 1u);
                        }
                        ++parts[entity->GetName()];
                        painted.emplace_back(&batch, batch.OverrideMaterial);
                    }
                    EXPECT_GE(parts["Lift tower"], 1u);
                    EXPECT_EQ(parts["Lift carriers"], lift.CarrierParts);

                    std::vector<u8> on, again, off;
                    ASSERT_NO_FATAL_FAILURE(ReadPixels(on));
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    ASSERT_NO_FATAL_FAILURE(ReadPixels(again));
                    for (auto& [batch, material] : painted)
                        batch->OverrideMaterial = {};
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    ASSERT_NO_FATAL_FAILURE(ReadPixels(off));
                    for (auto& [batch, material] : painted)
                        batch->OverrideMaterial = material;
                    ASSERT_NO_FATAL_FAILURE(SavePixels(directory / ("LiftTrim_" + run.Name + ".png"), on));
                    ASSERT_NO_FATAL_FAILURE(SavePixels(directory / ("LiftTrimOff_" + run.Name + ".png"), off));
                    const u32 noise = ChangedPixels(on, again);
                    const u32 changed = ChangedPixels(on, off);
                    std::cout << "[LiftTrim] " << run.Name << (cooked ? " cooked" : " loose") << " changed=" << changed << " noise=" << noise << '\n';
                    EXPECT_GT(changed, 2000u);
                    EXPECT_GT(changed, 10u * noise);

                    // Close to the occupied carrier nearest the tower: a picture to look at.
                    i32 nearest = -1;
                    for (const auto& [id, rider] : run.Sample->Riders)
                    {
                        if (rider.Lift != line.Lift || rider.Grip < 0)
                            continue;
                        const auto away = [&](i32 grip)
                        { return std::abs(line.Grips[grip][3].x - (tower - 8.0f)); };
                        if (nearest < 0 || away(rider.Grip) < away(nearest))
                            nearest = rider.Grip;
                    }
                    ASSERT_GE(nearest, 0);
                    const glm::vec3 grip(line.Grips[nearest][3]);
                    const bool surface = !line.Machine.Aerial;
                    run.Camera.Focus({ grip.x, surface ? 0.5f * grip.y : grip.y - 1.2f, grip.z }, surface ? 9.0f : 5.0f, 0.75f, 0.10f);
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    ASSERT_NO_FATAL_FAILURE(Capture(directory / ("LiftClose_" + run.Name + ".png")));
                }
                Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = 1u;
                Renderer3D::ApplyRendererSettings();
            }
        }

        // #2354: far lifts are drawn from simpler levels, and nobody sees it. Each view is one
        // paused instant drawn with and without the levels. The pictures are for a person to look at,
        // the single chair's right rail (#2339) first. The table says what each model's levels are.
        TEST(LiftVisualBenchmark, FarLiftsTakeSimplerLevelsAndLookTheSame)
        {
            const auto backend = Env::Get("OLO_LIFT_BENCH");
            if (!backend)
                GTEST_SKIP() << "Opt in on a reserved GPU with OLO_LIFT_BENCH=gl or vulkan";
            ASSERT_TRUE(*backend == "gl" || *backend == "vulkan");
            const auto directory = EvidenceDirectory(Env::Get("OLO_LIFT_OUTPUT"), false);
            std::filesystem::create_directories(directory);
            struct RestoreLever
            {
                bool FullDetail = Levers::InstancedFullDetail();
                RestoreLever() = default;
                RestoreLever(const RestoreLever&) = delete;
                RestoreLever& operator=(const RestoreLever&) = delete;
                ~RestoreLever()
                {
                    Levers::SetInstancedFullDetail(FullDetail);
                }
            } const restore;

            Device gpu;
            ASSERT_NO_FATAL_FAILURE(gpu.Start(*backend == "vulkan"));
            for (const auto& lift : kTrimLifts)
            {
                SCOPED_TRACE(lift.Name);
                auto scene = Scene::Create();
                ASSERT_NO_FATAL_FAILURE(BuildLines(*scene, 600.0f, false, lift.Type, lift.Corridor));
                EnableView(*scene);
                LiftRun run{ gpu, *scene };
                run.Length = 600.0f;
                run.Configure(RenderingPath::Forward);
                constexpr f64 instant = 45.0;
                ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                for (i32 frame = 0; frame < 100 && !run.World.Fits.empty(); ++frame)
                    LiftVisuals::Present(*scene, run.World, kStart + instant, true);
                ASSERT_TRUE(run.World.Fits.empty());

                std::map<std::string, i32> deepest;
                for (const u64 owner : AllOwners(run.World))
                {
                    auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(owner));
                    ASSERT_TRUE(entity);
                    if (!entity->HasComponent<LODGroupComponent>())
                        continue;
                    const auto& group = entity->GetComponent<LODGroupComponent>();
                    EXPECT_FALSE(group.m_AutoGenerated) << "a batch owns levels its keeper owns";
                    deepest[entity->GetName()] = std::max(deepest[entity->GetName()], group.m_LODGroup.Levels.Num());
                    const auto box = entity->GetComponent<InstancedMeshComponent>().MeshSource->GetBoundingBox().GetSize();
                    const f32 extent = std::max({ box.x, box.y, box.z });
                    std::cout << "[LiftLevels] " << lift.Name << ' ' << entity->GetName() << ':';
                    for (const auto& level : group.m_LODGroup.Levels)
                    {
                        // The distance from which the level is off by less than a pixel, at 1080 lines and 45 degrees.
                        std::cout << ' ' << level.TriangleCount << '@' << std::lround(level.Error * extent * 1304.0f) << 'm';
                    }
                    std::cout << '\n';
                }
                for (const char* name : { "Lift tower", "Lift carriers" })
                    EXPECT_GE(deepest[name], 2) << name << " has no simpler level";

                const u64 record = C::Find(*scene)->Records.Last().Id;
                const auto& line = run.World.Lines.at(record);
                ASSERT_GE(line.Layout.Supports.Num(), 3);
                const glm::vec3 tower(kLeft + static_cast<f32>(line.Layout.Supports[1].Distance), 6.0f, kFront);
                for (const f32 metres : { 10.0f, 18.0f, 40.0f, 135.0f, 400.0f })
                {
                    run.Camera.Focus(tower, metres, 0.4f, 0.12f);
                    std::vector<u8> full, levels;
                    Levers::SetInstancedFullDetail(true);
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    ASSERT_NO_FATAL_FAILURE(ReadPixels(full));
                    Levers::SetInstancedFullDetail(false);
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                    ASSERT_NO_FATAL_FAILURE(ReadPixels(levels));
                    const std::string name = std::string("LiftLevels_") + lift.Name + "_" + *backend + "_" + std::to_string(std::lround(metres)) + "m_";
                    ASSERT_NO_FATAL_FAILURE(SavePixels(directory / (name + "Full.png"), full));
                    ASSERT_NO_FATAL_FAILURE(SavePixels(directory / (name + "Levels.png"), levels));
                    const u32 changed = ChangedPixels(full, levels);
                    std::cout << "[LiftLevels] " << name << " changed=" << changed << '\n';
                    EXPECT_LT(changed, kWidth * kHeight / 200) << "the levels are seen at " << metres << " m";
                }

                // New batches, as after another lift is built, take the levels that are there.
                const auto keepers = run.World.Levels;
                ASSERT_FALSE(keepers.empty());
                scene->DestroyEntity(*scene->TryGetEntityWithUUID(OloEngine::UUID(run.World.SharedOwners[0])));
                ASSERT_NO_FATAL_FAILURE(run.Show(instant));
                EXPECT_EQ(run.World.Levels, keepers);

                // The fitted towers' levels go with the last lift. Those of the models wait for the next one.
                scene->TryGetEntityWithUUID(OloEngine::UUID(kSiteId))->GetComponent<KestrelConstructionComponent>().Records.Reset();
                LiftVisuals::Present(*scene, run.World, kStart + instant, true);
                EXPECT_TRUE(run.World.Lines.empty());
                EXPECT_LT(run.World.Levels.size(), keepers.size());
                EXPECT_LE(run.World.Levels.size(), 4u); // the tower's and the carrier's pieces'
                for (const auto& [model, keeper] : keepers)
                    EXPECT_EQ(scene->TryGetEntityWithUUID(OloEngine::UUID(keeper)).has_value(), run.World.Levels.contains(model));
            }
        }

        // The first lifts of a type appear without a longer frame than before they had levels (#2354): these are made while
        // the game loads. Frames with and without levels, in turns; no threshold, a machine is never as quiet as the last one.
        TEST(LiftVisualBenchmark, TheFirstLiftOfATypeAppearsWithoutAHitch)
        {
            const auto backend = Env::Get("OLO_LIFT_BENCH");
            if (!backend)
                GTEST_SKIP() << "Opt in on a reserved GPU with OLO_LIFT_BENCH=gl or vulkan";
            ASSERT_TRUE(*backend == "gl" || *backend == "vulkan");
            struct RestoreConfig
            {
                AutoLODImportConfig Config = ModelImporter::GetAutoLODConfig();
                RestoreConfig() = default;
                RestoreConfig(const RestoreConfig&) = delete;
                RestoreConfig& operator=(const RestoreConfig&) = delete;
                ~RestoreConfig()
                {
                    ModelImporter::GetAutoLODConfig() = Config;
                }
            } const restore;
            const auto since = [](std::chrono::steady_clock::time_point began)
            { return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - began).count(); };

            Device gpu;
            ASSERT_NO_FATAL_FAILURE(gpu.Start(*backend == "vulkan"));
            for (const auto& lift : kTrimLifts)
            {
                SCOPED_TRACE(lift.Name);
                auto scene = Scene::Create();
                ASSERT_NO_FATAL_FAILURE(BuildLines(*scene, 600.0f, false, lift.Type, lift.Corridor));
                EnableView(*scene);
                // The first two turns only load what both arms need.
                for (const bool levels : { false, true, false, true, true, false, false, true, true, false })
                {
                    ModelImporter::GetAutoLODConfig().Enabled = levels;
                    LiftRun run{ gpu, *scene };
                    run.Length = 600.0f;
                    run.Configure(RenderingPath::Forward);
                    for (int i = 0; i < 5; ++i)
                        gpu.Frame([&]
                                  { run.Draw(); });
                    auto began = std::chrono::steady_clock::now();
                    LiftVisuals::PrepareLevels(*scene, run.World);
                    const f64 loading = since(began);
                    f64 packed = 0.0;
                    began = std::chrono::steady_clock::now();
                    gpu.Frame([&]
                              {
                        LiftVisuals::Present(*scene, run.World, kStart + 1.0, true);
                        packed = since(began);
                        run.Draw(); });
                    std::cout << "[LiftHitch] " << lift.Name << (levels ? " levels" : " before") << " loading " << loading << " ms, lifts placed " << packed
                              << " ms, whole frame " << since(began) << " ms, " << run.World.SharedOwners.Num() << " batches";
                    f64 longest = 0.0;
                    i32 waiting = 0;
                    for (i32 i = 0; i < 30; ++i)
                    {
                        waiting += run.World.Fits.empty() ? 0 : 1;
                        began = std::chrono::steady_clock::now();
                        LiftVisuals::Present(*scene, run.World, kStart + 1.0, true);
                        longest = std::max(longest, since(began));
                        gpu.Frame([&]
                                  { run.Draw(); });
                    }
                    EXPECT_TRUE(run.World.Fits.empty());
                    std::cout << ", longest step in the 30 frames after " << longest << " ms, towers waited " << waiting << " frames\n";
                    for (const u64 owner : AllOwners(run.World))
                    {
                        if (auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(owner)))
                            scene->DestroyEntity(*entity);
                    }
                    for (const auto& [model, keeper] : run.World.Levels)
                        scene->DestroyEntity(*scene->TryGetEntityWithUUID(OloEngine::UUID(keeper)));
                }
            }
        }

        // One gust crosses a lift that stands in trees while it snows (#2094):
        // eight pictures over one gust, for a person to look at, with the wind,
        // the chairs' lean and the cable's sway printed beside each. A mocked clock steps it, so
        // both backends show the same instants. The last lines time the
        // turbulence volume at the grid it had before and the one it has now.
        TEST(LiftVisualBenchmark, AGustBendsTreesSnowAndChairsTogether)
        {
            const auto backend = Env::Get("OLO_LIFT_BENCH");
            if (!backend)
                GTEST_SKIP() << "Opt in on a reserved GPU with OLO_LIFT_BENCH=gl or vulkan";
            ASSERT_TRUE(*backend == "gl" || *backend == "vulkan");
            const auto directory = EvidenceDirectory(Env::Get("OLO_LIFT_OUTPUT"), false);
            std::filesystem::create_directories(directory);

            Device gpu;
            ASSERT_NO_FATAL_FAILURE(gpu.Start(*backend == "vulkan"));
            auto scene = Scene::Create();
            ASSERT_NO_FATAL_FAILURE(BuildLines(*scene, 200.0f, false, kSingleChair, kSingleChairCorridor));
            const glm::vec3 focus{ kLeft + 90.0f, 7.0f, kFront };
            // A run cut round the front lift: the camera stands on it with no tree before the
            // chairs, and the forest begins behind the lift.
            const ForestCorridor slope{ { focus.x - 70.0f, kFront + 8.0f }, { focus.x + 70.0f, kFront + 8.0f }, 60.0f };
            {
                // KestrelStart.olo's spruce, on flat ground.
                auto& foliage = scene->TryGetEntityWithUUID(OloEngine::UUID(kTerrainId))->AddComponent<FoliageComponent>();
                foliage.m_Enabled = true;
                FoliageLayer spruce;
                spruce.Name = "SpruceStand";
                spruce.MeshPath = "Assets/Models/Conifers/Spruce/SpruceStand.gltf";
                spruce.NormalMapPath = "Assets/Models/Conifers/Spruce/SpruceAtlasNormal.png";
                spruce.ThicknessMapPath = "Assets/Models/Conifers/Spruce/SpruceAtlasThickness.png";
                spruce.AlphaCutoff = 0.5f;
                spruce.BaseColor = { 0.64f, 0.84f, 0.70f };
                spruce.Roughness = 1.0f;
                spruce.Density = 0.0095f;
                spruce.SplatmapChannel = -1;
                spruce.MinHeight = 20.0f;
                spruce.MaxHeight = 27.0f;
                spruce.LodSolidFade = true;
                spruce.ViewDistance = 1400.0f;
                spruce.FadeStartDistance = 900.0f;
                spruce.UseAuthoredMesh = true;
                spruce.MeshViewDistance = 120.0f;
                spruce.MeshFadeStartDistance = 85.0f;
                spruce.WindStrength = 2.1f;
                spruce.WindStiffness = 0.85f;
                foliage.m_Layers.Add(spruce);
                foliage.m_NeedsRebuild = true;
            }
            EnableView(*scene);

            WindSettings wind;
            wind.Enabled = true;
            wind.Direction = glm::normalize(glm::vec3(0.5f, 0.0f, 0.87f));
            wind.Speed = 3.0f;
            wind.GustStrength = 2.3f;
            wind.GustFrequency = WindField::FrequencyForFrontSpeed(wind.Speed * (1.0f + wind.GustStrength));
            PrecipitationSettings snow = PrecipitationSettings::GetDefaultsForType(PrecipitationType::Snow);
            snow.Intensity = 0.8f;
            const auto publish = [&]
            {
                // The scene's copy alone, as a script or the weather sets it.
                scene->GetWindSettings() = wind;
                scene->GetPrecipitationSettings() = snow;
                Renderer3D::GetPrecipitationSettings() = snow;
            };
            publish();

            struct RestoreClock
            {
                ~RestoreClock()
                {
                    Time::ClearMockTime();
                }
            } restoreClock;
            constexpr f64 kFrame = 1.0 / 30.0;
            f64 elapsed = 0.0;
            const auto step = [&](LiftRun& run)
            {
                elapsed += kFrame;
                Time::SetMockTime(static_cast<f32>(elapsed));
                run.Show(elapsed);
            };

            LiftRun run{ gpu, *scene };
            run.Length = 200.0f;
            run.Configure(RenderingPath::Deferred);
            // From below the chairs, so that they hang against the sky.
            run.Camera.Focus(focus, 25.0f, 0.45f, -0.12f);
            // The lifts were built with the game's clock standing, which holds the weather too.
            scene->SetWeatherPaused(false);
            // The first frame makes the terrain, which holds the cut; the forest grows round it.
            ASSERT_NO_FATAL_FAILURE(step(run));
            {
                auto terrain = scene->TryGetEntityWithUUID(OloEngine::UUID(kTerrainId));
                auto& ground = terrain->GetComponent<TerrainComponent>().m_TerrainData;
                ASSERT_TRUE(ground);
                ASSERT_TRUE(ground->SetForestClearings({ &slope, 1 }));
                terrain->GetComponent<FoliageComponent>().m_NeedsRebuild = true;
            }
            // Trees generated, snow in the air, the start swing over.
            for (u32 i = 0; i < 300; ++i)
                ASSERT_NO_FATAL_FAILURE(step(run));
            const auto& foliage = scene->TryGetEntityWithUUID(OloEngine::UUID(kTerrainId))->GetComponent<FoliageComponent>();
            ASSERT_TRUE(foliage.m_Renderer);
            ASSERT_GT(foliage.m_Renderer->GetTotalInstanceCount(), 100u);
            const glm::vec3 eye = run.Camera.GetPosition();
            ASSERT_TRUE(slope.Contains({ eye.x, eye.z }));
            for (const auto& tree : foliage.m_Renderer->GetInstanceRegistry().GetRecords())
                ASSERT_FALSE(slope.Contains({ tree.m_Position.x, tree.m_Position.z })) << "a tree can stand before the lift";

            constexpr u32 kPictures = 8;
            const auto framesBetween = static_cast<u32>(std::lround(1.0 / (wind.GustFrequency * kPictures * kFrame)));
            std::vector<u8> calmest, strongest;
            f32 least = std::numeric_limits<f32>::max();
            f32 most = 0.0f;
            f32 calmestSway = 0.0f;
            f32 strongestSway = 0.0f;
            for (u32 picture = 0; picture < kPictures; ++picture)
            {
                for (u32 i = 0; i < framesBetween; ++i)
                    ASSERT_NO_FATAL_FAILURE(step(run));
                // Show places the lift before the frame's wind is published.
                // The same instant once more gives it the wind of the picture.
                ASSERT_NO_FATAL_FAILURE(run.Show(elapsed));
                std::vector<u8> pixels;
                ASSERT_NO_FATAL_FAILURE(ReadPixels(pixels));
                const f32 speed = glm::length(scene->GetWindField().VelocityAt(focus));
                f32 lean = 0.0f;
                f32 nearest = std::numeric_limits<f32>::max();
                f32 sway = 0.0f;
                for (const auto& [id, line] : run.World.Lines)
                {
                    f32 lineSway = 0.0f;
                    bool holdsNearest = false;
                    for (i32 i = 0; i < line.Grips.Num(); ++i)
                    {
                        const auto& grip = line.Grips[i];
                        lineSway = std::max(lineSway, glm::distance(glm::vec3(grip[3]), glm::vec3(line.Rope.Grip(line.Arcs[i])[3])));
                        const f32 distance = glm::distance(glm::vec3(grip[3]), focus);
                        if (distance >= nearest)
                            continue;
                        nearest = distance;
                        holdsNearest = true;
                        lean = glm::degrees(std::atan2(grip[0].y, grip[1].y));
                    }
                    if (holdsNearest)
                        sway = lineSway;
                }
                std::cout << "[Gust] " << *backend << " picture " << picture << " wind " << speed << " m/s, nearest chair leans " << lean << " degrees, its cable hangs "
                          << sway << " m aside\n";
                ASSERT_NO_FATAL_FAILURE(SavePixels(directory / ("Gust_" + *backend + "_" + std::to_string(picture) + ".png"), pixels));
                if (speed < least)
                {
                    least = speed;
                    calmest = pixels;
                    calmestSway = sway;
                }
                if (speed > most)
                {
                    most = speed;
                    strongest = std::move(pixels);
                    strongestSway = sway;
                }
            }
            EXPECT_LT(least, 1.0f) << "the pictures miss the lull";
            EXPECT_GT(most, 8.0f) << "the pictures miss the gust";
            EXPECT_GT(ChangedPixels(calmest, strongest), 2000u);
            EXPECT_GT(strongestSway, calmestSway + 0.05f) << "the cable stands still in the gust";

            for (const u32 resolution : { 128u, 64u })
            {
                wind.GridResolution = resolution;
                publish();
                std::vector<f64> samples;
                for (u32 i = 0; i < 60; ++i)
                {
                    ASSERT_NO_FATAL_FAILURE(step(run));
                    const auto timings = GPUPassTimerPool::GetInstance().GetLastFrameTimings();
                    for (const auto& pass : timings.Passes)
                    {
                        // The first frames still report the grid before.
                        if (i >= 10 && pass.Name == "WindTurbulence" && pass.IsValid())
                            samples.push_back(pass.Sample.ValueOr(0.0));
                    }
                }
                ASSERT_FALSE(samples.empty()) << "snow fell without the wind's volume";
                std::ranges::nth_element(samples, samples.begin() + static_cast<std::ptrdiff_t>(samples.size() / 2));
                std::cout << "[Gust] " << *backend << " turbulence volume " << resolution << "^3 median " << samples[samples.size() / 2]
                          << " ms of " << samples.size() << " frames\n";
            }
        }

        TEST(LiftVisualBenchmark, RopeTowTestRunAndStations)
        {
            const auto backend = Env::Get("OLO_LIFT_BENCH");
            if (!backend)
                GTEST_SKIP() << "Opt in on a reserved GPU with OLO_LIFT_BENCH=gl or vulkan";
            ASSERT_TRUE(*backend == "gl" || *backend == "vulkan");
            const auto directory = EvidenceDirectory(Env::Get("OLO_LIFT_OUTPUT"), false);
            std::filesystem::create_directories(directory);

            Device gpu;
            ASSERT_NO_FATAL_FAILURE(gpu.Start(*backend == "vulkan"));
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            // Remove authored C#-driven HUD canvases (C# scripts do not run in this C++ test)
            // so the scene and runtime-owned station labels (SortOrder < 0) render unobstructed.
            {
                TArray<Entity> hudRoots;
                auto canvases = scene->GetAllEntitiesWith<UICanvasComponent>();
                for (const auto e : canvases)
                    hudRoots.Add(Entity{ e, scene.Raw() });
                for (Entity e : hudRoots)
                {
                    if (scene->TryGetEntityWithUUID(e.GetUUID()))
                        scene->DestroyEntity(e);
                }
            }
            scene->PinGameContent();
            scene->PrepareNewGameWorld(BareJanuary());
            auto& clock = Clock::Ensure(*scene);
            clock.Pacing.Speed = 0;
            clock.DriveTimeOfDay = false;
            clock.StepBudgetMicroseconds = 0;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, FirstDescent::kMorning, 0));

            const auto towCmd = FirstDescent::Tow(*scene);
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, towCmd));
            const u64 recordId = C::Find(*scene)->Records.Last().Id;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kTest, C::ObjectCommand{ recordId }));

            scene->SetGridVisible(false);
            scene->SetWorldAxisHelperVisible(false);
            scene->SetLightGizmosVisible(false);
            scene->SetIs3DModeEnabled(true);
            scene->OnViewportResize(kWidth, kHeight);
            Renderer3D::OnWindowResize(kWidth, kHeight);
            scene->SetRenderingEnabled(true);

            // Always return top-down RGBA8 pixels matching screen coordinates (y=0 at top)
            // on both OpenGL and Vulkan so ROI and exclusion rectangles work identically.
            auto readPixels = [&]() -> std::vector<u8>
            {
                const auto target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
                EXPECT_TRUE(target);
                constexpr u32 row = kWidth * 4;
                std::vector<u8> pixels(row * kHeight);
                if (!target)
                    return pixels;
                EXPECT_TRUE(RenderCommand::ReadTextureImage(target->GetColorAttachmentHandle(0), 0, RHI::Format::RGBA8UNorm, pixels.size(), pixels.data()));
                if (RHI::RenderTargetRowsAreBottomUp())
                {
                    for (u32 y = 0; y < kHeight / 2; ++y)
                        std::swap_ranges(pixels.data() + row * y, pixels.data() + row * (y + 1), pixels.data() + row * (kHeight - 1 - y));
                }
                return pixels;
            };
            auto savePixels = [](const std::filesystem::path& file, const std::vector<u8>& pixels)
            {
                constexpr u32 row = kWidth * 4;
                ASSERT_EQ(pixels.size(), static_cast<sizet>(row) * kHeight);
                ASSERT_NE(stbi_write_png(file.string().c_str(), kWidth, kHeight, 4, pixels.data(), row), 0);
            };
            auto projectScreen = [](const EditorCamera& cam, const glm::vec3& pos, glm::vec2& outScreen) -> bool
            {
                const glm::vec4 clip = cam.GetViewProjection() * glm::vec4(pos, 1.0f);
                if (clip.w <= 0.0f)
                    return false;
                const glm::vec3 ndc = glm::vec3(clip) / clip.w;
                if (ndc.z < -1.0f || ndc.z > 1.0f)
                    return false;
                outScreen = { (ndc.x * 0.5f + 0.5f) * static_cast<f32>(kWidth),
                              (1.0f - (ndc.y * 0.5f + 0.5f)) * static_cast<f32>(kHeight) };
                return true;
            };
            auto pixelChanged = [](const std::vector<u8>& a, const std::vector<u8>& b, u32 x, u32 y) -> bool
            {
                const sizet i = (static_cast<sizet>(y) * kWidth + x) * 4u;
                return std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])) > 20 ||
                       std::abs(static_cast<int>(a[i + 1]) - static_cast<int>(b[i + 1])) > 20 ||
                       std::abs(static_cast<int>(a[i + 2]) - static_cast<int>(b[i + 2])) > 20;
            };
            auto diffOutsideRect = [&](const std::vector<u8>& a, const std::vector<u8>& b, glm::ivec2 exclMin, glm::ivec2 exclMax) -> u32
            {
                u32 count = 0;
                for (u32 y = 0; y < kHeight; ++y)
                {
                    const bool inY = static_cast<i32>(y) >= exclMin.y && static_cast<i32>(y) <= exclMax.y;
                    for (u32 x = 0; x < kWidth; ++x)
                    {
                        if (inY && static_cast<i32>(x) >= exclMin.x && static_cast<i32>(x) <= exclMax.x)
                            continue;
                        if (pixelChanged(a, b, x, y))
                            ++count;
                    }
                }
                return count;
            };
            auto diffPatch = [&](const std::vector<u8>& a, const std::vector<u8>& b, glm::vec2 center, i32 radius) -> u32
            {
                const i32 x0 = std::max(0, static_cast<i32>(std::floor(center.x)) - radius);
                const i32 x1 = std::min(static_cast<i32>(kWidth) - 1, static_cast<i32>(std::ceil(center.x)) + radius);
                const i32 y0 = std::max(0, static_cast<i32>(std::floor(center.y)) - radius);
                const i32 y1 = std::min(static_cast<i32>(kHeight) - 1, static_cast<i32>(std::ceil(center.y)) + radius);
                u32 count = 0;
                for (i32 y = y0; y <= y1; ++y)
                    for (i32 x = x0; x <= x1; ++x)
                        if (pixelChanged(a, b, static_cast<u32>(x), static_cast<u32>(y)))
                            ++count;
                return count;
            };

            LiftVisuals::World world;
            const auto presentAt = [&](f64 simTime, EditorCamera& cam)
            {
                gpu.Frame([&]()
                          {
                    LiftVisuals::Present(*scene, world, simTime, true);
                    scene->OnUpdateEditor(Timestep{ 1.0f / 60.0f }, cam); });
            };

            EditorCamera cam(45.0f, static_cast<f32>(kWidth) / kHeight, 0.2f, 5000.0f);
            cam.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));

            const f64 t0 = static_cast<f64>(FirstDescent::kMorning);
            LiftVisuals::Present(*scene, world, t0, true);
            ASSERT_TRUE(world.Lines.contains(recordId));
            const auto& line = world.Lines.at(recordId);
            const auto& bot = line.Layout.Supports[0];
            const auto botPt = line.Layout.PointAt(bot.Distance);
            const glm::vec3 botWorld(static_cast<f32>(botPt.x), static_cast<f32>(bot.Ground + bot.Height), static_cast<f32>(botPt.y));
            const glm::vec3 botHubWorld = botWorld; // the wheel lies level at the rope
            const f32 wheelRadius = line.Gauge * 0.5f;

            // Verify tow handles move along the cable strands strictly outside the bottom
            // bullwheel bounding box so rotating spokes alone cannot pass the check.
            auto checkCarrierMotion = [&](const std::string& tag, const std::vector<u8>& pxA, const std::vector<u8>& pxB,
                                          const std::vector<glm::vec3>& gripsA, const std::vector<glm::vec3>& gripsB,
                                          const EditorCamera& activeCam)
            {
                const glm::vec3 hubRebased = scene->AbsoluteToRebased(botHubWorld);
                const f32 wheelHalfExtent = wheelRadius + 0.15f;
                glm::vec2 exclMin(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
                glm::vec2 exclMax(0.0f, 0.0f);
                bool anyCornerProjected = false;
                for (f32 dx : { -wheelHalfExtent, wheelHalfExtent })
                    for (f32 dy : { -wheelHalfExtent, wheelHalfExtent })
                        for (f32 dz : { -wheelHalfExtent, wheelHalfExtent })
                        {
                            glm::vec2 pt{};
                            if (projectScreen(activeCam, hubRebased + glm::vec3(dx, dy, dz), pt))
                            {
                                exclMin = glm::min(exclMin, pt);
                                exclMax = glm::max(exclMax, pt);
                                anyCornerProjected = true;
                            }
                        }
                ASSERT_TRUE(anyCornerProjected) << tag;
                constexpr f32 kExclMargin = 16.0f;
                const glm::ivec2 exMin(std::max(0, static_cast<i32>(std::floor(exclMin.x - kExclMargin))),
                                       std::max(0, static_cast<i32>(std::floor(exclMin.y - kExclMargin))));
                const glm::ivec2 exMax(std::min(static_cast<i32>(kWidth) - 1, static_cast<i32>(std::ceil(exclMax.x + kExclMargin))),
                                       std::min(static_cast<i32>(kHeight) - 1, static_cast<i32>(std::ceil(exclMax.y + kExclMargin))));

                const u32 outsideWheelPx = diffOutsideRect(pxA, pxB, exMin, exMax);
                u32 inspectedPatches = 0;
                u32 changedPatches = 0;
                constexpr i32 kPatchRadius = 28;
                auto inspectSet = [&](const std::vector<glm::vec3>& grips)
                {
                    for (const glm::vec3& absPos : grips)
                    {
                        if (glm::distance(absPos, botHubWorld) <= wheelRadius + 1.2f)
                            continue;
                        glm::vec2 sc{};
                        if (!projectScreen(activeCam, scene->AbsoluteToRebased(absPos), sc))
                            continue;
                        if (sc.x < 40.0f || sc.x > static_cast<f32>(kWidth) - 40.0f ||
                            sc.y < 40.0f || sc.y > static_cast<f32>(kHeight) - 40.0f)
                            continue;
                        if (sc.x + kPatchRadius >= static_cast<f32>(exMin.x) && sc.x - kPatchRadius <= static_cast<f32>(exMax.x) &&
                            sc.y + kPatchRadius >= static_cast<f32>(exMin.y) && sc.y - kPatchRadius <= static_cast<f32>(exMax.y))
                            continue;
                        ++inspectedPatches;
                        if (diffPatch(pxA, pxB, sc, kPatchRadius) > 20u)
                            ++changedPatches;
                    }
                };
                inspectSet(gripsA);
                inspectSet(gripsB);
                std::cout << "[TowCarrierMotion] " << tag << " outside_wheel_px=" << outsideWheelPx
                          << " patches=" << changedPatches << "/" << inspectedPatches << '\n';
                EXPECT_GT(outsideWheelPx, 150u) << tag;
                EXPECT_GE(inspectedPatches, 2u) << tag;
                EXPECT_GE(changedPatches, 2u) << tag;
            };

            auto snapshotGrips = [&]() -> std::vector<glm::vec3>
            {
                std::vector<glm::vec3> pts;
                const auto& cur = world.Lines.at(recordId).Grips;
                pts.reserve(static_cast<sizet>(cur.Num()));
                for (const auto& g : cur)
                    pts.emplace_back(g[3]);
                return pts;
            };

            const auto configure = [&](RenderingPath path, QualityPreset preset, UpscaleMode upscale, u32 requestedSamples) -> u32
            {
                const u32 settingLimit = Renderer3D::GetMaxMSAASamples();
                const u32 framebufferLimit = std::max(1u, RenderCommand::GetMaxFramebufferSamples());
                const u32 limit = settingLimit ? std::min(settingLimit, framebufferLimit) : framebufferLimit;
                const u32 effectiveSamples = path == RenderingPath::Deferred ? std::min(requestedSamples, limit) : 1u;

                const auto tier = GetPresetSettings(preset);
                auto& settings = Renderer3D::GetRendererSettings();
                auto& post = Renderer3D::GetPostProcessSettings();
                ShadowSettings shadow = Renderer3D::GetShadowMap().GetSettings();
                ApplyTieringToSettings(tier, post, shadow);
                Renderer3D::GetShadowMap().SetSettings(shadow);
                ApplyTieringToRendererSettings(tier, settings);
                settings.Path = path;
                settings.ShowGrid = false;
                settings.Deferred.MSAASampleCount = effectiveSamples;
                post.Upscale = upscale;
                post.Technique = UpscalerTechnique::Spatial;
                post.AutoExposureEnabled = false;
                post.Exposure = 1.0f;
                post.TAAEnabled = false;
                Renderer3D::ApplyRendererSettings();
                return effectiveSamples;
            };

            // Test-run carrier motion (matching t0/t2 captures) + StartView labels across
            // Forward, Forward+, Deferred (High and Low, 1x & 4x MSAA), and Deferred
            // UltraPerformance. The stations in motion, to look at, are the film
            // scripts/film/plans/kestrel-tow-stations.json (docs/guides/play-and-film.md).
            struct MatrixCase
            {
                RenderingPath Path;
                QualityPreset Preset;
                UpscaleMode Upscale;
                u32 MSAASamples;
                const char* Suffix;
            };
            constexpr std::array<MatrixCase, 6> kCases{ {
                { RenderingPath::Forward, QualityPreset::High, UpscaleMode::Off, 1u, "Forward_Native" },
                { RenderingPath::ForwardPlus, QualityPreset::High, UpscaleMode::Off, 1u, "ForwardPlus_Native" },
                { RenderingPath::Deferred, QualityPreset::High, UpscaleMode::Off, 1u, "Deferred_Native" },
                { RenderingPath::Deferred, QualityPreset::Low, UpscaleMode::Off, 1u, "Deferred_Low" },
                { RenderingPath::Deferred, QualityPreset::High, UpscaleMode::Off, 4u, "Deferred_MSAA4x" },
                { RenderingPath::Deferred, QualityPreset::High, UpscaleMode::UltraPerformance, 1u, "Deferred_UltraPerf" },
            } };
            for (const auto& mc : kCases)
            {
                const std::string tag = *backend + "_" + mc.Suffix;
                const u32 activeSamples = configure(mc.Path, mc.Preset, mc.Upscale, mc.MSAASamples);
                ASSERT_EQ(activeSamples, mc.MSAASamples) << tag << " (hardware/settings MSAA limit below requested)";

                cam.Focus(botWorld + glm::vec3(0.0f, 0.7f, 0.0f), 6.5f, 0.55f, 0.35f);
                presentAt(t0, cam);
                presentAt(t0, cam);
                const auto& resolution = Renderer3D::GetUpscaleResolution();
                ASSERT_TRUE(resolution.Latched) << tag;
                ASSERT_EQ(resolution.SceneSampleCount, activeSamples) << tag;
                if (mc.Path == RenderingPath::Deferred)
                {
                    const auto* geomPass = static_cast<SceneRenderPass*>(Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
                    ASSERT_TRUE(geomPass && geomPass->GetGBuffer()) << tag;
                    ASSERT_EQ(geomPass->GetGBuffer()->GetSampleCount(), activeSamples) << tag;
                }
                const auto gripsA = snapshotGrips();
                const auto a = readPixels();
                ASSERT_NO_FATAL_FAILURE(savePixels(directory / ("Tow_" + tag + "_TestRun_t0.png"), a));

                presentAt(t0 + 2.0, cam);
                presentAt(t0 + 2.0, cam);
                const auto gripsB = snapshotGrips();
                const auto b = readPixels();
                ASSERT_NO_FATAL_FAILURE(savePixels(directory / ("Tow_" + tag + "_TestRun_t2.png"), b));
                ASSERT_NO_FATAL_FAILURE(checkCarrierMotion(tag, a, b, gripsA, gripsB, cam));

                // StartView: KestrelStart.olo Strategy Camera pose.
                cam.SetPose(FirstDescent::kOverlook, FirstDescent::kOverlookYaw, FirstDescent::kOverlookPitch);
                presentAt(t0 + 2.0, cam);
                presentAt(t0 + 2.0, cam);
                ASSERT_NO_FATAL_FAILURE(Capture(directory / ("Tow_" + tag + "_StartView.png")));
                EXPECT_TRUE(world.PlacedSymbols.IsEmpty()) << tag << ": a lift being tested has no symbol";
                std::cout << "[TowMatrix] " << tag << " msaa=" << activeSamples << "x\n";
            }
        }
    } // namespace
} // namespace Kestrel::Tests
