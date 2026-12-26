// OLO_TEST_LAYER: unit
//
// Ambience beds (#1756): many equal small sources summed into one level and one
// direction, weather turned into wind and precipitation levels, and the player
// that moves the beds without steps. Levels are measured on the rendered mix of a
// device-free engine.
#include "OloEnginePCH.h"

#include "OfflineAudio.h"

#include "OloEngine/Audio/Ambience/AmbientBeds.h"
#include "OloEngine/Audio/Ambience/AmbientField.h"
#include "OloEngine/Audio/Ambience/WeatherAmbience.h"
#include "OloEngine/Audio/AudioSource.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <limits>

using namespace OloEngine; // NOLINT(google-build-using-namespace)
using namespace OloEngine::Audio;
using namespace OloEngine::Tests;

namespace
{
    f64 Decibels(f64 ratio)
    {
        return 20.0 * std::log10(std::max(ratio, 1e-12));
    }

    constexpr AmbientFalloff kNoAir{ 10.0f, 0.0f, 100.0f };
} // namespace

// ── AmbientField ────────────────────────────────────────────────────────────

TEST(AmbientField, EqualSourcesAddInPowerAndFallWithTheSquareOfDistance)
{
    const auto level = [](f32 distance, f32 strength)
    {
        AmbientField field(AmbientListener{}, kNoAir);
        field.Add({ 0.0f, 0.0f, -distance }, strength);
        return field.Resolve().Level;
    };
    // Far below full, the level is the amplitude: 6 dB per doubling of distance.
    EXPECT_NEAR(Decibels(level(400.0f, 1.0f) / level(200.0f, 1.0f)), -6.02, 0.05);
    EXPECT_NEAR(Decibels(level(400.0f, 4.0f) / level(400.0f, 1.0f)), 6.02, 0.05) << "four guests are twice the amplitude of one";
    EXPECT_NEAR(level(3.0f, 1.0f), level(10.0f, 1.0f), 1e-6f) << "nothing grows inside the reference distance";
    EXPECT_NEAR(level(10.0f, 100.0f), 0.84f, 0.01f) << "full strength at the reference distance";
    EXPECT_LE(level(10.0f, 1.0e6f), 1.0f) << "a crowd never exceeds its clip";

    AmbientField one(AmbientListener{}, kNoAir);
    one.Add({ 0.0f, 0.0f, -50.0f }, 200.0f);
    AmbientField many(AmbientListener{}, kNoAir);
    for (u32 i = 0; i < 200; ++i)
        many.Add({ 0.0f, 0.0f, -50.0f }, 1.0f);
    EXPECT_NEAR(one.Resolve().Level, many.Resolve().Level, 1e-4f) << "one queue of 200 is 200 queues of one";
}

TEST(AmbientField, AirTakesItsShareOverDistance)
{
    AmbientField dry(AmbientListener{}, kNoAir);
    AmbientField air(AmbientListener{}, AmbientFalloff{ 10.0f, 6.0f, 100.0f });
    const f32 ratio = air.Add({ 1000.0f, 0.0f, 0.0f }, 1.0f) / dry.Add({ 1000.0f, 0.0f, 0.0f }, 1.0f);
    EXPECT_NEAR(10.0 * std::log10(ratio), -6.0, 0.05);
}

