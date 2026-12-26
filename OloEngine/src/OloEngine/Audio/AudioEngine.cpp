#include "OloEnginePCH.h"
#include "AudioEngine.h"
#include "OloEngine/Audio/DSP/Reverb.h"
#include "OloEngine/Audio/DSP/Spatializer/Spatializer.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Task/NamedThreads.h"
#include "OloEngine/Debug/Profiler.h"

#define MINIAUDIO_IMPLEMENTATION
// miniaudio's FLAC decoder uses _mm_alignr_epi8 (SSSE3) with a non-constant
// shift in a function that GCC inlines, causing "not an 8-bit immediate" errors.
// Disabling SSE4.1 also turns off the SSSE3 code path that triggers this.
#if defined(__GNUC__) && !defined(__clang__)
#define MA_DR_FLAC_NO_SSE41
#endif
#include <miniaudio.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

// Before 0.11.26 a smoothed volume was written on the game thread into state the mixer was
// using, and a ramp longer than one block ran past its target (see kVolumeRampFrames).
static_assert(MA_VERSION_MAJOR > 0 || MA_VERSION_MINOR > 11 || (MA_VERSION_MINOR == 11 && MA_VERSION_REVISION >= 26),
              "miniaudio 0.11.26 or later is required: reconfigure so that vcpkg installs the pinned version");

namespace OloEngine
{
    // Volume changes ramp over this many frames (21 ms at 48 kHz), just over one frame at
    // 60 fps, so a volume driven once per frame moves continuously. miniaudio's default is
    // no ramp, which steps the waveform and clicks. A sound's first volume applies at once.
    static constexpr u32 kVolumeRampFrames = 1024;

    // What miniaudio keeps of its listener in plain floats, on its way from the game thread
    // to the mixer. The direction is not one of them, but goes with the up vector: a block must
    // not mix one with the other's predecessor.
    struct ListenerSettings
    {
        std::atomic_flag Busy;
        bool ConePending = false; // this and the values below: only while holding Busy
        bool OrientationPending = false;
        f32 InnerAngle = 0.0f;
        f32 OuterAngle = 0.0f;
        f32 OuterGain = 0.0f;
        glm::vec3 Direction{ 0.0f, 0.0f, -1.0f };
        glm::vec3 Up{ 0.0f, 1.0f, 0.0f };
    };
    static ListenerSettings s_Listener;

    // Called by miniaudio on the mixing thread after every block. It never waits.
    static void ApplyListenerSettings(void* engine, float* /*frames*/, ma_uint64 /*frameCount*/)
    {
        if (s_Listener.Busy.test_and_set(std::memory_order_acquire))
            return; // being written: the next block takes it
        auto* mixer = static_cast<ma_engine*>(engine);
        if (s_Listener.ConePending)
        {
            ::ma_engine_listener_set_cone(mixer, 0, s_Listener.InnerAngle, s_Listener.OuterAngle, s_Listener.OuterGain);
            s_Listener.ConePending = false;
        }
        if (s_Listener.OrientationPending)
        {
            ::ma_engine_listener_set_direction(mixer, 0, s_Listener.Direction.x, s_Listener.Direction.y, s_Listener.Direction.z);
            ::ma_engine_listener_set_world_up(mixer, 0, s_Listener.Up.x, s_Listener.Up.y, s_Listener.Up.z);
            s_Listener.OrientationPending = false;
        }
        s_Listener.Busy.clear(std::memory_order_release);
    }

    ma_engine* AudioEngine::s_Engine = nullptr;
    bool AudioEngine::s_Offline = false;
    ma_context* AudioEngine::s_SilentContext = nullptr;
    FThread AudioEngine::s_AudioThread;
    std::atomic<bool> AudioEngine::s_AudioThreadRunning{ false };
    Audio::DSP::Reverb* AudioEngine::s_MasterReverb = nullptr;
    Audio::DSP::Spatializer* AudioEngine::s_Spatializer = nullptr;

