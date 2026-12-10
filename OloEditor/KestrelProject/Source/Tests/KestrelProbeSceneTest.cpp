// A Kestrel component is authored data like any engine component: it must survive
// every way a scene is written, copied and restored. Each case here is one of the
// engine touch-points that walks the active game module's components.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Probe/KestrelProbeComponent.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Prefab.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Serialization/Archive.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <limits>
#include <string>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    class KestrelProbeScene : public KestrelSceneTest
    {
      protected:
        Entity AddProbe(const std::string& name, f32 rate)
        {
            Entity entity = m_Scene->CreateEntity(name);
            entity.AddComponent<KestrelProbeComponent>().Rate = rate;
            return entity;
        }
    };

    TEST_F(KestrelProbeScene, SceneYamlRoundTripKeepsTheAuthoredRateAndDropsRuntimeState)
    {
        Entity probe = AddProbe("Probe", 7.5f);
        auto& authored = probe.GetComponent<KestrelProbeComponent>();
        authored.Accumulated = 123.0f; // runtime state: must not reach the file
        authored.Ticks = 9;
        const UUID id = probe.GetUUID();

        const std::string yaml = SceneSerializer(m_Scene).SerializeToYAML();
        EXPECT_NE(yaml.find("GameModule: Kestrel"), std::string::npos) << "the scene records the module it was saved with";
        EXPECT_NE(yaml.find("KestrelProbeComponent:"), std::string::npos);
        EXPECT_NE(yaml.find("Rate: 7.5"), std::string::npos);
        EXPECT_EQ(yaml.find("Accumulated"), std::string::npos) << "runtime state leaked into the scene file";
        EXPECT_EQ(yaml.find("Ticks"), std::string::npos) << "runtime state leaked into the scene file";

        Ref<Scene> reloaded = Scene::Create();
        ASSERT_TRUE(SceneSerializer(reloaded).DeserializeFromYAML(yaml));
        Entity loaded = reloaded->TryGetEntityWithUUID(id).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(loaded));
        ASSERT_TRUE(loaded.HasComponent<KestrelProbeComponent>());
        const auto& restored = loaded.GetComponent<KestrelProbeComponent>();
        EXPECT_FLOAT_EQ(restored.Rate, 7.5f);
        EXPECT_FLOAT_EQ(restored.Accumulated, 0.0f);
        EXPECT_EQ(restored.Ticks, 0u);

        // Save, load, save again: byte-identical, or the editor would dirty a scene by opening it.
        EXPECT_EQ(SceneSerializer(reloaded).SerializeToYAML(), yaml);
    }

    TEST_F(KestrelProbeScene, AnOutOfRangeRateInTheFileIsClampedOnLoad)
    {
        const UUID id = AddProbe("Probe", 1.0f).GetUUID();
        std::string yaml = SceneSerializer(m_Scene).SerializeToYAML();
        const std::string authored = "Rate: 1";
        const sizet at = yaml.find(authored);
        ASSERT_NE(at, std::string::npos);
        yaml.replace(at, authored.size(), "Rate: 50000");

        Ref<Scene> reloaded = Scene::Create();
        ASSERT_TRUE(SceneSerializer(reloaded).DeserializeFromYAML(yaml));
        Entity loaded = reloaded->TryGetEntityWithUUID(id).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(loaded));
        EXPECT_FLOAT_EQ(loaded.GetComponent<KestrelProbeComponent>().Rate, 1000.0f);
    }

    // The scene-level half of the refusal: a scene saved with one module cannot be
    // loaded with another active, because its game components would be dropped.
    TEST_F(KestrelProbeScene, ASceneSavedWithAnotherModuleIsRefused)
    {
        AddProbe("Probe", 2.0f);
        std::string yaml = SceneSerializer(m_Scene).SerializeToYAML();
        const std::string recorded = "GameModule: Kestrel";
        const sizet at = yaml.find(recorded);
        ASSERT_NE(at, std::string::npos);
        yaml.replace(at, recorded.size(), "GameModule: SomeOtherGame");

        Ref<Scene> reloaded = Scene::Create();
        EXPECT_FALSE(SceneSerializer(reloaded).DeserializeFromYAML(yaml));
    }

    // Scene::Copy is what Play does. A component missing from it reverts to nothing
    // the moment the user presses Play.
    TEST_F(KestrelProbeScene, SceneCopyForPlayCarriesTheProbe)
    {
        const UUID id = AddProbe("Probe", 3.25f).GetUUID();

        Ref<Scene> playing = Scene::Copy(m_Scene);
        Entity copied = playing->TryGetEntityWithUUID(id).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(copied));
        ASSERT_TRUE(copied.HasComponent<KestrelProbeComponent>());
        EXPECT_FLOAT_EQ(copied.GetComponent<KestrelProbeComponent>().Rate, 3.25f);

        // ...and it is a copy: the play scene's simulation must not write the edit scene.
        copied.GetComponent<KestrelProbeComponent>().Rate = 99.0f;
        EXPECT_FLOAT_EQ(m_Scene->GetEntityByUUID(id).GetComponent<KestrelProbeComponent>().Rate, 3.25f);
    }

    TEST_F(KestrelProbeScene, DuplicateEntityCarriesTheProbe)
    {
        Entity original = AddProbe("Probe", 4.5f);
        Entity duplicate = m_Scene->DuplicateEntity(original);
        ASSERT_TRUE(duplicate.HasComponent<KestrelProbeComponent>());
        EXPECT_FLOAT_EQ(duplicate.GetComponent<KestrelProbeComponent>().Rate, 4.5f);
    }

    TEST_F(KestrelProbeScene, PrefabInstantiationCarriesTheProbe)
    {
        // A prefab needs an asset handle before it can be authored; a test has no
        // asset manager to hand one out.
        class HandledPrefab : public Prefab
        {
          public:
            HandledPrefab()
            {
                SetHandle(UUID{});
            }
        };

        Entity source = AddProbe("Probe", 6.0f);
        Ref<Prefab> prefab = Ref<HandledPrefab>::Create();
        prefab->Create(source, false);

        Entity instance = prefab->Instantiate(*m_Scene);
        ASSERT_TRUE(instance);
        ASSERT_TRUE(instance.HasComponent<KestrelProbeComponent>());
        EXPECT_FLOAT_EQ(instance.GetComponent<KestrelProbeComponent>().Rate, 6.0f);
    }

    // The module's smoke scene, which a live run of the editor, the runtime or the
    // server opens to see the module work (its ProbeSelfTest script logs the result).
    TEST_F(KestrelProbeScene, TheCommittedModuleProbeSceneLoadsWithItsProbe)
    {
        const std::filesystem::path committed = ProjectDirectory() / "Assets" / "Scenes" / "ModuleProbe.olo";
        ASSERT_TRUE(std::filesystem::is_regular_file(committed)) << committed;
        // A copy in the test's own directory: a load writes a .scenebin sidecar next
        // to the file, which in the checkout would make the next run load the sidecar
        // instead of the YAML this test is about.
        const std::filesystem::path directory = FreshTempDir("KestrelProbeScene_Committed");
        const std::filesystem::path scene = directory / "ModuleProbe.olo";
        std::filesystem::copy_file(committed, scene);
        ASSERT_TRUE(SceneSerializer(m_Scene).Deserialize(scene));

        Entity probe = m_Scene->TryGetEntityWithUUID(UUID(173100000000001ull)).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(probe));
        ASSERT_TRUE(probe.HasComponent<KestrelProbeComponent>());
        EXPECT_FLOAT_EQ(probe.GetComponent<KestrelProbeComponent>().Rate, 2.0f);
        ASSERT_TRUE(probe.HasComponent<ScriptComponent>());
        EXPECT_EQ(probe.GetComponent<ScriptComponent>().ClassName, "Kestrel.ProbeSelfTest");
    }

    // The amendment to #1731: nothing outside the module writes its state, and a
    // script's entity lifetime calls are such a path (C#, Lua and visual scripts
    // all queue through ScriptDestroyEntity / ScriptInstantiatePrefab).
    TEST_F(KestrelProbeScene, AScriptCannotDestroyAnEntityThatCarriesModuleState)
    {
        Entity parent = m_Scene->CreateEntity("Parent");
        Entity probe = AddProbe("Probe", 1.0f);
        probe.SetParent(parent);
        Entity plain = m_Scene->CreateEntity("Plain");
        const UUID parentId = parent.GetUUID();
        const UUID probeId = probe.GetUUID();
        const UUID plainId = plain.GetUUID();

        m_Scene->ScriptDestroyEntity(probeId);
        m_Scene->ScriptDestroyEntity(parentId); // a child carries module state
        m_Scene->ScriptDestroyEntity(plainId);
        m_Scene->FlushPendingEntityCommands();

        EXPECT_TRUE(m_Scene->TryGetEntityWithUUID(probeId).has_value());
        EXPECT_TRUE(m_Scene->TryGetEntityWithUUID(parentId).has_value());
        EXPECT_FALSE(m_Scene->TryGetEntityWithUUID(plainId).has_value()) << "an ordinary entity must still be destroyable";
    }

    // A save-game is the one place runtime state is persisted.
    TEST_F(KestrelProbeScene, SaveGameRoundTripRestoresRuntimeState)
    {
        UseOneTickPerStep(*m_Scene);
        Entity probe = AddProbe("Probe", 2.0f);
        const UUID id = probe.GetUUID();
        RunFrames(30);
        const KestrelProbeComponent saved = probe.GetComponent<KestrelProbeComponent>();
        ASSERT_EQ(saved.Ticks, 30u);
        ASSERT_GT(saved.Accumulated, 0.0f);

        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());

        // Diverge, then restore.
        RunFrames(30);
        ASSERT_EQ(probe.GetComponent<KestrelProbeComponent>().Ticks, 60u);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, save));

        Entity restored = m_Scene->TryGetEntityWithUUID(id).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(restored));
        ASSERT_TRUE(restored.HasComponent<KestrelProbeComponent>());
        const auto& after = restored.GetComponent<KestrelProbeComponent>();
        EXPECT_FLOAT_EQ(after.Rate, saved.Rate);
        EXPECT_FLOAT_EQ(after.Accumulated, saved.Accumulated);
        EXPECT_EQ(after.Ticks, saved.Ticks);
        EXPECT_EQ(after.RateSince, saved.RateSince);
        EXPECT_FLOAT_EQ(after.AccumulatedAtRateSince, saved.AccumulatedAtRateSince);
        EXPECT_EQ(after.TicksAtRateSince, saved.TicksAtRateSince);
    }

    TEST_F(KestrelProbeScene, ProbeSaveBlockRejectsWrongVersionAndInvalidValues)
    {
        const auto* info = GameModuleHost::FindActiveComponent("KestrelProbeComponent");
        ASSERT_NE(info, nullptr);
        const auto refuses = [info](u32 version, f32 rate, f32 accumulated)
        {
            std::vector<u8> bytes;
            FMemoryWriter writer(bytes);
            u32 ticks = 1;
            u64 rateSince = 0;
            f32 accumulatedAtRateSince = 0.0f;
            u32 ticksAtRateSince = 0;
            writer << version << rate << accumulated << ticks << rateSince << accumulatedAtRateSince << ticksAtRateSince;
            FMemoryReader reader(bytes);
            reader.ArIsSaveGame = true;
            KestrelProbeComponent loaded;
            info->SerializeSaveGame(reader, &loaded);
            return reader.IsError();
        };
        EXPECT_TRUE(refuses(1, 1.0f, 0.0f)) << "version 1 has no rate starting point (#1849)";
        EXPECT_TRUE(refuses(2, -1.0f, 0.0f));
        EXPECT_TRUE(refuses(2, 1.0f, std::numeric_limits<f32>::quiet_NaN()));
        EXPECT_FALSE(refuses(2, 1.0f, 0.0f));
    }
} // namespace Kestrel::Tests
