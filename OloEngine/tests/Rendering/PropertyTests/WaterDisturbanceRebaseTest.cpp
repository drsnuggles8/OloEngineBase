#include "OloEnginePCH.h"

// OLO_TEST_LAYER: L1

// =============================================================================
// WaterDisturbanceRebaseTest (issue #2162)
//
// The wake and foam field stores world positions as texel addresses, so a
// floating-origin rebase has to move it with the water. Each case stamps a
// splat, rebases the scene and reads the field texture back at world positions:
// at the new place the wake has to be there, at the old one it must not.
// =============================================================================

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"

#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Water/WaterDisturbanceField.h"
#include "OloEngine/Renderer/Water/WaterDisturbanceSystem.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>
#include <gtest/gtest.h>

namespace OloEngine::Tests
{
    class WaterDisturbanceRebaseTest : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override {}

        void TearDown() override
        {
            WaterDisturbanceSystem::Reset();
            RendererAttachedTest::TearDown();
        }

        static void Splash(glm::vec2 worldXZ)
        {
            WaterDisturbanceSplat splat;
            splat.m_From = worldXZ;
            splat.m_To = worldXZ;
            splat.m_Radius = 3.0f;
            splat.m_Strength = 1.0f;
            splat.m_Softness = 1.0f;
            ASSERT_TRUE(WaterDisturbanceSystem::SubmitSplat(splat));
        }

        // One field update that ages nothing: dt 0 leaves the decay at 1.
        void UpdateField(glm::vec2 followXZ)
        {
            WaterDisturbanceSettings settings;
            settings.m_Enabled = true;
            RunInFrame([&]()
                       { WaterDisturbanceSystem::Update(settings, WaterFoam::WaterFoamSettings{}, followXZ, Timestep(0.0f)); });
        }

        static void ReadWake(glm::vec2 worldXZ, f32& wake)
        {
            const glm::ivec2 texel = WaterDisturbance::StorageForLattice(WaterDisturbance::LatticeForWorld(worldXZ));
            u64 packed = 0;
            ASSERT_TRUE(RenderCommand::ReadTextureSubImage(WaterDisturbanceSystem::GetFieldTextureHandle(), 0, texel.x, texel.y, 0,
                                                           1, 1, 1, RHI::Format::RGBA16Float, sizeof(packed), &packed));
            wake = glm::unpackHalf4x16(packed).x;
        }

        // Stamps one splat into the field, queues a second one, rebases, and
        // expects both at their shifted positions, except the first when the
        // shift cannot keep the field.
        void RebaseAndCheck(glm::vec2 shiftXZ, bool keepsField)
        {
            const glm::vec2 stamped{ 10.0f, 20.0f };
            const glm::vec2 queued{ -30.0f, 5.0f };
            WaterDisturbanceSystem::Reset();
            ASSERT_NO_FATAL_FAILURE(Splash(stamped));
            UpdateField({ 0.0f, 0.0f });
            f32 before = 0.0f;
            ASSERT_NO_FATAL_FAILURE(ReadWake(stamped, before));
            ASSERT_GT(before, 0.5f) << "the splat never reached the field";

            ASSERT_NO_FATAL_FAILURE(Splash(queued));
            GetScene().RebaseOrigin({ shiftXZ.x, 0.0f, shiftXZ.y });
            UpdateField(shiftXZ);

            f32 moved = 0.0f;
            ASSERT_NO_FATAL_FAILURE(ReadWake(stamped + shiftXZ, moved));
            EXPECT_NEAR(moved, keepsField ? before : 0.0f, 1.0e-3f) << "at the shifted position";
            f32 movedQueued = 0.0f;
            ASSERT_NO_FATAL_FAILURE(ReadWake(queued + shiftXZ, movedQueued));
            EXPECT_GT(movedQueued, 0.5f) << "a splat queued before the rebase landed at its old position";
            if (!keepsField)
            {
                f32 leftBehind = 0.0f;
                ASSERT_NO_FATAL_FAILURE(ReadWake(stamped, leftBehind));
                EXPECT_LT(leftBehind, 1.0e-3f) << "the wake stayed at its pre-rebase coordinates";
            }
        }
    };

    TEST_F(WaterDisturbanceRebaseTest, AShiftOfWholeFieldExtentsKeepsTheWakeOnTheWater)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ASSERT_TRUE(WaterDisturbanceSystem::IsInitialized());
        RebaseAndCheck({ -1024.0f, 512.0f }, true);
    }

    TEST_F(WaterDisturbanceRebaseTest, AnyOtherShiftLeavesNoWakeAtTheOldCoordinates)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ASSERT_TRUE(WaterDisturbanceSystem::IsInitialized());
        // Smaller than the 256 m window, so most of it overlaps its old place.
        RebaseAndCheck({ -64.0f, 0.0f }, false);
    }
} // namespace OloEngine::Tests
