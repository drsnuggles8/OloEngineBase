// OLO_TEST_LAYER: integration
#include "OloEnginePCH.h"
#include "TestTempDir.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Dialogue/DialogueSystem.h"
#include "OloEngine/Dialogue/DialogueTreeAsset.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "OloEngine/Scripting/Lua/LuaScriptEngine.h"
#include "OloEngine/Scripting/VisualScript/VisualScriptGraph.h"
#include "OloEngine/Scripting/VisualScript/VisualScriptNodeRegistry.h"
#include "OloEngine/Scripting/VisualScript/VisualScriptSystem.h"
#include "TestPaths.h"

#include <gtest/gtest.h>
#include <sol/sol.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <string>
#include <vector>

// =============================================================================
// SaveGameInTickLoadTest: a save-game load asked for inside a tick is queued and
// restored when the tick returns (#2001).
//
// Before, the restore replaced the registry under its caller: the dialogue or
// visual-script system still on the stack, the script loops' views, the Jolt
// step. Each case loads from a different callback inside the tick and checks
// the same contract. The call returns Queued and the world is unchanged until
// the tick ends. After it, the restored world holds the saved entities, every
// script entity has exactly one live instance (none stale for an entity the
// restore removed, none missing for one it added), and the scripts run on.
// Under the clangcl-asan preset the same cases prove no use-after-free.
//
// Application owns process-wide scripting, physics and scheduler state, so each
// case runs in a fresh process, like SaveGameStartupTest.
// =============================================================================

using namespace OloEngine;

namespace OloEngine::Scripting
{
    sol::state* GetState();
} // namespace OloEngine::Scripting

namespace
{
    namespace fs = std::filesystem;

    constexpr const char* kSlot = "intick";

