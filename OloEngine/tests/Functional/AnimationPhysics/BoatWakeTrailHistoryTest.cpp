#include "OloEnginePCH.h"

// OLO_TEST_LAYER: Functional

// =============================================================================
// BoatWakeTrailHistoryTest (issue #2162)
//
// Seam under test: Scene's per-boat pose history (BoatWakeSystem) across the
// things that happen to it between ticks: other boats joining, a boat being
// destroyed, and the floating origin moving. The history itself is private, so
// each case reads what it produces: the arm samples in the hull record that
// WaterWakeSystem publishes. The boats sail parallel lanes, so an arm sample
// taken from another boat's history lands in the wrong lane.
// =============================================================================

#include "Functional/FunctionalTest.h"

#include "OloEngine/Renderer/Water/WaterDisturbanceSystem.h"
#include "OloEngine/Renderer/Water/WaterRainRippleSystem.h"
#include "OloEngine/Renderer/Water/WaterSpraySystem.h"
#include "OloEngine/Renderer/Water/WaterWake.h"
#include "OloEngine/Renderer/Water/WaterWakeSystem.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <glm/glm.hpp>

#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace OloEngine;
using namespace OloEngine::Functional;

namespace
{
    constexpr f32 kLaneSpacing = 60.0f;
    constexpr f32 kHalfLane = kLaneSpacing * 0.5f;
} // namespace

class BoatWakeTrailHistoryTest : public FunctionalTest
{
  protected:
    void BuildScene() override
    {
        Time::SetMockTime(0.0f);
        ResetWaterSystems();

        Entity water = GetScene().CreateEntity("Water");
        auto& tile = water.AddComponent<WaterComponent>();
        tile.m_Enabled = true;
        tile.m_WorldSizeX = 800.0f;
        tile.m_WorldSizeZ = 800.0f;
        tile.m_WaveAmplitude = 0.0f;

        for (u32 lane = 0; lane < m_Boats.size(); ++lane)
        {
            Entity boat = GetScene().CreateEntity("Boat" + std::to_string(lane));
            boat.GetComponent<TransformComponent>().Translation = { LaneX(lane), 0.0f, 0.0f };
            auto& body = boat.AddComponent<Rigidbody3DComponent>();
            body.m_Type = BodyType3D::Dynamic;
            body.m_Mass = 2000.0f;
            body.m_DisableGravity = true;
            body.m_InitialLinearVelocity = { 0.0f, 0.0f, 6.0f };
            boat.AddComponent<BoxCollider3DComponent>().m_HalfExtents = { 1.0f, 0.5f, 2.0f };
            boat.AddComponent<BoatComponent>().m_Enabled = false;
            m_Boats[lane] = boat;
        }
        EnablePhysics3D();
    }

    void TearDown() override
    {
        Time::ClearMockTime();
        ResetWaterSystems();
        FunctionalTest::TearDown();
    }

    // The ticks submit hulls and splats to process-wide services that
    // Scene::OnRuntimeStart resets, and the harness never calls it. The same
    // four it resets, so no case starts with another one's wake or counters.
    static void ResetWaterSystems()
    {
        WaterDisturbanceSystem::Reset();
        WaterWakeSystem::Reset();
        WaterRainRippleSystem::Reset();
        WaterSpraySystem::Reset();
    }

    static f32 LaneX(u32 lane)
    {
        return static_cast<f32>(lane) * kLaneSpacing;
    }

    struct Arms
    {
        bool Found = false;
        std::vector<glm::vec2> Points;
    };

