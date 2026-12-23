// OLO_TEST_LAYER: unit
//
// The master reverb bus on every speaker layout a device can report (#2072). It
// used to refuse anything but stereo, so a PC on 7.1 output played with no reverb
// at all. Each layout runs on a device-free engine with that channel count; the
// stereo result is held to the algorithm as it was, sample for sample.
#include "OloEnginePCH.h"

#include "OfflineAudio.h"

#include "Functional/FunctionalTest.h"

#include "OloEngine/Audio/AudioSource.h"
#include "OloEngine/Audio/DSP/DelayLine.h"
#include "OloEngine/Audio/DSP/Reverb.h"
#include "OloEngine/Audio/DSP/ReverbModel.h"

#include <algorithm>
#include <vector>

using namespace OloEngine; // NOLINT(google-build-using-namespace)
using namespace OloEngine::Tests;

namespace
{
    // A second of decorrelated noise on every channel, and silence after it.
    std::vector<f32> ReferenceClip(u32 channels, u32 frames)
    {
        std::vector<f32> clip(static_cast<sizet>(frames) * channels, 0.0f);
        u32 state = 0x1756u;
        for (sizet i = 0; i < clip.size() / 2; ++i)
        {
            state = state * 1664525u + 1013904223u;
            clip[i] = 0.25f * (static_cast<f32>(state >> 8) / 8388608.0f - 1.0f);
        }
        return clip;
    }

    // Plays the clip into the reverb bus only and returns what comes out of it. The source is
    // destroyed after `heldFrames`, and the rest of the clip's length is rendered without it.
    std::vector<f32> ThroughTheBus(const OfflineAudio& audio, const std::vector<f32>& clip, u32 channels, u32 heldFrames = ~0u)
    {
        auto* engine = static_cast<ma_engine*>(AudioEngine::GetEngine());
        const u32 frames = static_cast<u32>(clip.size() / channels);
        auto config = ::ma_audio_buffer_config_init(ma_format_f32, channels, frames, clip.data(), nullptr);
        config.sampleRate = kOfflineRate;
        ma_audio_buffer buffer;
        EXPECT_EQ(::ma_audio_buffer_init(&config, &buffer), MA_SUCCESS);
        ma_sound sound;
        EXPECT_EQ(::ma_sound_init_from_data_source(engine, &buffer, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH | MA_SOUND_FLAG_NO_DEFAULT_ATTACHMENT, nullptr, &sound),
                  MA_SUCCESS);
        EXPECT_EQ(::ma_node_attach_output_bus(&sound, 0, AudioEngine::GetMasterReverb()->GetNode(), 0), MA_SUCCESS);
        EXPECT_EQ(::ma_sound_start(&sound), MA_SUCCESS);
        const u32 held = std::min(heldFrames, frames);
        auto out = audio.Render(held);
        ::ma_sound_uninit(&sound);
        ::ma_audio_buffer_uninit(&buffer);
        if (held < frames)
        {
            const auto rest = audio.Render(frames - held);
            out.insert(out.end(), rest.begin(), rest.end());
        }
        return out;
    }
} // namespace

class ReverbSpeakerLayout : public ::testing::TestWithParam<u32>
{
};

TEST_P(ReverbSpeakerLayout, TheMasterBusRunsAndReachesEverySpeaker)
{
    const u32 channels = GetParam();
    const OfflineAudio audio(channels);
    ASSERT_TRUE(audio.IsReady());
    ASSERT_NE(AudioEngine::GetMasterReverb(), nullptr) << "no reverb on " << channels << " channels";
    EXPECT_TRUE(AudioEngine::GetStats().ReverbAvailable);

    const auto out = ThroughTheBus(audio, ReferenceClip(channels, kOfflineRate), channels);
    // miniaudio's 5.1 and 7.1 order: front left, front right, centre, LFE, then the surrounds.
    for (u32 c = 0; c < channels; ++c)
    {
        if (channels >= 6 && c == 3)
            EXPECT_EQ(audio.Rms(out, c), 0.0) << "the subwoofer carries no reverb";
        else
            EXPECT_GT(audio.Rms(out, c), 1e-4) << "channel " << c << " of " << channels;
    }
}

