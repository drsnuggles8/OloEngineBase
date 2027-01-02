// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// The resort's sound (#1756), heard on the kestrel.cp1.guests fixture through a
// device-free audio engine: nothing plays, every level is measured. Zooming from
// the massif to a busy lift station fades machinery and murmur in one way only;
// twenty thousand guests take no more voices than there are beds; a lift that
// stops is heard stopping at once; a paused world and days that are skipped are silent;
// and listening changes nothing the digest covers.
//
// The runs write what they rendered to OloEditor/assets/tests/visual/
// KestrelResortSound_*.wav (git-ignored), for a person to listen to, and the
// zoom's levels to KestrelResortSound_Zoom.csv.

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Network/KestrelPisteNetworkComponent.h"
#include "Kestrel/Presentation/GroomingVisuals.h"
#include "Kestrel/Presentation/ResortSound.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Research/KestrelResearchComponent.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Audio/Ambience/AmbientBeds.h"
#include "OloEngine/Audio/AudioEngine.h"
#include "OloEngine/Audio/VoiceManager.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace RS = ResortSound;

    namespace
    {
        constexpr f32 kFixedStep = 1.0f / 60.0f;
        constexpr u32 kRate = 48'000;
        constexpr u32 kFrameSamples = kRate / 60;

        f64 Decibels(f64 value)
        {
            return 20.0 * std::log10(std::max(value, 1e-9));
        }

        f64 Rms(std::span<const f32> samples)
        {
            f64 sum = 0.0;
            for (const f32 sample : samples)
                sum += static_cast<f64>(sample) * sample;
            return std::sqrt(sum / static_cast<f64>(std::max<sizet>(samples.size(), 1)));
        }

        // What was rendered, as a 16-bit stereo WAV.
        void WriteWav(const std::string& name, std::span<const f32> stereo)
        {
            static_assert(std::endian::native == std::endian::little);
            const auto directory = RepositoryRoot() / "OloEditor" / "assets" / "tests" / "visual";
            std::filesystem::create_directories(directory);
            std::ofstream out(directory / ("KestrelResortSound_" + name + ".wav"), std::ios::binary);
            const auto put = [&out]<typename T>(T value)
            { out.write(reinterpret_cast<const char*>(&value), sizeof(value)); };
            const u32 bytes = static_cast<u32>(stereo.size() * sizeof(i16));
            out << "RIFF";
            put(36u + bytes);
            out << "WAVEfmt ";
            put(16u);
            put(u16{ 1 });
            put(u16{ 2 });
            put(kRate);
            put(kRate * 4u);
            put(u16{ 4 });
            put(u16{ 16 });
            out << "data";
            put(bytes);
            for (const f32 sample : stereo)
                put(static_cast<i16>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 32'767.0f)));
        }

        Audio::AmbientListener LookingAt(const glm::vec3& eye, const glm::vec3& target)
        {
            return { eye, glm::normalize(target - eye), { 0.0f, 1.0f, 0.0f } };
        }

        class ResortSoundTest : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                Audio::VoiceManager::Get().Reset();
                ASSERT_TRUE(AudioEngine::Init({ .Offline = true, .Channels = 2, .SampleRate = kRate }));
            }
            void TearDown() override
            {
                // The scene owns the beds, and their sources must go before the engine.
                m_Scene.Reset();
                AudioEngine::Shutdown();
                Audio::VoiceManager::Get().Reset();
            }

            // A rung of the guest ladder, on a slope so that the stations stand on the
            // ground, simulated to `minute` of the first day.
            void Open(const std::string& rung, u32 minute)
            {
                const auto load = [](const char* name)
                {
                    std::ifstream input(ProjectDirectory() / "Fixtures" / name);
                    return nlohmann::json::parse(input);
                };
                const auto fixture = load("cp1-guests.json");
                const auto ladder = load("cp1-guests-ladder.json").at("configurations");
                const auto found = std::ranges::find_if(ladder, [&rung](const auto& entry)
                                                        { return entry.at("id") == rung; });
                ASSERT_NE(found, ladder.end());
                auto configuration = *found;
                configuration["data"]["slope_percent"] = 25u;
                m_Scene = PrepareGameFixtureScene(fixture, configuration, 42);
                while (Clock::Now(*m_Scene) < 60ull * minute)
                    m_Scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
                Clock::Find(*m_Scene)->Pacing.Speed = 1;
                auto& wind = m_Scene->GetWindSettings();
                wind.Enabled = true;
                wind.Speed = 5.0f;
                wind.GustStrength = 0.6f;
                m_Scene->GetPrecipitationSettings().Enabled = false;
                RS::Refresh(*m_Scene, m_Map);
            }

            // One displayed frame, appended to `mix`.
            void Frame(const Audio::AmbientListener& listener, std::vector<f32>& mix)
            {
                RS::Present(*m_Scene, listener, kFixedStep);
                const sizet at = mix.size();
                mix.resize(at + 2 * kFrameSamples);
                ASSERT_TRUE(AudioEngine::RenderOffline(std::span(mix).subspan(at)));
            }

            std::vector<f32> Hold(const Audio::AmbientListener& listener, f32 seconds)
            {
                std::vector<f32> mix;
                for (u32 i = 0; i < static_cast<u32>(seconds * 60.0f); ++i)
                    Frame(listener, mix);
                return mix;
            }

            [[nodiscard]] f32 Gain(RS::Bed bed) const
            {
                const auto* beds = RS::Beds(*m_Scene);
                return beds ? beds->GetGain(beds->Find(RS::NameOf(bed))) : 0.0f;
            }

            // The bottom station of the lift with the longest queue.
            [[nodiscard]] glm::vec3 BusiestStation() const
            {
                const Lifts::Lift* busiest = nullptr;
                for (const auto& lift : Lifts::Find(*m_Scene)->Operated)
                {
                    if (!busiest || lift.QueueLength() > busiest->QueueLength())
                        busiest = &lift;
                }
                EXPECT_NE(busiest, nullptr);
                EXPECT_GT(busiest->QueueLength(), 0u) << "the fixture has a queue";
                return m_Map.Lifts.at(busiest->Id).Bottom;
            }

            Ref<Scene> m_Scene;
            RS::SoundMap m_Map;
        };
    } // namespace

    // Acceptance 1 of #1756, as far as it can be measured.
    TEST_F(ResortSoundTest, ZoomingFromTheMassifToABusyStationCrossfadesWithoutPumping)
    {
        ASSERT_NO_FATAL_FAILURE(Open("guests-1k", 12 * 60 + 30));
        const glm::vec3 station = BusiestStation();
        const glm::vec3 look = station + glm::vec3(0.0f, 2.0f, 0.0f);
        const glm::vec3 back = glm::normalize(glm::vec3(0.35f, 0.75f, 0.6f));
        constexpr f32 kFar = 3'000.0f;
        constexpr f32 kNear = 20.0f; // the strategy camera's closest

        std::vector<f32> mix = Hold(LookingAt(look + back * kFar, look), 3.0f);
        const f64 massif = Rms(std::span(mix).last(2 * kRate));
        const f32 farWind = Gain(RS::Bed::Wind);

        std::string log = "second,distance_m,mix_db";
        for (u32 bed = 0; bed < RS::kBedCount; ++bed)
            log += std::format(",{}_db", RS::NameOf(static_cast<RS::Bed>(bed)));
        log += ",voices\n";

        // Four seconds of zoom, the distance falling at a constant ratio like the wheel's, then settle.
        constexpr u32 kZoomFrames = 240;
        f32 lastCrowd = Gain(RS::Bed::Crowd);
        f32 lastMotor = Gain(RS::Bed::LiftMotor);
        f64 total = 0.0;     // the beds' summed power, in dB
        f64 wandering = 0.0; // its ups and downs, added up
        f64 first = 0.0;
        for (u32 i = 0; i < kZoomFrames + 180; ++i)
        {
            const f32 part = std::min(static_cast<f32>(i) / kZoomFrames, 1.0f);
            const f32 distance = kFar * std::pow(kNear / kFar, part);
            Frame(LookingAt(look + back * distance, look), mix);

            EXPECT_GE(Gain(RS::Bed::Crowd), lastCrowd * 0.999f) << "the murmur only rises, frame " << i;
            EXPECT_GE(Gain(RS::Bed::LiftMotor), lastMotor * 0.999f) << "the motor only rises, frame " << i;
            lastCrowd = Gain(RS::Bed::Crowd);
            lastMotor = Gain(RS::Bed::LiftMotor);

            f64 power = 0.0;
            for (u32 bed = 0; bed < RS::kBedCount; ++bed)
                power += std::pow(static_cast<f64>(Gain(static_cast<RS::Bed>(bed))), 2.0);
            const f64 now = 10.0 * std::log10(std::max(power, 1e-12));
            if (i == 0)
                first = now;
            else
            {
                EXPECT_LT(std::abs(now - total), 1.0) << "a step at frame " << i;
                wandering += std::abs(now - total);
            }
            total = now;

            if (i % 6 == 0)
            {
                log += std::format("{:.2f},{:.1f},{:.2f}", static_cast<f32>(i) / 60.0f, distance, Decibels(Rms(std::span(mix).last(12 * 2 * kFrameSamples))));
                for (u32 bed = 0; bed < RS::kBedCount; ++bed)
                    log += std::format(",{:.1f}", Decibels(Gain(static_cast<RS::Bed>(bed))));
                log += std::format(",{}\n", Audio::VoiceManager::Get().GetStats().Playing);
            }
        }
        // A pure rise travels exactly its own height. One dip on the way (the wind drops
        // before the station is loud) travels twice its depth more; pumping travels far more.
        EXPECT_LT(wandering - std::abs(total - first), 6.0) << "the level goes up and down on the way in";
        EXPECT_LT(Gain(RS::Bed::Wind), 0.7f * farWind) << "sheltered near the ground";
        const f64 close = Rms(std::span(mix).last(2 * kRate));
        EXPECT_GT(Decibels(close / massif), 3.0) << "a busy station is louder than the massif";

        f32 peak = 0.0f;
        for (const f32 sample : mix)
            peak = std::max(peak, std::abs(sample));
        EXPECT_LT(peak, 0.9f) << "headroom for single sounds on top";
        RecordProperty("massif_db", std::format("{:.1f}", Decibels(massif)));
        RecordProperty("station_db", std::format("{:.1f}", Decibels(close)));
        RecordProperty("wandering_db", std::format("{:.2f}", wandering - std::abs(total - first)));
        RecordProperty("peak", std::format("{:.3f}", peak));

        WriteWav("Zoom", mix);
        std::ofstream(RepositoryRoot() / "OloEditor" / "assets" / "tests" / "visual" / "KestrelResortSound_Zoom.csv", std::ios::binary) << log;
    }

    // Acceptance 2 of #1756. The population changes the levels, never the voices.
    TEST_F(ResortSoundTest, TwentyThousandGuestsTakeNoMoreVoicesThanThereAreBeds)
    {
        ASSERT_NO_FATAL_FAILURE(Open("guests-20k", 12 * 60));
        const auto* guests = Guests::Find(*m_Scene);
        ASSERT_NE(guests, nullptr);
        ASSERT_GE(Guests::CensusOf(*guests).Present, 20'000u);
        // Everything at once: storm, snow and rain are heard with the busiest station.
        m_Scene->GetWindSettings().Speed = 15.0f;
        auto& precipitation = m_Scene->GetPrecipitationSettings();
        precipitation.Enabled = true;
        precipitation.Type = PrecipitationType::Sleet;
        precipitation.Intensity = 1.0f;

        const glm::vec3 station = BusiestStation();
        const auto mix = Hold(LookingAt(station + glm::vec3(15.0f, 12.0f, 25.0f), station), 4.0f);
        const auto stats = Audio::VoiceManager::Get().GetStats();
        EXPECT_LE(stats.Playing + stats.Virtual, RS::kBedCount);
        EXPECT_LT(stats.Playing, stats.MaxVoices / 2) << "the rest of the budget is for single sounds";
        EXPECT_EQ(stats.Virtual, 0u) << "no bed had to wait for a voice";
        EXPECT_GE(stats.Playing, 7u) << "wind, gusts, snow, rain, crowd, skis and lifts are all there";
        RecordProperty("voices", std::to_string(stats.Playing));
        RecordProperty("guests", std::to_string(Guests::CensusOf(*guests).Present));
        WriteWav("BusyStorm", mix);
    }

    TEST_F(ResortSoundTest, ALiftThatStopsIsHeardStoppingAtOnceAndRunsUpAgain)
    {
        ASSERT_NO_FATAL_FAILURE(Open("guests-1k", 12 * 60 + 30));
        const glm::vec3 station = BusiestStation();
        const auto listener = LookingAt(station + glm::vec3(10.0f, 12.0f, 20.0f), station);
        std::vector<f32> mix = Hold(listener, 3.0f);
        const f32 running = Gain(RS::Bed::LiftMotor);
        const f32 sheaves = Gain(RS::Bed::LiftSheaves);
        ASSERT_GT(running, 0.05f);
        const auto* beds = RS::Beds(*m_Scene);
        // A faster type of lift hums higher.
        const f32 pitch = beds->GetState(beds->Find("LiftMotor")).TargetPitch;

        auto& lifts = Lifts::Ensure(*m_Scene);
        const auto operators = [&lifts](Lifts::StaffingPolicy policy, u32 limit)
        {
            lifts.Staffing = policy;
            lifts.OperatorLimit = limit;
            lifts.Roster.Valid = false;
        };
        operators(Lifts::StaffingPolicy::Required, 0);
        ASSERT_EQ(Lifts::StatusOf(*m_Scene, lifts.Operated[0]).State, Lifts::LiftState::Stopped);
        for (u32 i = 0; i < 6; ++i)
            Frame(listener, mix);
        // 1.4 dB is a change people notice in a steady hum; the rope still coasts.
        const f32 stopping = Gain(RS::Bed::LiftMotor);
        EXPECT_LT(stopping, 0.85f * running) << "within a tenth of a second";
        EXPECT_GT(Gain(RS::Bed::LiftSheaves), 0.8f * sheaves) << "the rope coasts";
        EXPECT_LT(beds->GetState(beds->Find("LiftMotor")).TargetPitch, 0.98f * pitch) << "and it slows down";
        const auto rundown = Hold(listener, 12.0f);
        mix.insert(mix.end(), rundown.begin(), rundown.end());
        EXPECT_EQ(Gain(RS::Bed::LiftMotor), 0.0f) << "a stopped lift is silent";
        EXPECT_EQ(Gain(RS::Bed::LiftSheaves), 0.0f);

        operators(Lifts::StaffingPolicy::FixtureSatisfied, Lifts::kMaxLifts);
        for (u32 i = 0; i < 6; ++i)
            Frame(listener, mix);
        // Every clip has the same loudness, so the gains say what covers what. A hum
        // 12 dB under broadband wind and voices still stands out of them.
        const f32 starting = Gain(RS::Bed::LiftMotor);
        f64 covering = 0.0;
        for (u32 bed = 0; bed < RS::kBedCount; ++bed)
        {
            if (static_cast<RS::Bed>(bed) != RS::Bed::LiftMotor)
                covering += std::pow(static_cast<f64>(Gain(static_cast<RS::Bed>(bed))), 2.0);
        }
        const f64 over = Decibels(starting) - 10.0 * std::log10(std::max(covering, 1e-12));
        EXPECT_GT(over, -12.0) << "within a tenth of a second";
        RecordProperty("stop_db", std::format("{:.1f}", Decibels(stopping / running)));
        RecordProperty("start_db", std::format("{:.1f}", Decibels(starting / running)));
        RecordProperty("start_over_the_rest_db", std::format("{:.1f}", over));
        const auto again = Hold(listener, 6.0f);
        mix.insert(mix.end(), again.begin(), again.end());
        EXPECT_NEAR(Gain(RS::Bed::LiftMotor), running, 0.03f * running);
        WriteWav("LiftStopsAndStarts", mix);
    }

    // A resort of rope tows and T-bars must not sound like it already has chairs.
    TEST_F(ResortSoundTest, OnlyAChairliftRattlesItsChairs)
    {
        ASSERT_NO_FATAL_FAILURE(Open("guests-1k", 0));
        u32 surface = 0;
        u32 chairs = 0;
        for (const auto& lift : Lifts::Find(*m_Scene)->Operated)
        {
            const std::string_view type = lift.Type.ToView();
            SCOPED_TRACE(std::string(type));
            const bool chair = type.find("chair") != std::string_view::npos;
            ++(chair ? chairs : surface);
            RS::Memory only; // this lift turns and no other
            only.Machines[lift.Id] = { 1.0f, 1.0f };
            for (const glm::vec3& station : { m_Map.Lifts.at(lift.Id).Bottom, m_Map.Lifts.at(lift.Id).Top })
            {
                const auto mix = RS::Listen(*m_Scene, m_Map, only, LookingAt(station + glm::vec3(8.0f, 6.0f, 12.0f), station), true);
                EXPECT_GT(mix[RS::Bed::LiftSheaves].Level, 0.0f);
                EXPECT_GT(mix[RS::Bed::LiftMotor].Level, 0.0f);
                if (chair)
                {
                    EXPECT_GT(mix[RS::Bed::LiftClatter].Level, 0.1f);
                }
                else
                {
                    EXPECT_EQ(mix[RS::Bed::LiftClatter].Level, 0.0f);
                }
            }
        }
        EXPECT_GT(surface, 0u) << "the fixture has both kinds";
        EXPECT_GT(chairs, 0u);
    }

    // Playtest of 2027-01-01: skipping days sounded like water, and something never stopped.
    // Every picture of an advance is another day; none of them may be heard.
    TEST_F(ResortSoundTest, AnAdvanceIsQuietAndTheDayItEndsOnComesUpSlowly)
    {
        ASSERT_NO_FATAL_FAILURE(Open("guests-1k", 12 * 60 + 30));
        const glm::vec3 station = BusiestStation();
        const auto listener = LookingAt(station + glm::vec3(10.0f, 12.0f, 20.0f), station);
        const auto rain = [&](f32 intensity)
        {
            auto& weather = m_Scene->GetPrecipitationSettings();
            weather.Enabled = intensity > 0.0f;
            weather.Type = PrecipitationType::Rain;
            weather.Intensity = intensity;
        };
        const auto loudest = [&]
        {
            f32 gain = 0.0f;
            for (u32 bed = 0; bed < RS::kBedCount; ++bed)
                gain = std::max(gain, Gain(static_cast<RS::Bed>(bed)));
            return gain;
        };
        std::vector<f32> all = Hold(listener, 4.0f);
        const f64 before = Rms(std::span(all).last(2 * kRate));
        ASSERT_GT(Decibels(before), -60.0);

        // Six days from evening to evening as the interface asks for them, with a moment between two,
        // and every second day wet.
        auto& clock = *Clock::Find(*m_Scene);
        std::vector<f32> skipped;
        for (u32 day = 0; day < 6; ++day)
        {
            const u64 evening = (Clock::Now(*m_Scene) / 86'400 + 1) * 86'400 + 18 * 3'600;
            auto& commands = m_Scene->GetGameState().Commands;
            ASSERT_TRUE(commands.Submit(*m_Scene, Clock::kAdvanceToCommand, AdvanceToCommand{ evening, 0, 0 }).Accepted);
            for (u32 picture = 0; picture < 400 && Clock::Now(*m_Scene) < evening; ++picture)
            {
                m_Scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
                rain(day % 2 == 0 ? 0.8f : 0.0f);
                Frame(listener, skipped);
            }
            ASSERT_EQ(Clock::Now(*m_Scene), evening);
            clock.Pacing.Speed = 1;
            for (u32 picture = 0; picture < 20; ++picture)
                Frame(listener, skipped);
            // The first two days fade what was heard before; from then on there is silence.
            if (day > 1)
                EXPECT_LT(loudest(), 1.0e-3f) << "after day " << day + 1;
        }
        all.insert(all.end(), skipped.begin(), skipped.end());
        EXPECT_LT(Decibels(Rms(std::span(skipped).last(skipped.size() / 2))), -90.0);

        // Afterwards the evening it is comes up over seconds: here a dry one, so no rain at all.
        rain(0.0f);
        std::vector<f32> after = Hold(listener, 1.2f);
        EXPECT_LT(Decibels(Rms(after)), Decibels(before) - 10.0) << "it does not start with a bang";
        const auto rest = Hold(listener, 10.0f);
        after.insert(after.end(), rest.begin(), rest.end());
        EXPECT_GT(Gain(RS::Bed::Wind), 0.0f);
        EXPECT_EQ(Gain(RS::Bed::Rain), 0.0f);
        EXPECT_EQ(Gain(RS::Bed::Snowfall), 0.0f);
        all.insert(all.end(), after.begin(), after.end());
        WriteWav("SkippingDays", all);
    }

    TEST_F(ResortSoundTest, APausedWorldIsSilentAndTheMenuPauseToo)
    {
        ASSERT_NO_FATAL_FAILURE(Open("guests-1k", 12 * 60 + 30));
        auto& weather = m_Scene->GetPrecipitationSettings();
        weather.Enabled = true;
        weather.Type = PrecipitationType::Rain;
        weather.Intensity = 0.8f;
        const glm::vec3 station = BusiestStation();
        const auto listener = LookingAt(station + glm::vec3(10.0f, 12.0f, 20.0f), station);
        const auto expectSilence = [&]
        {
            (void)Hold(listener, 8.0f);
            for (u32 bed = 0; bed < RS::kBedCount; ++bed)
                EXPECT_EQ(Gain(static_cast<RS::Bed>(bed)), 0.0f) << RS::NameOf(static_cast<RS::Bed>(bed));
            EXPECT_LT(Decibels(Rms(Hold(listener, 1.0f))), -90.0);
        };
        (void)Hold(listener, 4.0f);
        const f32 crowd = Gain(RS::Bed::Crowd);
        const f32 rain = Gain(RS::Bed::Rain);
        ASSERT_GT(crowd, 0.0f);
        ASSERT_GT(rain, 0.0f);

        Clock::Find(*m_Scene)->Pacing.Speed = 0;
        expectSilence();
        Clock::Find(*m_Scene)->Pacing.Speed = 1;
        (void)Hold(listener, 6.0f);
        EXPECT_NEAR(Gain(RS::Bed::Crowd), crowd, 0.1f * crowd);
        EXPECT_NEAR(Gain(RS::Bed::Rain), rain, 0.1f * rain);
        m_Scene->SetPaused(true);
        expectSilence();
        m_Scene->SetPaused(false);
    }

    TEST_F(ResortSoundTest, ListeningChangesNoSimulationState)
    {
        ASSERT_NO_FATAL_FAILURE(Open("guests-1k", 12 * 60 + 30));
        const auto digest = StateDigest::Compute(*m_Scene);
        const glm::vec3 station = BusiestStation();
        (void)Hold(LookingAt(station + glm::vec3(0.0f, 40.0f, 60.0f), station), 1.0f);
        EXPECT_GT(RS::Beds(*m_Scene)->PlayingCount(), 0u);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), digest);
    }

    // The crews of the morning: heard where they are drawn, from the roller era on.
    TEST_F(ResortSoundTest, InTheMorningTheCrewsAreHeardWhereTheyWork)
    {
        ASSERT_NO_FATAL_FAILURE(Open("guests-1k", 12 * 60 + 30));
        auto& field = Simulation::WorldEntity(*m_Scene).HasComponent<KestrelSnowpackComponent>()
                          ? Simulation::WorldEntity(*m_Scene).GetComponent<KestrelSnowpackComponent>().Mountain
                          : Simulation::WorldEntity(*m_Scene).AddComponent<KestrelSnowpackComponent>().Mountain;
        constexpr u64 kTrail = 900'001;
        auto sites = m_Scene->GetAllEntitiesWith<KestrelConstructionComponent>();
        auto& site = sites.begin() == sites.end() ? m_Scene->CreateEntity("Site").AddComponent<KestrelConstructionComponent>()
                                                  : sites.get<KestrelConstructionComponent>(*sites.begin());
        Construction::Record piste;
        piste.Id = kTrail;
        piste.Asset = kTrail;
        piste.Kind = Construction::Kind::Trail;
        piste.Present = true;
        piste.Status = Construction::Lifecycle::Green;
        for (const auto& point : m_Map.Runs.begin()->second)
            piste.Shape.Points.Add({ point.x, point.z });
        piste.Shape.HalfWidth = 8.0f;
        site.Records.Add(piste);
        auto& cells = field.Runs.AddDefaulted_GetRef();
        cells.Asset = kTrail;
        cells.Metres = 2000.0f;
        cells.Addresses.SetNumZeroed(64); // as many as the shift works
        Snow::Operation shift;
        shift.Id = kTrail;
        shift.Kind = Snow::Service::Piste;
        shift.Result = Snow::Outcome::Packed;
        shift.Units = 64;
        field.Operations.Empty();
        field.Operations.Add(shift);

        auto& clock = *Clock::Find(*m_Scene);
        const u64 opening = Clock::ConfigOf(clock).LiftsOpenSecond;
        // Halfway down with the roller.
        const u64 working = opening - 667;
        glm::vec3 at{ 0.0f };
        const auto groomer = [&](u64 secondOfDay) -> f32
        {
            clock.State.Now = secondOfDay;
            return RS::Listen(*m_Scene, m_Map, RS::Memory{}, LookingAt(at + glm::vec3(0.0f, 60.0f, 80.0f), at), true)[RS::Bed::Groomer].Level;
        };
        auto& research = Research::Ensure(*m_Scene);
        const auto known = [&research](const char* node)
        {
            Research::ResearchRecord record;
            record.Node = FString(node);
            research.Researched.Add(std::move(record));
            std::sort(research.Researched.GetData(), research.Researched.GetData() + research.Researched.Num(),
                      [](const auto& a, const auto& b)
                      { return a.Node.ToView() < b.Node.ToView(); });
        };
        EXPECT_TRUE(GroomingVisuals::Place(*m_Scene, static_cast<f64>(working)).IsEmpty()) << "crews on foot are not drawn";
        known("kestrel.tech.roller_packing");
        const auto crews = GroomingVisuals::Place(*m_Scene, static_cast<f64>(working));
        ASSERT_EQ(crews.Num(), 1);
        at = crews[0].Position;
        const f32 roller = groomer(working);
        EXPECT_GT(roller, 0.0f);
        EXPECT_LT(groomer(opening - 60), roller) << "they have gone down the piste";
        EXPECT_EQ(groomer(12 * 3'600), 0.0f) << "not while the lifts run";
        EXPECT_EQ(groomer(4 * 3'600), 0.0f) << "the crews start an hour before the lifts";
        // Where a lift stands at the foot of the piste, the machine keeps off its station and the people before it.
        const glm::vec2 foot = site.Records.Last().Shape.Points.Last();
        const auto toFoot = [&]
        {
            const auto last = GroomingVisuals::Place(*m_Scene, static_cast<f64>(opening) - 1.0);
            return last.IsEmpty() ? -1.0f : glm::distance(glm::vec2(last[0].Position.x, last[0].Position.z), foot);
        };
        const f32 open = toFoot();
        ASSERT_GE(open, 0.0f);
        EXPECT_LT(open, 6.0f) << "without a lift it goes down to the end";
        Construction::Record lift;
        lift.Id = kTrail + 1;
        lift.Kind = Construction::Kind::Lift;
        lift.Present = true;
        lift.Status = Construction::Lifecycle::Green;
        lift.Shape.Points = { foot, foot + glm::vec2(0.0f, 400.0f) };
        site.Records.Add(lift);
        EXPECT_GT(toFoot(), 10.0f);
        site.Records.RemoveAt(site.Records.Num() - 1);
        // A run longer than the shift, or too steep in places, is still packed in part.
        for (const auto partly : { Snow::Outcome::NoShift, Snow::Outcome::Steep })
        {
            field.Operations[0].Result = partly;
            EXPECT_FLOAT_EQ(groomer(working), roller) << "worked in part, result " << static_cast<u32>(partly);
        }
        field.Operations[0].Units = 0;
        EXPECT_EQ(groomer(working), 0.0f) << "a run nobody packed";
    }

    // The shipped bed file against the shipped clips: every bed is there, at the
    // level the file says, and loops without a click.
    TEST_F(ResortSoundTest, EveryShippedBedLoadsLoopsAndHasItsLevel)
    {
        std::ifstream input(ProjectDirectory() / "Assets" / "Audio" / "ResortSound.yaml", std::ios::binary);
        const std::string text{ std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
        std::string error;
        auto definitions = Audio::ParseAmbientBeds(text, error);
        ASSERT_TRUE(definitions) << error;
        ASSERT_EQ(definitions->Num(), static_cast<i32>(RS::kBedCount)) << "a bed nothing drives";
        const auto authored = *definitions;
        Audio::AmbientBeds beds;
        ASSERT_TRUE(beds.Open(std::move(*definitions), ProjectDirectory() / "Assets"));
        for (u32 bed = 0; bed < RS::kBedCount; ++bed)
        {
            const std::string name(RS::NameOf(static_cast<RS::Bed>(bed)));
            SCOPED_TRACE(name);
            const i32 index = beds.Find(name);
            ASSERT_GE(index, 0);
            for (i32 i = 0; i < beds.Num(); ++i)
                beds.SetTarget(i, { .Level = i == index ? 1.0f : 0.0f });
            for (u32 i = 0; i < 20; ++i)
                beds.Update(1.0f);
            ASSERT_EQ(beds.PlayingCount(), 1u);
            // Longer than any clip, so the seam is in it.
            std::vector<f32> mix(sizet{ 2 } * kRate * 30);
            ASSERT_TRUE(AudioEngine::RenderOffline(mix));
            const f64 level = Decibels(Rms(mix)) - authored[index].GainDb;
            RecordProperty(name + "_db", std::format("{:.1f}", level));
            EXPECT_NEAR(level, -23.0, 1.5);
            f32 loudest = 0.0f;
            for (const f32 sample : mix)
                loudest = std::max(loudest, std::abs(sample));
            EXPECT_LT(Decibels(loudest) - authored[index].GainDb, -2.5) << "no clipping";
        }
    }

    TEST_F(ResortSoundTest, TheCameraHearsInAbsoluteCoordinatesWhereItLooks)
    {
        m_Scene = Scene::Create();
        EXPECT_FALSE(RS::CameraListener(*m_Scene)) << "no camera, no ears";
        auto camera = m_Scene->CreateEntity("Camera");
        camera.AddComponent<CameraComponent>().Primary = true;
        auto& transform = camera.GetComponent<TransformComponent>();
        transform.Translation = { 2'100.0f, 300.0f, 50.0f };
        transform.SetRotationEuler({ 0.0f, 1.5707963f, 0.0f }); // looking along -X
        m_Scene->RebaseOrigin({ 2'000.0f, 0.0f, 0.0f });
        const auto ears = RS::CameraListener(*m_Scene);
        ASSERT_TRUE(ears);
        EXPECT_NEAR(ears->Position.x, 2'100.0f, 1e-2f) << "absolute, whatever the render origin";
        EXPECT_NEAR(ears->Forward.x, -1.0f, 1e-4f);
    }

    // The render throttle skips the frame hook, which then gets only the last frame's time. The
    // sound must have moved on by all of it.
    TEST_F(ResortSoundTest, AFrameAfterSkippedOnesMovesTheSoundByTheWholeInterval)
    {
        m_Scene = Scene::Create();
        Clock::Ensure(*m_Scene).Pacing.Speed = 1;
        auto& wind = m_Scene->GetWindSettings();
        wind.Enabled = true;
        wind.Speed = 15.0f;
        m_Scene->CreateEntity("Camera").AddComponent<CameraComponent>().Primary = true;

        constexpr f32 kFrame = 1.0e-4f;
        RS::PresentFrame(*m_Scene, kFrame);
        const auto* beds = RS::Beds(*m_Scene);
        ASSERT_NE(beds, nullptr);
        const auto& state = beds->GetState(beds->Find("Wind"));
        ASSERT_GT(state.Target.Level, 0.0f);
        EXPECT_LT(state.Now.Level, 0.01f * state.Target.Level) << "the first call has only the frame's time";

        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        RS::PresentFrame(*m_Scene, kFrame);
        // At least 250 ms of the wind's 0.8 s attack: 27 %.
        EXPECT_GT(state.Now.Level, 0.2f * state.Target.Level);
    }

    // First frame before anything is built, then a network appears and ground changes:
    // the cached map must not stay empty or keep stale heights.
    TEST_F(ResortSoundTest, SoundMapRefreshesWhenNetworkAppearsAndWhenGroundChanges)
    {
        m_Scene = Scene::Create();
        Clock::Ensure(*m_Scene).Pacing.Speed = 1;
        auto& wind = m_Scene->GetWindSettings();
        wind.Enabled = true;
        wind.Speed = 5.0f;

        const auto listener = LookingAt({ 0.0f, 30.0f, 40.0f }, { 0.0f, 0.0f, 0.0f });
        // Present before any network or construction exists.
        (void)Hold(listener, 0.25f);
        EXPECT_GT(Gain(RS::Bed::Wind), 0.0f);
        EXPECT_EQ(Gain(RS::Bed::LiftMotor), 0.0f);

        RS::SoundMap map;
        RS::Refresh(*m_Scene, map);
        EXPECT_FALSE(map.HasNetwork);
        EXPECT_TRUE(map.Nodes.empty());
        EXPECT_TRUE(map.Lifts.empty());

        // A network appears even at revision 0.
        auto world = Simulation::WorldEntity(*m_Scene);
        world.AddComponent<KestrelPisteNetworkComponent>();
        RS::Refresh(*m_Scene, map);
        EXPECT_TRUE(map.HasNetwork);

        // Ground changes without touching PisteNetwork::Revision.
        auto& site = world.AddComponent<KestrelConstructionComponent>();
        RS::Refresh(*m_Scene, map);
        const u64 beforeGroundKey = map.GroundKey;
        site.Revision += 1;
        RS::Refresh(*m_Scene, map);
        EXPECT_NE(map.GroundKey, beforeGroundKey);
    }

    TEST_F(ResortSoundTest, LiftBedsHaveNoHarshPeriodicKnocking)
    {
        for (const char* name : { "LiftSheaves", "LiftClatter" })
        {
            SCOPED_TRACE(name);
            const auto path = ProjectDirectory() / "Assets" / "Audio" / "Beds" / (std::string(name) + ".wav");
            std::ifstream in(path, std::ios::binary);
            ASSERT_TRUE(in) << path.string();
            char header[44]{};
            in.read(header, sizeof(header));
            ASSERT_EQ(in.gcount(), 44);
            u32 sampleRate = 0;
            u32 dataBytes = 0;
            std::memcpy(&sampleRate, header + 24, sizeof(sampleRate));
            std::memcpy(&dataBytes, header + 40, sizeof(dataBytes));
            ASSERT_GT(sampleRate, 0u);
            ASSERT_GT(dataBytes, 0u);
            std::vector<i16> pcm(dataBytes / sizeof(i16));
            in.read(reinterpret_cast<char*>(pcm.data()), static_cast<std::streamsize>(dataBytes));
            ASSERT_EQ(static_cast<u32>(in.gcount()), dataBytes);

            f64 sumSq = 0.0;
            f64 peak = 0.0;
            for (const i16 s : pcm)
            {
                const f64 v = static_cast<f64>(s) / 32768.0;
                sumSq += v * v;
                peak = std::max(peak, std::abs(v));
            }
            const f64 rms = std::sqrt(sumSq / static_cast<f64>(pcm.size()));
            const f64 crest = peak / std::max(rms, 1e-9);
            const sizet win = std::max<sizet>(1, sampleRate / 50); // 20 ms window
            f64 maxWinRms = 0.0;
            for (sizet i = 0; i + win <= pcm.size(); i += win)
            {
                f64 wSq = 0.0;
                for (sizet j = 0; j < win; ++j)
                {
                    const f64 v = static_cast<f64>(pcm[i + j]) / 32768.0;
                    wSq += v * v;
                }
                maxWinRms = std::max(maxWinRms, std::sqrt(wSq / static_cast<f64>(win)));
            }
            const f64 spikeRatio = maxWinRms / std::max(rms, 1e-9);
            RecordProperty(std::string(name) + "_crest", std::format("{:.2f}", crest));
            RecordProperty(std::string(name) + "_spike", std::format("{:.2f}", spikeRatio));
            EXPECT_LT(crest, 6.5) << "loud knocking spikes in " << name;
            EXPECT_LT(spikeRatio, 2.8) << "loud 20 ms bursts in " << name;
        }
    }
} // namespace Kestrel::Tests
