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
#include "OloEngine/Renderer/Texture2DArray.h"
#include "OloEngine/Renderer/Water/WaterDisturbanceField.h"
#include "OloEngine/Renderer/Water/WaterDisturbanceSystem.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace OloEngine::Tests
{
    class WaterDisturbanceRebaseTest : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(64, 64);
            GetScene().CreateEntity("Camera").AddComponent<CameraComponent>().Primary = true;
        }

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

        // One field update. The default dt of 0 leaves the wake's decay at 1.
        void UpdateField(glm::vec2 followXZ, const WaterFoam::WaterFoamSettings& foam = {}, f32 dt = 0.0f)
        {
            WaterDisturbanceSettings settings;
            settings.m_Enabled = true;
            RunInFrame([&]()
                       { WaterDisturbanceSystem::Update(settings, foam, followXZ, Timestep(dt)); });
        }

        static constexpr u32 kSeaTexels = 8;

        // One tile of an ocean that is pushed back and forth along X. Where
        // `folds` is set, half of the tile also lays down foam.
        static Ref<Texture2DArray> MakeSea(bool folds)
        {
            Texture2DArraySpecification spec;
            spec.Width = kSeaTexels;
            spec.Height = kSeaTexels;
            spec.Layers = 1;
            spec.Format = Texture2DArrayFormat::RGBA32F;
            spec.RepeatWrap = true;
            std::array<glm::vec4, kSeaTexels * kSeaTexels> texels{};
            for (u32 i = 0; i < texels.size(); ++i)
            {
                const u32 x = i % kSeaTexels;
                texels[i] = glm::vec4(x % 2 == 0 ? 2.0f : -2.0f, 0.0f, 0.0f, folds && x < kSeaTexels / 2 ? 1.0f : 0.0f);
            }
            Ref<Texture2DArray> sea = Texture2DArray::Create(spec);
            sea->SetLayerData(0, texels.data(), kSeaTexels, kSeaTexels);
            return sea;
        }

        static WaterFoam::WaterFoamSettings FoamFrom(const Ref<Texture2DArray>& sea)
        {
            WaterFoam::WaterFoamSettings foam;
            foam.m_Enabled = true;
            foam.m_HalfLifeSeconds = 1.0e6f;
            foam.m_FFTDisplacement = sea->GetRHIHandle();
            foam.m_FFTParams = glm::vec4(1.0f, 1.0f / 80.0f, 0.0f, 0.0f); // one 80 m cascade
            return foam;
        }

        using FieldRow = std::array<u64, static_cast<sizet>(WaterDisturbance::kResolution)>;

        static void ReadRow(FieldRow& row)
        {
            ASSERT_TRUE(RenderCommand::ReadTextureSubImage(WaterDisturbanceSystem::GetFieldTextureHandle(), 0, 0, 0, 0,
                                                           WaterDisturbance::kResolution, 1, 1, RHI::Format::RGBA16Float, sizeof(row), row.data()));
        }

        static f32 LargestFoamChange(const FieldRow& a, const FieldRow& b)
        {
            f32 change = 0.0f;
            for (sizet i = 0; i < a.size(); ++i)
                change = std::max(change, std::abs(glm::unpackHalf4x16(a[i]).y - glm::unpackHalf4x16(b[i]).y));
            return change;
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
            RunFrames(1); // the scene drawn last owns the field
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

    TEST_F(WaterDisturbanceRebaseTest, RebasingAnotherSceneLeavesTheFieldAlone)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ASSERT_TRUE(WaterDisturbanceSystem::IsInitialized());
        RunFrames(1);
        WaterDisturbanceSystem::Reset();
        const glm::vec2 stamped{ 10.0f, 20.0f };
        ASSERT_NO_FATAL_FAILURE(Splash(stamped));
        UpdateField({ 0.0f, 0.0f });

        // One that never ran, and one that ticks but draws nothing.
        Scene::Create()->RebaseOrigin({ -64.0f, 0.0f, 0.0f });
        Ref<Scene> headless = Scene::Create();
        headless->SetRenderingEnabled(false);
        headless->OnUpdateRuntime(1.0f / 60.0f);
        headless->RebaseOrigin({ -64.0f, 0.0f, 0.0f });
        UpdateField({ 0.0f, 0.0f });
        f32 wake = 0.0f;
        ASSERT_NO_FATAL_FAILURE(ReadWake(stamped, wake));
        EXPECT_GT(wake, 0.5f);
    }

    // The first ticks can queue splats before anything has been drawn.
    TEST_F(WaterDisturbanceRebaseTest, SplatsQueuedByATickMoveWithASceneThatWasNeverDrawn)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ASSERT_TRUE(WaterDisturbanceSystem::IsInitialized());
        WaterDisturbanceSystem::Reset();
        Ref<Scene> undrawn = Scene::Create();
        undrawn->SetRenderingEnabled(false);
        undrawn->OnUpdateRuntime(1.0f / 60.0f);
        const glm::vec2 queued{ 10.0f, 20.0f };
        const glm::vec2 shift{ -64.0f, 0.0f };
        ASSERT_NO_FATAL_FAILURE(Splash(queued));
        undrawn->RebaseOrigin({ shift.x, 0.0f, shift.y });
        UpdateField(shift);
        f32 wake = 0.0f;
        ASSERT_NO_FATAL_FAILURE(ReadWake(queued + shift, wake));
        EXPECT_GT(wake, 0.5f);
    }

    // The field also stores last frame's ocean displacement, to get the speed
    // of the water. After a rebase the ocean is sampled somewhere else, so the
    // difference is not a speed and must not drag the foam.
    TEST_F(WaterDisturbanceRebaseTest, FoamStaysPutInTheFrameAfterARebase)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ASSERT_TRUE(WaterDisturbanceSystem::IsInitialized());
        RunFrames(1);
        WaterDisturbanceSystem::Reset();
        const Ref<Texture2DArray> folding = MakeSea(true);
        const Ref<Texture2DArray> calm = MakeSea(false);
        constexpr f32 kDt = 0.1f;

        UpdateField({ 0.0f, 0.0f }, FoamFrom(folding), kDt);
        UpdateField({ 0.0f, 0.0f }, FoamFrom(calm), kDt);
        FieldRow before{};
        ASSERT_NO_FATAL_FAILURE(ReadRow(before));
        ASSERT_GT(LargestFoamChange(before, FieldRow{}), 0.5f) << "the sea laid no foam";

        // Whole field extents, so each texel keeps its place, but 12.8 tiles.
        const glm::vec2 shift{ -1024.0f, 0.0f };
        GetScene().RebaseOrigin({ shift.x, 0.0f, shift.y });
        UpdateField(shift, FoamFrom(calm), kDt);
        FieldRow after{};
        ASSERT_NO_FATAL_FAILURE(ReadRow(after));
        EXPECT_LT(LargestFoamChange(before, after), 2.0e-3f) << "the rebase dragged the foam";
    }

    TEST_F(WaterDisturbanceRebaseTest, AVerticalRebaseDoesNotStopTheFoam)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ASSERT_TRUE(WaterDisturbanceSystem::IsInitialized());
        RunFrames(1);
        WaterDisturbanceSystem::Reset();
        const Ref<Texture2DArray> folding = MakeSea(true);
        const Ref<Texture2DArray> calm = MakeSea(false);
        WaterFoam::WaterFoamSettings drifting = FoamFrom(calm);
        drifting.m_DriftMetresPerSecond = { 5.0f, 0.0f };
        constexpr f32 kDt = 0.1f; // one 0.5 m texel per update

        UpdateField({ 0.0f, 0.0f }, FoamFrom(folding), kDt);
        UpdateField({ 0.0f, 0.0f }, drifting, kDt);
        FieldRow before{};
        ASSERT_NO_FATAL_FAILURE(ReadRow(before));
        GetScene().RebaseOrigin({ 0.0f, 128.0f, 0.0f });
        UpdateField({ 0.0f, 0.0f }, drifting, kDt);
        FieldRow after{};
        ASSERT_NO_FATAL_FAILURE(ReadRow(after));
        EXPECT_GT(LargestFoamChange(before, after), 0.05f) << "the foam stood still";
    }
} // namespace OloEngine::Tests