    // Every case's script population: an observer in the save and in the running
    // world, one only in the save, and one only in the running world.
    constexpr const char* kObserverLua = R"(
        return {
            OnCreate = function(id) entity_utils.set_translation(id, vec3.new(1, 0, 0)) end,
            OnUpdate = function(id) entity_utils.set_translation(id, vec3.new(2, 0, 0)) end
        })";

    struct InTickCase
    {
        // Adds the entity, or entities, whose callback loads kSlot inside a tick.
        // Runs before the save is captured, so they are in the save too.
        std::function<void(Scene&, const fs::path& assets)> AddTrigger;
        // After OnRuntimeStart, for what exists only once the runtime runs.
        std::function<void(Scene&)> AfterStart;
        // After the restoring tick: what the trigger observed during its call.
        std::function<void()> CheckTriggerObservations;
        u32 MaxTicks = 1;
        // The slot the save is written to: the one the trigger loads.
        std::string Slot = kSlot;
        // When set, each frame is the editor's and OloRuntime's fixed-step update
        // catching up this many steps (OnUpdateRuntimeFixed), not one OnUpdateRuntime.
        u32 FixedStepsPerFrame = 0;
    };

    [[nodiscard]] f32 TranslationX(const Scene& scene, OloEngine::UUID id)
    {
        const auto entity = scene.TryGetEntityWithUUID(id);
        return entity ? entity->GetComponent<TransformComponent>().Translation.x : -1.0f;
    }

    [[nodiscard]] std::set<u64> ToSet(const TArray<OloEngine::UUID>& ids)
    {
        std::set<u64> set;
        for (const OloEngine::UUID id : ids)
            set.insert(static_cast<u64>(id));
        return set;
    }

    // Exactly one live instance per script entity: the instance maps are keyed by
    // entity OloEngine::UUID and hold at most one each, so the sets must match.
    void ExpectOneInstancePerScriptEntity(Scene& scene, const char* when)
    {
        std::set<u64> luaEntities;
        for (auto [handle, id, lua] : scene.GetAllEntitiesWith<IDComponent, LuaScriptComponent>().each())
        {
            if (!lua.ScriptFile.empty())
                luaEntities.insert(static_cast<u64>(id.ID));
        }
        EXPECT_EQ(ToSet(LuaScriptEngine::GetEntityInstanceIDs()), luaEntities)
            << when << ": a Lua script entity has no live instance, or an instance outlived its entity";

        std::set<u64> managedEntities;
        for (auto [handle, id, script] : scene.GetAllEntitiesWith<IDComponent, ScriptComponent>().each())
        {
            if (!script.ClassName.empty())
                managedEntities.insert(static_cast<u64>(id.ID));
        }
        EXPECT_EQ(ToSet(ScriptEngine::GetEntityInstanceIDs()), managedEntities)
            << when << ": a C# script entity has no live instance, or an instance outlived its entity";
    }

    void RunInTickLoad(const fs::path& projectDir, const InTickCase& testCase)
    {
        ApplicationSpecification spec;
        spec.Name = "In-tick load test";
        spec.IsHeadless = true;
        spec.WorkingDirectory = OLO_TEST_EDITOR_ROOT;
        Application app(spec);
        ProjectConfig config;
        config.AssetDirectory = "Assets";
        Project::NewInMemory(projectDir, config);
        const fs::path assets = projectDir / "Assets";
        fs::create_directories(assets);
        fs::create_directories(projectDir / "Saves");
        auto assetManager = Ref<EditorAssetManager>::Create();
        assetManager->Initialize(false);
        Project::SetAssetManager(assetManager);
        std::ofstream(assets / "Observer.lua") << kObserverLua;

        auto scene = Scene::Create();
        auto addObserver = [&scene](const char* tag)
        {
            auto entity = scene->CreateEntity(tag);
            entity.AddComponent<LuaScriptComponent>().ScriptFile = "Observer.lua";
            return entity.GetUUID();
        };
        const OloEngine::UUID observer = addObserver("Observer");
        const OloEngine::UUID savedOnly = addObserver("Saved only");
        testCase.AddTrigger(*scene, assets);
        if (::testing::Test::HasFatalFailure())
            return;

        const auto payload = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_FALSE(payload.empty());
        SaveGameHeader header;
        SaveGameManager::StampGameModule(header, *scene);
        header.EntityCount = static_cast<u32>(scene->GetAllEntitiesWith<IDComponent>().size());
        header.PayloadUncompressedSize = payload.size();
        SaveGameMetadata metadata;
        metadata.TimestampUTC = 1; // QuickLoad picks the newest quick-save by its timestamp
        ASSERT_TRUE(SaveGameFile::Write(SaveGameManager::GetSaveFilePath(testCase.Slot), header, metadata, {}, payload));

        scene->DestroyEntity(scene->GetEntityByUUID(savedOnly));
        const OloEngine::UUID afterSave = addObserver("After save");

        scene->OnRuntimeStart();
        if (testCase.AfterStart)
            testCase.AfterStart(*scene);
        if (::testing::Test::HasFatalFailure())
            return;
        ExpectOneInstancePerScriptEntity(*scene, "before the load");

        // The restore lands at the end of the tick whose callback asked for it.
        u32 ticks = 0;
        constexpr f32 kStep = 1.0f / 60.0f;
        while (scene->TryGetEntityWithUUID(afterSave) && ticks < testCase.MaxTicks)
        {
            if (testCase.FixedStepsPerFrame > 0)
                scene->OnUpdateRuntimeFixed(Timestep{ kStep * (static_cast<f32>(testCase.FixedStepsPerFrame) + 0.5f) }, kStep);
            else
                scene->OnUpdateRuntime(Timestep{ kStep });
            ++ticks;
        }
        testCase.CheckTriggerObservations();
        ASSERT_FALSE(scene->TryGetEntityWithUUID(afterSave).has_value())
            << "no load was restored within " << testCase.MaxTicks << " ticks";
        EXPECT_FALSE(scene->HasQueuedCheckpointLoad());

        EXPECT_TRUE(scene->IsRunning()) << "the restore restarts the runtime on the restored world";
        EXPECT_TRUE(scene->TryGetEntityWithUUID(savedOnly).has_value()) << "the saved world was not restored";
        ExpectOneInstancePerScriptEntity(*scene, "after the restoring tick");
        EXPECT_FLOAT_EQ(TranslationX(*scene, observer), 1.0f) << "the restored entity's script was created afresh";
        EXPECT_FLOAT_EQ(TranslationX(*scene, savedOnly), 1.0f) << "the entity only the save holds got its script";

        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        EXPECT_FLOAT_EQ(TranslationX(*scene, observer), 2.0f) << "and the scripts run on";
        EXPECT_FLOAT_EQ(TranslationX(*scene, savedOnly), 2.0f);
        ExpectOneInstancePerScriptEntity(*scene, "a tick later");
        scene->OnRuntimeStop();
    }

    // What a Lua trigger recorded in globals during its call: the call's result,
    // and whether the world from before the load was still there on the next line.
    // The Lua state outlives the runtime restart; the globals also keep the
    // restored trigger from asking again.
    void ExpectLuaObservedAQueuedLoad()
    {
        sol::state* lua = Scripting::GetState();
        ASSERT_NE(lua, nullptr);
        const sol::optional<int> result = (*lua)["inTickLoadResult"];
        ASSERT_TRUE(result.has_value()) << "the trigger never called SaveGame.Load";
        EXPECT_EQ(*result, static_cast<int>(SaveLoadResult::Queued));
        const sol::optional<bool> unchanged = (*lua)["inTickWorldUnchanged"];
        EXPECT_TRUE(unchanged.value_or(false)) << "the world changed before the tick ended";
    }

    // The loader also asks for a save that does not exist after queuing the real
    // one. That later failure is what GetLastLoadFailure reports once the queued
    // load has completed: a queued load's success does not wipe it.
    constexpr const char* kLoaderThenMissingLua = R"(
        return {
            OnUpdate = function(id)
                if inTickLoadResult == nil then
                    inTickLoadResult = SaveGame.Load("intick")
                    inTickWorldUnchanged = entity_utils.find_by_name("After save") ~= nil
                    inTickLaterResult = SaveGame.Load("missing")
                end
            end
        })";

    void VerifyLuaOnUpdateLoad(const fs::path& projectDir)
    {
        InTickCase testCase;
        testCase.AddTrigger = [](Scene& scene, const fs::path& assets)
        {
            std::ofstream(assets / "Loader.lua") << kLoaderThenMissingLua;
            scene.CreateEntity("Loader").AddComponent<LuaScriptComponent>().ScriptFile = "Loader.lua";
        };
        testCase.CheckTriggerObservations = []
        {
            ExpectLuaObservedAQueuedLoad();
            const sol::optional<int> later = (*Scripting::GetState())["inTickLaterResult"];
            EXPECT_EQ(later.value_or(-1), static_cast<int>(SaveLoadResult::FileNotFound));
            EXPECT_EQ(SaveGameManager::GetLastLoadFailure().Result, SaveLoadResult::FileNotFound)
                << "the queued load's success wiped the failure of the load asked for after it";
            EXPECT_EQ(SaveGameManager::GetLastLoadFailure().Slot, "missing");
        };
        RunInTickLoad(projectDir, testCase);
    }

    // A fixed-step frame that catches up four steps: the loader asks for the load
    // in the first, and no later step of that frame may run on the world the load
    // replaces. The loader counts the updates it sees before the restore.
    void VerifyAFixedStepFrameStopsAtTheStepThatQueuedTheLoad(const fs::path& projectDir)
    {
        InTickCase testCase;
        testCase.AddTrigger = [](Scene& scene, const fs::path& assets)
        {
            std::ofstream(assets / "Loader.lua") << R"(
                return {
                    OnUpdate = function(id)
                        -- Only the world from before the restore has "After save".
                        if entity_utils.find_by_name("After save") == nil then return end
                        inTickUpdatesBeforeRestore = (inTickUpdatesBeforeRestore or 0) + 1
                        if inTickLoadResult == nil then
                            inTickLoadResult = SaveGame.Load("intick")
                            inTickWorldUnchanged = entity_utils.find_by_name("After save") ~= nil
                        end
                    end
                })";
            scene.CreateEntity("Loader").AddComponent<LuaScriptComponent>().ScriptFile = "Loader.lua";
        };
        testCase.CheckTriggerObservations = []
        {
            ExpectLuaObservedAQueuedLoad();
            const sol::optional<int> updates = (*Scripting::GetState())["inTickUpdatesBeforeRestore"];
            EXPECT_EQ(updates.value_or(0), 1) << "steps after the one that queued the load ran on the replaced world";
        };
        testCase.FixedStepsPerFrame = 4;
        RunInTickLoad(projectDir, testCase);
    }

    // A dialogue action: the handler loads while DialogueSystem::ProcessNode is on
    // the stack, which goes on to read the tree, the entity and the next node after
    // the handler returns. A Lua OnUpdate starts the conversation, so the action
    // runs inside the tick.
    struct DialogueObservations
    {
        bool Called = false;
        SaveLoadResult Result = SaveLoadResult::Success;
        bool WorldUnchanged = false;
    };
    DialogueObservations s_Dialogue;

    void VerifyDialogueActionLoad(const fs::path& projectDir)
    {
        InTickCase testCase;
        testCase.AddTrigger = [](Scene& scene, const fs::path& assets)
        {
            auto tree = Ref<DialogueTreeAsset>::Create();
            DialogueNodeData action;
            action.ID = OloEngine::UUID{ 0xA1 };
            action.Type = "action";
            action.Name = "Load";
            action.Properties.try_emplace("actionName", DialoguePropertyValue{ std::string("load_checkpoint") });
            tree->GetNodesWritable().AddTail(std::move(action));
            DialogueNodeData line;
            line.ID = OloEngine::UUID{ 0xA2 };
            line.Type = "dialogue";
            line.Name = "After";
            line.Properties.try_emplace("speaker", DialoguePropertyValue{ std::string("Keeper") });
            line.Properties.try_emplace("text", DialoguePropertyValue{ std::string("Loaded.") });
            tree->GetNodesWritable().AddTail(std::move(line));
            DialogueConnection connection;
            connection.SourceNodeID = OloEngine::UUID{ 0xA1 };
            connection.TargetNodeID = OloEngine::UUID{ 0xA2 };
            tree->GetConnectionsWritable().Add(connection);
            tree->SetRootNodeID(OloEngine::UUID{ 0xA1 });
            tree->RebuildNodeIndex();
            const AssetHandle handle = AssetManager::AddMemoryOnlyAsset<DialogueTreeAsset>(tree);
            ASSERT_NE(static_cast<u64>(handle), 0ULL);

            Entity keeper = scene.CreateEntity("Keeper");
            keeper.AddComponent<DialogueComponent>().m_DialogueTree = handle;
            std::ofstream(assets / "Talker.lua") << R"(
                return {
                    OnUpdate = function(id)
                        if not inTickDialogueStarted then
                            inTickDialogueStarted = true
                            dialogue.start(id)
                        end
                    end
                })";
            keeper.AddComponent<LuaScriptComponent>().ScriptFile = "Talker.lua";
        };
        testCase.AfterStart = [](Scene& scene)
        {
            ASSERT_NE(scene.GetDialogueSystem(), nullptr);
            scene.GetDialogueSystem()->RegisterActionHandler(
                "load_checkpoint", [&scene](OloEngine::UUID, const std::string&, const std::string&)
                {
                    if (s_Dialogue.Called)
                        return;
                    s_Dialogue.Called = true;
                    s_Dialogue.Result = SaveGameManager::Load(scene, kSlot);
                    s_Dialogue.WorldUnchanged = static_cast<bool>(scene.FindEntityByName("After save")); });
        };
        testCase.CheckTriggerObservations = []
        {
            ASSERT_TRUE(s_Dialogue.Called) << "the dialogue never reached its action";
            EXPECT_EQ(s_Dialogue.Result, SaveLoadResult::Queued);
            EXPECT_TRUE(s_Dialogue.WorldUnchanged) << "the world changed under the running dialogue";
        };
        RunInTickLoad(projectDir, testCase);
    }

    // A physics contact: Jolt reports the falling box landing, its graph's
    // OnCollisionEnter calls a Lua function, and that function loads.
    void VerifyPhysicsContactLoad(const fs::path& projectDir)
    {
        InTickCase testCase;
        testCase.AddTrigger = [](Scene& scene, const fs::path& assets)
        {
            std::ofstream(assets / "HitLoader.lua") << R"(
                function InTickLoadOnHit(_)
                    if inTickLoadResult == nil then
                        inTickLoadResult = SaveGame.Load("intick")
                        inTickWorldUnchanged = entity_utils.find_by_name("After save") ~= nil
                    end
                    return inTickLoadResult
                end
                return {})";
            scene.CreateEntity("Hit loader").AddComponent<LuaScriptComponent>().ScriptFile = "HitLoader.lua";

            Entity falling = scene.CreateEntityWithUUID(OloEngine::UUID{ 7010 }, "Falling");
            falling.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 1.0f, 0.0f);
            falling.AddComponent<Rigidbody3DComponent>().m_Type = BodyType3D::Dynamic;
            falling.AddComponent<BoxCollider3DComponent>();
            falling.AddComponent<VisualScriptComponent>();
            Entity ground = scene.CreateEntity("Ground");
            ground.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
            ground.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f, 1.0f, 20.0f);
            ground.AddComponent<Rigidbody3DComponent>().m_Type = BodyType3D::Static;
            ground.AddComponent<BoxCollider3DComponent>();
        };
        testCase.AfterStart = [](Scene& scene)
        {
            using namespace VisualScript;
            NodeRegistry::EnsureStandardLibrary();
            auto asset = Ref<VisualScriptAsset>::Create();
            VisualScriptGraph& graph = asset->m_EventGraph;
            const NodeId hit = graph.AddNode(std::string(NodeTypes::kOnCollisionEnter)).m_Id;
            const NodeId call = graph.AddNode("Script.CallLuaFunction").m_Id;
            graph.FindNode(call)->m_PinDefaults["Function"] = PinValue::MakeString("InTickLoadOnHit");
            graph.AddLink(hit, "Then", call, "Enter");
            std::vector<CompileDiagnostic> errors;
            Ref<VisualScriptPlan> plan = VisualScriptPlan::Compile(*asset, errors);
            ASSERT_TRUE(plan) << (errors.empty() ? std::string("compile failed") : errors[0].m_Message);
            ASSERT_NE(scene.GetVisualScripts(), nullptr);
            scene.GetVisualScripts()->InstallInstanceForTesting(OloEngine::UUID{ 7010 }, plan);
        };
        testCase.CheckTriggerObservations = &ExpectLuaObservedAQueuedLoad;
        testCase.MaxTicks = 240; // the box lands after about 20 ticks
        RunInTickLoad(projectDir, testCase);
    }

    // A save that would be refused at the end of the tick is refused to its
    // caller instead: the load is staged and checked before it is queued, so the
    // script gets the error and the reason, and nothing is queued. Here the
    // payload is cut short behind an intact header and checksum.
    void VerifyARefusedInTickLoadIsNotQueued(const fs::path& projectDir)
    {
        ApplicationSpecification spec;
        spec.Name = "Refused in-tick load test";
        spec.IsHeadless = true;
        spec.WorkingDirectory = OLO_TEST_EDITOR_ROOT;
        Application app(spec);
        ProjectConfig config;
        config.AssetDirectory = "Assets";
        Project::NewInMemory(projectDir, config);
        const fs::path assets = projectDir / "Assets";
        fs::create_directories(assets);
        fs::create_directories(projectDir / "Saves");
        std::ofstream(assets / "Loader.lua") << R"(
            return {
                OnUpdate = function(id)
                    if inTickLoadResult == nil then
                        inTickLoadResult = SaveGame.Load("broken")
                        inTickFailureMessage = SaveGame.GetLastLoadFailure().Message
                    end
                end
            })";

        auto scene = Scene::Create();
        scene->CreateEntity("Loader").AddComponent<LuaScriptComponent>().ScriptFile = "Loader.lua";
        std::vector<u8> payload = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_GT(payload.size(), 16u);
        payload.resize(payload.size() - 8);
        SaveGameHeader header;
        SaveGameManager::StampGameModule(header, *scene);
        header.PayloadUncompressedSize = payload.size();
        ASSERT_TRUE(SaveGameFile::Write(SaveGameManager::GetSaveFilePath("broken"), header, {}, {}, payload));
        const OloEngine::UUID marker = scene->CreateEntity("After save").GetUUID();

        scene->OnRuntimeStart();
        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        sol::state* lua = Scripting::GetState();
        ASSERT_NE(lua, nullptr);
        const sol::optional<int> result = (*lua)["inTickLoadResult"];
        ASSERT_TRUE(result.has_value()) << "the loader never called SaveGame.Load";
        EXPECT_EQ(*result, static_cast<int>(SaveLoadResult::SerializationFailed)) << "a doomed load was queued";
        const sol::optional<std::string> message = (*lua)["inTickFailureMessage"];
        EXPECT_FALSE(message.value_or("").empty()) << "the script was not told why";
        EXPECT_FALSE(scene->HasQueuedCheckpointLoad());
        EXPECT_TRUE(scene->TryGetEntityWithUUID(marker).has_value()) << "a refused load changed the world";
        ExpectOneInstancePerScriptEntity(*scene, "after the refused load");
        scene->OnRuntimeStop();
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    // C#: Sandbox.InTickLoadProbe's OnUpdate quick-loads on its first update, and
    // its Check() reports what it saw. Needs the Sandbox assembly (the
    // OloProjectScripts target).
    void VerifyCSharpOnUpdateLoad(const fs::path& projectDir)
    {
        InTickCase testCase;
        testCase.AddTrigger = [](Scene& scene, const fs::path&)
        {
            const fs::path sandbox = fs::path(OLO_TEST_EDITOR_ROOT) / "SandboxProject/Assets/Scripts/Binaries/Sandbox-Scripting.dll";
            ASSERT_TRUE(fs::is_regular_file(sandbox)) << "build the OloProjectScripts target first";
            ASSERT_TRUE(ScriptEngine::SetProjectAssembly(sandbox));
            Entity probe = scene.CreateEntity("Probe");
            probe.AddComponent<ScriptComponent>().ClassName = "Sandbox.InTickLoadProbe";
            const Ref<ScriptClass> probeClass = ScriptEngine::GetEntityClass("Sandbox.InTickLoadProbe");
            ASSERT_TRUE(probeClass) << "the Sandbox assembly has no InTickLoadProbe";
            ScriptFieldInstance& loadOnFirstUpdate = ScriptEngine::GetScriptFieldMap(probe)["LoadOnFirstUpdate"];
            loadOnFirstUpdate.Field = probeClass->GetFields().at("LoadOnFirstUpdate");
            loadOnFirstUpdate.SetValue(true);
        };
        testCase.Slot = "quicksave_0";
        testCase.CheckTriggerObservations = []
        {
            ScriptClass probe("Sandbox", "InTickLoadProbe");
            MonoMethod* check = probe.GetMethod("Check", 0);
            ASSERT_NE(check, nullptr);
            bool threw = false;
            (void)probe.InvokeMethod(nullptr, check, nullptr, &threw);
            EXPECT_FALSE(threw) << "Sandbox.InTickLoadProbe.Check threw: its message, in the log, lists each failure";
        };
        RunInTickLoad(projectDir, testCase);
    }
