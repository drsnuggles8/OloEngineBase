// OLO_TEST_LAYER: integration
#include "OloEnginePCH.h"
#include "RendererAttachedTest.h"

#include "OloEngine/Renderer/AnimatedModel.h"
#include "OloEngine/Renderer/Crowd/CrowdRenderer.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ModelImporter.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <string>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u64 kMiB = 1024u * 1024u;
        // What docs/analysis/crowd-clip-store-1748.md promises for the resort's
        // whole wardrobe: 52 clips on 12 bodies, on a card with 6 GB.
        constexpr u32 kBodies = 12;
        constexpr u32 kClips = 52;
        constexpr u64 kCrowdLimit = 300u * kMiB;
        // The store alone: tables at their limit of 96, and poses held once. If
        // every body kept its own, the poses alone would pass this.
        constexpr u64 kStoreLimit = 160u * kMiB;
    } // namespace

    class CrowdMemoryEvidence : public RendererAttachedTest
    {
      protected:
        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            auto camera = GetScene().CreateEntity("Camera");
            auto& lens = camera.AddComponent<CameraComponent>();
            lens.Primary = true;
            lens.Camera.SetPerspective(glm::radians(55.0f), 0.1f, 400.0f);
            camera.GetComponent<TransformComponent>().Translation = { 0, 6, 30 };
            EnableRendering(384, 216);
        }

        void TearDown() override
        {
            CrowdRenderer::SetDrawPath(m_Path);
            CrowdRenderer::SetNearPoseBudget(std::nullopt);
            RendererAttachedTest::TearDown();
        }

        // `bodies` crowd owners with a skier each and `clips` guests, every guest
        // in a clip of its own. As an import does, each body brings its own copy
        // of the rig and of every clip.
        void AddBodies(u32 bodies, u32 clips)
        {
            const auto path = (std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "KestrelProject/Assets/Models/Skier/LodenLOD0.gltf").string();
            const auto model = Ref<AnimatedModel>::Create(path);
            ASSERT_TRUE(model->HasSkeleton());
            ASSERT_FALSE(model->GetAnimations().empty());
            for (u32 body = 0; body < bodies; ++body)
            {
                auto owner = GetScene().CreateEntity("Body " + std::to_string(body));
                ModelImporter::PopulateAnimatedEntity(owner, model, path);
                owner.AddComponent<CrowdAnimationComponent>();
                auto& animation = owner.GetComponent<AnimationStateComponent>();
                const auto imported = animation.m_AvailableClips;
                ASSERT_FALSE(imported.empty());
                animation.m_AvailableClips.clear();
                for (u32 i = 0; i < clips; ++i)
                {
                    const auto& source = imported[i % imported.size()];
                    auto clip = Ref<AnimationClip>::Create();
                    clip->Name = source->Name + " " + std::to_string(i);
                    clip->Duration = source->Duration;
                    clip->BoneAnimations = source->BoneAnimations;
                    // A clip past the imported ones stands a little higher.
                    for (auto& track : clip->BoneAnimations)
                        for (auto& key : track.PositionKeys)
                            key.Position.y += 0.002f * static_cast<f32>(i / imported.size());
                    clip->InitializeBoneCache();
                    animation.m_AvailableClips.push_back(clip);
                }
                animation.m_CurrentClipIndex = 0;
                animation.m_CurrentClip = animation.m_AvailableClips[0];
                auto& batch = owner.AddComponent<InstancedMeshComponent>();
                for (u32 i = 0; i < clips; ++i)
                {
                    InstanceData member;
                    member.StableID = i + 1u;
                    member.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<f32>(i) - 0.5f * static_cast<f32>(clips), 0.0f, -2.0f * static_cast<f32>(body)));
                    member.SetCrowdClipIndex(static_cast<i32>(i));
                    batch.Instances.Add(member);
                }
            }
        }

        // Graphics memory of the crowd's owner scopes once it has settled, and
        // under "peak" the most it held at the end of any frame on the way: the
        // buffers a growth replaced stay until the frames that read them are done.
        std::map<std::string, u64> Measure(const char* arm, u32 bodies, u32 clips)
        {
            std::map<std::string, u64> bytes;
            u64 peak = 0;
            for (u32 frame = 0; frame < 16u; ++frame)
            {
                RunFrames(1);
                bytes.clear();
                u64 total = 0;
                for (const auto& owner : RendererMemoryTracker::GetInstance().BuildReport().Owners)
                    if (const auto name = owner.Owner.ToStdString(); name.starts_with("Crowd "))
                    {
                        // On Vulkan the small buffers are slices of the heaps' pages.
                        const u64 held = owner.GpuLiveBytes + owner.GpuRetiringBytes + owner.GpuSuballocatedBytes;
                        bytes[name] += held;
                        total += held;
                    }
                bytes["total"] = total;
                peak = std::max(peak, total);
            }
            bytes["peak"] = peak;
            for (const auto& [name, size] : bytes)
                std::cout << "[ CROWD ] " << arm << ' ' << bodies << " bodies " << clips << " clips: " << name << ' ' << static_cast<f64>(size) / static_cast<f64>(kMiB) << " MiB\n";
            const auto counts = GetScene().ReadCrowdVisibilityCounts();
            EXPECT_EQ(counts.Members, bodies * clips);
            EXPECT_GT(counts.Visible[0] + counts.Visible[1] + counts.Visible[2], 0u);
            return bytes;
        }

      private:
        CrowdDrawPath m_Path = CrowdRenderer::GetDrawPath();
    };

    TEST_F(CrowdMemoryEvidence, TwelveBodiesAndFiftyTwoClipsStayUnderTheLimit)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CrowdRenderer::SetDrawPath(CrowdDrawPath::PoseStore);
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                           { AddBodies(kBodies, kClips); }));
        const auto bytes = Measure("store", kBodies, kClips);
        ASSERT_TRUE(bytes.contains("Crowd pose store"));
        EXPECT_LT(bytes.at("Crowd pose store"), kStoreLimit);
        EXPECT_LT(bytes.at("total"), kCrowdLimit);
        EXPECT_LT(bytes.at("peak"), kCrowdLimit) << "a scene that opens passes the limit on its way";
        // The members alone are a buffer a body, whatever the backend books it as.
        ASSERT_TRUE(bytes.contains("Crowd cull buffers"));
        EXPECT_GE(bytes.at("Crowd cull buffers"), static_cast<u64>(kBodies) * kClips * sizeof(InstanceData));
    }

    // The control, and the reason for the store: a batch per body and clip is
    // over the limit when each body has played its first clip. The near guests'
    // posed vertices are most of that, so their budget is given here: the
    // device's own share may leave them out.
    TEST_F(CrowdMemoryEvidence, ABatchPerClipPassesTheLimitWithOneClipABody)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CrowdRenderer::SetDrawPath(CrowdDrawPath::ClipBatches);
        CrowdRenderer::SetNearPoseBudget(1024u * kMiB);
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                           { AddBodies(kBodies, 1u); }));
        EXPECT_GT(Measure("batches", kBodies, 1u).at("total"), kCrowdLimit);
    }
} // namespace OloEngine::Tests