TEST(AmbientField, DirectionFollowsTheListenersHeadAndACrowdAllAroundHasNone)
{
    // Looking along +X, so world +Z is to the right.
    const AmbientListener turned{ .Position = { 5.0f, 0.0f, 0.0f }, .Forward = { 1.0f, 0.0f, 0.0f } };
    AmbientField field(turned, kNoAir);
    field.Add({ 5.0f, 0.0f, 80.0f }, 1.0f);
    const auto right = field.Resolve();
    EXPECT_NEAR(right.Direction.x, 1.0f, 1e-4f);
    EXPECT_NEAR(right.Focus, 1.0f, 1e-4f) << "one place is a point";

    AmbientField ahead(turned, kNoAir);
    ahead.Add({ 85.0f, 0.0f, 0.0f }, 1.0f);
    EXPECT_NEAR(ahead.Resolve().Direction.z, -1.0f, 1e-4f);

    AmbientField around(turned, kNoAir);
    for (const f32 side : { -80.0f, 80.0f })
        around.Add({ 5.0f, 0.0f, side }, 1.0f);
    EXPECT_NEAR(around.Resolve().Focus, 0.0f, 1e-4f);

    AmbientField beneath(turned, kNoAir);
    beneath.Add({ 5.0f, 0.0f, 0.5f }, 1.0f);
    EXPECT_LT(beneath.Resolve().Focus, 0.1f) << "right on top of a source it is all around, not to one side";

    // Straight up or down with the world's up: Up has no part across Forward.
    for (const f32 vertical : { -1.0f, 1.0f })
    {
        const AmbientListener ears{ .Forward = { 0.0f, vertical, 0.0f } };
        AmbientField faced(ears, kNoAir);
        faced.Add({ 0.0f, 80.0f * vertical, 0.0f }, 1.0f);
        EXPECT_NEAR(faced.Resolve().Direction.z, -1.0f, 1e-4f) << "what is looked at is ahead, not above";
        AmbientField beside(ears, kNoAir);
        beside.Add({ 80.0f, 0.0f, 0.0f }, 1.0f);
        EXPECT_NEAR(beside.Resolve().Direction.x, 1.0f, 1e-4f);
    }
}

TEST(AmbientField, NonsenseContributesNothing)
{
    AmbientField field(AmbientListener{}, kNoAir);
    constexpr f32 kNaN = std::numeric_limits<f32>::quiet_NaN();
    EXPECT_EQ(field.Add({ kNaN, 0.0f, 0.0f }, 1.0f), 0.0f);
    EXPECT_EQ(field.Add({ 1.0f, 0.0f, 0.0f }, kNaN), 0.0f);
    EXPECT_EQ(field.Add({ 1.0f, 0.0f, 0.0f }, -3.0f), 0.0f);
    EXPECT_EQ(field.Resolve().Level, 0.0f);
    EXPECT_EQ(field.Resolve().Focus, 0.0f);
}

// ── WeatherAmbience ─────────────────────────────────────────────────────────

TEST(WeatherAmbience, WindGrowsWithSpeedAndHeight)
{
    f32 last = -1.0f;
    for (const f32 speed : { 0.0f, 2.0f, 5.0f, 10.0f, 18.0f })
    {
        const f32 level = WeatherLevels({ .WindMetresPerSecond = speed }).Wind;
        EXPECT_GT(level, last) << speed << " m/s";
        last = level;
    }
    EXPECT_NEAR(last, 1.0f, 1e-4f) << "a gale at 10 m is full";
    EXPECT_NEAR(WindExposure(10.0f), 1.0f, 1e-4f);
    EXPECT_NEAR(WindExposure(1.7f), 0.63f, 0.01f) << "sheltered at head height";
    EXPECT_NEAR(WindExposure(5000.0f), 1.5f, 1e-4f);
    EXPECT_NEAR(WindExposure(-20.0f), WindExposure(1.7f), 1e-6f) << "a camera under the terrain is on the ground";
    EXPECT_EQ(WeatherLevels({ .WindMetresPerSecond = 6.0f, .GustMetresPerSecond = 6.5f }).Gusts, 0.0f) << "a steady breeze does not whistle";
    EXPECT_GT(WeatherLevels({ .WindMetresPerSecond = 6.0f, .GustMetresPerSecond = 15.0f }).Gusts, 0.0f);
    EXPECT_EQ(WeatherLevels({ .WindMetresPerSecond = std::numeric_limits<f32>::quiet_NaN() }).Wind, 0.0f);
}

TEST(WeatherAmbience, TheScenesWeatherSettingsAreWhatIsHeard)
{
    auto scene = Scene::Create();
    auto& wind = scene->GetWindSettings();
    auto& precipitation = scene->GetPrecipitationSettings();
    wind.Enabled = false;
    precipitation.Enabled = false;
    precipitation.Intensity = 0.8f;
    const auto calm = ReadSceneWeather(*scene);
    EXPECT_EQ(calm.WindMetresPerSecond, 0.0f);
    EXPECT_EQ(calm.Snow + calm.Rain, 0.0f) << "a disabled setting makes no sound";

    wind.Enabled = true;
    wind.Speed = 8.0f;
    wind.GustStrength = 0.5f;
    precipitation.Enabled = true;
    precipitation.Type = PrecipitationType::Snow;
    const auto snow = ReadSceneWeather(*scene);
    EXPECT_FLOAT_EQ(snow.WindMetresPerSecond, 8.0f);
    EXPECT_FLOAT_EQ(snow.GustMetresPerSecond, 12.0f);
    EXPECT_FLOAT_EQ(snow.Snow, 0.8f);
    EXPECT_EQ(snow.Rain, 0.0f);
    precipitation.Type = PrecipitationType::Rain;
    EXPECT_FLOAT_EQ(ReadSceneWeather(*scene).Rain, 0.8f);
    precipitation.Type = PrecipitationType::Sleet;
    EXPECT_FLOAT_EQ(ReadSceneWeather(*scene).Rain, 0.4f);
    EXPECT_FLOAT_EQ(ReadSceneWeather(*scene).Snow, 0.4f);
}

