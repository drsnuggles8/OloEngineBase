// OLO_TEST_LAYER: unit
//
// #1886 — the device-free half of the packaged runtime's scene pipeline gate
// (ScenePipelineGate.h), driven with injected readiness states:
//
//   1. It holds while a program the scene draws with is still compiling, while
//      its shader is still compiling, and while any pipeline is queued or being
//      created; it opens when none is.
//   2. A pipeline nobody requested, or one whose creation failed, does not hold
//      it: neither will ever finish, so waiting would only run into the timeout.
//   3. On a backend with no pipeline objects (OpenGL) it opens on its first
//      poll, whatever the states say.
//   4. At the timeout it opens anyway and logs, as an error, which programs
//      were still pending; it never opens silently.
//   5. The engine's default is off, which is what the editor runs with;
//      OloRuntime turns it on, and the lever overrides both.
//
// The device half (the routes noted ahead of a scene's first frame are the keys
// its terrain, water and foliage draws use) is PipelineSceneOpenedAhead in
// PipelineDeclarationCoverageTest.cpp, in the Vulkan process.

#include "OloEnginePCH.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Renderer/ScenePipelineGate.h"

#include <gtest/gtest.h>
#include <spdlog/sinks/callback_sink.h>

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace OloEngine;

namespace
{
    [[nodiscard]] ScenePipelineGateProgram Program(const char* name, const PipelineContentState state,
                                                   const bool shaderReady = true)
    {
        ScenePipelineGateProgram program;
        program.Name = FString(name);
        program.State = state;
        program.ShaderReady = shaderReady;
        return program;
    }

    // A Vulkan sample: pipeline objects, nothing queued, the given programs.
    [[nodiscard]] ScenePipelineGateSample VulkanSample(std::initializer_list<ScenePipelineGateProgram> programs)
    {
        ScenePipelineGateSample sample;
        sample.HasPipelineObjects = true;
        for (const ScenePipelineGateProgram& program : programs)
            sample.Programs.Add(program);
        return sample;
    }

    constexpr f64 kTimeout = 20.0;

    // Collects what the loggers write while it lives.
    class LogCapture
    {
      public:
        LogCapture()
            : m_Sink(std::make_shared<spdlog::sinks::callback_sink_mt>(
                  [this](const spdlog::details::log_msg& msg)
                  {
                      const std::scoped_lock lock(m_Mutex);
                      m_Lines.emplace_back(msg.level, std::string(msg.payload.data(), msg.payload.size()));
                  }))
        {
            Log::Get().AttachSink(m_Sink);
        }
        ~LogCapture()
        {
            Log::Get().DetachSink(m_Sink);
        }
        LogCapture(const LogCapture&) = delete;
        LogCapture& operator=(const LogCapture&) = delete;

        [[nodiscard]] u32 Count(const spdlog::level::level_enum level, const std::string_view needle) const
        {
            const std::scoped_lock lock(m_Mutex);
            u32 count = 0;
            for (const auto& [lineLevel, text] : m_Lines)
                count += (lineLevel == level && text.find(needle) != std::string::npos) ? 1u : 0u;
            return count;
        }
        [[nodiscard]] std::string Find(const std::string_view needle) const
        {
            const std::scoped_lock lock(m_Mutex);
            for (const auto& [lineLevel, text] : m_Lines)
            {
                if (text.find(needle) != std::string::npos)
                    return text;
            }
            return {};
        }

      private:
        mutable std::mutex m_Mutex;
        std::vector<std::pair<spdlog::level::level_enum, std::string>> m_Lines;
        spdlog::sink_ptr m_Sink;
    };

    // Restores the policy a test changes.
    class ScopedGatePolicy
    {
      public:
        ScopedGatePolicy()
            : m_Default(ScenePipelineGate::IsEnabledByDefault()), m_Lever(Levers::ScenePipelineGate()),
              m_Timeout(Levers::ScenePipelineGateTimeoutSeconds())
        {
        }
        ~ScopedGatePolicy()
        {
            ScenePipelineGate::SetEnabledByDefault(m_Default);
            Levers::SetScenePipelineGate(m_Lever);
            Levers::SetScenePipelineGateTimeoutSeconds(m_Timeout);
        }
        ScopedGatePolicy(const ScopedGatePolicy&) = delete;
        ScopedGatePolicy& operator=(const ScopedGatePolicy&) = delete;

      private:
        bool m_Default;
        Levers::Tristate m_Lever;
        std::optional<f32> m_Timeout;
    };
} // namespace

// ---------------------------------------------------------------------------
// 1. Holds while something the scene draws with is pending
// ---------------------------------------------------------------------------

TEST(ScenePipelineGateContract, HoldsWhileAProgramTheSceneDrawsWithIsCompiling)
{
    const auto sample = VulkanSample({ Program("Terrain_PBR", PipelineContentState::Compiling),
                                       Program("Water", PipelineContentState::Ready) });
    EXPECT_EQ(ScenePipelineGate::Decide(sample, 0.5, kTimeout), ScenePipelineGateVerdict::Hold);
    EXPECT_FALSE(ScenePipelineGate::IsReady(sample));
}

