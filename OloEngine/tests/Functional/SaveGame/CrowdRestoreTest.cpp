// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

#include "Functional/FunctionalTest.h"
#include "Rendering/ScopedRendererApi.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

namespace OloEngine::Functional
{
    class CrowdRestore : public FunctionalTest
    {
      protected:
        void BuildScene() override
        {
            (void)GetScene().CreateEntity("Empty world");
        }
    };

    TEST_F(CrowdRestore, OnlyACommittedVulkanRestoreReplacesTheExtractionOwner)
    {
        auto& scene = GetScene();
        RunFrames(1);
        const auto save = SaveGameSerializer::CaptureSceneState(scene);
        ASSERT_FALSE(save.empty());
        for (auto api : { RendererAPI::API::OpenGL, RendererAPI::API::Vulkan })
        {
            const Tests::ScopedRendererApi backend(api);
            const u64 before = scene.GetGPUSceneOwnerToken();
            auto crowd = scene.CreateEntity("Crowd");
            const UUID id = crowd.GetUUID();
            crowd.AddComponent<CrowdAnimationComponent>();
            crowd.AddComponent<InstancedMeshComponent>().Instances.SetNum(20'000);
            RunFrames(1);
            EXPECT_FALSE(SaveGameSerializer::RestoreSceneState(scene, {}));
            EXPECT_TRUE(scene.TryGetEntityWithUUID(id));
            EXPECT_EQ(scene.GetGPUSceneOwnerToken(), before);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(scene, save));
            RunFrames(1);
            EXPECT_FALSE(scene.TryGetEntityWithUUID(id));
            EXPECT_EQ(scene.GetGPUSceneOwnerToken() != before, api == RendererAPI::API::Vulkan);
        }
    }

    TEST_F(CrowdRestore, ShadowCascadeMaskSurvivesSaveLoadRoundTrip)
    {
        auto& scene = GetScene();
        auto crowd = scene.CreateEntity("MaskedCrowd");
        const UUID id = crowd.GetUUID();
        auto& settings = crowd.AddComponent<CrowdAnimationComponent>();
        settings.m_ShadowCascadeMask = 0x3u;
        RunFrames(1);

        const auto save = SaveGameSerializer::CaptureSceneState(scene);
        ASSERT_FALSE(save.empty());

        settings.m_ShadowCascadeMask = 0xFu;
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(scene, save));
        RunFrames(1);

        auto restored = scene.TryGetEntityWithUUID(id);
        ASSERT_TRUE(restored && restored->HasComponent<CrowdAnimationComponent>());
        EXPECT_EQ(restored->GetComponent<CrowdAnimationComponent>().m_ShadowCascadeMask, 0x3u);
    }
} // namespace OloEngine::Functional