// ── AudioSource, as the beds use it ─────────────────────────────────────────

// A volume set once per frame must not step the waveform: every step is a click.
TEST(AudioSourceVolume, AChangeRampsInsteadOfStepping)
{
    const auto path = WriteSine("ramp.wav", 100, 0.8f);
    const OfflineAudio audio;
    auto source = Ref<AudioSource>::Create(path.string().c_str());
    AudioSourceConfig config;
    config.Looping = true;
    config.VolumeMultiplier = 0.9f;
    source->SetConfig(config);
    source->Play();
    const auto before = audio.Render(kOfflineRate / 4 + 120); // a quarter second and a quarter cycle
    source->SetVolume(0.05f);
    const auto mix = audio.Render(4096);
    // A step would be between the last sample before the change and the first one after it.
    f32 last = before[before.size() - 2];
    ASSERT_GT(std::abs(last), 0.7f) << "the change comes at a peak, where a step is largest";
    f32 step = 0.0f;
    for (sizet i = 0; i < mix.size(); i += 2)
    {
        step = std::max(step, std::abs(mix[i] - last));
        last = mix[i];
    }
    // The sine itself moves by at most 0.72 x 2 pi x 100 / 48000 a sample.
    EXPECT_LT(step, 0.012f);
    EXPECT_LT(audio.Rms(std::span(mix).last(1024), 0), 0.05) << "and it arrives";
}

// The ramp is longer than a block of the mixer, so it spans several. It must stop at its
// target: one that runs on past zero turns the wave over and snaps back, which is a click.
TEST(AudioSourceVolume, AFadeToSilenceStopsAtSilence)
{
    const auto path = WriteSine("fade.wav", 100, 0.8f);
    for (const u32 block : { 256u, 480u, 800u })
    {
        const OfflineAudio audio;
        auto source = Ref<AudioSource>::Create(path.string().c_str());
        AudioSourceConfig config;
        config.Looping = true;
        source->SetConfig(config);
        source->Play();
        (void)audio.Render(kOfflineRate / 4); // whole cycles
        source->SetVolume(0.0f);
        std::vector<f32> mix;
        while (mix.size() < sizet{ 2 } * 4096)
        {
            const auto next = audio.Render(block);
            mix.insert(mix.end(), next.begin(), next.end());
        }
        f32 lowest = 1.0f;
        f32 highest = 0.0f;
        for (sizet frame = 0; frame < mix.size() / 2; ++frame)
        {
            const f32 sine = 0.8f * static_cast<f32>(std::sin(2.0 * std::numbers::pi * 100.0 * static_cast<f64>(frame) / kOfflineRate));
            if (std::abs(sine) < 0.2f)
                continue; // too small to divide by
            const f32 gain = mix[2 * frame] / sine;
            lowest = std::min(lowest, gain);
            highest = std::max(highest, gain);
        }
        EXPECT_GE(lowest, -1e-3f) << "blocks of " << block;
        EXPECT_GT(highest, 0.8f) << "it starts from where it was";
        EXPECT_EQ(audio.Rms(std::span(mix).last(1024), 0), 0.0) << "and it arrives";
    }
}

