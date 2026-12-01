#pragma once

// The packaged runtime's scene pipeline gate (issue #1886).
//
// A packaged game keeps its loading screen up (at startup), or keeps presenting
// the scene it is leaving (on a scene switch), until the pipelines the scene it
// is opening draws with are created. Terrain, water and foliage are not mesh
// components, so the per-mesh skip of #1651 cannot hold them back, and on a
// cold first run their draws used to wait hundreds of milliseconds on the draw
// thread in the first frame of the scene. Decided 2026-11-29 on the issue:
// this gate for the packaged runtime, nothing for the editor (whose first frame
// keeps its hitch on a cold cache).
//
// What "ready" means here:
//   - the render passes have published their declarations (until they have,
//     nothing the scene notes can be requested),
//   - every program the scene was found to draw with (the routes the opening
//     scene noted, Renderer3D::ContentRoute) has a compiled shader and no
//     pipeline of it requested and not yet created,
//   - no DECLARED pipeline is queued or being created: that covers the
//     pass-owned draws the frame graph declares (Water_Depth, the foliage and
//     depth prepasses, the shadow casters) without naming them here, and
//     leaves out what only the manifest asked for, which no frame of this
//     scene may need, and
//   - all of that held on two consecutive polls. A shader reports itself
//     compiled a moment before the backend tracks it, and in that moment its
//     content state reads Unknown; the next frame reads it Compiling.
// A pipeline whose creation failed is not "compiling": its draw retries
// synchronously, counted, so the gate does not wait for it for ever.
//
// Bounded: after the timeout the gate opens anyway and logs, as an error, what
// was still pending. It never opens silently.
//
// Backends: only Vulkan has pipeline objects created off the draw thread. On
// OpenGL (and the null backend) the gate opens on its first poll; it never
// holds a frame there.
//
// The decision is a pure function of a sample (Decide), so a test drives it
// with injected states; ScenePipelineHold adds the clock, the frame count and
// the log lines; LiveScenePipelineSample reads the real backend.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/PipelineDrawDeclaration.h"

#include <functional>

namespace OloEngine
{
    class Shader;

    // One program the gate waits for.
    struct ScenePipelineGateProgram
    {
        FString Name;
        bool ShaderReady = true; ///< The shader itself is compiled; until then nothing of it can be requested.
        PipelineContentState State = PipelineContentState::Ready;
    };

    template<>
    struct TIsTriviallyRelocatable<ScenePipelineGateProgram>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(ScenePipelineGateProgram::Name)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePipelineGateProgram::ShaderReady)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePipelineGateProgram::State)>;
    };

    // What the gate reads in one poll.
    struct ScenePipelineGateSample
    {
        bool HasPipelineObjects = false;   ///< Vulkan with the precache running; false opens the gate at once.
        bool DeclarationsPublished = true; ///< The frame graph's passes have published what they draw (lane targets declared).
        u64 DeclaredPending = 0;           ///< Declared pipelines requested and not created yet.
        TArray<ScenePipelineGateProgram> Programs;
    };

    enum class ScenePipelineGateVerdict : u8
    {
        Hold,     ///< Keep the loading screen (or the previous scene) up.
        Open,     ///< Everything the scene draws with is created: present it.
        TimedOut, ///< Still pending at the timeout: present it anyway, and say what was pending.
    };

    [[nodiscard]] constexpr const char* ToString(const ScenePipelineGateVerdict verdict)
    {
        switch (verdict)
        {
            case ScenePipelineGateVerdict::Hold:
                return "hold";
            case ScenePipelineGateVerdict::Open:
                return "open";
            case ScenePipelineGateVerdict::TimedOut:
                return "timed-out";
        }
        return "hold";
    }

    namespace ScenePipelineGate
    {
        // 20 s. On an RTX 4090 the cold first run of Drift (empty shader and
        // driver caches) had its four late draws wait 0.07-0.29 s each, and
        // with the gate on it held 1.9-2.2 s before every pipeline the scene
        // was found to draw with existed (issue #1886, measured 2026-11-30).
        // The GTX 1660 KESTREL targets compiles several times slower; 20 s
        // leaves about a factor of nine over the 4090's measured hold for
        // that and for a larger scene, and is still short enough that a
        // pipeline that never finishes costs a player one long load rather
        // than a hung game.
        // OLO_SCENE_PIPELINE_GATE_TIMEOUT_S overrides it.
        inline constexpr f64 kDefaultTimeoutSeconds = 20.0;

        // Whether a scene being opened waits for its pipelines: the lever
        // OLO_SCENE_PIPELINE_GATE when it is set, the application's default
        // otherwise. The engine's default is off (the editor's choice);
        // OloRuntime turns it on.
        [[nodiscard]] bool IsEnabled();
        void SetEnabledByDefault(bool enabled);
        [[nodiscard]] bool IsEnabledByDefault();
        [[nodiscard]] f64 GetTimeoutSeconds();

        // The decision for one sample. Pure.
        [[nodiscard]] ScenePipelineGateVerdict Decide(const ScenePipelineGateSample& sample, f64 elapsedSeconds,
                                                      f64 timeoutSeconds);
        // True when the sample alone says nothing the scene draws with is
        // pending (the Open half of Decide, without the clock).
        [[nodiscard]] bool IsReady(const ScenePipelineGateSample& sample);
        // "Terrain_PBR (pipeline compiling), Water (shader compiling); 3 declared pipeline(s) not created yet".
        [[nodiscard]] FString DescribePending(const ScenePipelineGateSample& sample);
    } // namespace ScenePipelineGate

    // One scene's wait: the clock, the frames held and the log lines around a
    // run of Decide. Poll once per frame; it opens on the second consecutive
    // ready poll (a backend without pipeline objects: the first), the verdict
    // sticks once it is not Hold, and the line saying so is written once.
    class ScenePipelineHold
    {
      public:
        using SampleFn = std::function<ScenePipelineGateSample()>;

        ScenePipelineHold(FString sceneName, SampleFn sample, f64 timeoutSeconds, f64 startSeconds);

        ScenePipelineGateVerdict Poll(f64 nowSeconds);

        [[nodiscard]] ScenePipelineGateVerdict GetVerdict() const
        {
            return m_Verdict;
        }
        [[nodiscard]] u32 GetFramesHeld() const
        {
            return m_FramesHeld;
        }
        [[nodiscard]] f64 GetHeldSeconds() const
        {
            return m_HeldSeconds;
        }
        [[nodiscard]] const FString& GetSceneName() const
        {
            return m_SceneName;
        }

      private:
        FString m_SceneName;
        SampleFn m_Sample;
        f64 m_TimeoutSeconds = ScenePipelineGate::kDefaultTimeoutSeconds;
        f64 m_StartSeconds = 0.0;
        f64 m_HeldSeconds = 0.0;
        u32 m_FramesHeld = 0;
        bool m_ReadyOnce = false; ///< The previous poll was ready; the next ready one opens.
        ScenePipelineGateVerdict m_Verdict = ScenePipelineGateVerdict::Hold;
    };

    // The real backend's sample for `programs`: RenderCommand's pipeline
    // readiness and per-program content state, and each shader's own
    // compilation status.
    [[nodiscard]] ScenePipelineGateSample LiveScenePipelineSample(const TArray<Ref<Shader>>& programs);
} // namespace OloEngine
