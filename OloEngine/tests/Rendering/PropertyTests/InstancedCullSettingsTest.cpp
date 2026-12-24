// OLO_TEST_LAYER: cullinglod
//
// InstancedMeshComponent's two culling settings reach the draw. Both were saved, scriptable
// and shown in the inspector while no renderer code read them (found in #2186), so this
// counts what the frame submits and what it culls, through the real Scene render path.
#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"

#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <glm/gtc/matrix_transform.hpp>
#include <gtest/gtest.h>

namespace OloEngine::Tests
{
    class InstancedCullSettings : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            constexpr u32 size = 128;
            EnableRendering(size, size);
            Renderer3D::GetRendererSettings().ShowGrid = false;
            Renderer3D::ApplyRendererSettings();
            // At the origin, looking along -Z.
            Entity camera = GetScene().CreateEntity("Camera");
            auto& view = camera.AddComponent<CameraComponent>();
            view.Primary = true;
            view.Camera.SetPerspective(glm::radians(60.0f), 0.05f, 500.0f);
            view.Camera.SetViewportSize(size, size);

            m_Cubes = GetScene().CreateEntity("Cubes");
            auto& cubes = m_Cubes.AddComponent<InstancedMeshComponent>();
            if (const Ref<Mesh> cube = MeshPrimitives::CreateCube())
                cubes.MeshSource = cube->GetMeshSource();
            // Near, far, and behind the camera.
            for (const f32 z : { -10.0f, -60.0f, 10.0f })
            {
                InstanceData cube;
                cube.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, z));
                cube.PrevTransform = cube.Transform;
                cubes.Instances.Add(cube);
            }
        }

        struct Counts
        {
            u32 Submitted = 0;
            u32 Culled = 0;
        };
        [[nodiscard]] Counts Frame()
        {
            RunFrames(2);
            const auto& stats = Renderer3D::GetStats();
            return { stats.TotalMeshes, stats.CulledMeshes };
        }

        Entity m_Cubes;
    };

    TEST_F(InstancedCullSettings, TheDistanceAndTheFrustumSwitchDecideWhatIsDrawn)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& cubes = m_Cubes.GetComponent<InstancedMeshComponent>();
        ASSERT_TRUE(cubes.MeshSource);
        RunFrames(8); // programs compile
        const Counts all = Frame();
        EXPECT_EQ(all.Submitted, 3u);
        EXPECT_EQ(all.Culled, 1u) << "the one behind the camera";

        cubes.FrustumCullPerInstance = false;
        const Counts uncut = Frame();
        EXPECT_EQ(uncut.Submitted, 3u);
        EXPECT_EQ(uncut.Culled, 0u) << "the switch is off: every instance is drawn";

        cubes.FrustumCullPerInstance = true;
        cubes.CullDistance = 30.0f;
        const Counts nearby = Frame();
        EXPECT_EQ(nearby.Submitted, 2u) << "the one 60 m away is not in the frame";
        EXPECT_EQ(nearby.Culled, 1u);

        cubes.CullDistance = 5.0f;
        EXPECT_EQ(Frame().Submitted, 0u);
        cubes.CullDistance = 0.0f;
        EXPECT_EQ(Frame().Submitted, 3u) << "0 is no limit";
    }
} // namespace OloEngine::Tests
