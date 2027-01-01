// OLO_TEST_LAYER: L8
// Scene::SetWeatherPaused (#2281): clouds, drifting fog, precipitation and wind hold still while the scene
// goes on, and so do the snow cover and a wake; they resume without a jump, and precipitation neither runs out nor stays behind when the
// camera moves through the pause.

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "../SnowfallDirection.h"

#include "OloEngine/Particle/GPUParticleData.h"
#include "OloEngine/Particle/GPUParticleSystem.h"
#include "OloEngine/Precipitation/PrecipitationEmitter.h"
#include "OloEngine/Precipitation/PrecipitationSystem.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/Water/WaterDisturbanceField.h"
#include "OloEngine/Renderer/Water/WaterDisturbanceSystem.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Snow/SnowAccumulationSystem.h"
#include "OloEngine/Utils/PlatformUtils.h"
#include "OloEngine/Wind/WindSystem.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <array>
#include <vector>

namespace OloEngine::Tests
{
    class WeatherPauseTest : public RendererAttachedTest
    {
      protected:
        static constexpr f32 kFrame = 1.0f / 60.0f;

        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void TearDown() override
        {
            Time::ClearMockTime();
            SnowAccumulationSystem::Reset();
            WaterDisturbanceSystem::Reset();
            RendererAttachedTest::TearDown();
        }

        void BuildScene() override
        {
            EnableRendering(64, 64);
            Time::SetMockTime(m_Now);

            m_Camera = GetScene().CreateEntity("Camera");
            m_Camera.GetComponent<TransformComponent>().Translation = { 0.0f, 500.0f, 0.0f };
            auto& lens = m_Camera.AddComponent<CameraComponent>();
            lens.Primary = true;
            lens.Camera.SetPerspective(glm::radians(60.0f), 0.5f, 5000.0f);
            lens.Camera.SetViewportSize(64, 64);

            Entity sun = GetScene().CreateEntity("Sun");
            sun.AddComponent<DirectionalLightComponent>().m_CastShadows = false;
            auto& clouds = sun.AddComponent<CloudscapeComponent>();
            clouds.m_Enabled = true;
            clouds.m_MaxSteps = 32;

            auto& wind = GetScene().GetWindSettings();
            wind.Enabled = true;
            wind.Speed = 8.0f;
            GetScene().GetFogSettings().Enabled = true;
            Snowfall(true);
            Publish();
        }

        void Snowfall(bool on)
        {
            auto& falling = GetScene().GetPrecipitationSettings();
            falling = PrecipitationSettings::GetDefaultsForType(PrecipitationType::Snow);
            falling.Enabled = on;
            falling.Intensity = 0.8f;
            falling.TransitionSpeed = 20.0f;
            falling.FrameBudgetMs = 1000.0f; // a slow software device does not thin it out
        }

        void Publish()
        {
            Renderer3D::GetWindSettings() = GetScene().GetWindSettings();
            Renderer3D::GetFogSettings() = GetScene().GetFogSettings();
            Renderer3D::GetPrecipitationSettings() = GetScene().GetPrecipitationSettings();
            Renderer3D::GetSnowAccumulationSettings() = GetScene().GetSnowAccumulationSettings();
        }

        void Frames(u32 count)
        {
            for (u32 i = 0; i < count; ++i)
            {
                m_Now += kFrame;
                Time::SetMockTime(m_Now);
                Publish();
                RunFrames(1);
            }
        }

        static void ReadSnowDepth(f32& depth)
        {
            const auto middle = static_cast<i32>(SnowAccumulationSystem::GetTextureResolution() / 2);
            ASSERT_TRUE(RenderCommand::ReadTextureSubImage(SnowAccumulationSystem::GetSnowDepthTextureHandle(), 0, middle, middle, 0,
                                                           1, 1, 1, RHI::Format::R32Float, sizeof(depth), &depth));
        }

        static void ReadWake(f32& wake)
        {
            const glm::ivec2 texel = WaterDisturbance::StorageForLattice(WaterDisturbance::LatticeForWorld(glm::vec2(0.0f)));
            u64 packed = 0;
            ASSERT_TRUE(RenderCommand::ReadTextureSubImage(WaterDisturbanceSystem::GetFieldTextureHandle(), 0, texel.x, texel.y, 0,
                                                           1, 1, 1, RHI::Format::RGBA16Float, sizeof(packed), &packed));
            wake = glm::unpackHalf4x16(packed).x;
        }

        [[nodiscard]] static u32 InTheAir()
        {
            const auto stats = PrecipitationSystem::GetStatistics();
            return stats.NearFieldAlive + stats.FarFieldAlive;
        }

        Entity m_Camera;
        f32 m_Now = 100.0f;
    };

