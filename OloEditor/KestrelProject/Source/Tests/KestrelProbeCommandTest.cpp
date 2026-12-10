// The authoritative-state contract (issue #1731, amendment of 2026-11-28), exercised
// natively: a command is validated by the module, queued, applied at the next
// command point and visible through the read-only view; an invalid one is refused
// with a reason and changes nothing.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Probe/KestrelProbeSystem.h"

#include "OloEngine/Project/GameModule/GameSceneState.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <limits>
#include <span>
#include <string>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    class KestrelProbeCommand : public KestrelSceneTest
    {
      protected:
        void SetUp() override
        {
            KestrelSceneTest::SetUp();
            UseOneTickPerStep(*m_Scene);
            m_Probe = m_Scene->CreateEntity("Probe");
            m_Probe.AddComponent<KestrelProbeComponent>().Rate = 1.0f;
        }

        GameCommandReceipt SetRate(u64 entity, f32 rate)
        {
            return Commands().Submit(*m_Scene, Probe::kSetRateCommand, SetProbeRateCommand{ entity, rate, 0 });
        }

        GameCommandQueue& Commands()
        {
            return m_Scene->GetGameState().Commands;
        }

        f32 ViewRateOf(u64 entity)
        {
            const GameStateViewStore& views = m_Scene->GetGameState().Views;
            const auto ids = views.GetColumn<u64>(Probe::kView, Probe::kViewEntityId);
            const auto rates = views.GetColumn<f32>(Probe::kView, Probe::kViewRate);
            for (sizet row = 0; row < ids.size() && row < rates.size(); ++row)
            {
                if (ids[row] == entity)
                    return rates[row];
            }
            ADD_FAILURE() << "entity " << entity << " is not in the probe view";
            return std::numeric_limits<f32>::quiet_NaN();
        }

        Entity m_Probe;
    };

    TEST_F(KestrelProbeCommand, AValidCommandIsQueuedThenAppliedAndVisibleThroughTheView)
    {
        const u64 id = m_Probe.GetUUID();
        const GameCommandReceipt receipt = SetRate(id, 12.5f);
        ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
        ASSERT_NE(receipt.Id, 0u);

        // Accepted is not applied: state changes at the command point, not at submit.
        EXPECT_FLOAT_EQ(m_Probe.GetComponent<KestrelProbeComponent>().Rate, 1.0f);
        EXPECT_EQ(Commands().GetOutcome(receipt.Id).Status, GameCommandStatus::Queued);
        EXPECT_EQ(Commands().GetPendingCount(), 1u);

        RunFrames(1);

        EXPECT_EQ(Commands().GetOutcome(receipt.Id).Status, GameCommandStatus::Applied);
        EXPECT_EQ(Commands().GetPendingCount(), 0u);
        EXPECT_FLOAT_EQ(m_Probe.GetComponent<KestrelProbeComponent>().Rate, 12.5f);
        // The command point is the start of the step, at simulated second 0, so the
        // step's one tick ran at the new rate and was published.
        EXPECT_FLOAT_EQ(ViewRateOf(id), 12.5f);
        EXPECT_FLOAT_EQ(m_Probe.GetComponent<KestrelProbeComponent>().Accumulated, 12.5f * 60.0f);
        EXPECT_EQ(m_Probe.GetComponent<KestrelProbeComponent>().RateSince, 0u);
    }

    TEST_F(KestrelProbeCommand, AnInvalidCommandIsRefusedWithAReasonAndChangesNothing)
    {
        const u64 id = m_Probe.GetUUID();

        const GameCommandReceipt tooHigh = SetRate(id, 5000.0f);
        EXPECT_FALSE(tooHigh.Accepted);
        EXPECT_EQ(tooHigh.Id, 0u);
        EXPECT_NE(tooHigh.Reason.find("between 0 and 1000"), std::string::npos) << tooHigh.Reason;

        const GameCommandReceipt negative = SetRate(id, -1.0f);
        EXPECT_FALSE(negative.Accepted);
        EXPECT_NE(negative.Reason.find("between 0 and 1000"), std::string::npos) << negative.Reason;

        const GameCommandReceipt notANumber = SetRate(id, std::numeric_limits<f32>::quiet_NaN());
        EXPECT_FALSE(notANumber.Accepted);
        EXPECT_FALSE(notANumber.Reason.empty());

        const GameCommandReceipt noSuchEntity = SetRate(0xDEADBEEFull, 3.0f);
        EXPECT_FALSE(noSuchEntity.Accepted);
        EXPECT_NE(noSuchEntity.Reason.find("no entity"), std::string::npos) << noSuchEntity.Reason;

        Entity plain = m_Scene->CreateEntity("No probe here");
        const GameCommandReceipt noProbe = SetRate(plain.GetUUID(), 3.0f);
        EXPECT_FALSE(noProbe.Accepted);
        EXPECT_NE(noProbe.Reason.find("KestrelProbeComponent"), std::string::npos) << noProbe.Reason;

        EXPECT_EQ(Commands().GetPendingCount(), 0u) << "a refused command must not be queued";
        EXPECT_EQ(Commands().GetRefusedCount(), 5u);

        RunFrames(2);
        EXPECT_FLOAT_EQ(m_Probe.GetComponent<KestrelProbeComponent>().Rate, 1.0f);
        EXPECT_FLOAT_EQ(ViewRateOf(id), 1.0f);
    }

    // The two refusals that protect the boundary itself rather than a game rule.
    TEST_F(KestrelProbeCommand, AnUnknownCommandOrAMismatchedPayloadIsRefused)
    {
        const SetProbeRateCommand payload{ m_Probe.GetUUID(), 2.0f, 0 };

        const GameCommandReceipt unknown = Commands().Submit(*m_Scene, "Kestrel.NoSuchCommand", payload);
        EXPECT_FALSE(unknown.Accepted);
        EXPECT_NE(unknown.Reason.find("Kestrel.NoSuchCommand"), std::string::npos) << unknown.Reason;

        // What a drifted managed mirror struct would send: the right command, the wrong size.
        const std::span<const std::byte> truncated = std::as_bytes(std::span<const SetProbeRateCommand, 1>(&payload, 1)).first(12);
        const GameCommandReceipt mismatched = Commands().SubmitBytes(*m_Scene, Probe::kSetRateCommand, truncated);
        EXPECT_FALSE(mismatched.Accepted);
        EXPECT_NE(mismatched.Reason.find("12 bytes"), std::string::npos) << mismatched.Reason;
        EXPECT_NE(mismatched.Reason.find("16"), std::string::npos) << mismatched.Reason;

        RunFrames(1);
        EXPECT_FLOAT_EQ(m_Probe.GetComponent<KestrelProbeComponent>().Rate, 1.0f);
    }

    // Validation runs again at the command point: what was true at submit may not be
    // when the command comes to be applied. The caller was told "accepted", so the
    // late refusal must be findable, with its reason, not silently dropped.
    TEST_F(KestrelProbeCommand, ACommandThatNoLongerHoldsAtTheCommandPointIsRefusedThere)
    {
        const u64 id = m_Probe.GetUUID();
        const GameCommandReceipt receipt = SetRate(id, 9.0f);
        ASSERT_TRUE(receipt.Accepted) << receipt.Reason;

        m_Probe.RemoveComponent<KestrelProbeComponent>();
        RunFrames(1);

        const GameCommandOutcome outcome = Commands().GetOutcome(receipt.Id);
        EXPECT_EQ(outcome.Status, GameCommandStatus::Refused);
        EXPECT_NE(outcome.Reason.find("KestrelProbeComponent"), std::string::npos) << outcome.Reason;
        EXPECT_EQ(Commands().GetAppliedCount(), 0u);
    }

    // A rate change takes effect at its command point's simulated second: what was
    // accrued before stays, at the old rate.
    TEST_F(KestrelProbeCommand, ARateChangeKeepsWhatAccruedBeforeItsInstant)
    {
        const u64 id = m_Probe.GetUUID();
        RunFrames(10);
        ASSERT_EQ(Clock::Now(*m_Scene), 600u);
        ASSERT_TRUE(SetRate(id, 4.0f).Accepted);
        RunFrames(5);
        const auto& probe = m_Probe.GetComponent<KestrelProbeComponent>();
        EXPECT_EQ(probe.RateSince, 600u);
        EXPECT_FLOAT_EQ(probe.AccumulatedAtRateSince, 600.0f);
        EXPECT_FLOAT_EQ(probe.Accumulated, 600.0f + 4.0f * 300.0f);
        EXPECT_EQ(probe.Ticks, 15u);
    }

    // A probe added mid-world starts at the instant of its first step, not at 0.
    TEST_F(KestrelProbeCommand, AProbeAddedMidWorldAccruesFromItsFirstStep)
    {
        RunFrames(10);
        ASSERT_EQ(Clock::Now(*m_Scene), 600u);
        Entity late = m_Scene->CreateEntity("Late Probe");
        late.AddComponent<KestrelProbeComponent>().Rate = 2.0f;
        RunFrames(3);
        const auto& probe = late.GetComponent<KestrelProbeComponent>();
        EXPECT_EQ(probe.RateSince, 600u);
        EXPECT_EQ(probe.Ticks, 3u);
        EXPECT_FLOAT_EQ(probe.Accumulated, 2.0f * 180.0f);
    }

    TEST_F(KestrelProbeCommand, CommandsApplyInSubmissionOrder)
    {
        const u64 id = m_Probe.GetUUID();
        ASSERT_TRUE(SetRate(id, 10.0f).Accepted);
        ASSERT_TRUE(SetRate(id, 20.0f).Accepted);
        ASSERT_TRUE(SetRate(id, 30.0f).Accepted);
        RunFrames(1);
        EXPECT_FLOAT_EQ(m_Probe.GetComponent<KestrelProbeComponent>().Rate, 30.0f);
        EXPECT_EQ(Commands().GetAppliedCount(), 3u);
    }

    // A pause stops the simulation, not the player: a command issued while paused
    // (the one that unpauses, a build order placed during a pause) still applies.
    TEST_F(KestrelProbeCommand, ACommandAppliesWhileTheSimulationIsPaused)
    {
        const u64 id = m_Probe.GetUUID();
        RunFrames(1);
        m_Scene->SetPaused(true);

        const GameCommandReceipt receipt = SetRate(id, 77.0f);
        ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
        RunFrames(1);

        EXPECT_EQ(Commands().GetOutcome(receipt.Id).Status, GameCommandStatus::Applied);
        const auto& probe = m_Probe.GetComponent<KestrelProbeComponent>();
        EXPECT_FLOAT_EQ(probe.Rate, 77.0f);
        EXPECT_EQ(probe.Ticks, 1u) << "the paused frame applied the command without simulating a step";
    }
} // namespace Kestrel::Tests