// Destroying the last source on the bus leaves its tail to ring out, exactly as if the
// source had stayed attached and fallen silent.
TEST_P(ReverbSpeakerLayout, TheTailOutlivesTheLastSource)
{
    const u32 channels = GetParam();
    const auto clip = ReferenceClip(channels, kOfflineRate); // silent from the middle on
    const auto play = [&](u32 held)
    {
        const OfflineAudio audio(channels);
        return ThroughTheBus(audio, clip, channels, held);
    };
    const auto kept = play(kOfflineRate);
    const auto destroyed = play(kOfflineRate / 2);
    ASSERT_EQ(kept.size(), destroyed.size());
    f32 worst = 0.0f;
    f32 loudest = 0.0f;
    for (sizet i = kept.size() / 2; i < kept.size(); ++i)
    {
        worst = std::max(worst, std::abs(kept[i] - destroyed[i]));
        loudest = std::max(loudest, std::abs(kept[i]));
    }
    EXPECT_GT(loudest, 1e-3f) << "there is a tail to lose";
    EXPECT_LE(worst, 1e-6f);
}

// The same sound on every speaker, as miniaudio plays a mono clip, comes back as wet
// on a surround device as on a stereo one.
TEST_P(ReverbSpeakerLayout, ACentredSoundIsAsWetAsInStereo)
{
    const u32 channels = GetParam();
    constexpr u32 kFrames = kOfflineRate / 2;
    const auto mono = ReferenceClip(1, kFrames);
    const auto wet = [&mono](u32 count) -> f64
    {
        std::vector<f32> clip;
        for (const f32 sample : mono)
            clip.insert(clip.end(), count, sample);
        const OfflineAudio audio(count);
        const auto out = ThroughTheBus(audio, clip, count);
        return audio.Rms(out, 0);
    };
    const f64 stereo = wet(2);
    ASSERT_GT(stereo, 1e-4);
    // Mono folds two partly decorrelated tails into one speaker: up to 3 dB less.
    const f64 difference = 20.0 * std::log10(wet(channels) / stereo);
    EXPECT_LE(difference, 0.1);
    EXPECT_GE(difference, channels == 1 ? -3.5 : -0.1);
}

INSTANTIATE_TEST_SUITE_P(Channels, ReverbSpeakerLayout, ::testing::Values(1u, 2u, 6u, 8u));

// The stereo bus against the algorithm it ran before #2072, built here from the same delay
// line and model. The bus's own output is written to OloEditor/assets/tests/visual/
// ReverbStereo_Bus.wav (git-ignored): this test on another revision of Reverb.cpp writes the
// other side of an A/B.
TEST(ReverbStereo, TheStereoBusIsUnchanged)
{
    const auto clip = ReferenceClip(2, kOfflineRate);
    const OfflineAudio audio(2);
    ASSERT_NE(AudioEngine::GetMasterReverb(), nullptr);
    const auto out = ThroughTheBus(audio, clip, 2);
    const auto evidence = Functional::GetEditorRoot() / "assets" / "tests" / "visual";
    std::filesystem::create_directories(evidence);
    WriteWave(evidence / "ReverbStereo_Bus.wav", out, 2);

    Audio::DSP::DelayLine delay(static_cast<int>(kOfflineRate) + 1);
    delay.SetConfig(2, kOfflineRate);
    delay.SetDelayMs(50);
    Audio::DSP::ReverbModel model(kOfflineRate);
    std::vector<f32> expected(clip.size());
    for (sizet i = 0; i < clip.size(); i += 2)
    {
        expected[i] = delay.PopSample(0);
        expected[i + 1] = delay.PopSample(1);
        delay.PushSample(0, clip[i]);
        delay.PushSample(1, clip[i + 1]);
    }
    model.ProcessReplace(expected.data(), expected.data() + 1, expected.data(), expected.data() + 1, static_cast<i64>(clip.size() / 2), 2);

    f32 worst = 0.0f;
    for (sizet i = 0; i < out.size(); ++i)
        worst = std::max(worst, std::abs(out[i] - expected[i]));
    RecordProperty("largest_difference", std::to_string(worst));
    EXPECT_LE(worst, 1e-7f);
    EXPECT_GT(audio.Loudness(out), 1e-4) << "a silent bus would match nothing";
}

// A source's reverb send reaches the bus whatever the device: the send's splitter
// forced stereo and could not be wired on a mono device.
TEST_P(ReverbSpeakerLayout, ASourcesSendIsHeard)
{
    const u32 channels = GetParam();
    const auto path = WriteSine("send.wav", 440, 0.5f);
    const OfflineAudio audio(channels);
    const auto tail = [&](f32 send) -> f64
    {
        auto source = Ref<AudioSource>::Create(path.string().c_str());
        AudioSourceConfig config;
        config.ReverbSend = send;
        source->SetConfig(config);
        source->Play();
        (void)audio.Render(kOfflineRate); // the clip ends
        return audio.Loudness(audio.Render(kOfflineRate / 4));
    };
    EXPECT_LT(tail(0.0f), 1e-6);
    EXPECT_GT(tail(1.0f), 1e-4) << "no tail on " << channels << " channels";
}