    TEST_F(WeatherPauseTest, TheWeatherHoldsWhileTheSceneGoesOnAndResumesWithoutAJump)
    {
        Frames(30);
        const auto running = Renderer3D::GetFrameSamplingContext();
        Frames(10);
        auto held = Renderer3D::GetFrameSamplingContext();
        ASSERT_GT(held.CloudTime, running.CloudTime) << "control: the clouds move";
        ASSERT_GT(held.FogTime, running.FogTime);
        ASSERT_GT(held.WindTime, running.WindTime);
        f32 trees = GetScene().GetLastAnimationTime();
        ASSERT_GT(glm::length(held.CloudWindOffset - running.CloudWindOffset), 0.0f);

        // By the game's own pause, and by the scene's.
        for (const bool scenePause : { false, true })
        {
            if (scenePause)
                GetScene().SetPaused(true);
            else
                GetScene().SetWeatherPaused(true);
            Frames(60);
            const auto paused = Renderer3D::GetFrameSamplingContext();
            EXPECT_FLOAT_EQ(paused.CloudTime, held.CloudTime);
            EXPECT_FLOAT_EQ(paused.CloudWindOffset.x, held.CloudWindOffset.x);
            EXPECT_FLOAT_EQ(paused.CloudWindOffset.y, held.CloudWindOffset.y);
            EXPECT_FLOAT_EQ(paused.FogTime, held.FogTime);
            EXPECT_FLOAT_EQ(paused.WindTime, held.WindTime);
            EXPECT_FLOAT_EQ(GetScene().GetLastAnimationTime(), trees) << "what sways in the wind stands too";
            // The one wind of the frame (#2094): what the shaders and a game's cables read.
            const auto published = WindSystem::GetGPUData();
            EXPECT_GT(published.TimeAndFlags.y, 0.5f) << "it stands, it is not switched off";
            EXPECT_FLOAT_EQ(published.TimeAndFlags.x, trees);
            EXPECT_FLOAT_EQ(published.TimeAndFlags.w, trees) << "nothing that stands has a velocity";
            EXPECT_FLOAT_EQ(GetScene().GetWindField().Time, trees);
            GetScene().SetPaused(false);
            GetScene().SetWeatherPaused(false);
            Frames(1);
            const auto resumed = Renderer3D::GetFrameSamplingContext();
            EXPECT_NEAR(resumed.CloudTime - held.CloudTime, kFrame, 1e-3f) << "the pause is not owed afterwards";
            EXPECT_NEAR(resumed.FogTime - held.FogTime, kFrame, 1e-3f);
            held = resumed;
            EXPECT_NEAR(GetScene().GetLastAnimationTime() - trees, kFrame, 1e-3f);
            trees = GetScene().GetLastAnimationTime();
        }
    }

    // The shader's own drift agrees with the arithmetic that chooses the limit.
    TEST_F(WeatherPauseTest, TheWindCarriesAParticleNoFasterThanTheLimit)
    {
        auto settings = PrecipitationSettings::GetDefaultsForType(PrecipitationType::Snow);
        WindSettings wind;
        wind.Enabled = true;
        wind.Direction = { 1.0f, 0.0f, 0.0f };
        wind.Speed = 12.0f;
        wind.GustStrength = 0.0f;
        wind.TurbulenceIntensity = 0.0f;
        const glm::vec3 middle(0.0f, 500.0f, 0.0f);
        ASSERT_TRUE(WindSystem::IsInitialized());
        for (const f32 limit : { 0.0f, 1.5f })
        {
            settings.WindDriftLimit = limit;
            GPUParticleSystem system(256);
            ASSERT_TRUE(system.IsInitialized());
            std::vector<GPUParticle> particles(256);
            particles[0].PositionLifetime = glm::vec4(middle, 100.0f);
            particles[0].VelocityMaxLifetime = glm::vec4(0.0f, 0.0f, 0.0f, 100.0f);
            particles[0].Misc.z = 1.0f;
            Ref<StorageBuffer> buffer = system.GetParticleSSBO();
            buffer->SetData(particles.data(), static_cast<u32>(particles.size() * sizeof(GPUParticle)), 0);
            GPUSimParams params{};
            params.DeltaTime = 0.05f;
            params.EnableWind = 1;
            params.WindInfluence = settings.WindInfluence;
            params.WindDriftLimit = limit;
            params.EnableDrag = 1;
            params.DragCoefficient = settings.DragCoefficient;
            RunInFrame([&]()
                       {
                WindSystem::Update(wind, middle, kFrame, 0.0f);
                for (u32 i = 0; i < 160; ++i)
                    system.Simulate(params); });
            buffer->GetData(particles.data(), static_cast<u32>(particles.size() * sizeof(GPUParticle)), 0);
            const f32 expected = PrecipitationEmitter::SteadyVelocity(settings, wind.Direction, wind.Speed).x;
            EXPECT_NEAR(particles[0].VelocityMaxLifetime.x, expected, 0.15f * expected) << "limit " << limit;
        }
    }

