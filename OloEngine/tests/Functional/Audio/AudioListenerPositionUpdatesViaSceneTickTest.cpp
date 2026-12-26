#include "OloEnginePCH.h"

// =============================================================================
// AudioRuntimeTicksViaSceneTest — Functional Test.
//
// Cross-subsystem seam under test:
//   Scene tick × Scene::m_AudioEventsManager × AudioListenerComponent.
//   Scene::OnUpdateRuntime contains:
//     (a) `m_AudioEventsManager->Update(ts)` — drains queued audio events
//     (b) a loop over Active AudioListenerComponents that resyncs
//         listener.SetPosition/SetOrientation from TransformComponent.
//   Both rely on (1) InitAudioRuntime having created m_AudioEventsManager
//   and the listener Ref<AudioListener>, and (2) OnUpdateRuntime actually
//   invoking the audio block (not gated on a state we forgot to set).
//
// Scenario: an Active AudioListenerComponent on an entity. Run InitAudioRuntime,
// tick several frames. Assert the listener Ref<> persists and the scene
// stays alive — the audio loop must run without crashing on the listener's
// SetPosition call.
//
// VoiceManager exposes the exact position used for voice admission, even
// when the test harness has no miniaudio device.
// =============================================================================

#include "Functional/FunctionalTest.h"

#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Audio/AudioListener.h"
#include "OloEngine/Audio/AudioTransform.h"
#include "OloEngine/Audio/SoundGraph/SoundGraphSound.h"
#include "OloEngine/Audio/VoiceManager.h"

#include "../../Audio/OfflineAudio.h"

using namespace OloEngine;
using namespace OloEngine::Functional;

class AudioRuntimeTicksViaSceneTest : public FunctionalTest
{
  protected:
    void BuildScene() override
    {
        m_Listener = GetScene().CreateEntityWithUUID(UUID{ 777 }, "Listener");
        m_Listener.GetComponent<TransformComponent>().Translation = { 1.0f, 2.0f, 3.0f };
        auto& ac = m_Listener.AddComponent<AudioListenerComponent>();
        ac.Active = true;

        EnableAudio();
    }

    Entity m_Listener;
};

TEST_F(AudioRuntimeTicksViaSceneTest, ParentedListenerScoresVoicesFromItsWorldPosition)
{
    Entity parent = GetScene().CreateEntity("Listener Rig");
    parent.GetComponent<TransformComponent>().Translation = { 20.0f, 4.0f, -7.0f };
    parent.GetComponent<TransformComponent>().SetRotationEuler({ 0.0f, glm::half_pi<f32>(), 0.0f });
    m_Listener.SetParent(parent);

    RunFrames(1);
    const glm::vec3 parented = Audio::VoiceManager::Get().GetListenerPosition();
    const glm::vec3 expected(23.0f, 6.0f, -8.0f);
    EXPECT_NEAR(glm::length(parented - expected), 0.0f, 1.0e-4f);

    Entity twin = GetScene().CreateEntity("Root Listener");
    twin.GetComponent<TransformComponent>().Translation = expected;
    auto& twinAudio = twin.AddComponent<AudioListenerComponent>();
    twinAudio.Active = true;
    m_Listener.GetComponent<AudioListenerComponent>().Active = false;
    RunFrames(1);
    EXPECT_TRUE(twinAudio.Listener);
    EXPECT_NEAR(glm::length(Audio::VoiceManager::Get().GetListenerPosition() - parented), 0.0f, 1.0e-4f);
}