TEST(ScenePipelineGateContract, HoldsWhileAProgramsShaderIsStillCompiling)
{
    // Nothing of a shader still compiling can be requested yet, so its
    // content state is Unknown; the gate must not read that as "nothing to
    // wait for".
    const auto sample =
        VulkanSample({ Program("Foliage_Impostor", PipelineContentState::Unknown, /*shaderReady=*/false) });
    EXPECT_EQ(ScenePipelineGate::Decide(sample, 0.5, kTimeout), ScenePipelineGateVerdict::Hold);
}

TEST(ScenePipelineGateContract, HoldsWhilePipelinesAreQueuedOrBeingCreated)
{
    // Every scene program created, but a pass-owned pipeline (Water_Depth, a
    // prepass twin, a shadow caster) is still queued or in flight.
    auto queued = VulkanSample({ Program("Terrain_PBR", PipelineContentState::Ready) });
    queued.Queued = 1;
    EXPECT_EQ(ScenePipelineGate::Decide(queued, 0.5, kTimeout), ScenePipelineGateVerdict::Hold);

    auto inFlight = VulkanSample({ Program("Terrain_PBR", PipelineContentState::Ready) });
    inFlight.InFlight = 2;
    EXPECT_EQ(ScenePipelineGate::Decide(inFlight, 0.5, kTimeout), ScenePipelineGateVerdict::Hold);
}

TEST(ScenePipelineGateContract, OpensWhenEverythingTheSceneDrawsWithIsCreated)
{
    const auto sample = VulkanSample({ Program("Terrain_PBR", PipelineContentState::Ready),
                                       Program("Water", PipelineContentState::Ready),
                                       Program("Foliage_Impostor", PipelineContentState::Ready) });
    EXPECT_EQ(ScenePipelineGate::Decide(sample, 0.0, kTimeout), ScenePipelineGateVerdict::Open);
}

// ---------------------------------------------------------------------------
// 2. What will never finish does not hold it
// ---------------------------------------------------------------------------

TEST(ScenePipelineGateContract, AProgramNobodyRequestedOrWhoseCreationFailedDoesNotHoldIt)
{
    // Unknown with a compiled shader: the backend holds no request for it (the
    // precache is off, or its creation failed). Its draw creates it, counted.
    const auto sample = VulkanSample({ Program("Water", PipelineContentState::Unknown, /*shaderReady=*/true) });
    EXPECT_EQ(ScenePipelineGate::Decide(sample, 0.0, kTimeout), ScenePipelineGateVerdict::Open);
}

// ---------------------------------------------------------------------------
// 3. OpenGL: nothing to wait for
// ---------------------------------------------------------------------------

TEST(ScenePipelineGateContract, ABackendWithoutPipelineObjectsOpensOnTheFirstPoll)
{
    ScenePipelineGateSample sample;
    sample.HasPipelineObjects = false;
    sample.Programs.Add(Program("Terrain_PBR", PipelineContentState::Compiling, /*shaderReady=*/false));
    sample.Queued = 5;

    u32 polls = 0;
    ScenePipelineHold hold(
        "GL.olo", [&]
        {
            ++polls;
            return sample;
        },
        kTimeout, /*startSeconds=*/100.0);
    EXPECT_EQ(hold.Poll(100.0), ScenePipelineGateVerdict::Open);
    EXPECT_EQ(hold.GetFramesHeld(), 0u);
    EXPECT_EQ(polls, 1u);
}

// ---------------------------------------------------------------------------
// The hold: frames, a sticky verdict, the log lines
// ---------------------------------------------------------------------------

TEST(ScenePipelineGateContract, TheHoldCountsHeldFramesAndOpensOnceTheProgramsAreCreated)
{
    PipelineContentState terrain = PipelineContentState::Compiling;
    u64 queued = 3;
    const auto source = [&]
    {
        auto sample = VulkanSample({ Program("Terrain_PBR", terrain) });
        sample.Queued = queued;
        return sample;
    };

    LogCapture log;
    ScenePipelineHold hold("Drift.olo", source, kTimeout, /*startSeconds=*/10.0);
    EXPECT_EQ(hold.Poll(10.0), ScenePipelineGateVerdict::Hold);
    EXPECT_EQ(hold.Poll(10.1), ScenePipelineGateVerdict::Hold);
    queued = 0; // the queue drained; the terrain is still being created
    EXPECT_EQ(hold.Poll(10.2), ScenePipelineGateVerdict::Hold);
    EXPECT_EQ(hold.GetFramesHeld(), 3u);

    terrain = PipelineContentState::Ready;
    EXPECT_EQ(hold.Poll(10.75), ScenePipelineGateVerdict::Open);
    EXPECT_NEAR(hold.GetHeldSeconds(), 0.75, 1e-9);
    EXPECT_EQ(log.Count(spdlog::level::info, "'Drift.olo': its pipelines are ready after 750 ms (3 frame(s) held)"), 1u)
        << log.Find("Drift.olo");

    // Sticky: a later change (a reload compiling again) is not this hold's
    // business, and the line is written once.
    terrain = PipelineContentState::Compiling;
    EXPECT_EQ(hold.Poll(11.0), ScenePipelineGateVerdict::Open);
    EXPECT_EQ(hold.GetFramesHeld(), 3u);
    EXPECT_EQ(log.Count(spdlog::level::info, "'Drift.olo': its pipelines are ready"), 1u);
}