    bool AudioEngine::Init(const AudioEngineConfig& engineConfig)
    {
        OLO_PROFILE_FUNCTION();

        if (s_Engine)
        {
            OLO_CORE_WARN("[AudioEngine] Already initialized.");
            return true;
        }

        OLO_CORE_TRACE("[AudioEngine] Initializing.");
        ma_engine_config config = ::ma_engine_config_init();
        config.listenerCount = 1;
        config.defaultVolumeSmoothTimeInPCMFrames = kVolumeRampFrames;
        if (engineConfig.Offline)
        {
            config.noDevice = MA_TRUE;
            config.channels = engineConfig.Channels;
            config.sampleRate = engineConfig.SampleRate;
        }
        else if (Levers::AudioSilent())
        {
            const ma_backend backend = ma_backend_null;
            s_SilentContext = new ::ma_context();
            if (::ma_context_init(&backend, 1, nullptr, s_SilentContext) == MA_SUCCESS)
            {
                config.pContext = s_SilentContext;
                OLO_CORE_INFO("[AudioEngine] OLO_AUDIO_SILENT is set: playing to a silent device");
            }
            else
            {
                // Never open the speakers when silence was asked for.
                OLO_CORE_ERROR("[AudioEngine] The silent device could not be opened: the mix is not rendered at all");
                delete s_SilentContext;
                s_SilentContext = nullptr;
                config.noDevice = MA_TRUE;
                config.channels = engineConfig.Channels;
                config.sampleRate = engineConfig.SampleRate;
            }
        }

        s_Engine = new ::ma_engine();
        s_Listener.ConePending = false; // no mixer yet; what an earlier engine left is not ours
        s_Listener.OrientationPending = false;
        config.onProcess = &ApplyListenerSettings;
        config.pProcessUserData = s_Engine;
        ma_result result = ::ma_engine_init(&config, s_Engine);

        if (result == MA_SUCCESS)
        {
            s_Offline = engineConfig.Offline;
            OLO_CORE_TRACE("[AudioEngine] Initialized successfully with sample rate {}", ::ma_engine_get_sample_rate(s_Engine));

            // Start dedicated audio thread with TimeCritical priority
            s_AudioThreadRunning.store(true, std::memory_order_release);
            s_AudioThread = FThread(
                "OloEngine::AudioThread",
                &AudioEngine::AudioThreadFunc,
                0, // Default stack size
                EThreadPriority::TPri_TimeCritical,
                FThreadAffinity{},
                FThread::NonForkable);

            OLO_CORE_TRACE("[AudioEngine] Audio thread started with TimeCritical priority");

            // Initialize master reverb bus attached to the endpoint
            s_MasterReverb = new Audio::DSP::Reverb();
            if (!s_MasterReverb->Initialize(s_Engine, &s_Engine->nodeGraph.endpoint))
            {
                OLO_CORE_WARN("[AudioEngine] Failed to initialize master reverb bus — reverb unavailable.");
                delete s_MasterReverb;
                s_MasterReverb = nullptr;
            }
            else
            {
                OLO_CORE_TRACE("[AudioEngine] Master reverb bus initialized.");
            }

            // Initialize 3D spatializer
            s_Spatializer = new Audio::DSP::Spatializer();
            if (!s_Spatializer->Initialize(s_Engine))
            {
                OLO_CORE_WARN("[AudioEngine] Failed to initialize spatializer — 3D audio unavailable.");
                delete s_Spatializer;
                s_Spatializer = nullptr;
            }
            else
            {
                OLO_CORE_TRACE("[AudioEngine] 3D spatializer initialized.");
            }

            return true;
        }
        else
        {
            OLO_CORE_ERROR("[AudioEngine] Failed to initialize audio engine! Error code: {}", static_cast<i32>(result));
            delete s_Engine;
            s_Engine = nullptr;
            CloseSilentContext();
            OLO_CORE_ASSERT(false, "Failed to initialize audio engine!");
            return false;
        }
    }

    void AudioEngine::CloseSilentContext()
    {
        if (!s_SilentContext)
            return;
        ::ma_context_uninit(s_SilentContext);
        delete s_SilentContext;
        s_SilentContext = nullptr;
    }

