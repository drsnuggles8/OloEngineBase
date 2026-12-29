// OLO_TEST_LAYER: integration

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"
#include "TestTempDir.h"
#include "VisualEvidenceGuards.h"

#include "OloEngine/Animation/AnimationGraphAsset.h"
#include "OloEngine/Animation/AnimationGraphComponent.h"
#include "OloEngine/Animation/AnimationGraphSerializer.h"
#include "OloEngine/Animation/AnimationGraphSystem.h"
#include "OloEngine/Animation/AnimationSystem.h"
#include "OloEngine/Animation/Retargeting/SkeletonRetargetMap.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetManager/RuntimeAssetManager.h"
#include "OloEngine/Asset/AssetPackBuilder.h"
#include "OloEngine/Build/GameBuildPipeline.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/AnimatedModel.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "TestPaths.h"

#include <gtest/gtest.h>
#include <glm/gtc/quaternion.hpp>
#include <stb_image/stb_image_write.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <unordered_map>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;
        const fs::path kEditor = OLO_TEST_EDITOR_ROOT;
        const fs::path kProject = kEditor / "KestrelProject";
        const fs::path kSkier = "Assets/Models/Skier";
        const fs::path kPreview = "Assets/Scenes/SkierPreview.olo";
        constexpr u64 kLodenPreview = 174800000000010;
        constexpr u64 kExhibit = 174800000000020;
        constexpr u32 kWidth = 768;
        constexpr u32 kHeight = 432;

        struct ProjectLifetime
        {
            const Ref<Project> Previous = Project::GetActive();
            const Ref<AssetManagerBase> Assets = Project::GetAssetManager();

            ~ProjectLifetime()
            {
                Project::RestoreActive(Previous, Assets);
            }
        };

        struct WorkingDirectory
        {
            const fs::path Previous = fs::current_path();
            ~WorkingDirectory()
            {
                std::error_code error;
                fs::current_path(Previous, error);
            }
        };

        struct Cell
        {
            RenderingPath Path;
            const char* Name;
        };
        constexpr std::array kPaths{ Cell{ RenderingPath::Forward, "Forward" },
                                     Cell{ RenderingPath::ForwardPlus, "ForwardPlus" },
                                     Cell{ RenderingPath::Deferred, "Deferred" } };

        sizet BoneIndex(const Skeleton& rig, std::string_view name)
        {
            return static_cast<sizet>(std::ranges::find(rig.m_BoneNames, name) - rig.m_BoneNames.begin());
        }

        ProjectConfig SkierProjectConfig()
        {
            ProjectConfig config;
            config.Name = "KESTREL skier evidence";
            config.AssetDirectory = "Assets";
            config.StartScene = "Scenes/SkierPreview.olo";
            return config;
        }

        void CopySkierProject(const fs::path& destination)
        {
            fs::create_directories((destination / kPreview).parent_path());
            fs::copy_file(kProject / kPreview, destination / kPreview);
            fs::create_directories(destination / kSkier);
            for (const auto& entry : fs::directory_iterator(kProject / kSkier))
            {
                const auto extension = entry.path().extension();
                if (extension == ".gltf" || extension == ".bin" || extension == ".png" ||
                    extension == ".oloimport" || extension == ".oloanimgraph" || extension == ".olomesh" ||
                    entry.path().filename() == "PreviewSamples.json")
                    fs::copy_file(entry.path(), destination / kSkier / entry.path().filename());
            }
            AssetRegistry sourceRegistry;
            ASSERT_TRUE(sourceRegistry.Deserialize(kProject / "AssetRegistry.oar"));
            AssetRegistry selectedRegistry;
            for (const auto& asset : sourceRegistry.GetAllAssets())
            {
                if (asset.FilePath == kPreview || (asset.FilePath.parent_path() == kSkier && fs::exists(destination / asset.FilePath)))
                    ASSERT_TRUE(selectedRegistry.AddAsset(asset));
            }
            ASSERT_TRUE(selectedRegistry.Serialize(destination / "AssetRegistry.oar"));
        }
    } // namespace

    class SkierPreviewEvidence : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override {}

        void Capture(std::string cell, const glm::vec3& focus, f32 distance, std::vector<u8>& pixels, bool temporalRequest = false)
        {
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 160.0f);
            camera.SetViewportSize(kWidth, kHeight);
            camera.Focus(focus, distance, 2.45f, 0.29f);
            RunEditorFrames(camera, 3, 0.0f);

            if (temporalRequest)
            {
                const auto& resolution = Renderer3D::GetUpscaleResolution();
                ASSERT_TRUE(resolution.Latched);
                ASSERT_EQ(resolution.Mode, UpscaleMode::Quality);
                ASSERT_EQ(resolution.Technique, UpscalerTechnique::Temporal);
                if (resolution.Result.Resolved == TemporalUpscalePolicy::ResolvedUpscaler::Temporal)
                    cell += "_FSR2Quality";
                else
                {
                    std::cout << "[ SKIER ] " << cell << " temporal upscaling fell back (reason "
                              << static_cast<int>(resolution.Result.Fallback) << ")\n";
                    cell += "_TemporalFallback";
                }
            }

            u32 width = 0;
            u32 height = 0;
            ASSERT_TRUE(ReadbackComposite(pixels, width, height));
            ASSERT_EQ(width, kWidth);
            ASSERT_EQ(height, kHeight);

            VisualEvidence::FlipRgbaRowsInPlace(pixels, width, height);
            const fs::path directory = kEditor / "assets/tests/visual";
            fs::create_directories(directory);
            const auto path = directory / (TestRenderBackend::EvidenceName("SkierPreview") + "_" + cell + ".png");
            ASSERT_TRUE(stbi_write_png(path.string().c_str(), width, height, 4, pixels.data(), static_cast<i32>(width * 4)));
        }

        glm::vec3 SetPreviewTime(f32 seconds)
        {
            Scene& scene = GetScene();
            for (auto handle : scene.GetAllEntitiesWith<AnimationStateComponent, SkeletonComponent>())
            {
                Entity entity{ handle, &scene };
                auto& state = entity.GetComponent<AnimationStateComponent>();
                auto& skeleton = entity.GetComponent<SkeletonComponent>().m_Skeleton;
                if (!skeleton)
                {
                    ADD_FAILURE() << "Missing rig on preview entity " << entity.GetName();
                    continue;
                }
                if (state.m_RootMotion && state.m_CurrentClip)
                {
                    // Snap the fixture to the same entity position root motion
                    // would reach after playing to this pose.
                    const auto* root = state.m_CurrentClip->FindBoneAnimation("Root");
                    if (root && !root->PositionKeys.empty())
                    {
                        auto& transform = entity.GetComponent<TransformComponent>();
                        const auto origin = m_PreviewOrigins.try_emplace(static_cast<u64>(entity.GetUUID()), transform.Translation).first;
                        transform.Translation = origin->second + AnimatedModel::SampleBonePosition(root->PositionKeys, seconds);
                    }
                }
                state.m_CurrentTime = seconds;
                Animation::AnimationSystem::Update(state, *skeleton, 0.0f);
            }
            const auto loden = scene.GetEntityByUUID(UUID(kLodenPreview));
            const auto& skeleton = *loden.GetComponent<SkeletonComponent>().m_Skeleton;
            const auto root = std::ranges::find(skeleton.m_BoneNames, "Root");
            EXPECT_NE(root, skeleton.m_BoneNames.end());
            if (root == skeleton.m_BoneNames.end())
                return {};
            const auto index = static_cast<sizet>(root - skeleton.m_BoneNames.begin());
            return loden.GetComponent<TransformComponent>().Translation + glm::vec3(skeleton.m_GlobalTransforms[index][3]);
        }

        std::unordered_map<u64, glm::vec3> m_PreviewOrigins;
    };

    TEST_F(SkierPreviewEvidence, ImportsMatchingRigAndCompleteMotionSetAtEveryLod)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto project = TempDir("skier-import");
        ASSERT_NO_FATAL_FAILURE(CopySkierProject(project));
        ProjectLifetime activeProject;
        ASSERT_TRUE(Project::NewInMemory(project, SkierProjectConfig()));
        // The clips the graph and the lifts use, first in the list. More follow (#1748):
        // every body and level has all of them, in one order.
        constexpr std::array names{ "Straight", "Snowplough", "SnowploughLeft", "SnowploughRight",
                                    "ParallelLeft", "ParallelRight", "CarveLeft", "CarveRight",
                                    "Fall", "GetUp", "Queue", "Chair", "TBar", "Walk",
                                    "Shuffle", "Wait", "BoardBar", "BoardChair", "Attendant" };
        constexpr std::array durations{ 1.6f, 1.6f, 1.6f, 1.6f, 1.6f, 1.6f, 1.6f, 1.6f,
                                        .9f, 4.2f, 3.2f, 2.4f, 2.0f, 1.34f,
                                        1.8f, 6.0f, 2.0f, 2.0f, 16.0f };
        std::vector<std::pair<std::string, f32>> everyClip;
        Ref<Skeleton> referenceRig;
        RunInFrame([&]
                   {
            for (const char* variant : { "Loden", "Garnet", "Slate" })
            {
                i32 finerIndices = std::numeric_limits<i32>::max();
                for (i32 tier = 0; tier < 3; ++tier)
                {
                    SCOPED_TRACE(std::string(variant) + std::to_string(tier));
                    const auto path = project / kSkier / (std::string(variant) + "LOD" + std::to_string(tier) + ".gltf");
                    const auto model = Ref<AnimatedModel>::Create(path.string());
                    const auto mesh = model->GetEntityMeshSource();
                    ASSERT_TRUE(mesh);
                    ASSERT_TRUE(mesh->HasBoneInfluences());
                    ASSERT_TRUE(model->GetSkeleton());
                    const auto& rig = *model->GetSkeleton();
                    ASSERT_EQ(rig.m_BoneNames.size(), 22u);
                    if (!referenceRig)
                        referenceRig = model->GetSkeleton();
                    EXPECT_EQ(rig.m_BoneNames, referenceRig->m_BoneNames);
                    EXPECT_EQ(rig.m_ParentIndices, referenceRig->m_ParentIndices);
                    EXPECT_EQ(Animation::SkeletonRetargetMap::BuildByName(*referenceRig, rig).GetMappedBoneCount(), 22u);
                    EXPECT_EQ(Animation::SkeletonRetargetMap::BuildByHumanoidRole(*referenceRig, rig).GetMappedBoneCount(), 17u);
                    for (sizet bone = 0; bone < rig.m_BoneNames.size(); ++bone)
                    {
                        const glm::mat4 rest = rig.m_GlobalTransforms[bone] * rig.m_InverseBindPoses[bone];
                        for (glm::length_t col = 0; col < 4; ++col)
                            for (glm::length_t row = 0; row < 4; ++row)
                            {
                                EXPECT_NEAR(rest[col][row], col == row ? 1.0f : 0.0f, 1e-4f);
                                EXPECT_NEAR(rig.m_InverseBindPoses[bone][col][row],
                                            referenceRig->m_InverseBindPoses[bone][col][row], 1e-4f);
                            }
                    }
                    EXPECT_LT(mesh->GetIndices().Num(), finerIndices);
                    finerIndices = mesh->GetIndices().Num();
                    ASSERT_GE(model->GetAnimations().size(), names.size());
                    if (everyClip.empty())
                    {
                        for (const auto& clip : model->GetAnimations())
                            everyClip.emplace_back(clip->Name, clip->Duration);
                    }
                    ASSERT_EQ(model->GetAnimations().size(), everyClip.size());
                    for (sizet index = 0; index < everyClip.size(); ++index)
                    {
                        EXPECT_EQ(model->GetAnimations()[index]->Name, everyClip[index].first);
                        EXPECT_NEAR(model->GetAnimations()[index]->Duration, everyClip[index].second, .002f);
                    }
                    for (sizet index = 0; index < names.size(); ++index)
                    {
                        const auto& clip = model->GetAnimations()[index];
                        EXPECT_EQ(clip->Name, names[index]);
                        EXPECT_NEAR(clip->Duration, durations[index], .002f);
                    }
                    for (const auto& influence : mesh->GetBoneInfluences())
                    {
                        f32 sum = 0;
                        for (f32 weight : influence.m_Weights)
                            sum += weight;
                        EXPECT_NEAR(sum, 1.0f, 1e-4f);
                    }
                }
            } });
    }

    TEST_F(SkierPreviewEvidence, RealGraphBanksTowardTheScriptedPathAndKeepsBindingsAttached)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto project = TempDir("skier-graph");
        ASSERT_NO_FATAL_FAILURE(CopySkierProject(project));
        ProjectLifetime activeProject;
        ASSERT_TRUE(Project::NewInMemory(project, SkierProjectConfig()));
        RunInFrame([&]
                   {
            const auto directory = project / kSkier;
            const auto model = Ref<AnimatedModel>::Create((directory / "LodenLOD0.gltf").string());
            ASSERT_TRUE(model->GetSkeleton());
            auto rig = model->GetSkeleton()->Instantiate();
            auto graph = AnimationGraphSerializer::Deserialize((directory / "Skier.oloanimgraph").string());
            ASSERT_TRUE(graph);
            const auto clips = model->GetAnimations();
            graph->ResolveClips(std::vector<Ref<AnimationClip>>(clips.begin(), clips.end()));
            ASSERT_FALSE(graph->HasUnresolvedClips());
            graph->Start();
            AnimationGraphComponent component;
            component.RuntimeGraph = graph;
            component.Parameters = graph->Parameters;
            const sizet hips = BoneIndex(*rig, "Hips");
            const sizet left = BoneIndex(*rig, "LeftSki");
            const sizet right = BoneIndex(*rig, "RightSki");
            ASSERT_LT(hips, rig->m_BoneNames.size());
            ASSERT_LT(left, rig->m_BoneNames.size());
            ASSERT_LT(right, rig->m_BoneNames.size());
            EXPECT_EQ(rig->m_ParentIndices[left], static_cast<i32>(BoneIndex(*rig, "LeftFoot")));
            EXPECT_EQ(rig->m_ParentIndices[right], static_cast<i32>(BoneIndex(*rig, "RightFoot")));

            const auto fixture = YAML::LoadFile((directory / "PreviewSamples.json").string());
            const auto markers = fixture["markers"];
            ASSERT_EQ(markers.size(), 8u);
            std::vector<std::pair<f32, f32>> steeringKeys;
            for (const auto& key : fixture["steeringKeys"])
            {
                const f32 time = key[0].as<f32>();
                const f32 steering = key[1].as<f32>();
                ASSERT_TRUE(std::isfinite(time));
                ASSERT_TRUE(std::isfinite(steering));
                ASSERT_TRUE(steeringKeys.empty() || time > steeringKeys.back().first);
                steeringKeys.emplace_back(time, steering);
            }
            ASSERT_GE(steeringKeys.size(), 2u);
            sizet keyIndex = 0;
            f32 largestStep = 0.0f;
            f32 largestBindingError = 0.0f;
            f32 largestBindingAngle = 0.0f;
            for (sizet index = 0; index < markers.size(); ++index)
            {
                const auto row = markers[index];
                const f32 time = row["time"].as<f32>();
                const f32 nextTime = index + 1 < markers.size() ? markers[index + 1]["time"].as<f32>() : 24.5f;
                const auto expected = row["state"].as<std::string>();
                ASSERT_TRUE(std::isfinite(time));
                ASSERT_TRUE(std::isfinite(nextTime));
                ASSERT_GT(nextTime - time, .55f);
                SCOPED_TRACE(expected + " at " + std::to_string(time));
                component.Parameters.SetInt("Motion", row["motion"].as<i32>());
                const auto start = static_cast<i32>(std::lround(time * 120.0f));
                const auto end = static_cast<i32>(std::lround(nextTime * 120.0f));
                glm::vec3 heldHip{};
                for (i32 tick = start; tick < end; ++tick)
                {
                    if (expected == "Parallel")
                    {
                        const f32 sampleTime = static_cast<f32>(tick) / 120.0f;
                        while (keyIndex + 2 < steeringKeys.size() && steeringKeys[keyIndex + 1].first < sampleTime)
                            ++keyIndex;
                        const auto [t0, s0] = steeringKeys[keyIndex];
                        const auto [t1, s1] = steeringKeys[keyIndex + 1];
                        component.Parameters.SetFloat("Steering", std::lerp(s0, s1, std::clamp((sampleTime - t0) / (t1 - t0), 0.0f, 1.0f)));
                    }
                    const auto previous = glm::vec3(rig->m_GlobalTransforms[hips][3]);
                    Animation::AnimationGraphSystem::Update(component, *rig, 1.0f / 120.0f);
                    const auto current = glm::vec3(rig->m_GlobalTransforms[hips][3]);
                    const f32 step = glm::length(previous - current);
                    ASSERT_TRUE(std::isfinite(step));
                    // The very first update takes the rig out of its bind pose.
                    if (tick > 0)
                        largestStep = std::max(largestStep, step);
                    // This trace uses mounted poses throughout. The separate
                    // Walk clip intentionally moves the skis into the hands.
                    for (const auto ski : { left, right })
                    {
                        const auto& attachmentTransform = rig->m_LocalTransforms[ski];
                        const glm::vec3 attachment{ attachmentTransform[3] };
                        const f32 distance = glm::length(attachment - glm::vec3(0, -.143f, 0));
                        ASSERT_TRUE(std::isfinite(distance));
                        largestBindingError = std::max(largestBindingError, distance);
                        const auto rotation = glm::normalize(glm::quat_cast(glm::mat3(attachmentTransform)));
                        const f32 angle = glm::degrees(2.0f * std::acos(std::min(std::abs(rotation.w), 1.0f)));
                        ASSERT_TRUE(std::isfinite(angle));
                        largestBindingAngle = std::max(largestBindingAngle, angle);
                    }
                    if (expected == "Fall" && tick == start + 120)
                        heldHip = current;
                    if (expected == "Fall" && tick > start + 120)
                        EXPECT_LT(glm::length(current - heldHip), .001f);
                    if (tick == start + 65)
                    {
                        EXPECT_EQ(graph->GetCurrentStateName(), expected);
                        const f32 markerSteering = row["steering"].as<f32>();
                        ASSERT_TRUE(std::isfinite(markerSteering));
                        if (std::abs(markerSteering) > .5f)
                            EXPECT_GT(rig->m_LocalTransforms[hips][3].x * markerSteering, .015f);
                    }
                }
            }
            EXPECT_LT(largestStep, .03f);
            EXPECT_LT(largestBindingError, .025f);
            EXPECT_LT(largestBindingAngle, 1.0f);
            std::cout << "[ SKIER ] Graph max hip step=" << largestStep
                      << " m, max boot attachment deviation=" << largestBindingError
                      << " m, max boot attachment angle=" << largestBindingAngle << " degrees\n"; });
    }

    TEST_F(SkierPreviewEvidence, CapturesLoosePreviewInEveryRenderingPath)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto project = TempDir("skier-loose");
        ASSERT_NO_FATAL_FAILURE(CopySkierProject(project));
        ProjectLifetime activeProject;
        ASSERT_TRUE(Project::NewInMemory(project, SkierProjectConfig()));
        auto manager = Ref<EditorAssetManager>::Create();
        manager->Initialize(false);
        Project::SetAssetManager(manager);
        RunInFrame([&]
                   {
            ASSERT_TRUE(SceneSerializer(GetSceneRef()).Deserialize(project / kPreview));
            auto source = GetSceneRef();
            auto playback = Scene::Copy(source);
            playback->SetRenderingEnabled(false);
            playback->SetRunning(true);
            const auto skier = playback->GetEntityByUUID(UUID(kLodenPreview));
            ASSERT_TRUE(skier && skier.HasComponent<AnimationStateComponent>());
            const auto& animation = skier.GetComponent<AnimationStateComponent>();
            ASSERT_TRUE(animation.m_RootMotion && animation.m_CurrentClip);
            const auto* root = animation.m_CurrentClip->FindBoneAnimation("Root");
            ASSERT_TRUE(root && !root->PositionKeys.empty());
            const auto& transform = skier.GetComponent<TransformComponent>();
            const auto origin = transform.Translation;
            for (u32 tick = 0; tick < 606; ++tick)
                playback->OnUpdateRuntime(Timestep(1.0f / 60.0f));
            const auto displacement = transform.Translation - origin;
            EXPECT_GT(displacement.z, 7.0f);
            const auto expected = AnimatedModel::SampleBonePosition(root->PositionKeys, animation.m_CurrentTime) - root->PositionKeys.front().Position;
            EXPECT_LT(glm::length(displacement - expected), .02f); });
        ASSERT_FALSE(HasFatalFailure());
        Scene& scene = GetScene();
        auto loden = scene.GetEntityByUUID(UUID(kLodenPreview));
        ASSERT_TRUE(loden);
        ASSERT_TRUE(loden.HasComponent<SkeletonComponent>());
        ASSERT_TRUE(loden.GetComponent<SkeletonComponent>().m_Skeleton);
        scene.SetGridVisible(false);
        scene.SetWorldAxisHelperVisible(false);
        scene.SetLightGizmosVisible(false);
        scene.SetCameraFrustumsVisible(false);
        EnableRendering(kWidth, kHeight);
        auto& post = Renderer3D::GetPostProcessSettings();
        auto& renderer = Renderer3D::GetRendererSettings();
        post.TAAEnabled = false;
        renderer.ForwardPlusAutoSwitch = false;
        auto exhibit = scene.GetEntityByUUID(UUID(kExhibit));
        ASSERT_TRUE(exhibit && exhibit.HasComponent<AnimationStateComponent>() && exhibit.HasComponent<LODGroupComponent>());
        auto& exhibitAnimation = exhibit.GetComponent<AnimationStateComponent>();
        const auto walk = std::ranges::find_if(exhibitAnimation.m_AvailableClips,
                                               [](const auto& clip)
                                               { return clip && clip->Name == "Walk"; });
        ASSERT_NE(walk, exhibitAnimation.m_AvailableClips.end());
        exhibitAnimation.m_CurrentClip = *walk;
        const auto exhibitFocus = exhibit.GetComponent<TransformComponent>().Translation + glm::vec3(0, .85f, 0);

        for (const auto& cell : kPaths)
        {
            SCOPED_TRACE(cell.Name);
            renderer.Path = cell.Path;
            renderer.Deferred.MSAASampleCount = 1;
            Renderer3D::ApplyRendererSettings();
            std::vector<u8> subject;
            const auto root = SetPreviewTime(6.0f);
            const auto chairFocus = root + glm::vec3(0, .9f, 0);
            ASSERT_NO_FATAL_FAILURE(Capture(std::string(cell.Name) + "_ChairClose", chairFocus, 4.7f, subject));
            std::vector<u8> repeat;
            ASSERT_NO_FATAL_FAILURE(Capture(std::string(cell.Name) + "_ChairRepeat", chairFocus, 4.7f, repeat));
            const f64 noise = VisualEvidence::Rgba8Rmse(subject, repeat);
            auto& mesh = loden.GetComponent<MeshComponent>().m_MeshSource;
            const auto keep = mesh;
            mesh.Reset();
            std::vector<u8> control;
            ASSERT_NO_FATAL_FAILURE(Capture(std::string(cell.Name) + "_ChairControl", chairFocus, 4.7f, control));
            mesh = keep;
            ASSERT_EQ(subject.size(), control.size());
            sizet changed = 0;
            for (sizet i = 0; i < subject.size(); i += 4)
            {
                if (std::abs(static_cast<int>(subject[i]) - control[i]) > 12 ||
                    std::abs(static_cast<int>(subject[i + 1]) - control[i + 1]) > 12 ||
                    std::abs(static_cast<int>(subject[i + 2]) - control[i + 2]) > 12)
                    ++changed;
            }
            EXPECT_GT(changed, 200u);
            std::cout << "[ SKIER ] " << cell.Name << " chair silhouette pixels >12: " << changed << '\n';

            constexpr std::array times{ 1.0f, 10.1f, 13.0f, 18.1f, 21.2f, 24.5f };
            constexpr std::array names{ "QueueClose", "TurnRightClose", "TurnLeftClose", "CrashClose", "GetUpClose", "RecoveredClose" };
            const auto lodenGreen = [](u32 r, u32 g, u32 b)
            { return g > 30 && 100 * g > 110 * r && 100 * g > 110 * b; };
            std::vector<std::vector<u8>> turns;
            for (sizet i = 0; i < times.size(); ++i)
            {
                const auto position = SetPreviewTime(times[i]);
                ASSERT_NO_FATAL_FAILURE(Capture(std::string(cell.Name) + "_" + names[i], position + glm::vec3(0, 0.8f, 0), 5.2f, subject));
                VisualEvidence::ExpectFrameHasSubject(subject, names[i], lodenGreen, .0003);
                if (i == 1 || i == 2)
                    turns.push_back(subject);
            }
            VisualEvidence::ExpectCapturesAreDistinct(turns, { names[1], names[2] }, noise);
            const auto position = SetPreviewTime(13.0f);
            ASSERT_NO_FATAL_FAILURE(Capture(std::string(cell.Name) + "_DescentStrategy", position + glm::vec3(-2, 0, 0), 24.0f, subject));
            const auto lift = SetPreviewTime(6.0f);
            ASSERT_NO_FATAL_FAILURE(Capture(std::string(cell.Name) + "_TBarClose", lift + glm::vec3(-4.4f, 0, 0), 4.7f, subject));
            SetPreviewTime(.38f);
            constexpr std::array distances{ 4.7f, 18.0f, 45.0f };
            const auto& lod = exhibit.GetComponent<LODGroupComponent>();
            for (i32 tier = 0; tier < static_cast<i32>(distances.size()); ++tier)
            {
                ASSERT_NO_FATAL_FAILURE(Capture(std::string(cell.Name) + "_WalkLOD" + std::to_string(tier),
                                                exhibitFocus, distances[static_cast<sizet>(tier)], subject));
                EXPECT_EQ(lod.m_ActiveAnimatedLOD, tier);
            }

            const auto downhill = SetPreviewTime(10.1f) + glm::vec3(0, .8f, 0);
            post.Upscale = UpscaleMode::Quality;
            post.Technique = UpscalerTechnique::Spatial;
            Renderer3D::ApplyRendererSettings();
            ASSERT_NO_FATAL_FAILURE(Capture(std::string(cell.Name) + "_FSR1Quality", downhill, 5.2f, subject));
            EXPECT_EQ(Renderer3D::GetUpscaleResolution().Result.Resolved, TemporalUpscalePolicy::ResolvedUpscaler::Spatial);
            if (!TestRenderBackend::IsVulkanProcess() && TemporalUpscalerUsable())
            {
                post.Technique = UpscalerTechnique::Temporal;
                Renderer3D::ApplyRendererSettings();
                ASSERT_NO_FATAL_FAILURE(Capture(cell.Name, downhill, 5.2f, subject, true));
            }
            post.Technique = UpscalerTechnique::Spatial;
            post.Upscale = UpscaleMode::Off;
            if (cell.Path == RenderingPath::Deferred && Renderer3D::GetMaxMSAASamples() >= 4u)
            {
                renderer.Deferred.MSAASampleCount = 4;
                Renderer3D::ApplyRendererSettings();
                ASSERT_NO_FATAL_FAILURE(Capture("Deferred_MSAA4", downhill, 5.2f, subject));
            }
        }
    }

    TEST_F(SkierPreviewEvidence, RoundTripsSceneAndCookedSkierKit)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto temporary = TempDir("skier-pack");
        const auto authoring = temporary / "authoring";
        const auto runtime = temporary / "runtime";
        ASSERT_NO_FATAL_FAILURE(CopySkierProject(authoring));
        ProjectLifetime activeProject;
        const ProjectConfig config = SkierProjectConfig();
        ASSERT_TRUE(Project::NewInMemory(authoring, config));
        auto editorAssets = Ref<EditorAssetManager>::Create();
        editorAssets->Initialize(false);
        Project::SetAssetManager(editorAssets);
        std::vector<AssetHandle> meshes;
        AssetHandle graphHandle = 0;
        AssetHandle sceneHandle = 0;
        AssetHandle twill = 0;
        const fs::path packPath = runtime / "Assets/AssetPack.olopack";
        fs::create_directories(packPath.parent_path());
        constexpr std::array lanes{
            std::pair{ kLodenPreview, "ChairPreview" },
            std::pair{ u64{ 174800000000011 }, "TBarPreview" },
            std::pair{ u64{ 174800000000012 }, "CarvePreview" },
        };
        const auto expectPreviewClips = [&lanes](const Scene& scene, const fs::path& projectRoot)
        {
            for (const auto& [id, clipName] : lanes)
            {
                SCOPED_TRACE(clipName);
                const auto skier = scene.GetEntityByUUID(UUID(id));
                ASSERT_TRUE(skier && skier.HasComponent<AnimationStateComponent>());
                const auto& animation = skier.GetComponent<AnimationStateComponent>();
                ASSERT_TRUE(animation.m_CurrentClip);
                EXPECT_EQ(animation.m_CurrentClip->Name, clipName);
                EXPECT_NEAR(animation.m_CurrentClip->Duration, 25.0f, .002f);
                EXPECT_EQ(fs::path(animation.m_SourceFilePath), projectRoot / kSkier / (std::string(clipName) + ".gltf"));
                EXPECT_TRUE(animation.m_RootMotion);
                EXPECT_FALSE(animation.m_Loop);
            }
        };
        RunInFrame([&]
                   {
            for (const char* variant : { "Loden", "Garnet", "Slate" })
            {
                for (i32 tier = 0; tier < 3; ++tier)
                {
                    const auto path = kSkier / (std::string(variant) + "LOD" + std::to_string(tier) + ".gltf");
                    const auto handle = editorAssets->ImportAsset(authoring / path);
                    ASSERT_NE(handle, AssetHandle(0)) << path;
                    meshes.push_back(handle);
                }
            }
            graphHandle = editorAssets->ImportAsset(authoring / kSkier / "Skier.oloanimgraph");
            twill = editorAssets->ImportAsset(authoring / kSkier / "SkierTwill.png");
            sceneHandle = editorAssets->ImportAsset(authoring / kPreview);
            ASSERT_NE(graphHandle, AssetHandle(0));
            ASSERT_NE(twill, AssetHandle(0));
            ASSERT_NE(sceneHandle, AssetHandle(0));

            auto scene = Scene::Create();
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(authoring / kPreview));
            auto reloaded = Scene::Create();
            ASSERT_TRUE(SceneSerializer(reloaded).DeserializeFromYAML(SceneSerializer(scene).SerializeToYAML()));
            ASSERT_NO_FATAL_FAILURE(expectPreviewClips(*reloaded, authoring));

            AssetPackBuilder::BuildSettings settings;
            settings.m_OutputPath = packPath;
            settings.m_IncludeScriptModule = false;
            settings.m_IncludeLocalizationFiles = false;
            std::atomic<f32> progress{ 0.0f };
            ASSERT_TRUE(editorAssets->SerializeAssetRegistry());
            AssetRegistry registry;
            ASSERT_TRUE(registry.Deserialize(Project::GetAssetRegistryPath()));
            const auto result = AssetPackBuilder::BuildFromRegistry(registry, settings, progress);
            ASSERT_TRUE(result.m_Success) << result.m_ErrorMessage;
            EXPECT_EQ(result.m_FailedAssetCount, 0u);
            EXPECT_EQ(result.m_SceneCount, 1u);
            std::cout << "[ SKIER ] Pack assets=" << result.m_AssetCount << " scenes=" << result.m_SceneCount << '\n'; });
        ASSERT_FALSE(HasFatalFailure());
        const WorkingDirectory workingDirectory;
        fs::current_path(kEditor);
        std::string error;
        ASSERT_TRUE(GameBuildPipeline::StageRuntimeContent(runtime, error)) << error;
        for (const auto& lane : lanes)
            EXPECT_TRUE(fs::is_regular_file(runtime / kSkier / (std::string(lane.second) + "Motion.bin"))) << lane.second;

        Project::Unload();
        editorAssets.Reset();
        fs::rename(authoring, temporary / "authoring-offline");
        fs::current_path(runtime);
        ASSERT_TRUE(Project::NewInMemory(runtime, config));
        auto runtimeAssets = Ref<RuntimeAssetManager>::Create(false);
        Project::SetAssetManager(runtimeAssets);
        RunInFrame([&]
                   {
            auto scene = Scene::Create();
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(runtime / "Scenes/Scenes/SkierPreview.olo"));
            expectPreviewClips(*scene, runtime); });
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_TRUE(runtimeAssets->LoadAssetPack(packPath));
        const auto texturePath = runtime / kSkier / "SkierTwill.png";
        fs::rename(texturePath, temporary / texturePath.filename());
        RunInFrame([&]
                   {
            for (const auto handle : meshes)
            {
                const auto mesh = runtimeAssets->GetAsset(handle).As<MeshSource>();
                ASSERT_TRUE(mesh);
                EXPECT_TRUE(mesh->HasBoneInfluences());
                ASSERT_TRUE(mesh->GetSkeleton());
                EXPECT_EQ(mesh->GetSkeleton()->m_BoneNames.size(), 22u);
                EXPECT_GE(mesh->GetImportedMaterials().size(), 10u);
                const auto materials = mesh->GetImportedMaterials();
                const auto shell = std::ranges::find_if(materials, [](const auto& material)
                                                       { return material && material->GetName() == "Shell"; });
                ASSERT_NE(shell, materials.end());
                const auto albedo = (*shell)->GetAlbedoMap();
                ASSERT_TRUE(albedo);
                EXPECT_EQ(albedo->GetHandle(), twill);
            }
            const auto texture = runtimeAssets->GetAsset(twill).As<Texture2D>();
            ASSERT_TRUE(texture);
            EXPECT_EQ(texture->GetWidth(), 128u);
            EXPECT_EQ(texture->GetHeight(), 128u);
            EXPECT_EQ(texture->GetSpecification().Format, ImageFormat::BC7);
            EXPECT_TRUE(texture->GetSpecification().SRGB);
            EXPECT_EQ(texture->GetMipLevelCount(), 8u);
            const auto graph = runtimeAssets->GetAsset(graphHandle).As<AnimationGraphAsset>();
            ASSERT_TRUE(graph && graph->GetGraph()); });
        fs::rename(temporary / texturePath.filename(), texturePath);
        ASSERT_FALSE(HasFatalFailure());
        RunInFrame([&]
                   {
            const auto scene = runtimeAssets->GetAsset(sceneHandle).As<Scene>();
            ASSERT_TRUE(scene);
            expectPreviewClips(*scene, runtime); });
    }
} // namespace OloEngine::Tests