// ---------------------------------------------------------------------------
// 4. The timeout opens it, loudly
// ---------------------------------------------------------------------------

TEST(ScenePipelineGateContract, AtTheTimeoutItOpensAnywayAndNamesWhatWasPending)
{
    const auto source = []
    {
        auto sample =
            VulkanSample({ Program("Terrain_PBR", PipelineContentState::Ready),
                           Program("Water", PipelineContentState::Compiling),
                           Program("Foliage_Impostor", PipelineContentState::Unknown, /*shaderReady=*/false) });
        sample.Queued = 2;
        sample.InFlight = 1;
        return sample;
    };

    LogCapture log;
    ScenePipelineHold hold("Stuck.olo", source, /*timeoutSeconds=*/5.0, /*startSeconds=*/0.0);
    EXPECT_EQ(hold.Poll(1.0), ScenePipelineGateVerdict::Hold);
    EXPECT_EQ(hold.Poll(4.999), ScenePipelineGateVerdict::Hold);
    EXPECT_EQ(log.Count(spdlog::level::err, "Stuck.olo"), 0u) << "nothing is logged while it holds";

    EXPECT_EQ(hold.Poll(5.0), ScenePipelineGateVerdict::TimedOut);
    EXPECT_EQ(hold.GetVerdict(), ScenePipelineGateVerdict::TimedOut);
    EXPECT_EQ(log.Count(spdlog::level::err, "'Stuck.olo': pipelines still not ready after 5.0 s (2 frame(s) held)"), 1u)
        << log.Find("Stuck.olo");
    const std::string line = log.Find("Stuck.olo");
    EXPECT_NE(line.find("Water (pipeline compiling)"), std::string::npos) << line;
    EXPECT_NE(line.find("Foliage_Impostor (shader compiling)"), std::string::npos) << line;
    EXPECT_EQ(line.find("Terrain_PBR"), std::string::npos) << "a created program is not pending: " << line;
    EXPECT_NE(line.find("2 pipeline(s) queued, 1 being created"), std::string::npos) << line;

    // Once, not every frame after.
    EXPECT_EQ(hold.Poll(6.0), ScenePipelineGateVerdict::TimedOut);
    EXPECT_EQ(log.Count(spdlog::level::err, "Stuck.olo"), 1u);
}

TEST(ScenePipelineGateContract, ReadyAtTheTimeoutIsOpenNotTimedOut)
{
    const auto sample = VulkanSample({ Program("Terrain_PBR", PipelineContentState::Ready) });
    EXPECT_EQ(ScenePipelineGate::Decide(sample, 999.0, kTimeout), ScenePipelineGateVerdict::Open);
}

// ---------------------------------------------------------------------------
// 5. The policy: off in the editor, on in OloRuntime, the lever over both
// ---------------------------------------------------------------------------

TEST(ScenePipelineGateContract, TheEnginesDefaultIsOffSoTheEditorPresentsAtOnce)
{
    // Nothing in this process has asked for the gate, which is the editor's
    // configuration: OloRuntimeApp.cpp is the only caller of
    // SetEnabledByDefault(true).
    ScopedGatePolicy restore;
    Levers::SetScenePipelineGate(Levers::Tristate::Unset);
    EXPECT_FALSE(ScenePipelineGate::IsEnabledByDefault());
    EXPECT_FALSE(ScenePipelineGate::IsEnabled());
}

TEST(ScenePipelineGateContract, TheRuntimesDefaultIsOnAndTheLeverOverridesEither)
{
    ScopedGatePolicy restore;
    Levers::SetScenePipelineGate(Levers::Tristate::Unset);
    ScenePipelineGate::SetEnabledByDefault(true);
    EXPECT_TRUE(ScenePipelineGate::IsEnabled());

    Levers::SetScenePipelineGate(Levers::Tristate::Off);
    EXPECT_FALSE(ScenePipelineGate::IsEnabled()) << "OLO_SCENE_PIPELINE_GATE=0 turns the runtime's gate off";

    ScenePipelineGate::SetEnabledByDefault(false);
    Levers::SetScenePipelineGate(Levers::Tristate::On);
    EXPECT_TRUE(ScenePipelineGate::IsEnabled()) << "OLO_SCENE_PIPELINE_GATE=1 turns it on where the default is off";
}

TEST(ScenePipelineGateContract, TheTimeoutIsTwentySecondsUnlessTheLeverSetsIt)
{
    ScopedGatePolicy restore;
    Levers::SetScenePipelineGateTimeoutSeconds(std::nullopt);
    EXPECT_DOUBLE_EQ(ScenePipelineGate::GetTimeoutSeconds(), 20.0);
    Levers::SetScenePipelineGateTimeoutSeconds(45.0f);
    EXPECT_DOUBLE_EQ(ScenePipelineGate::GetTimeoutSeconds(), 45.0);
}
