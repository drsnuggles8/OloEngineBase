#pragma once

// Shared pieces of Kestrel-Tests, KESTREL's own GoogleTest target (issue #1731).
// It is built only with -DOLO_GAME_PROJECT=KestrelProject and is the one place
// KESTREL's code is tested; OloEngine-Tests never links the module.

#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelClock.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Core/Timestep.h"
#include "OloEngine/Project/GameModule/GameWorld.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Renderer/Water/WaterDisturbanceSystem.h"
#include "OloEngine/Renderer/Water/WaterRainRippleSystem.h"
#include "OloEngine/Renderer/Water/WaterSpraySystem.h"
#include "OloEngine/Renderer/Water/WaterWakeSystem.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <string_view>

namespace Kestrel::Tests
{
    // The project and repository directories, from the paths the test target's
    // CMake defines (cmake/GameModule.cmake). Defined in KestrelTestMain.cpp, the
    // one file that needs those definitions, so this header parses on its own.
    [[nodiscard]] std::filesystem::path ProjectDirectory();
    [[nodiscard]] std::filesystem::path RepositoryRoot();

    // A fresh, empty directory that belongs to this process and `name` only:
    // ::testing::TempDir() is shared by every test run on the machine, so two
    // worktrees running Kestrel-Tests at once would remove each other's files.
    [[nodiscard]] std::filesystem::path FreshTempDir(std::string_view name);
    // Removes every FreshTempDir of this process (KestrelTestMain, after the run).
    void RemoveProcessTempRoot();

    // The start scene on 1 January 1950 with bare ground, the winter day most tests on
    // it play: PrepareNewGameWorld(BareJanuary()) before the runtime starts. A new
    // game itself starts on 1 November after a simulated October (#2169,
    // KestrelNovemberStartTest.cpp). Fixtures/cp0-start-january.json states the same.
    inline OloEngine::GameNewWorldParams BareJanuary()
    {
        OloEngine::GameNewWorldParams params;
        params.Data = { { "clock_start_month", 1 }, { "snow_from_month", 0 } };
        return params;
    }

    // The same start with the snow of the autumn before it, for the runs to open
    // (#2169). A replay builds its world from the fixture, so the snow belongs there.
    inline nlohmann::json WithAutumnSnow(nlohmann::json fixture)
    {
        fixture.at("data").at("snow_from_month") = 10u; // the reader takes unsigned numbers only
        return fixture;
    }

    // Packed snow of this depth on the whole mountain: runs need it to open (#2169).
    inline void CoverWithSnow(OloEngine::Scene& scene, i32 millimetres = 500)
    {
        auto* field = Snow::Find(scene);
        ASSERT_NE(field, nullptr) << "the scene has no mountain yet";
        for (i32 i = 0; i < field->Grid.Size(); ++i)
        {
            auto& snow = field->Grid[i].Snow;
            snow = {};
            snow.OldDensity = Snow::kPackedDensity;
            snow.Old = millimetres * Snow::kPackedDensity;
            snow.Temperature = -50;
        }
        ++field->Revision;
    }

    // A lift-kind record's corridor half width wide enough for every shipped lift
    // type's (CorridorHalfWidthMetres, at most 3.5 m; #1741).
    inline constexpr f32 kLiftCorridor = 3.5f;

    // The advance the HUD test plays (#1995): from 00:00 on 1 January 1950 the
    // player chooses "In a week" and ticks only "Lifts close". The HUD sends this
    // Kestrel.AdvanceTo; the fixture replays its bytes in OloServer. Both stop when
    // the lifts close at 16:30 on the first day, at every speed (D-14).
    inline constexpr u64 kHudAdvanceTarget = 7 * 86'400 + (8 * 60 + 30) * 60;
    inline constexpr u32 kHudAdvanceStopMask = ClockEventBit(ClockEventClass::LiftsClose);
    inline constexpr u64 kHudAdvanceStop = (16 * 60 + 30) * 60;

    // One clock tick (60 simulated seconds) per engine step of 1/60 s: speed 1 runs
    // at 3 600 simulated seconds per real second. For tests that count what a step
    // does to state that follows simulated time, such as the probe (D-4).
    inline void UseOneTickPerStep(OloEngine::Scene& scene)
    {
        Clock::Ensure(scene).Speed1Rate = 3600;
    }