TEST_F(AudioRuntimeTicksViaSceneTest, ParentedSoundGraphTracksTheRootTwin)
{
    using Audio::SoundGraph::SoundGraphSound;
    Entity parent = GetScene().CreateEntity("Sound Graph Rig");
    parent.GetComponent<TransformComponent>().Translation = { 20.0f, -4.0f, 0.0f };
    auto addSound = [this](glm::vec3 position)
    {
        Entity entity = GetScene().CreateEntity("Sound Graph");
        entity.GetComponent<TransformComponent>().Translation = position;
        auto& component = entity.AddComponent<AudioSoundGraphComponent>();
        component.Sound = Ref<SoundGraphSound>::Create();
        EXPECT_TRUE(component.Sound->InitializeDetachedSource());
        return entity;
    };
    Entity child = addSound({ 2.0f, 4.0f, 0.0f });
    Entity root = addSound({ 22.0f, 0.0f, 0.0f });
    child.SetParent(parent);
    auto childSound = child.GetComponent<AudioSoundGraphComponent>().Sound;
    auto rootSound = root.GetComponent<AudioSoundGraphComponent>().Sound;

    RunFrames(1);
    EXPECT_NEAR(glm::length(childSound->GetLocation() - glm::vec3(22.0f, 0.0f, 0.0f)), 0.0f, 1.0e-4f);
    EXPECT_NEAR(glm::length(childSound->GetLocation() - rootSound->GetLocation()), 0.0f, 1.0e-4f);

    parent.GetComponent<TransformComponent>().Translation.x += 3.0f;
    root.GetComponent<TransformComponent>().Translation.x += 3.0f;
    RunFrames(1);
    EXPECT_NEAR(glm::length(childSound->GetLocation() - rootSound->GetLocation()), 0.0f, 1.0e-4f);
}

TEST_F(AudioRuntimeTicksViaSceneTest, DirectSourcePoseMatchesItsRootTwinBeforePropagation)
{
    Entity parent = GetScene().CreateEntity("Source Rig");
    parent.GetComponent<TransformComponent>().Translation = { 20.0f, 4.0f, -7.0f };
    parent.GetComponent<TransformComponent>().SetRotationEuler({ 0.0f, glm::half_pi<f32>(), 0.0f });
    Entity child = GetScene().CreateEntity("Child Source");
    child.GetComponent<TransformComponent>().Translation = { 1.0f, 2.0f, 3.0f };
    child.SetParent(parent);
    Entity root = GetScene().CreateEntity("Root Source");
    root.GetComponent<TransformComponent>().Translation = { 23.0f, 6.0f, -8.0f };
    root.GetComponent<TransformComponent>().SetRotationEuler({ 0.0f, glm::half_pi<f32>(), 0.0f });

    const auto childPose = GetScene().GetAudioSourceWorldPose(child);
    const auto rootPose = GetScene().GetAudioSourceWorldPose(root);
    EXPECT_NEAR(glm::length(childPose.Position - rootPose.Position), 0.0f, 1.0e-4f);
    EXPECT_NEAR(glm::length(childPose.Orientation - rootPose.Orientation), 0.0f, 1.0e-4f);
    EXPECT_NEAR(glm::length(childPose.Up - rootPose.Up), 0.0f, 1.0e-4f);
}

// An entity's axes are the columns of its transform. The pose read the columns of the
// inverse, which turn the other way: a camera turned right heard its right side on the left.
TEST_F(AudioRuntimeTicksViaSceneTest, AnAudioPoseTurnsWithItsEntity)
{
    Entity entity = GetScene().CreateEntity("Turned");
    auto& transform = entity.GetComponent<TransformComponent>();
    transform.SetRotationEuler({ 0.0f, glm::half_pi<f32>(), 0.0f }); // looking along -X
    const auto turned = GetScene().GetAudioSourceWorldPose(entity);
    EXPECT_NEAR(glm::length(turned.Orientation - glm::vec3(1.0f, 0.0f, 0.0f)), 0.0f, 1.0e-4f);

    transform.SetRotationEuler({ -0.5f, 0.0f, 0.0f }); // looking down
    const auto pitched = GetScene().GetAudioSourceWorldPose(entity);
    EXPECT_NEAR(glm::length(-pitched.Orientation - glm::vec3(0.0f, -std::sin(0.5f), -std::cos(0.5f))), 0.0f, 1.0e-4f);
    EXPECT_GT(pitched.Up.y, 0.0f);
    EXPECT_LT(pitched.Up.z, 0.0f) << "the head tips forward";
}

