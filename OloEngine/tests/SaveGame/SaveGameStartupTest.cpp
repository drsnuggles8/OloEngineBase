// OLO_TEST_LAYER: integration
#include "OloEnginePCH.h"
#include "TestTempDir.h"
#include "Functional/Helpers/AnimationFixtures.h"
#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Scene/Scene.h"
#include "TestPaths.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>

using namespace OloEngine;

namespace
{
    void VerifySynchronousStartupLoad(const std::filesystem::path& projectDir)
    {
        ApplicationSpecification spec;
        spec.Name = "Checkpoint startup test";
        spec.IsHeadless = true;
        spec.WorkingDirectory = OLO_TEST_EDITOR_ROOT;
        Application app(spec);
        ProjectConfig config;
        config.AssetDirectory = "Assets";
        Project::NewInMemory(projectDir, config);
        const auto assets = projectDir / "Assets";
        std::filesystem::create_directories(assets);
        std::filesystem::create_directories(projectDir / "Saves");
        std::ofstream(assets / "Loader.lua") << R"(
            return {
                OnCreate = function(id)
                    loaderCalls = (loaderCalls or 0) + 1
                    assert(loaderCalls == 1)
                    assert(SaveGame.Load("startup") == 0)
                    assert(loaderCalls == 1)
                    entity_utils.set_translation(id, vec3.new(7, 0, 0))
                end,
                OnUpdate = function(id) entity_utils.set_translation(id, vec3.new(8, 0, 0)) end
            })";
        std::ofstream(assets / "Observer.lua") << R"(
            return {
                OnCreate = function(id) entity_utils.set_translation(id, vec3.new(1, 0, 0)) end,
                OnUpdate = function(id) entity_utils.set_translation(id, vec3.new(2, 0, 0)) end
            })";
        auto scene = Scene::Create();
        auto addScript = [&](const char* tag, const char* file)
        {
            auto e = scene->CreateEntity(tag);
            e.AddComponent<LuaScriptComponent>().ScriptFile = file;
            return e.GetUUID();
        };
        const UUID loader = addScript("Loader", "Loader.lua");
        const UUID observer = addScript("Before", "Observer.lua");
        const UUID savedOnly = addScript("Saved only", "Observer.lua");
        const auto payload = SaveGameSerializer::CaptureSceneState(*scene);
        SaveGameHeader header;
        header.EntityCount = 3;
        header.PayloadUncompressedSize = payload.size();
        ASSERT_TRUE(SaveGameFile::Write(projectDir / "Saves/startup.olosave", header, {}, {}, payload));
        scene->DestroyEntity(scene->GetEntityByUUID(savedOnly));
        scene->GetEntityByUUID(loader).GetComponent<LuaScriptComponent>().ScriptFile = "./Loader.lua";

        scene->OnRuntimeStart();
        const auto x = [&](UUID id)
        {
            const auto e = scene->TryGetEntityWithUUID(id);
            return e ? e->GetComponent<TransformComponent>().Translation.x : -1.0f;
        };
        EXPECT_FLOAT_EQ(x(loader), 7.0f);
        EXPECT_FLOAT_EQ(x(observer), 1.0f);
        EXPECT_FLOAT_EQ(x(savedOnly), 1.0f);
        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        EXPECT_FLOAT_EQ(x(loader), 8.0f);
        EXPECT_FLOAT_EQ(x(observer), 2.0f);
        EXPECT_FLOAT_EQ(x(savedOnly), 2.0f);
        scene->OnRuntimeStop();
    }

    // A host restoring a checkpoint into a scene in Play (the editor's Quick
    // Load): the runtime stops while the old registry is installed and starts on
    // the restored one, so every script entity has an instance again (#1989:
    // before, none did, and each frame logged "Could not find ScriptInstance").
    void VerifyLoadDuringPlay(const std::filesystem::path& projectDir)
    {
        ApplicationSpecification spec;
        spec.Name = "Load during play test";
        spec.IsHeadless = true;
        spec.WorkingDirectory = OLO_TEST_EDITOR_ROOT;
        Application app(spec);
        ProjectConfig config;
        config.AssetDirectory = "Assets";
        Project::NewInMemory(projectDir, config);
        const auto assets = projectDir / "Assets";
        std::filesystem::create_directories(assets);
        std::ofstream(assets / "Observer.lua") << R"(
            return {
                OnCreate = function(id) entity_utils.set_translation(id, vec3.new(1, 0, 0)) end,
                OnUpdate = function(id) entity_utils.set_translation(id, vec3.new(2, 0, 0)) end
            })";
        auto scene = Scene::Create();
        auto observer = scene->CreateEntity("Observer");
        observer.AddComponent<LuaScriptComponent>().ScriptFile = "Observer.lua";
        const UUID observerID = observer.GetUUID();
        auto actor = scene->CreateEntity("Paused before saving");
        const UUID actorID = actor.GetUUID();
        using namespace OloEngine::Functional::Fixtures;
        const std::array clips{ MakeTranslationClip(1.0f) };
        ModelImporter::PopulateAnimatedEntityFromParts(actor, Ref<MeshSource>::Create(), MakeSingleBoneSkeleton(), clips, nullptr, "Fox.gltf");

        scene->OnRuntimeStart();
        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        auto& animation = scene->GetEntityByUUID(actorID).GetComponent<AnimationStateComponent>();
        animation.m_IsPlaying = false;
        animation.m_CurrentTime = 0.5f;
        const auto checkpoint = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, checkpoint));

        const auto x = [&]
        { return scene->GetEntityByUUID(observerID).GetComponent<TransformComponent>().Translation.x; };
        EXPECT_TRUE(scene->IsRunning());
        EXPECT_FLOAT_EQ(x(), 1.0f) << "the restored entity's script was created afresh";
        scene->GetEntityByUUID(observerID).GetComponent<TransformComponent>().Translation.x = 9.0f;
        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        EXPECT_FLOAT_EQ(x(), 2.0f) << "and it runs";
        // The checkpoint's paused playback survives the restart exactly once.
        const auto& inGame = scene->GetEntityByUUID(actorID).GetComponent<AnimationStateComponent>();
        EXPECT_FALSE(inGame.m_IsPlaying);
        EXPECT_FLOAT_EQ(inGame.m_CurrentTime, 0.5f);
        scene->OnRuntimeStop();
        scene->OnRuntimeStart();
        EXPECT_TRUE(scene->GetEntityByUUID(actorID).GetComponent<AnimationStateComponent>().m_IsPlaying)
            << "a later fresh start autoplays";
        scene->OnRuntimeStop();
    }
} // namespace

TEST(SaveGameStartupTest, LoadDuringPlayRestartsTheRuntimeOnTheRestoredWorld)
{
    const auto oldStyle = GTEST_FLAG_GET(death_test_style);
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_EXIT({
        const auto project = OloEngine::Tests::TempDir("load-during-play-project");
        VerifyLoadDuringPlay(project);
        std::filesystem::remove_all(project);
        std::_Exit(::testing::Test::HasFailure() ? 1 : 0); }, ::testing::ExitedWithCode(0), "");
    GTEST_FLAG_SET(death_test_style, oldStyle);
}

TEST(SaveGameStartupTest, SynchronousLoadRecoversScriptInstancesAndShutsDownCleanly)
{
    // Application owns process-wide scripting, physics and scheduler state.
    // Exercise its real startup and shutdown in a fresh process.
    const auto oldStyle = GTEST_FLAG_GET(death_test_style);
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_EXIT({
        const auto project = OloEngine::Tests::TempDir("startup-project");
        VerifySynchronousStartupLoad(project);
        std::filesystem::remove_all(project);
        std::_Exit(::testing::Test::HasFailure() ? 1 : 0); }, ::testing::ExitedWithCode(0), "");
    GTEST_FLAG_SET(death_test_style, oldStyle);
}