    TEST_F(WeatherPauseTest, SnowStaysInTheAirRoundTheCameraAndBeginsAndEndsAtOnce)
    {
        Frames(60);
        const u32 running = InTheAir();
        Frames(10);
        const u32 before = InTheAir();
        ASSERT_GT(before, running) << "control: more comes in while it falls";

        GetScene().SetWeatherPaused(true);
        Frames(1);
        const u32 held = InTheAir();
        EXPECT_EQ(held, before) << "nothing comes in and nothing ends";
        // Further than any layer reaches, and longer than any particle lives.
        m_Camera.GetComponent<TransformComponent>().Translation += glm::vec3(900.0f, 250.0f, -700.0f);
        Frames(30);
        m_Now += 60.0f;
        Frames(1);
        EXPECT_EQ(InTheAir(), held);

        Snowfall(false);
        Frames(1);
        EXPECT_EQ(InTheAir(), 0u) << "where no snow falls none hangs in the air";
        Snowfall(true);
        Frames(1);
        const u32 filled = InTheAir();
        EXPECT_GT(filled, held) << "and where it does the air is full, not empty until time goes on";
        Frames(30);
        EXPECT_EQ(InTheAir(), filled) << "it is put there once";

        // A weather that is on and has faded to nothing is no snowfall either.
        GetScene().GetPrecipitationSettings().Intensity = 0.0f;
        Frames(1);
        EXPECT_EQ(InTheAir(), 0u);
        GetScene().GetPrecipitationSettings().Intensity = 0.8f;
        Frames(1);
        EXPECT_GT(InTheAir(), 0u);

        // Nor is one that faded at once before the pause and whose last flakes are still falling,
        // even when what falls now lives shorter.
        GetScene().SetWeatherPaused(false);
        auto& faded = GetScene().GetPrecipitationSettings();
        faded.Intensity = 0.0f;
        faded.TransitionSpeed = 1000.0f;
        faded.NearFieldLifetime = 0.1f;
        faded.FarFieldLifetime = 0.1f;
        Frames(30);
        ASSERT_GT(InTheAir(), 0u) << "control: flakes outlive the shower";
        GetScene().SetWeatherPaused(true);
        Frames(1);
        EXPECT_EQ(InTheAir(), 0u);
    }

    // The particles the shader moves, seen by a camera that looks down steeply, pulls back, tilts and stands
    // (PrecipitationSettings::FallsDownTheScreen), while the snow falls and in a pause.
    TEST_F(WeatherPauseTest, NoFlakeClimbsTheScreenOfACameraThatLooksDownAndMoves)
    {
        auto& wind = GetScene().GetWindSettings();
        wind.Direction = { 0.0f, 0.0f, -1.0f }; // away from the camera
        const auto view = [&]()
        {
            const auto& camera = m_Camera.GetComponent<TransformComponent>();
            return PrecipitationView::FromMatrices(camera.Translation, glm::inverse(camera.GetTransform()), m_Camera.GetComponent<CameraComponent>().Camera.GetProjection());
        };
        const auto directionOver = [&](u32 frames, const glm::vec3& move, f32 tilt)
        {
            SnowfallDirection direction;
            auto last = SnowfallReading::Take(view(), 1.0f);
            for (u32 i = 0; i < frames; ++i)
            {
                auto& camera = m_Camera.GetComponent<TransformComponent>();
                camera.Translation += move;
                camera.SetRotationEuler(camera.GetRotationEuler() + glm::vec3(-tilt, 0.0f, 0.0f));
                Frames(1);
                auto now = SnowfallReading::Take(view(), 1.0f);
                direction.Count(SnowfallWays(last, now));
                last = std::move(now);
            }
            return direction;
        };
        for (const bool kept : { false, true })
        {
            SCOPED_TRACE(kept ? "down the screen" : "through the world");
            GetScene().SetWeatherPaused(false);
            GetScene().GetPrecipitationSettings().WindDriftLimit = 1.5f;
            GetScene().GetPrecipitationSettings().FallsDownTheScreen = kept;
            m_Camera.GetComponent<TransformComponent>().SetRotationEuler({ glm::radians(-70.0f), 0.0f, 0.0f });
            PrecipitationSystem::Reset();
            Frames(240);
            const auto still = directionOver(6, {}, 0.0f);
            const auto pulledBack = directionOver(6, { 0.0f, 0.5f, 3.0f }, 0.0f);
            const auto tilted = directionOver(6, {}, 0.02f);
            GetScene().SetWeatherPaused(true);
            Frames(1);
            const auto paused = directionOver(6, { 0.0f, 0.5f, 3.0f }, 0.0f);
            for (const auto& [name, direction] : { std::pair{ "still", still }, { "pulled back", pulledBack }, { "tilted", tilted }, { "paused and pulled back", paused } })
            {
                ASSERT_GT(direction.Seen, 200u) << name << ": too few flakes in the picture to tell";
                if (kept)
                    EXPECT_EQ(direction.Rising, 0u) << name << ", highest " << direction.Highest;
                else
                    EXPECT_GT(direction.Rising, direction.Seen / 50) << name << ": control, the world's own snow climbs";
            }
        }
    }