// A scale changes how long an axis is, not where it points.
TEST_F(AudioRuntimeTicksViaSceneTest, AVerySmallOrLargeEntityStillFacesWhereItLooks)
{
    Entity entity = GetScene().CreateEntity("Scaled");
    auto& transform = entity.GetComponent<TransformComponent>();
    transform.SetRotationEuler({ 0.0f, glm::pi<f32>(), 0.0f });
    for (const f32 scale : { 1.0f, 1.0e-5f, 1.0e-30f, 1.0e-40f, 1.0e30f })
    {
        SCOPED_TRACE(scale);
        transform.Scale = glm::vec3(scale);
        const auto pose = GetScene().GetAudioSourceWorldPose(entity);
        EXPECT_NEAR(glm::length(pose.Orientation - glm::vec3(0.0f, 0.0f, -1.0f)), 0.0f, 1.0e-4f);
        EXPECT_NEAR(glm::length(pose.Up - glm::vec3(0.0f, 1.0f, 0.0f)), 0.0f, 1.0e-4f);
    }
}

// A parent with a zero scale leaves axes that are parallel or gone. The pose must stay a usable
// pair of directions: the spatializer builds a lookAt from it, which is NaN otherwise.
TEST_F(AudioRuntimeTicksViaSceneTest, ASquashedParentStillGivesAUsablePose)
{
    Entity parent = GetScene().CreateEntity("Squashed");
    Entity child = GetScene().CreateEntity("Ears");
    child.SetParent(parent);
    for (const glm::vec3 scale : { glm::vec3(1.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 1.0f), glm::vec3(0.0f, 1.0f, 1.0f), glm::vec3(0.0f) })
    {
        for (const glm::vec3 turn : { glm::vec3(0.0f), glm::vec3(glm::quarter_pi<f32>(), 0.0f, 0.0f), glm::vec3(-glm::quarter_pi<f32>(), 0.0f, 0.0f), glm::vec3(0.3f, 0.8f, -0.4f) })
        {
            SCOPED_TRACE(::testing::Message() << "scale " << scale.x << ' ' << scale.y << ' ' << scale.z << ", turn " << turn.x << ' ' << turn.y << ' ' << turn.z);
            parent.GetComponent<TransformComponent>().Scale = scale;
            child.GetComponent<TransformComponent>().SetRotationEuler(turn);
            const auto pose = GetScene().GetAudioSourceWorldPose(child);
            EXPECT_NEAR(glm::length(pose.Orientation), 1.0f, 1.0e-4f);
            EXPECT_NEAR(glm::length(pose.Up), 1.0f, 1.0e-4f);
            EXPECT_NEAR(glm::dot(pose.Orientation, pose.Up), 0.0f, 1.0e-4f);
            if (std::abs(pose.Orientation.y) > 0.999f)
            {
                // A listener looks along -Orientation. miniaudio's own spatializer hears +X on
                // the right of one that looks straight up or down.
                EXPECT_NEAR(glm::cross(-pose.Orientation, pose.Up).x, 1.0f, 1.0e-3f);
            }
        }
    }
}

// The same through the mix: a sound on the turned listener's right is louder on the right.
TEST_F(AudioRuntimeTicksViaSceneTest, ATurnedListenerHearsASoundOnTheSideItIsOn)
{
    const auto clip = OloEngine::Tests::WriteSine("side.wav", 480, 0.5f);
    const OloEngine::Tests::OfflineAudio audio;
    ASSERT_TRUE(audio.IsReady());
    m_Listener.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f);
    m_Listener.GetComponent<TransformComponent>().SetRotationEuler({ 0.0f, glm::half_pi<f32>(), 0.0f }); // looking along -X: -Z is right

    Entity sound = GetScene().CreateEntity("Sound");
    sound.GetComponent<TransformComponent>().Translation = { 0.0f, 0.0f, -5.0f };
    auto& component = sound.AddComponent<AudioSourceComponent>();
    component.Source = Ref<AudioSource>::Create(clip.string().c_str());
    auto& config = component.GetConfig();
    config.Looping = true;
    config.Spatialization = true;
    config.MinDistance = 5.0f;
    component.Source->SetConfig(config);
    component.Source->Play();
    RunFrames(2);
    (void)audio.Render(4800);
    const auto mix = audio.Render(4800);
    EXPECT_GT(audio.Rms(mix, 1), 2.0 * audio.Rms(mix, 0));
    component.Source = nullptr; // before the engine goes
}

