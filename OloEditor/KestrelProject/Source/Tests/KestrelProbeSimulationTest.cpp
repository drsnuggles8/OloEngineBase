// The probe's systems on the real gameplay schedule, driven by the real
// Scene::OnUpdateRuntime with no window and no renderer, and the state view they
// publish, at the population the slice is sized for.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Probe/KestrelProbeSystem.h"

#include "OloEngine/Project/GameModule/GameSceneState.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    class KestrelProbeSimulation : public KestrelSceneTest
    {
      protected:
        void SetUp() override
        {
            KestrelSceneTest::SetUp();
            UseOneTickPerStep(*m_Scene);
        }
    };

    // A probe follows simulated time, not engine steps (D-4): at simulated second
    // Now it holds Rate * Now and one tick per clock tick.
    TEST_F(KestrelProbeSimulation, TheSystemBringsEveryProbeToTheClocksSimulatedSecond)
    {
        Entity slow = m_Scene->CreateEntity("Slow");
        slow.AddComponent<KestrelProbeComponent>().Rate = 2.0f;
        Entity fast = m_Scene->CreateEntity("Fast");
        fast.AddComponent<KestrelProbeComponent>().Rate = 60.0f;

        RunFrames(120);

        const auto& slowProbe = slow.GetComponent<KestrelProbeComponent>();
        const auto& fastProbe = fast.GetComponent<KestrelProbeComponent>();
        // 120 steps of one 60-second tick each.
        ASSERT_EQ(Clock::Now(*m_Scene), 7200u);
        EXPECT_EQ(slowProbe.Ticks, 120u);
        EXPECT_EQ(fastProbe.Ticks, 120u);
        EXPECT_FLOAT_EQ(slowProbe.Accumulated, 2.0f * 7200.0f);
        EXPECT_FLOAT_EQ(fastProbe.Accumulated, 60.0f * 7200.0f);
    }

    TEST_F(KestrelProbeSimulation, APausedSceneDoesNotAdvanceTheProbe)
    {
        Entity probe = m_Scene->CreateEntity("Probe");
        probe.AddComponent<KestrelProbeComponent>();
        RunFrames(10);
        m_Scene->SetPaused(true);
        RunFrames(10);
        EXPECT_EQ(probe.GetComponent<KestrelProbeComponent>().Ticks, 10u);
    }

    TEST_F(KestrelProbeSimulation, TheViewPublishesOneRowPerProbeOrderedByEntityId)
    {
        std::vector<u64> ids;
        for (u32 i = 0; i < 8; ++i)
        {
            Entity probe = m_Scene->CreateEntity("Probe " + std::to_string(i));
            probe.AddComponent<KestrelProbeComponent>().Rate = static_cast<f32>(i);
            ids.push_back(static_cast<u64>(probe.GetUUID()));
        }
        std::ranges::sort(ids);

        const GameStateViewStore& views = m_Scene->GetGameState().Views;
        EXPECT_EQ(views.GetVersion(Probe::kView), 0u) << "nothing is published before the first step";
        RunFrames(3);
        EXPECT_EQ(views.GetVersion(Probe::kView), 3u) << "one publish per simulation step";

        const auto entityIds = views.GetColumn<u64>(Probe::kView, Probe::kViewEntityId);
        const auto ticks = views.GetColumn<u32>(Probe::kView, Probe::kViewTicks);
        const auto rates = views.GetColumn<f32>(Probe::kView, Probe::kViewRate);
        const auto accumulated = views.GetColumn<f32>(Probe::kView, Probe::kViewAccumulated);
        ASSERT_EQ(entityIds.size(), ids.size());
        ASSERT_EQ(ticks.size(), ids.size());
        ASSERT_EQ(rates.size(), ids.size());
        ASSERT_EQ(accumulated.size(), ids.size());
        for (sizet row = 0; row < ids.size(); ++row)
        {
            EXPECT_EQ(entityIds[row], ids[row]) << "row " << row;
            EXPECT_EQ(ticks[row], 3u) << "row " << row;
            const auto& probe = m_Scene->GetEntityByUUID(UUID(ids[row])).GetComponent<KestrelProbeComponent>();
            EXPECT_FLOAT_EQ(rates[row], probe.Rate) << "row " << row;
            EXPECT_FLOAT_EQ(accumulated[row], probe.Accumulated) << "row " << row;
        }

        // Asking for a column as the wrong type gives nothing, not reinterpreted bytes.
        EXPECT_TRUE(views.GetColumn<f32>(Probe::kView, Probe::kViewEntityId).empty());
        EXPECT_TRUE(views.GetColumn<f32>(Probe::kView, "NoSuchColumn").empty());
    }

    // AUD-21: the slice simulates at least 20 000 skiers, so the interface C# and UI
    // read through is shaped for that from the start. This pins the shape, not a
    // frame time: every row is one array element, a reader takes a whole column with
    // one call, and a steady-state publish reuses its storage.
    TEST_F(KestrelProbeSimulation, TheViewCarriesTwentyThousandRowsAsContiguousColumns)
    {
        constexpr u32 kPopulation = 20'000;
        for (u32 i = 0; i < kPopulation; ++i)
            m_Scene->CreateEntity("Probe").AddComponent<KestrelProbeComponent>().Rate = 1.0f;

        RunFrames(1);
        const GameStateViewStore& views = m_Scene->GetGameState().Views;
        const auto firstIds = views.GetColumn<u64>(Probe::kView, Probe::kViewEntityId);
        const auto firstTicks = views.GetColumn<u32>(Probe::kView, Probe::kViewTicks);
        ASSERT_EQ(firstIds.size(), kPopulation);
        ASSERT_EQ(firstTicks.size(), kPopulation);
        EXPECT_TRUE(std::ranges::is_sorted(firstIds));
        EXPECT_TRUE(std::ranges::all_of(firstTicks, [](u32 ticks)
                                        { return ticks == 1u; }));
        const u64* storage = firstIds.data();

        RunFrames(1);
        const auto secondIds = views.GetColumn<u64>(Probe::kView, Probe::kViewEntityId);
        const auto secondTicks = views.GetColumn<u32>(Probe::kView, Probe::kViewTicks);
        ASSERT_EQ(secondIds.size(), kPopulation);
        EXPECT_EQ(secondIds.data(), storage) << "an unchanged population must republish into the same storage";
        EXPECT_TRUE(std::ranges::all_of(secondTicks, [](u32 ticks)
                                        { return ticks == 2u; }));
    }
} // namespace Kestrel::Tests
