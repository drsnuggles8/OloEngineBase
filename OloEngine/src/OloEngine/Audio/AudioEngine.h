#pragma once

#include "OloEngine/HAL/Thread.h"
#include <glm/vec3.hpp>

#include <atomic>
#include <optional>
#include <span>

struct ma_context;
struct ma_engine;

namespace OloEngine
{
    namespace Audio::DSP
    {
        class Reverb;
        class Spatializer;
        enum class ReverbParameter : u8;
    } // namespace Audio::DSP

    using AudioEngineInternal = void*;

    struct AudioStats
    {
        u32 SampleRate = 0;
        bool ReverbAvailable = false;
        bool SpatializerAvailable = false;
        bool AudioThreadRunning = false;
    };

    struct AudioEngineConfig
    {
        /// Open no device: nothing is heard, and the caller pulls the mix with
        /// AudioEngine::RenderOffline. Measurements and tests use it.
        bool Offline = false;
        /// The offline mix's format. A real device decides its own.
        u32 Channels = 2;
        u32 SampleRate = 48000;
    };

    class AudioEngine
    {
      public:
        // With OLO_AUDIO_SILENT=1 in the environment the device is miniaudio's null one:
        // everything plays in real time and nothing is heard. Automated runs set it.
        static bool Init(const AudioEngineConfig& config = {});
        static void Shutdown();

        [[nodiscard("Store this!")]] static AudioEngineInternal GetEngine();

        // Renders the next frames of an offline engine's mix into `interleaved`, whose size is
        // a multiple of the channel count. False (and untouched) when the engine is not offline.
        static bool RenderOffline(std::span<f32> interleaved);

        // The engine's master volume, 0 silent .. 1 full (the player's setting, #1759). Clamped;
        // a non-finite value is refused and logged. A no-op before Init.
        static void SetMasterVolume(f32 volume);
        [[nodiscard]] static f32 GetMasterVolume();

        // Master reverb bus
        [[nodiscard("Store this!")]] static Audio::DSP::Reverb* GetMasterReverb();
        static void SetMasterReverbParameter(Audio::DSP::ReverbParameter parameter, float value);
        [[nodiscard("Store this!")]] static std::optional<float> GetMasterReverbParameter(Audio::DSP::ReverbParameter parameter);

        // The one listener's cone, in radians. miniaudio keeps it in plain floats that the mixer
        // reads, so the mixing thread applies it: it is heard from the next block on. A no-op
        // before Init. RenderOffline applies it before it mixes.
        static void SetListenerCone(f32 innerAngle, f32 outerAngle, f32 outerGain);
        // Where the one listener looks and which way is up for it: unit vectors, not parallel. They
        // reach the mixer together, the way the cone does.
        static void SetListenerOrientation(const glm::vec3& direction, const glm::vec3& up);

        // The gain that undoes what the spatializer takes from a listener-relative sound: with it
        // the summed power of all speakers does not depend on `direction` (a unit vector in
        // listener space) or `focus` (0..1). It depends on the device's speakers: 1 on mono, which
        // loses nothing, and 2 straight ahead in stereo. 1 before Init.
        [[nodiscard]] static f32 GetPlacementGain(const glm::vec3& direction, f32 focus);

        // 3D spatializer
        [[nodiscard("Store this!")]] static Audio::DSP::Spatializer* GetSpatializer();

        // Statistics
        [[nodiscard("Store this!")]] static AudioStats GetStats();

        // Audio thread utilities
        static bool IsAudioThread();

      private:
        static void AudioThreadFunc();
        static void CloseSilentContext();

      private:
        static ma_engine* s_Engine;
        static bool s_Offline;
        static ma_context* s_SilentContext;
        static FThread s_AudioThread;
        static std::atomic<bool> s_AudioThreadRunning;
        static Audio::DSP::Reverb* s_MasterReverb;
        static Audio::DSP::Spatializer* s_Spatializer;
    };
} // namespace OloEngine