// Left and right turn over with the head: the listener's up vector reaches the mixer too, from a
// listener component and from the camera that stands in for one.
TEST_F(AudioRuntimeTicksViaSceneTest, AHeadUpsideDownHearsTheRightSideOnItsLeft)
{
    const auto clip = OloEngine::Tests::WriteSine("rolled.wav", 480, 0.5f);
    Entity camera = GetScene().CreateEntity("Camera");
    camera.AddComponent<CameraComponent>().Primary = true;
    m_Listener.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f);
    Entity sound = GetScene().CreateEntity("Sound");
    sound.GetComponent<TransformComponent>().Translation = { 5.0f, 0.0f, 0.0f };
    auto& component = sound.AddComponent<AudioSourceComponent>();
    auto& config = component.GetConfig();
    config.Looping = true;
    config.Spatialization = true;
    config.MinDistance = 5.0f;
    for (const bool byCamera : { false, true })
    {
        m_Listener.GetComponent<AudioListenerComponent>().Active = !byCamera;
        Entity ears = byCamera ? camera : m_Listener;
        for (const bool rolled : { false, true })
        {
            SCOPED_TRACE(::testing::Message() << (byCamera ? "camera" : "listener") << (rolled ? ", upside down" : ", upright"));
            const OloEngine::Tests::OfflineAudio audio;
            ASSERT_TRUE(audio.IsReady());
            ears.GetComponent<TransformComponent>().SetRotationEuler({ 0.0f, 0.0f, rolled ? glm::pi<f32>() : 0.0f });
            component.Source = Ref<AudioSource>::Create(clip.string().c_str());
            component.Source->SetConfig(config);
            component.Source->Play();
            RunFrames(2);
            (void)audio.Render(4800);
            const auto mix = audio.Render(4800);
            EXPECT_GT(audio.Rms(mix, rolled ? 0 : 1), 2.0 * audio.Rms(mix, rolled ? 1 : 0));
            component.Source = nullptr; // before the engine goes
        }
    }
}

// Where the listener looks and which way is up change for the mixer in one step: a block never
// hears the new direction with the old up vector. Before a read both are still the old ones.
TEST_F(AudioRuntimeTicksViaSceneTest, TheMixerGetsDirectionAndUpTogether)
{
    const OloEngine::Tests::OfflineAudio audio;
    ASSERT_TRUE(audio.IsReady());
    auto* mixer = static_cast<ma_engine*>(AudioEngine::GetEngine());
    const auto facing = [mixer]
    {
        const ma_vec3f direction = ::ma_engine_listener_get_direction(mixer, 0);
        const ma_vec3f up = ::ma_engine_listener_get_world_up(mixer, 0);
        return std::pair{ glm::vec3(direction.x, direction.y, direction.z), glm::vec3(up.x, up.y, up.z) };
    };
    auto& transform = m_Listener.GetComponent<TransformComponent>();
    transform.SetRotationEuler(glm::vec3(0.0f));
    RunFrames(1);
    (void)audio.Render(480);
    const auto before = facing();
    EXPECT_NEAR(glm::length(before.first - glm::vec3(0.0f, 0.0f, -1.0f)), 0.0f, 1.0e-4f);

    transform.SetRotationEuler({ -glm::half_pi<f32>(), 0.0f, 0.0f }); // straight down
    RunFrames(1);
    const auto waiting = facing();
    EXPECT_NEAR(glm::length(waiting.first - before.first), 0.0f, 1.0e-4f);
    EXPECT_NEAR(glm::length(waiting.second - before.second), 0.0f, 1.0e-4f);
    (void)audio.Render(480);
    const auto after = facing();
    EXPECT_NEAR(glm::length(after.first - glm::vec3(0.0f, -1.0f, 0.0f)), 0.0f, 1.0e-3f);
    EXPECT_NEAR(glm::length(after.second - glm::vec3(0.0f, 0.0f, -1.0f)), 0.0f, 1.0e-3f);
}

// A scene with no listener is heard from its camera, not from the world origin.
TEST_F(AudioRuntimeTicksViaSceneTest, WithoutAListenerThePrimaryCameraHears)
{
    Entity camera = GetScene().CreateEntity("Camera");
    camera.GetComponent<TransformComponent>().Translation = { 40.0f, 600.0f, -70.0f };
    camera.AddComponent<CameraComponent>().Primary = true;
    RunFrames(1);
    EXPECT_NEAR(Audio::VoiceManager::Get().GetListenerPosition().x, 1.0f, 1.0e-4f) << "a listener that exists is used";

    m_Listener.GetComponent<AudioListenerComponent>().Active = false;
    RunFrames(1);
    EXPECT_NEAR(glm::length(Audio::VoiceManager::Get().GetListenerPosition() - glm::vec3(40.0f, 600.0f, -70.0f)), 0.0f, 1.0e-3f);
}

