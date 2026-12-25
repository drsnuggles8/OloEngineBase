#pragma once

// The audio engine without a device: the test pulls the mix itself, so nothing
// is ever heard and a level is measured, not judged.

#include "TestTempDir.h"

#include "OloEngine/Audio/AudioEngine.h"
#include "OloEngine/Audio/VoiceManager.h"
#include "OloEngine/Core/Base.h"

#include <gtest/gtest.h>
#include <miniaudio.h>

#include <cmath>
#include <filesystem>
#include <numbers>
#include <span>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    inline constexpr u32 kOfflineRate = 48000;

    class OfflineAudio
    {
      public:
        explicit OfflineAudio(u32 channels = 2)
            : m_Channels(channels)
        {
            Audio::VoiceManager::Get().Reset();
            m_Ready = AudioEngine::Init({ .Offline = true, .Channels = channels, .SampleRate = kOfflineRate });
        }
        ~OfflineAudio()
        {
            if (m_Ready)
                AudioEngine::Shutdown();
            Audio::VoiceManager::Get().Reset();
        }
        OfflineAudio(const OfflineAudio&) = delete;
        OfflineAudio& operator=(const OfflineAudio&) = delete;

        [[nodiscard]] bool IsReady() const
        {
            return m_Ready;
        }

        // The next frames of the mix, interleaved.
        [[nodiscard]] std::vector<f32> Render(u32 frames) const
        {
            std::vector<f32> mix(static_cast<sizet>(frames) * m_Channels);
            EXPECT_TRUE(AudioEngine::RenderOffline(mix));
            return mix;
        }

        // RMS of one channel of an interleaved mix.
        [[nodiscard]] f64 Rms(std::span<const f32> mix, u32 channel) const
        {
            f64 sum = 0.0;
            for (sizet i = channel; i < mix.size(); i += m_Channels)
                sum += static_cast<f64>(mix[i]) * mix[i];
            return std::sqrt(sum / static_cast<f64>(mix.size() / m_Channels));
        }

        // RMS over all channels together.
        [[nodiscard]] f64 Loudness(std::span<const f32> mix) const
        {
            f64 sum = 0.0;
            for (const f32 sample : mix)
                sum += static_cast<f64>(sample) * sample;
            return std::sqrt(sum / static_cast<f64>(mix.size()));
        }

      private:
        u32 m_Channels;
        bool m_Ready = false;
    };

    // Interleaved samples as a 32-bit float WAV at kOfflineRate, bit for bit.
    inline void WriteWave(const std::filesystem::path& path, std::span<const f32> samples, u32 channels)
    {
        const auto config = ::ma_encoder_config_init(ma_encoding_format_wav, ma_format_f32, channels, kOfflineRate);
        ma_encoder encoder;
        if (::ma_encoder_init_file(path.string().c_str(), &config, &encoder) != MA_SUCCESS)
        {
            ADD_FAILURE() << "could not write " << path;
            return;
        }
        ma_uint64 written = 0;
        EXPECT_EQ(::ma_encoder_write_pcm_frames(&encoder, samples.data(), samples.size() / channels, &written), MA_SUCCESS);
        ::ma_encoder_uninit(&encoder);
        EXPECT_EQ(written, samples.size() / channels);
    }

    // A mono sine clip that loops without a seam (whole cycles per second).
    [[nodiscard]] inline std::filesystem::path WriteSine(const std::string& name, u32 hertz, f32 amplitude, u32 seconds = 1)
    {
        const auto path = TempFile(name);
        std::vector<f32> samples(static_cast<sizet>(kOfflineRate) * seconds);
        for (sizet i = 0; i < samples.size(); ++i)
            samples[i] = amplitude * static_cast<f32>(std::sin(2.0 * std::numbers::pi * hertz * static_cast<f64>(i) / kOfflineRate));
        WriteWave(path, samples, 1);
        return path;
    }
} // namespace OloEngine::Tests