    void AudioEngine::Shutdown()
    {
        OLO_PROFILE_FUNCTION();
        OLO_CORE_TRACE("[AudioEngine] Shutting down.");

        // Stop audio thread first
        if (s_AudioThreadRunning.load(std::memory_order_acquire))
        {
            OLO_CORE_TRACE("[AudioEngine] Stopping audio thread...");
            s_AudioThreadRunning.store(false, std::memory_order_release);

            // Wake up the audio thread if it's waiting
            Tasks::FNamedThreadManager::Get().WakeThread(Tasks::ENamedThread::AudioThread);

            // Wait for thread to finish
            if (s_AudioThread.IsJoinable())
            {
                s_AudioThread.Join();
            }
            OLO_CORE_TRACE("[AudioEngine] Audio thread stopped.");
        }

        if (s_Engine)
        {
            // Uninitialize spatializer before reverb teardown
            if (s_Spatializer)
            {
                s_Spatializer->Uninitialize();
                delete s_Spatializer;
                s_Spatializer = nullptr;
            }

            // Uninitialize master reverb before engine teardown.
            // Null out pointer first so concurrent AudioSource access sees null.
            if (s_MasterReverb)
            {
                auto* reverbToDelete = s_MasterReverb;
                s_MasterReverb = nullptr;
                reverbToDelete->Uninitialize();
                delete reverbToDelete;
            }

            ::ma_engine_uninit(s_Engine);
            delete s_Engine;
            s_Engine = nullptr;
            s_Offline = false;
            CloseSilentContext();
        }

        OLO_CORE_TRACE("[AudioEngine] Shutdown complete.");
    }

    [[nodiscard("Store this!")]] AudioEngineInternal AudioEngine::GetEngine()
    {
        return s_Engine;
    }

    bool AudioEngine::RenderOffline(const std::span<f32> interleaved)
    {
        if (!s_Engine || !s_Offline)
        {
            OLO_CORE_ERROR("[AudioEngine] RenderOffline needs an engine initialised offline");
            return false;
        }
        const u32 channels = ::ma_engine_get_channels(s_Engine);
        if (interleaved.size() % channels != 0)
        {
            OLO_CORE_ERROR("[AudioEngine] RenderOffline: {} samples are not whole frames of {} channels", interleaved.size(), channels);
            return false;
        }
        // onProcess runs after the whole read. No other thread mixes offline, so what the caller
        // has just set is already heard in the frames it asks for.
        ApplyListenerSettings(s_Engine, nullptr, 0);
        const ma_uint64 frames = interleaved.size() / channels;
        ma_uint64 read = 0;
        return ::ma_engine_read_pcm_frames(s_Engine, interleaved.data(), frames, &read) == MA_SUCCESS && read == frames;
    }

    void AudioEngine::SetMasterVolume(const f32 volume)
    {
        if (!std::isfinite(volume))
        {
            OLO_CORE_WARN("[Audio] Master volume {} refused: not a finite number", volume);
            return;
        }
        if (s_Engine)
            ma_engine_set_volume(s_Engine, std::clamp(volume, 0.0f, 1.0f));
    }

    f32 AudioEngine::GetMasterVolume()
    {
        return s_Engine ? ma_engine_get_volume(s_Engine) : 1.0f;
    }

    Audio::DSP::Reverb* AudioEngine::GetMasterReverb()
    {
        return s_MasterReverb;
    }

    void AudioEngine::SetMasterReverbParameter(Audio::DSP::ReverbParameter parameter, float value)
    {
        if (s_MasterReverb)
        {
            s_MasterReverb->SetParameter(parameter, value);
        }
    }

    std::optional<float> AudioEngine::GetMasterReverbParameter(Audio::DSP::ReverbParameter parameter)
    {
        if (s_MasterReverb)
        {
            return s_MasterReverb->GetParameter(parameter);
        }
        return std::nullopt;
    }

    void AudioEngine::SetListenerCone(const f32 innerAngle, const f32 outerAngle, const f32 outerGain)
    {
        if (!s_Engine)
            return;
        while (s_Listener.Busy.test_and_set(std::memory_order_acquire))
            std::this_thread::yield();
        s_Listener.InnerAngle = innerAngle;
        s_Listener.OuterAngle = outerAngle;
        s_Listener.OuterGain = outerGain;
        s_Listener.ConePending = true;
        s_Listener.Busy.clear(std::memory_order_release);
    }

    void AudioEngine::SetListenerOrientation(const glm::vec3& direction, const glm::vec3& up)
    {
        if (!s_Engine)
            return;
        while (s_Listener.Busy.test_and_set(std::memory_order_acquire))
            std::this_thread::yield();
        s_Listener.Direction = direction;
        s_Listener.Up = up;
        s_Listener.OrientationPending = true;
        s_Listener.Busy.clear(std::memory_order_release);
    }