    // Puts `project` (and its asset manager) back when another project is active.
    // True when it had to: the caller had left that project open.
    inline bool RestoreProjectIfChanged(const OloEngine::Ref<OloEngine::Project>& project, const OloEngine::Ref<OloEngine::AssetManagerBase>& assets)
    {
        if (OloEngine::Project::GetActive() == project)
            return false;
        OloEngine::Project::RestoreActive(project, assets);
        return true;
    }

    // Mirror scene-load resets for fixtures that step without Scene::OnRuntimeStart.
    inline void ResetWaterSystems()
    {
        OloEngine::WaterDisturbanceSystem::Reset();
        OloEngine::WaterWakeSystem::Reset();
        OloEngine::WaterRainRippleSystem::Reset();
        OloEngine::WaterSpraySystem::Reset();
    }

    // A headless scene driven by the real Scene::OnUpdateRuntime, with the KESTREL
    // project open (KestrelTestMain opens it once for the process), so the module
    // is active exactly as it is in the editor and the runtime.
    class KestrelSceneTest : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            // A test may open another project (synthetic content) and must put this
            // one back; TearDown checks it did, crash or not.
            m_Project = OloEngine::Project::GetActive();
            m_Assets = OloEngine::Project::HasAssetManager() ? OloEngine::Project::GetAssetManager() : nullptr;
            m_ProjectCaptured = true;
            m_Scene = OloEngine::Scene::Create();
            // No GL context in this process: keep OnUpdateRuntime out of the renderer.
            m_Scene->SetRenderingEnabled(false);
            m_Scene->PinGameContent();
            OloEngine::Renderer3D::ResetFrameCamera();
            OloEngine::Renderer3D::ResetSceneState();
            ResetWaterSystems();
        }

        void TearDown() override
        {
            m_Scene.Reset();
            OloEngine::Renderer3D::ResetSceneState();
            // A test body that crashed (an SEH exception skips its destructors) or
            // forgot to restore the project would leave every later test of the
            // process on its content (#1990). Put the process's project back and say so.
            // A SetUp that stopped before the snapshot (a derived fixture's ASSERT)
            // has nothing to compare against: a null project is a valid snapshot.
            if (m_ProjectCaptured && RestoreProjectIfChanged(m_Project, m_Assets))
                ADD_FAILURE() << "The test left another project active; the process's project was restored.";
            m_ProjectCaptured = false;
        }

        OloEngine::Ref<OloEngine::Project> m_Project;
        OloEngine::Ref<OloEngine::AssetManagerBase> m_Assets;
        bool m_ProjectCaptured = false;

        void RunFrames(u32 count, f32 dtSeconds = kStep)
        {
            for (u32 i = 0; i < count; ++i)
                m_Scene->OnUpdateRuntime(OloEngine::Timestep{ dtSeconds });
        }

        static constexpr f32 kStep = 1.0f / 60.0f;
        OloEngine::Ref<OloEngine::Scene> m_Scene;
    };

#if OLO_ENABLE_CSHARP_SCRIPTING
    // The C# script runtime with OloEngine-ScriptCore and the project assembly loaded,
    // started on first use and shared by every C# test of the process: Mono cannot be
    // started again once it is shut down (mono_jit_cleanup), so no suite may stop it.
    // False, with the reason reported as a test failure, when it cannot start.
    // Kestrel-Tests depends on the Kestrel-Scripting target, so a missing assembly is a
    // broken build, not a reason to skip. Defined in KestrelTestMain.cpp.
    [[nodiscard]] bool StartScriptRuntimeOnce();
    // Stops the runtime if a test started it (KestrelTestMain, after the run).
    void StopScriptRuntime();

    // A KestrelSceneTest whose scene runs scripts.
    class KestrelScriptTest : public KestrelSceneTest
    {
      protected:
        void SetUp() override
        {
            ASSERT_TRUE(StartScriptRuntimeOnce());
            KestrelSceneTest::SetUp();
            OloEngine::ScriptEngine::OnRuntimeStart(m_Scene.Raw());
            m_ScriptsRunning = true;
        }

        void TearDown() override
        {
            if (m_ScriptsRunning)
                OloEngine::ScriptEngine::OnRuntimeStop();
            m_ScriptsRunning = false;
            KestrelSceneTest::TearDown();
        }

      private:
        bool m_ScriptsRunning = false;
    };
#endif
} // namespace Kestrel::Tests