#endif

    void RunInFreshProcess(const char* project, void (*verify)(const fs::path&))
    {
        const auto oldStyle = GTEST_FLAG_GET(death_test_style);
        GTEST_FLAG_SET(death_test_style, "threadsafe");
        EXPECT_EXIT({
            const auto directory = OloEngine::Tests::TempDir(project);
            verify(directory);
            std::error_code ignored;
            fs::remove_all(directory, ignored);
            std::_Exit(::testing::Test::HasFailure() ? 1 : 0); }, ::testing::ExitedWithCode(0), "");
        GTEST_FLAG_SET(death_test_style, oldStyle);
    }
} // namespace

TEST(SaveGameInTickLoadTest, ALuaOnUpdateLoadIsQueuedAndRestoredWhenTheTickEnds)
{
    RunInFreshProcess("intick-lua", &VerifyLuaOnUpdateLoad);
}

TEST(SaveGameInTickLoadTest, AFixedStepFrameStopsAtTheStepThatQueuedTheLoad)
{
    RunInFreshProcess("intick-fixed", &VerifyAFixedStepFrameStopsAtTheStepThatQueuedTheLoad);
}

TEST(SaveGameInTickLoadTest, ADialogueActionLoadIsQueuedAndRestoredWhenTheTickEnds)
{
    RunInFreshProcess("intick-dialogue", &VerifyDialogueActionLoad);
}

TEST(SaveGameInTickLoadTest, APhysicsContactLoadIsQueuedAndRestoredWhenTheTickEnds)
{
    RunInFreshProcess("intick-physics", &VerifyPhysicsContactLoad);
}

TEST(SaveGameInTickLoadTest, AnInTickLoadThatWouldBeRefusedIsRefusedToItsCallerNotQueued)
{
    RunInFreshProcess("intick-refused", &VerifyARefusedInTickLoadIsNotQueued);
}

TEST(SaveGameInTickLoadTest, ACSharpOnUpdateLoadIsQueuedAndRestoredWhenTheTickEnds)
{
#if OLO_ENABLE_CSHARP_SCRIPTING
    // Like the other managed checks, only on request, in its own process: it
    // needs the built Sandbox assembly. OLO_INTICK_LOAD_CSHARP=1.
    if (!Env::Get("OLO_INTICK_LOAD_CSHARP"))
        GTEST_SKIP() << "Set OLO_INTICK_LOAD_CSHARP=1 for the managed in-tick load check";
    RunInFreshProcess("intick-csharp", &VerifyCSharpOnUpdateLoad);
#else
    GTEST_SKIP() << "C# scripting disabled in this build";
#endif
}