    f32 AudioEngine::GetPlacementGain(const glm::vec3& direction, const f32 focus)
    {
        if (!s_Engine)
            return 1.0f;
        // ma_spatializer_process_pcm_frames gives a speaker in direction s the gain
        // (1 + mix(1, direction.s, focus)) / 2, no less than 0.2 (its minSpatializationChannelGain).
        // One without a direction, such as the only speaker of a mono device, keeps gain 1.
        constexpr f32 kMinSpeakerGain = 0.2f;
        const auto& ears = s_Engine->listeners[0].config;
        f32 speakers = 0.0f;
        f32 power = 0.0f;
        for (u32 c = 0; c < ears.channelsOut; ++c)
        {
            const ma_channel channel = ::ma_channel_map_get_channel(ears.pChannelMapOut, ears.channelsOut, c);
            if (channel == MA_CHANNEL_NONE)
                continue; // plays nothing
            f32 gain = 1.0f;
            if (::ma_is_spatial_channel_position(channel))
            {
                const ma_vec3f speaker = ::ma_get_channel_direction(channel);
                const f32 facing = direction.x * speaker.x + direction.y * speaker.y + direction.z * speaker.z;
                gain = std::max(1.0f + 0.5f * focus * (facing - 1.0f), kMinSpeakerGain);
            }
            speakers += 1.0f;
            power += gain * gain;
        }
        return power > 0.0f ? std::sqrt(speakers / power) : 1.0f;
    }

    Audio::DSP::Spatializer* AudioEngine::GetSpatializer()
    {
        return s_Spatializer;
    }

    AudioStats AudioEngine::GetStats()
    {
        AudioStats stats;
        if (s_Engine)
        {
            stats.SampleRate = ::ma_engine_get_sample_rate(s_Engine);
        }
        stats.ReverbAvailable = (s_MasterReverb != nullptr);
        stats.SpatializerAvailable = (s_Spatializer != nullptr);
        stats.AudioThreadRunning = s_AudioThreadRunning.load(std::memory_order_relaxed);
        return stats;
    }

    bool AudioEngine::IsAudioThread()
    {
        return Tasks::FNamedThreadManager::Get().GetCurrentThreadIfKnown() == Tasks::ENamedThread::AudioThread;
    }

    void AudioEngine::AudioThreadFunc()
    {
        OLO_PROFILE_FUNCTION();
        OLO_CORE_TRACE("[AudioEngine] Audio thread started (ID: {})", FPlatformTLS::GetCurrentThreadId());

        // Attach this thread to the AudioThread named thread system
        Tasks::FNamedThreadManager::Get().AttachToThread(Tasks::ENamedThread::AudioThread);

        // Main audio thread loop - process tasks from the named thread queue
        while (s_AudioThreadRunning.load(std::memory_order_acquire))
        {
            OLO_PROFILE_SCOPE("AudioThread::ProcessTasks");

            // Get the audio thread's task queue
            auto& Queue = Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::AudioThread);

            // Process all pending audio tasks
            u32 TasksProcessed = Queue.ProcessAll(true); // true = include local queue

            // If no tasks were processed, wait for notification to avoid busy-waiting
            if (TasksProcessed == 0 && s_AudioThreadRunning.load(std::memory_order_acquire))
            {
                // Prepare to wait for tasks
                FEventCountToken Token = Queue.PrepareWait();

                // Double-check that there are no tasks and we should still wait
                if (!Queue.HasPendingTasks(true) && s_AudioThreadRunning.load(std::memory_order_acquire))
                {
                    // Wait with timeout to periodically check s_AudioThreadRunning
                    // 10ms timeout gives responsive shutdown while avoiding busy-waiting
                    Queue.WaitFor(Token, FMonotonicTimeSpan::FromMilliseconds(10));
                }
            }
        }

        // Process remaining tasks before exit
        OLO_CORE_TRACE("[AudioEngine] Audio thread shutting down, processing remaining tasks...");
        auto& Queue = Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::AudioThread);
        Queue.ProcessUntilIdle(true);

        // Detach from named thread system
        Tasks::FNamedThreadManager::Get().DetachFromThread(Tasks::ENamedThread::AudioThread);

        OLO_CORE_TRACE("[AudioEngine] Audio thread exiting");
    }
} // namespace OloEngine