TEST(AudioSourceListenerRelative, PlacementPansWithoutChangingTheLoudness)
{
    const auto path = WriteSine("bed.wav", 480, 0.5f);
    const OfflineAudio audio;
    auto source = Ref<AudioSource>::Create(path.string().c_str());
    AudioSourceConfig config;
    config.Looping = true;
    config.VolumeMultiplier = 0.5f;
    source->SetConfig(config);

    const auto listen = [&](const glm::vec3& direction, f32 focus)
    {
        source->SetListenerRelative(direction, focus);
        if (!source->IsPlaying())
            source->Play();
        (void)audio.Render(4800); // let the ramps finish
        return audio.Render(4800);
    };
    const auto diffuse = listen({ 1.0f, 0.0f, 0.0f }, 0.0f);
    EXPECT_NEAR(audio.Rms(diffuse, 0), audio.Rms(diffuse, 1), 1e-4) << "no focus, no side";
    EXPECT_NEAR(audio.Loudness(diffuse), 0.25 / std::numbers::sqrt2, 2e-3);

    const auto right = listen({ 1.0f, 0.0f, 0.0f }, 1.0f);
    EXPECT_GT(audio.Rms(right, 1), 4.0 * audio.Rms(right, 0));
    const auto left = listen({ -1.0f, 0.0f, 0.0f }, 1.0f);
    EXPECT_GT(audio.Rms(left, 0), 4.0 * audio.Rms(left, 1));

    for (const f32 focus : { 0.3f, 0.7f, 1.0f })
    {
        for (f32 turn = 0.0f; turn < 6.2f; turn += 0.4f)
        {
            const auto mix = listen({ std::sin(turn), 0.0f, -std::cos(turn) }, focus);
            EXPECT_NEAR(Decibels(audio.Loudness(mix) / audio.Loudness(diffuse)), 0.0, 0.1) << "focus " << focus << " turn " << turn;
        }
    }
}

// The same promise on every layout a device can report. A mono device pans nothing, so
// there is nothing to make up for.
TEST(AudioSourceListenerRelative, TheLoudnessHoldsOnEverySpeakerLayout)
{
    const auto path = WriteSine("bed.wav", 480, 0.5f);
    for (const u32 channels : { 1u, 2u, 6u, 8u })
    {
        const OfflineAudio audio(channels);
        ASSERT_TRUE(audio.IsReady());
        auto source = Ref<AudioSource>::Create(path.string().c_str());
        AudioSourceConfig config;
        config.Looping = true;
        config.VolumeMultiplier = 0.25f;
        source->SetConfig(config);
        const auto level = [&](const glm::vec3& direction, f32 focus)
        {
            source->SetListenerRelative(direction, focus);
            if (!source->IsPlaying())
                source->Play();
            (void)audio.Render(4800); // let the ramps finish
            return audio.Loudness(audio.Render(4800));
        };
        const f64 diffuse = level({ 0.0f, 0.0f, -1.0f }, 0.0f);
        EXPECT_NEAR(diffuse, 0.125 / std::numbers::sqrt2, 1e-3) << channels << " channels";
        for (const f32 focus : { 0.5f, 1.0f })
        {
            for (const glm::vec3& direction : { glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(-0.7071f, 0.0f, -0.7071f) })
            {
                EXPECT_NEAR(Decibels(level(direction, focus) / diffuse), 0.0, 0.1)
                    << channels << " channels, focus " << focus << ", direction " << direction.x << ' ' << direction.y << ' ' << direction.z;
            }
        }
    }
}

// Nor on the way: the loss and what makes up for it must move together. Every window is one
// whole cycle of the clip.
TEST(AudioSourceListenerRelative, TheLoudnessHoldsWhileABedMovesAhead)
{
    const auto path = WriteSine("bed.wav", 480, 0.5f);
    const OfflineAudio audio;
    auto source = Ref<AudioSource>::Create(path.string().c_str());
    AudioSourceConfig config;
    config.Looping = true;
    config.VolumeMultiplier = 0.25f;
    source->SetConfig(config);
    source->SetListenerRelative({ 0.0f, 0.0f, -1.0f }, 0.0f);
    source->Play();
    (void)audio.Render(4800);
    const f64 diffuse = audio.Loudness(audio.Render(4800));
    source->SetListenerRelative({ 0.0f, 0.0f, -1.0f }, 1.0f);
    const auto mix = audio.Render(4800);
    for (sizet at = 0; at < mix.size(); at += 200)
        EXPECT_NEAR(Decibels(audio.Loudness(std::span(mix).subspan(at, 200)) / diffuse), 0.0, 0.1) << "frame " << at / 2;
}

