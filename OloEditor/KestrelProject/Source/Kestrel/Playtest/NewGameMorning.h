#pragma once

#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Scene.h"

#include <utility>

namespace Kestrel
{
    // Runs a new sandbox from its first midnight to its first morning (#2169), in one step, and with the sun
    // already where the clock says: the player never sees the night.
    class NewGameMorning
    {
      public:
        // A new game opens: its night is run with the next Frame.
        void Await()
        {
            m_Stage = Stage::Due;
        }

        void Cancel()
        {
            m_Stage = Stage::None;
        }

        [[nodiscard]] bool IsPending() const
        {
            return m_Stage != Stage::None;
        }

        // Once a frame, before the running game's update. False when the clock refuses to advance.
        [[nodiscard]] bool Frame(OloEngine::Scene& running)
        {
            if (m_Stage == Stage::None)
                return true;
            auto& commands = running.GetGameState().Commands;
            auto& clock = Clock::Ensure(running);
            // Asked for anew every frame, so a night that is cancelled leaves nothing behind.
            clock.Rate.SunAtOnce = true;
            if (m_Stage == Stage::Due)
            {
                m_Stage = Stage::Running;
                m_StepBudget = std::exchange(clock.StepBudgetMicroseconds, 0u);
                return commands.Submit(running, Clock::kAdvanceToCommand, AdvanceToCommand{ FirstDescent::kNewGameMorning, 0, 0 }).Accepted;
            }
            if (clock.State.Now >= FirstDescent::kNewGameMorning && !clock.Pacing.Advancing)
            {
                // An advance ends paused; a new game runs.
                m_Stage = Stage::None;
                clock.StepBudgetMicroseconds = m_StepBudget;
                const auto run = commands.Submit(running, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ clock.StartSpeed, Clock::kSpeedStops });
                OLO_CORE_INFO("[Playtest] The new game starts at second {} at speed {} ({})", clock.State.Now, clock.StartSpeed,
                              run.Accepted ? "running" : run.Reason);
            }
            return true;
        }

      private:
        enum class Stage : u8
        {
            None,
            Due,
            Running,
        };

        Stage m_Stage = Stage::None;
        u32 m_StepBudget = 0; // the clock's own, while the night runs
    };
} // namespace Kestrel