    // The first snow after a restart comes in round the camera of then, not of the run before.
    TEST_F(WeatherPauseTest, ARestartForgetsWhereTheCameraWas)
    {
        GetScene().GetPrecipitationSettings().FallsDownTheScreen = true;
        Frames(5);
        const u32 nearField = PrecipitationSystem::GetNearField()->GetMaxParticles();
        const u32 farField = PrecipitationSystem::GetFarField()->GetMaxParticles();
        PrecipitationSystem::Shutdown();
        PrecipitationSystem::Init(nearField, farField);
        ASSERT_TRUE(PrecipitationSystem::IsInitialized());
        auto& camera = m_Camera.GetComponent<TransformComponent>().Translation;
        camera += glm::vec3(900.0f, 0.0f, 0.0f);
        Frames(1);

        u32 seen = 0;
        for (const auto* layer : { PrecipitationSystem::GetNearField(), PrecipitationSystem::GetFarField() })
        {
            std::vector<GPUParticle> flakes(layer->GetMaxParticles());
            layer->GetParticleSSBO()->GetData(flakes.data(), static_cast<u32>(flakes.size() * sizeof(GPUParticle)), 0);
            // Position, then rotation and size.
            std::vector<std::array<glm::vec4, 2>> before(flakes.size());
            layer->GetPrevPositionSSBO()->GetData(before.data(), static_cast<u32>(before.size() * sizeof(before[0])), 0);
            f32 farthest = 0.0f;
            for (sizet i = 0; i < flakes.size(); ++i)
            {
                if (flakes[i].Misc.z < 0.5f)
                    continue;
                ++seen;
                farthest = std::max(farthest, glm::distance(glm::vec3(before[i][0]), camera));
            }
            EXPECT_LT(farthest, 200.0f) << "a flake came in where the camera was before the restart";
        }
        EXPECT_GT(seen, 0u) << "control: snow comes in";
    }

    TEST_F(WeatherPauseTest, TheSnowCoverAndAWakeStandToo)
    {
        auto& cover = GetScene().GetSnowAccumulationSettings();
        cover.Enabled = true;
        cover.AccumulationRate = 0.3f;
        cover.MaxDepth = 10.0f;
        GetScene().CreateEntity("Sea").AddComponent<WaterComponent>().m_WakeFoamEnabled = true;
        Frames(2);
        WaterDisturbanceSplat splat;
        splat.m_Radius = 5.0f;
        ASSERT_TRUE(WaterDisturbanceSystem::SubmitSplat(splat));
        Frames(1);

        f32 depth = 0.0f;
        f32 wake = 0.0f;
        const auto after = [&](u32 frames, f32& depthNow, f32& wakeNow)
        {
            Frames(frames);
            ReadSnowDepth(depthNow);
            ReadWake(wakeNow);
        };
        after(1, depth, wake);
        f32 depthThen = 0.0f;
        f32 wakeThen = 0.0f;
        after(20, depthThen, wakeThen);
        ASSERT_GT(depthThen, depth) << "control: the cover grows";
        ASSERT_LT(wakeThen, wake) << "control: the wake fades";
        ASSERT_GT(wakeThen, 0.0f);

        GetScene().SetWeatherPaused(true);
        after(60, depth, wake);
        EXPECT_FLOAT_EQ(depth, depthThen);
        EXPECT_FLOAT_EQ(wake, wakeThen);

        GetScene().SetWeatherPaused(false);
        after(1, depth, wake);
        EXPECT_GT(depth, depthThen);
        EXPECT_LT(depth - depthThen, 2.0f * kFrame * cover.AccumulationRate) << "the pause is not owed afterwards";
        EXPECT_LT(wake, wakeThen);
        EXPECT_GT(wake, wakeThen * WaterDisturbance::DecayFactor(6.0f, 2.0f * kFrame));
    }
} // namespace OloEngine::Tests