// A listener's cone is for sounds in the world. A bed is around the head.
TEST(AudioSourceListenerRelative, AListenersConeDoesNotMuteABed)
{
    const auto path = WriteSine("bed.wav", 480, 0.5f);
    const OfflineAudio audio;
    AudioEngine::SetListenerCone(1.0f, 1.0f, 0.0f);
    auto source = Ref<AudioSource>::Create(path.string().c_str());
    AudioSourceConfig config;
    config.Looping = true;
    config.VolumeMultiplier = 0.25f;
    source->SetConfig(config);
    source->SetListenerRelative({ 0.0f, 0.0f, 1.0f }, 1.0f); // behind
    source->Play();
    (void)audio.Render(4800);
    EXPECT_NEAR(audio.Loudness(audio.Render(4800)), 0.125 / std::numbers::sqrt2, 1e-3);
}

// What the caller sets is heard in the very next offline read, not one buffer later.
TEST(AudioEngineOffline, ANewListenerConeIsHeardInTheNextRead)
{
    const auto path = WriteSine("cone.wav", 480, 0.5f);
    const auto firstRead = [&path](bool narrow)
    {
        const OfflineAudio audio;
        auto source = Ref<AudioSource>::Create(path.string().c_str());
        AudioSourceConfig config;
        config.Looping = true;
        config.Spatialization = true;
        config.MinDistance = 5.0f;
        source->SetConfig(config);
        source->SetPosition({ 0.0f, 0.0f, 5.0f }); // behind the listener
        source->Play();
        if (narrow)
            AudioEngine::SetListenerCone(1.0f, 1.0f, 0.0f);
        return audio.Loudness(audio.Render(4800));
    };
    EXPECT_GT(firstRead(false), 0.05) << "control: heard without a cone";
    EXPECT_LT(firstRead(true), 1e-4);
}

// ── AmbientBeds ─────────────────────────────────────────────────────────────

TEST(AmbientBeds, ABedFileIsReadWholeOrRefusedWithTheReason)
{
    std::string error;
    const auto beds = ParseAmbientBeds("Beds:\n  - {Name: Wind, Clip: a.wav, GainDb: -6, AttackSeconds: 0.5, ReleaseSeconds: 2, Priority: 0.2}\n  - {Name: Rain, Clip: b.wav}\n", error);
    ASSERT_TRUE(beds) << error;
    ASSERT_EQ(beds->Num(), 2);
    EXPECT_EQ((*beds)[0].Name.ToView(), "Wind");
    EXPECT_FLOAT_EQ((*beds)[0].GainDb, -6.0f);
    EXPECT_FLOAT_EQ((*beds)[0].ReleaseSeconds, 2.0f);
    EXPECT_FLOAT_EQ((*beds)[1].GainDb, AmbientBedDefinition{}.GainDb) << "a missing field keeps its default";

    const std::pair<const char*, const char*> refused[] = {
        { "", "no Beds list" },
        { "Beds: 3", "no Beds list" },
        { "Beds:\n  - {Name: Wind}", "needs a Name and a Clip" },
        { "Beds:\n  - {Name: Wind, Clip: a.wav}\n  - {Name: Wind, Clip: b.wav}", "two beds are named Wind" },
        { "Beds:\n  - {Name: Wind, Clip: a.wav, GainDb: .nan}", "GainDb" },
        { "Beds:\n  - {Name: Wind, Clip: a.wav, GainDb: 6}", "GainDb" },
        { "Beds:\n  - {Name: Wind, Clip: a.wav, AttackSeconds: soon}", "AttackSeconds" },
        { "Beds: [", "" },
    };
    for (const auto& [yaml, reason] : refused)
    {
        error.clear();
        EXPECT_FALSE(ParseAmbientBeds(yaml, error)) << yaml;
        EXPECT_FALSE(error.empty()) << yaml;
        EXPECT_NE(error.find(reason), std::string::npos) << error;
    }
}