// The audio engine has one listener. Whoever becomes it brings its own cone: one left behind
// would mute everything behind the next listener.
TEST_F(AudioRuntimeTicksViaSceneTest, EveryChangeOfListenerAppliesItsOwnCone)
{
    const OloEngine::Tests::OfflineAudio audio;
    ASSERT_TRUE(audio.IsReady());
    const auto innerAngle = [this, &audio]
    {
        RunFrames(1);
        (void)audio.Render(480); // applies the cone, then mixes
        f32 inner = 0.0f;
        f32 outer = 0.0f;
        f32 gain = 0.0f;
        ::ma_engine_listener_get_cone(static_cast<ma_engine*>(AudioEngine::GetEngine()), 0, &inner, &outer, &gain);
        return inner;
    };
    const auto narrow = [](AudioListenerComponent& component, f32 angle)
    {
        component.Config.ConeInnerAngle = angle;
        component.Config.ConeOuterAngle = angle;
        component.Config.ConeOuterGain = 0.0f;
    };
    Entity camera = GetScene().CreateEntity("Camera");
    camera.AddComponent<CameraComponent>().Primary = true;
    Entity second = GetScene().CreateEntity("Second Listener");
    second.AddComponent<AudioListenerComponent>().Active = false;
    const auto choose = [&](bool first, bool other)
    {
        m_Listener.GetComponent<AudioListenerComponent>().Active = first;
        second.GetComponent<AudioListenerComponent>().Active = other;
    };
    narrow(m_Listener.GetComponent<AudioListenerComponent>(), 1.0f);
    narrow(second.GetComponent<AudioListenerComponent>(), 2.0f);
    const f32 all = AudioListenerConfig{}.ConeInnerAngle;

    choose(false, false);
    EXPECT_NEAR(innerAngle(), all, 1.0e-4f) << "the camera hears all around";
    choose(true, false);
    EXPECT_NEAR(innerAngle(), 1.0f, 1.0e-4f);
    choose(false, false);
    EXPECT_NEAR(innerAngle(), all, 1.0e-4f) << "and does again after a listener with a cone";
    choose(true, false);
    EXPECT_NEAR(innerAngle(), 1.0f, 1.0e-4f) << "a listener that comes back";
    choose(false, true);
    EXPECT_NEAR(innerAngle(), 2.0f, 1.0e-4f);
    choose(true, false);
    EXPECT_NEAR(innerAngle(), 1.0f, 1.0e-4f) << "from one component to another";
    narrow(m_Listener.GetComponent<AudioListenerComponent>(), 3.0f);
    EXPECT_NEAR(innerAngle(), 3.0f, 1.0e-4f) << "a script changes the cone while it listens";
}

TEST_F(AudioRuntimeTicksViaSceneTest, ListenerRefIsAllocatedAndTickingRunsCleanly)
{
    auto& ac = m_Listener.GetComponent<AudioListenerComponent>();
    ASSERT_TRUE(ac.Listener)
        << "Scene::InitAudioRuntime did not allocate Ref<AudioListener> for "
           "an entity with AudioListenerComponent — listener iteration is broken.";

    // Tick many frames with the listener active. If the audio loop in
    // OnUpdateRuntime dereferences a null Ref<> or hits stale state, this
    // crashes (the assertion only runs if we survive).
    RunFrames(30); // 0.5s

    EXPECT_TRUE(ac.Listener)
        << "Listener Ref<> went null during ticking";
    EXPECT_TRUE(ac.Active)
        << "Active flag was mutated by the sync loop";

    // Move the entity, tick more. The listener SetPosition path runs each
    // tick — crashing or asserting here would mean the listener writes
    // (which go into miniaudio internals) blew up on a stale handle.
    m_Listener.GetComponent<TransformComponent>().Translation = { -5.0f, 10.0f, 4.0f };
    RunFrames(10);

    EXPECT_TRUE(ac.Listener);
    EXPECT_TRUE(ac.Active);
}