    /// The arm samples of the hull published nearest to `centre`.
    static Arms ArmsOf(const glm::vec2& centre)
    {
        Arms arms;
        const glm::vec4* hulls = WaterWakeSystem::GetHullData();
        for (u32 hull = 0; hull < WaterWakeSystem::GetHullCount(); ++hull)
        {
            const glm::vec4* record = hulls + hull * WaterWake::kVec4PerHull;
            const glm::vec4& centreForward = record[WaterWake::kOffsetCentreForward];
            if (glm::distance(glm::vec2(centreForward.x, centreForward.y), centre) > 1.0f)
                continue;
            arms.Found = true;
            const auto samples = static_cast<u32>(record[WaterWake::kOffsetControl].x);
            for (u32 i = 0; i < samples; ++i)
            {
                const glm::vec4& starboard = record[WaterWake::kOffsetArms + 2 * i];
                const glm::vec4& port = record[WaterWake::kOffsetArms + 2 * i + 1];
                arms.Points.emplace_back(starboard.x, starboard.y);
                arms.Points.emplace_back(port.x, port.y);
            }
        }
        return arms;
    }

    void ExpectFullTrail(u32 lane, const char* when)
    {
        const glm::vec3 position = m_Boats[lane].GetComponent<TransformComponent>().Translation;
        const Arms arms = ArmsOf({ position.x, position.z });
        ASSERT_TRUE(arms.Found) << "boat " << lane << " published no hull " << when;
        EXPECT_EQ(arms.Points.size(), 2 * WaterWake::kMaxArmSamples)
            << "boat " << lane << " lost part of its history " << when;
        for (const glm::vec2& point : arms.Points)
        {
            EXPECT_LT(std::abs(point.x - position.x), kHalfLane)
                << "boat " << lane << " has an arm sample outside its lane " << when;
            EXPECT_LT(std::abs(point.y - position.z), 100.0f)
                << "boat " << lane << " has an arm sample far from its hull " << when;
        }
    }

    void Enable(u32 lane)
    {
        m_Boats[lane].GetComponent<BoatComponent>().m_Enabled = true;
    }

    std::array<Entity, WaterWake::kMaxHulls> m_Boats;
};

TEST_F(BoatWakeTrailHistoryTest, ABoatKeepsItsTrailWhileOthersJoinAndLeave)
{
    Enable(0);
    TickFor(3.0f); // longer than the oldest age an arm reads
    ASSERT_NO_FATAL_FAILURE(ExpectFullTrail(0, "after its own start"));

    for (u32 lane = 1; lane < m_Boats.size(); ++lane)
        Enable(lane);
    RunFrames(1);
    ASSERT_NO_FATAL_FAILURE(ExpectFullTrail(0, "in the tick the others joined"));

    TickFor(3.0f);
    for (u32 lane = 0; lane < m_Boats.size(); ++lane)
        ASSERT_NO_FATAL_FAILURE(ExpectFullTrail(lane, "with every boat under way"));

    GetScene().DestroyEntity(m_Boats[1]);
    RunFrames(1);
    for (const u32 lane : { 0u, 2u, 3u })
        ASSERT_NO_FATAL_FAILURE(ExpectFullTrail(lane, "after boat 1 was destroyed"));
}

TEST_F(BoatWakeTrailHistoryTest, AnOriginRebaseMovesTheTrailWithTheBoat)
{
    Enable(0);
    TickFor(3.0f);
    ASSERT_NO_FATAL_FAILURE(ExpectFullTrail(0, "before the rebase"));

    ASSERT_EQ(WaterWakeSystem::GetHullCount(), 1u);
    const glm::vec4 boundBefore = WaterWakeSystem::GetHullData()[WaterWake::kOffsetBound];
    constexpr f32 kShiftY = 128.0f;
    GetScene().RebaseOrigin({ -2048.0f, kShiftY, 1024.0f });
    // A frame without a simulation step draws the hull published before.
    ASSERT_NO_FATAL_FAILURE(ExpectFullTrail(0, "before the next tick"));
    // The shore-foam mask compares heights: hull bottom, hull top, still water.
    const glm::vec4 bound = WaterWakeSystem::GetHullData()[WaterWake::kOffsetBound];
    EXPECT_NEAR(bound.x, boundBefore.x + kShiftY, 1e-3f);
    EXPECT_NEAR(bound.y, boundBefore.y + kShiftY, 1e-3f);
    EXPECT_NEAR(bound.w, boundBefore.w + kShiftY, 1e-3f);
    RunFrames(1);
    ExpectFullTrail(0, "after the rebase");
}