class AmbientBedsMix : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        const auto clip = WriteSine("bed.wav", 480, 0.5f);
        m_Directory = clip.parent_path();
        ASSERT_TRUE(m_Audio.IsReady());
        TArray<AmbientBedDefinition> beds;
        for (const char* name : { "Wind", "Crowd" })
        {
            AmbientBedDefinition bed;
            bed.Name = FString(name);
            bed.Clip = FString("bed.wav");
            bed.GainDb = -6.0f;
            bed.AttackSeconds = 0.2f;
            bed.ReleaseSeconds = 0.4f;
            beds.Add(bed);
        }
        ASSERT_TRUE(m_Beds.Open(std::move(beds), m_Directory));
    }

    // One displayed frame: move the beds, then render what it sounds like.
    std::vector<f32> Frame()
    {
        m_Beds.Update(1.0f / 60.0f);
        return m_Audio.Render(kOfflineRate / 60);
    }

    // Declared first: the beds' sources must go before the engine does.
    OfflineAudio m_Audio;
    AmbientBeds m_Beds;
    std::filesystem::path m_Directory;
};

TEST_F(AmbientBedsMix, ASilentBedHoldsNoVoiceAndAnAudibleOneHoldsOne)
{
    for (u32 i = 0; i < 30; ++i)
        (void)Frame();
    EXPECT_EQ(m_Beds.PlayingCount(), 0u);
    EXPECT_EQ(VoiceManager::Get().GetStats().Playing, 0u);

    m_Beds.SetTarget(m_Beds.Find("Crowd"), { .Level = 0.8f });
    (void)Frame();
    EXPECT_EQ(VoiceManager::Get().GetStats().Playing, 1u) << "it is heard on the frame it is asked for";
    for (u32 i = 0; i < 120; ++i)
        (void)Frame();
    EXPECT_NEAR(m_Beds.GetGain(m_Beds.Find("Crowd")), 0.8f * 0.501f, 0.002f);
    EXPECT_NEAR(m_Audio.Loudness(Frame()), 0.8 * 0.501 * 0.5 / std::numbers::sqrt2, 0.003) << "what is reported is what is rendered";

    m_Beds.SetTarget(m_Beds.Find("Crowd"), {});
    u32 frames = 0;
    while (m_Beds.PlayingCount() > 0 && frames < 600)
    {
        (void)Frame();
        ++frames;
    }
    EXPECT_LT(frames, 300u) << "gone within five seconds";
    EXPECT_EQ(VoiceManager::Get().GetStats().Playing, 0u);
    EXPECT_EQ(VoiceManager::Get().GetStats().Virtual, 0u);
}

TEST_F(AmbientBedsMix, ACrossfadeNeitherStepsNorDips)
{
    const i32 wind = m_Beds.Find("Wind");
    const i32 crowd = m_Beds.Find("Crowd");
    m_Beds.SetTarget(wind, { .Level = 1.0f });
    for (u32 i = 0; i < 120; ++i)
        (void)Frame();
    m_Beds.SetTarget(wind, {});
    m_Beds.SetTarget(crowd, { .Level = 1.0f });
    f32 lastWind = m_Beds.GetGain(wind);
    f32 lastCrowd = 0.0f;
    f64 lastLoud = m_Audio.Loudness(Frame());
    for (u32 i = 0; i < 120; ++i)
    {
        const auto mix = Frame();
        EXPECT_LE(m_Beds.GetGain(wind), lastWind) << "one way down";
        EXPECT_GE(m_Beds.GetGain(crowd), lastCrowd) << "one way up";
        lastWind = m_Beds.GetGain(wind);
        lastCrowd = m_Beds.GetGain(crowd);
        const f64 loud = m_Audio.Loudness(mix);
        EXPECT_LT(std::abs(Decibels(loud / lastLoud)), 1.5) << "frame " << i;
        lastLoud = loud;
    }
}

TEST_F(AmbientBedsMix, AClipThatIsMissingSilencesOnlyItsOwnBed)
{
    TArray<AmbientBedDefinition> definitions;
    AmbientBedDefinition good;
    good.Name = FString("Good");
    good.Clip = FString("bed.wav");
    AmbientBedDefinition bad = good;
    bad.Name = FString("Bad");
    bad.Clip = FString("not-there.wav");
    definitions.Add(bad);
    definitions.Add(good);
    EXPECT_FALSE(m_Beds.Open(std::move(definitions), m_Directory)) << "the caller is told";
    m_Beds.SetTarget(m_Beds.Find("Bad"), { .Level = 1.0f });
    m_Beds.SetTarget(m_Beds.Find("Good"), { .Level = 1.0f });
    for (u32 i = 0; i < 60; ++i)
        (void)Frame();
    EXPECT_EQ(m_Beds.PlayingCount(), 1u);
    EXPECT_GT(m_Audio.Loudness(Frame()), 0.1);
}
