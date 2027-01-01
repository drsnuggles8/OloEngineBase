#include "OloEnginePCH.h"

// OLO_TEST_LAYER: unit
// =============================================================================
// GameModuleTest.cpp
//
// The engine half of the native game module (issue #1731, ADR 0027 §4), tested in
// the DEFAULT configuration: this binary is never linked with a real game module.
// The module here is one the tests define (GameModuleTestModule.h) and install for
// their own lifetime, which exercises the same engine seams a linked module goes
// through:
//
//   * the registry refuses a broken registration;
//   * a project that names a module this binary lacks is refused BY NAME, and one
//     that names the installed module activates it;
//   * a game component survives scene YAML, Scene::Copy, DuplicateEntity and a
//     save-game, and a scene saved with a module is refused without it;
//   * the editor's undo commands and its structural automation registry reach a
//     game component through the type-erased record, with no game type in sight;
//   * a system the module registers runs only while the module is active;
//   * a command is validated, queued, applied, and refused with a reason; a state
//     view is published and read back by column;
//   * no engine generated source and no ScriptCore source names a game.
//
// Where the scene applies queued commands in a real tick is the Functional test
// Functional/GameModule/GameCommandPointTest.cpp. KESTREL's own module is tested
// by Kestrel-Tests, a separate target built only with
// -DOLO_GAME_PROJECT=KestrelProject.
// =============================================================================

#include "GameModule/GameModuleTestModule.h"
#include "TestTempDir.h"

#include "Automation/AutomationComponentRegistry.h"
#include "UndoRedo/GameComponentCommands.h"

#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Physics3D/Physics3DSystem.h"
#include "OloEngine/Physics3D/PhysicsLayer.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/GameModule/GameTrace.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SystemScheduler.h"
#include "OloEngine/Templates/UnrealTemplate.h"
#include "TestPaths.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace OloEngine::Tests
{
    TEST(GameModuleCommandTest, UsesTheStoredApplyCallbacksLvalueOverload)
    {
        struct Apply
        {
            u32& Calls;
            void operator()(Scene&, const u64&) const&
            {
                ++Calls;
            }
            GameCommandVerdict operator()(Scene&, const u64&) &&
            {
                return GameCommandVerdict::Refuse("wrong overload");
            }
        };

        u32 calls = 0;
        GameModuleRegistry module("TestGame");
        module.AddCommand<u64>("TestGame.Apply", [](const Scene&, const u64&)
                               { return GameCommandVerdict::Accept(); }, Apply{ calls });
        const auto* command = module.FindCommand("TestGame.Apply");
        ASSERT_NE(command, nullptr);
        auto scene = Scene::Create();
        constexpr u64 payload = 0;
        EXPECT_TRUE(command->Apply(*scene, &payload).Accepted);
        EXPECT_EQ(calls, 1u);
    }

    TEST(GameFixtureTest, ParsesDecimalSeedBatchesWithoutLosingBits)
    {
        const auto seeds = ParseGameFixtureSeeds("0,42,18446744073709551615,42");
        ASSERT_EQ(seeds.Num(), 4);
        EXPECT_EQ(seeds[0], 0u);
        EXPECT_EQ(seeds[1], 42u);
        EXPECT_EQ(seeds[2], std::numeric_limits<u64>::max());
        EXPECT_EQ(seeds[3], 42u);
    }

    TEST(GameFixtureTest, RejectsMalformedCommandsAndScenes)
    {
        using Json = nlohmann::json;
        const auto config = Json::parse(R"({"schema_version":2,"configurations":[{"id":"a","engine_steps":1,"stress":false,"data":{}}]})");
        const std::array<u64, 1> seeds{ 42 };
        for (const auto* fixture : {
                 R"({"schema_version":2,"id":"t","version":1,"data":{},"commands":{}})",
                 R"({"schema_version":2,"id":"t","version":1,"data":{},"commands":[{"instant":0,"command":"X"}]})",
                 R"({"schema_version":2,"id":"t","version":1,"data":{},"commands":[{"instant":0,"command":"X","payload":"abc"}]})",
                 R"({"schema_version":2,"id":"t","version":1,"data":{},"commands":[{"instant":-1,"command":"X","payload":""}]})",
                 R"({"schema_version":2,"id":"t","version":1,"data":{},"scene":""})",
                 R"({"schema_version":2,"id":"t","version":1,"data":{},"scene":"../escape.olo"})",
                 R"({"schema_version":2,"id":"t","version":1,"data":{},"scene":"Scenes/../../escape.olo"})",
                 R"({"schema_version":2,"id":"t","version":1,"data":{},"scene":"/abs/escape.olo"})" })
            EXPECT_THROW((void)RunGameFixtureBatch(Json::parse(fixture), config, seeds), std::invalid_argument) << fixture;
    }

    TEST(GameTraceTest, ATraceRoundTripsThroughItsJson)
    {
        GameTrace trace;
        trace.Module = "TestGame";
        trace.BuildId = "1.0.0+abc";
        trace.BuildConfiguration = "Debug";
        trace.ContentFingerprint = "test-content-v1:0000000000000001";
        trace.Initial = { { "kind", "save" }, { "save_base64", "AAEC" } };
        trace.Seeds = { { "world_seed", "18446744073709551615" } };
        GameTraceCommand command;
        command.Sequence = 1;
        command.Instant = 18'446'744'073'709'551'000ull;
        command.Point = 3;
        command.Stepped = false;
        command.Name = "TestGame.SetStep";
        command.Payload.Add(0x00);
        command.Payload.Add(0xff);
        command.Applied = false;
        command.Reason = "a step must be a non-negative number";
        trace.Commands.push_back(command);
        trace.Checkpoints.push_back({ 0, 0, 0, "test-v1:0000000000000002", { { "A", 7 } } });
        trace.Checkpoints.push_back({ command.Instant, 0, 1, "test-v1:0000000000000003", { { "A", 9 }, { "B", ~0ull } } });

        const auto json = GameTraceToJson(trace);
        EXPECT_EQ(json.at("commands").at(0).at("payload"), "00ff");
        EXPECT_EQ(json.at("commands").at(0).at("instant"), "18446744073709551000") << "u64s are decimal strings";
        const auto back = GameTraceFromJson(json);
        EXPECT_EQ(GameTraceToJson(back), json);
        ASSERT_EQ(back.Commands.size(), 1u);
        EXPECT_FALSE(back.Commands[0].Stepped);
        EXPECT_EQ(back.Commands[0].Reason, command.Reason);
        EXPECT_EQ(back.Checkpoints[1].Parts[1].Value, ~0ull);
    }

    TEST(GameTraceTest, AnotherFormatOrAnInconsistentTraceIsRefused)
    {
        GameTrace trace;
        trace.Module = "TestGame";
        trace.Initial = { { "kind", "save" }, { "save_base64", "" } };
        trace.Checkpoints.push_back({ 0, 0, 0, "d", {} });
        const auto valid = GameTraceToJson(trace);
        EXPECT_NO_THROW((void)GameTraceFromJson(valid));

        auto other = valid;
        other["format_version"] = GameTrace::kFormatVersion + 1;
        EXPECT_THROW((void)GameTraceFromJson(other), std::invalid_argument);
        auto external = valid;
        external["external_inputs"].push_back({ { "kind", "network" } });
        EXPECT_THROW((void)GameTraceFromJson(external), std::invalid_argument) << "an input this build cannot replay is refused";
        auto noStart = valid;
        noStart["checkpoints"] = nlohmann::json::array();
        EXPECT_THROW((void)GameTraceFromJson(noStart), std::invalid_argument);
        auto unordered = valid;
        unordered["commands"] = nlohmann::json::array({ { { "sequence", "2" }, { "instant", "0" }, { "phase", 0 }, { "point", "1" }, { "stepped", true }, { "command", "X" }, { "payload", "" }, { "applied", true } } });
        EXPECT_THROW((void)GameTraceFromJson(unordered), std::invalid_argument);
        // A replay checks what commands did only at a checkpoint after them.
        auto unchecked = valid;
        unchecked["commands"] = nlohmann::json::array({ { { "sequence", "1" }, { "instant", "0" }, { "phase", 0 }, { "point", "1" }, { "stepped", true }, { "command", "X" }, { "payload", "" }, { "applied", true } } });
        EXPECT_THROW((void)GameTraceFromJson(unchecked), std::invalid_argument);
        unchecked["checkpoints"].push_back({ { "instant", "0" }, { "phase", 1 }, { "after_sequence", "1" }, { "digest", "e" }, { "parts", nlohmann::json::array() } });
        try
        {
            (void)GameTraceFromJson(unchecked);
        }
        catch (const std::exception& e)
        {
            ADD_FAILURE() << "a trace whose last checkpoint follows its command was refused: " << e.what();
        }
        std::string error;
        EXPECT_FALSE(GameTraceFromBlob("{", &error));
        EXPECT_FALSE(error.empty());
    }

    TEST(GameTraceTest, PayloadHexRoundTripsAndRejectsWhatIsNotHex)
    {
        const std::array bytes{ std::byte{ 0x00 }, std::byte{ 0x7f }, std::byte{ 0xa5 }, std::byte{ 0xff } };
        EXPECT_EQ(EncodeGameCommandPayloadHex(bytes), "007fa5ff");
        const auto decoded = DecodeGameCommandPayloadHex("007FA5ff");
        ASSERT_TRUE(decoded);
        EXPECT_TRUE(std::ranges::equal(*decoded, bytes));
        EXPECT_TRUE(DecodeGameCommandPayloadHex("") && DecodeGameCommandPayloadHex("")->empty());
        for (const auto* invalid : { "0", "0g", "0x00", " 00" })
            EXPECT_FALSE(DecodeGameCommandPayloadHex(invalid)) << invalid;
    }

    TEST(GameFixtureTest, RejectsInvalidSeeds)
    {
        for (const auto* invalid : { "", ",1", "1,", "1,,2", "-1", "1.5", "1, 2", "18446744073709551616" })
            EXPECT_THROW((void)ParseGameFixtureSeeds(invalid), std::invalid_argument) << invalid;
    }

    TEST(GameFixtureTest, RejectsUnknownSchemaAndDuplicateConfigurationIds)
    {
        using Json = nlohmann::json;
        // Version 1 inputs are refused, not migrated (issue #1849), and the
        // refusal says which version is read.
        auto fixture = Json::parse(R"({"schema_version":1,"id":"test","version":1,"data":{}})");
        auto config = Json::parse(R"({"schema_version":2,"configurations":[{"id":"a","engine_steps":1,"stress":false,"data":{}}]})");
        const std::array<u64, 1> seeds{ 42 };
        try
        {
            (void)RunGameFixtureBatch(fixture, config, seeds);
            ADD_FAILURE() << "a version 1 fixture was read";
        }
        catch (const std::invalid_argument& e)
        {
            EXPECT_NE(std::string(e.what()).find("schema_version 2"), std::string::npos) << e.what();
        }
        fixture["schema_version"] = kGameFixtureInputSchemaVersion;
        config["configurations"].push_back(config["configurations"].front());
        EXPECT_THROW((void)RunGameFixtureBatch(fixture, config, seeds), std::invalid_argument);
    }

    namespace
    {
        namespace fs = std::filesystem;

        // A descriptor on disk, as the editor would have written it.
        fs::path WriteProject(const fs::path& directory, std::string_view name, std::string_view gameModuleLine)
        {
            fs::create_directories(directory / "Assets");
            const fs::path descriptor = directory / (std::string(name) + ".oloproj");
            std::ofstream out(descriptor);
            out << "Project:\n  Name: " << name << "\n  StartScene: \"\"\n  AssetDirectory: Assets\n  ScriptModulePath: \"\"\n"
                << gameModuleLine;
            return descriptor;
        }

        std::string ReadFile(const fs::path& path)
        {
            std::ifstream in(path, std::ios::binary);
            std::ostringstream contents;
            contents << in.rdbuf();
            return contents.str();
        }

        // Puts the process-wide project back, whatever a test opened, and the
        // process-wide physics settings and collision layers a project load sets.
        struct RestoreProject
        {
            Ref<Project> Previous = Project::GetActive();
            Ref<AssetManagerBase> PreviousAssets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            PhysicsSettings PreviousPhysics = Physics3DSystem::GetSettings();
            std::vector<PhysicsLayer> PreviousLayers = PhysicsLayerManager::GetLayers();
            ~RestoreProject()
            {
                Project::RestoreActive(Previous, PreviousAssets);
                Physics3DSystem::SetSettings(PreviousPhysics);
                PhysicsLayerManager::ClearLayers();
                // GetLayers keeps a removed layer's slot (an invalid entry): a gap is
                // re-added under a placeholder name and removed again, so every layer
                // gets back its own id and bit.
                std::vector<std::pair<const PhysicsLayer*, u32>> restored;
                std::vector<u32> gaps;
                for (sizet i = 0; i < PreviousLayers.size(); ++i)
                {
                    const PhysicsLayer& layer = PreviousLayers[i];
                    if (!layer.IsValid())
                    {
                        gaps.push_back(PhysicsLayerManager::AddLayer("__restore_gap_" + std::to_string(i), false));
                        continue;
                    }
                    const u32 id = PhysicsLayerManager::AddLayer(layer.m_Name, false);
                    EXPECT_EQ(id, layer.m_LayerID) << "layer '" << layer.m_Name << "' came back under another id";
                    PhysicsLayerManager::SetLayerSelfCollision(id, layer.m_CollidesWithSelf);
                    restored.emplace_back(&layer, id);
                }
                for (const u32 gap : gaps)
                    PhysicsLayerManager::RemoveLayer(gap);
                for (const auto& [layer, id] : restored)
                {
                    for (const auto& [other, otherId] : restored)
                    {
                        if (layer != other && (layer->m_CollidesWith & other->m_BitValue) != 0)
                            PhysicsLayerManager::SetLayerCollision(id, otherId, true);
                    }
                }
            }
        };
    } // namespace

    // ── Registration ────────────────────────────────────────────────────────────

    TEST(GameModuleRegistryTest, ADuplicateOrIncompleteRegistrationIsRecordedAsAnError)
    {
        GameModuleRegistry registry("Broken");
        AddTestCounterComponent(registry);
        ASSERT_TRUE(registry.GetErrors().empty());

        AddTestCounterComponent(registry); // the same component again
        EXPECT_EQ(registry.GetComponents().size(), 1u);
        EXPECT_EQ(registry.GetErrors().size(), 1u);

        const sizet before = registry.GetErrors().size();
        registry.AddSystem("Broken.Twice", [](Scene&, Timestep) {});
        registry.AddSystem("Broken.Twice", [](Scene&, Timestep) {});
        registry.AddStateView({ "Broken.NoColumns", {} });
        registry.AddScriptBinding("", nullptr);
        EXPECT_EQ(registry.GetErrors().size(), before + 3);
    }

    // A module registers at most one state digest (issue #1841), and the host
    // computes the ACTIVE module's: none active, or none registered, is an empty
    // answer with a reason, never a digest of nothing.
    TEST(GameModuleRegistryTest, AStateDigestIsOptionalSingleAndComputedOnlyForTheActiveModule)
    {
        GameModuleRegistry twice("Twice");
        twice.SetStateDigest([](const Scene&)
                             { return GameStateDigest{ "twice", 1, 1 }; });
        twice.SetStateDigest([](const Scene&)
                             { return GameStateDigest{ "twice", 1, 2 }; });
        twice.SetStateDigest({});
        EXPECT_EQ(twice.GetErrors().size(), 2u);

        Ref<Scene> scene = Scene::Create();
        std::string reason;
        ASSERT_EQ(GameModuleHost::GetActive(), nullptr);
        EXPECT_FALSE(GameModuleHost::ComputeActiveStateDigest(*scene, &reason).has_value());
        EXPECT_NE(reason.find("No game module is active"), std::string::npos) << reason;

        {
            GameModuleHost::ScopedModuleForTesting withoutDigest(kTestGameModule, &RegisterTestGameModule);
            ASSERT_TRUE(withoutDigest.IsInstalled());
            EXPECT_FALSE(GameModuleHost::ComputeActiveStateDigest(*scene, &reason).has_value());
            EXPECT_NE(reason.find("registers no state digest"), std::string::npos) << reason;
        }

        const auto registerWithDigest = [](GameModuleRegistry& registry)
        {
            RegisterTestGameModule(registry);
            registry.SetStateDigest([](const Scene& digested)
                                    {
                                        u64 entities = 0;
                                        for ([[maybe_unused]] const auto entity : digested.GetAllEntitiesWith<IDComponent>())
                                            ++entities;
                                        return GameStateDigest{ "testgame-state", 3, 0xABCDull + entities }; });
        };
        GameModuleHost::ScopedModuleForTesting withDigest(kTestGameModule, registerWithDigest);
        ASSERT_TRUE(withDigest.IsInstalled());
        scene->CreateEntity("One");
        const auto digest = GameModuleHost::ComputeActiveStateDigest(*scene);
        ASSERT_TRUE(digest.has_value());
        EXPECT_EQ(digest->Value, 0xABCEull);
        EXPECT_EQ(digest->ToString(), "testgame-state-v3:000000000000abce");
        EXPECT_NE(*digest, (GameStateDigest{ "testgame-state", 4, 0xABCEull })) << "another version never compares equal";
    }

    // The app shell (GameAppShell.h, issue #1983) is optional and single, needs a
    // Start, and is reached only through the ACTIVE module: it goes away with the
    // module, and a module without one gives OloRuntime nothing to call.
    namespace AppShellProbe
    {
        int s_Starts = 0;
        int s_Closes = 0;
        GameAppShellStart Start(const GameAppShellLaunch& launch, FString& outReason)
        {
            ++s_Starts;
            if (!launch.Interactive)
                return GameAppShellStart::Inactive;
            if (launch.HasArgument("--refuse"))
            {
                outReason = "refused by the probe";
                return GameAppShellStart::Refused;
            }
            return launch.StartScene.filename() == "Shell.olo" ? GameAppShellStart::Active : GameAppShellStart::Inactive;
        }
        GameAppShellStart OtherStart(const GameAppShellLaunch&, FString&)
        {
            return GameAppShellStart::Inactive;
        }
        GameAppShellRequest Frame(Scene&)
        {
            return GameAppShellRequest::Open("Scenes/Next.olo", "slot");
        }
        void Close()
        {
            ++s_Closes;
        }
    } // namespace AppShellProbe

    TEST(GameModuleRegistryTest, AShellOpensASceneAsItIsAuthoredOrAsANewGameWithParameters)
    {
        const auto authored = GameAppShellRequest::Open("Scenes/Next.olo", "slot");
        EXPECT_EQ(authored.Action, GameAppShellRequest::Kind::OpenScene);
        EXPECT_TRUE(authored.NewGame.is_object());
        EXPECT_TRUE(authored.NewGame.empty());

        const auto chosen = GameAppShellRequest::OpenNewGame("Scenes/Next.olo", { { "clock_start_month", 1 } });
        EXPECT_EQ(chosen.Action, GameAppShellRequest::Kind::OpenScene);
        EXPECT_TRUE(chosen.SaveSlot.IsEmpty()) << "a save has its own world";
        EXPECT_EQ(chosen.NewGame.at("clock_start_month"), 1);
    }

    TEST(GameModuleRegistryTest, AnAppShellIsOptionalSingleNeedsAStartAndLeavesWithItsModule)
    {
        GameModuleRegistry registry("Shell");
        EXPECT_EQ(registry.GetAppShell(), nullptr) << "no shell until one is registered";

        GameAppShellHooks withoutStart;
        withoutStart.Close = &AppShellProbe::Close;
        registry.SetAppShell(withoutStart);
        EXPECT_EQ(registry.GetAppShell(), nullptr);
        ASSERT_EQ(registry.GetErrors().size(), 1u);
        EXPECT_NE(registry.GetErrors()[0].find("start"), std::string::npos) << registry.GetErrors()[0];

        GameAppShellHooks hooks;
        hooks.Start = &AppShellProbe::Start;
        hooks.Frame = &AppShellProbe::Frame;
        hooks.Close = &AppShellProbe::Close;
        registry.SetAppShell(hooks);
        GameAppShellHooks second;
        second.Start = &AppShellProbe::OtherStart;
        registry.SetAppShell(second);
        EXPECT_EQ(registry.GetErrors().size(), 2u) << "a second shell is an error";
        ASSERT_NE(registry.GetAppShell(), nullptr);
        EXPECT_EQ(registry.GetAppShell()->Start, &AppShellProbe::Start) << "the first shell stays";
        EXPECT_EQ(registry.GetAppShell()->Draw, nullptr) << "every hook but Start is optional";

        // Through the host, the way OloRuntime reaches it.
        ASSERT_EQ(GameModuleHost::GetActive(), nullptr);
        AppShellProbe::s_Starts = 0;
        AppShellProbe::s_Closes = 0;
        {
            GameModuleHost::ScopedModuleForTesting module(kTestGameModule,
                                                          [](GameModuleRegistry& installed)
                                                          {
                                                              RegisterTestGameModule(installed);
                                                              GameAppShellHooks table;
                                                              table.Start = &AppShellProbe::Start;
                                                              table.Frame = &AppShellProbe::Frame;
                                                              table.Close = &AppShellProbe::Close;
                                                              installed.SetAppShell(table);
                                                          });
            ASSERT_TRUE(module.IsInstalled());
            const auto* shell = GameModuleHost::GetActive()->GetAppShell();
            ASSERT_NE(shell, nullptr);

            const std::array<std::string_view, 2> arguments{ "--rhi=opengl", "--refuse" };
            FString reason;
            GameAppShellLaunch launch{ "build", "commit", "Scenes/Shell.olo", { arguments.data(), 1 }, true, true };
            EXPECT_EQ(shell->Start(launch, reason), GameAppShellStart::Active);
            EXPECT_TRUE(reason.IsEmpty());
            launch.StartScene = "Scenes/Other.olo";
            EXPECT_EQ(shell->Start(launch, reason), GameAppShellStart::Inactive) << "the shell decides which launches are its own";
            launch.StartScene = "Scenes/Shell.olo";
            launch.Arguments = arguments;
            EXPECT_EQ(shell->Start(launch, reason), GameAppShellStart::Refused);
            EXPECT_EQ(reason.ToView(), "refused by the probe");
            launch.Interactive = false;
            EXPECT_EQ(shell->Start(launch, reason), GameAppShellStart::Inactive) << "a package check never runs the shell";
            EXPECT_EQ(AppShellProbe::s_Starts, 4);

            Ref<Scene> scene = Scene::Create();
            const auto request = shell->Frame(*scene);
            EXPECT_EQ(request.Action, GameAppShellRequest::Kind::OpenScene);
            EXPECT_EQ(request.Scene.ToView(), "Scenes/Next.olo");
            EXPECT_EQ(request.SaveSlot.ToView(), "slot");
            shell->Close();
            EXPECT_EQ(AppShellProbe::s_Closes, 1);
        }
        // The table is held by the registry alone: once its module is gone, the
        // same module installed again without a shell offers nothing to call.
        ASSERT_EQ(GameModuleHost::GetActive(), nullptr) << "the scoped module was uninstalled";
        GameModuleHost::ScopedModuleForTesting withoutShell(kTestGameModule, &RegisterTestGameModule);
        ASSERT_TRUE(withoutShell.IsInstalled());
        EXPECT_EQ(GameModuleHost::GetActive()->GetAppShell(), nullptr)
            << "no shell survived its registry, and a module without one gives the runtime nothing to call";
    }

    // The generator refuses a module component named like an engine one; a
    // component registered by hand gets the same refusal from the registry.
    TEST(GameModuleRegistryTest, AComponentNamedLikeAnEngineComponentIsRefused)
    {
        GameModuleRegistry registry("Clash");
        registry.AddComponent(MakeGameComponentInfo<GameModuleTestCounter>("TransformComponent", "Transform"));
        EXPECT_TRUE(registry.GetComponents().empty());
        ASSERT_EQ(registry.GetErrors().size(), 1u);
        EXPECT_NE(registry.GetErrors().front().find("engine component"), std::string::npos) << registry.GetErrors().front();
    }

    // "Absent from every save, and nobody decided that" is the default this refuses.
    TEST(GameModuleRegistryTest, AComponentMustDeclareItsSaveGameBehaviour)
    {
        GameModuleRegistry undeclared("Undeclared");
        AddTestCounterComponent(undeclared);
        undeclared.FinishRegistration();
        ASSERT_EQ(undeclared.GetErrors().size(), 1u);
        EXPECT_NE(undeclared.GetErrors().front().find("save-games"), std::string::npos);

        GameModuleRegistry excluded("Excluded");
        AddTestCounterComponent(excluded);
        excluded.ExcludeFromSaveGames<GameModuleTestCounter>("rebuilt from the scene on load");
        excluded.FinishRegistration();
        EXPECT_TRUE(excluded.GetErrors().empty());

        // A module whose registration reported an error is never installed.
        GameModuleHost::ScopedModuleForTesting broken("Undeclared", &AddTestCounterComponent);
        EXPECT_FALSE(broken.IsInstalled());
        EXPECT_EQ(GameModuleHost::GetActive(), nullptr);
    }

    // A module's systems are checked against the engine's schedule when it
    // registers. Without that, a bad declaration only surfaces when the
    // process-wide schedule is first built, on the first Play of ANY project.
    TEST(GameModuleRegistryTest, AModuleWhoseSystemsDoNotFitTheGameplayScheduleIsNotInstalled)
    {
        const auto unknownTarget = [](GameModuleRegistry& registry)
        {
            RegisterTestGameModule(registry);
            registry.AddSystem("TestGame.Late", [](Scene&, Timestep) {}).After("TestGame.NoSuchSystem");
        };
        const auto engineName = [](GameModuleRegistry& registry)
        {
            RegisterTestGameModule(registry);
            registry.AddSystem("Scripts", [](Scene&, Timestep) {});
        };
        const auto cycle = [](GameModuleRegistry& registry)
        {
            RegisterTestGameModule(registry);
            registry.AddSystem("TestGame.A", [](Scene&, Timestep) {}).After("TestGame.B");
            registry.AddSystem("TestGame.B", [](Scene&, Timestep) {}).After("TestGame.A");
        };

        for (GameModuleHost::RegisterFn bad : { +unknownTarget, +engineName, +cycle })
        {
            GameModuleHost::ScopedModuleForTesting module(kTestGameModule, bad);
            EXPECT_FALSE(module.IsInstalled());
            EXPECT_EQ(GameModuleHost::GetActive(), nullptr);
        }

        // ...and a module whose systems do fit is installed.
        GameModuleHost::ScopedModuleForTesting good(kTestGameModule, &RegisterTestGameModule);
        EXPECT_TRUE(good.IsInstalled());
    }

    // ── The project file ────────────────────────────────────────────────────────

    TEST(GameModuleProjectTest, TheGameModuleKeyRoundTripsAndAMalformedOneFailsTheLoad)
    {
        RestoreProject restore;
        const fs::path directory = TempDir("project");

        // No key: no module, and saving writes none (the file a module-less project always had).
        const fs::path plain = WriteProject(directory / "plain", "Plain", "");
        {
            Ref<Project> project = Project::Load(plain);
            ASSERT_TRUE(project);
            EXPECT_TRUE(project->GetConfig().GameModule.empty());
            ASSERT_TRUE(Project::SaveActive(plain));
            EXPECT_EQ(ReadFile(plain).find("GameModule:"), std::string::npos);
        }

        // A malformed key must not read as "no module": that is the dangerous reading.
        for (const char* malformed : { "  GameModule: \"\"\n", "  GameModule: [Kestrel]\n", "  GameModule: \"two words\"\n" })
        {
            const fs::path bad = WriteProject(directory / "bad", "Bad", malformed);
            EXPECT_EQ(Project::Load(bad), nullptr) << malformed;
        }

        // With the module installed the key loads, activates it, and is written back.
        GameModuleHost::ScopedModuleForTesting module(kTestGameModule, &RegisterTestGameModule);
        ASSERT_TRUE(module.IsInstalled());
        const fs::path game = WriteProject(directory / "game", "Game", "  GameModule: TestGame\n");
        Ref<Project> project = Project::Load(game);
        ASSERT_TRUE(project) << Project::GetLastLoadError();
        EXPECT_EQ(project->GetConfig().GameModule, kTestGameModule);
        EXPECT_EQ(GameModuleHost::GetActiveName(), kTestGameModule);
        ASSERT_TRUE(Project::SaveActive(game));
        EXPECT_NE(ReadFile(game).find("GameModule: TestGame"), std::string::npos);

        // Opening a project without a module deactivates it again: one binary, either project.
        ASSERT_TRUE(Project::Load(plain));
        EXPECT_EQ(GameModuleHost::GetActive(), nullptr);
    }

    // ADR 0027 §4: a binary built without the module refuses to open the project,
    // naming the module, instead of loading scenes whose game components it cannot
    // read and would drop on save. This binary IS such a binary.
    TEST(GameModuleProjectTest, ABinaryWithoutTheModuleRefusesTheProjectAndNamesTheModule)
    {
        ASSERT_EQ(GameModuleHost::GetLinked(), nullptr) << "OloEngine-Tests must never be linked with a game module";

        RestoreProject restore;
        const fs::path directory = TempDir("refusal");
        ASSERT_TRUE(Project::Load(WriteProject(directory / "open", "Open", "")));
        const Ref<Project> open = Project::GetActive();

        const fs::path kestrel = WriteProject(directory / "needs", "Needs", "  GameModule: Kestrel\n");
        EXPECT_EQ(Project::Load(kestrel), nullptr);
        const std::string& error = Project::GetLastLoadError();
        EXPECT_NE(error.find("'Kestrel'"), std::string::npos) << error;
        EXPECT_NE(error.find("built without a game module"), std::string::npos) << error;
        EXPECT_NE(error.find("OLO_GAME_PROJECT"), std::string::npos) << "the refusal says how to fix it: " << error;
        EXPECT_EQ(Project::GetActive(), open) << "a refused project must leave the open one untouched";

        // The same refusal for a packaged game, which has no descriptor to load.
        ProjectConfig packaged;
        packaged.Name = "Packaged";
        packaged.AssetDirectory = "Assets";
        packaged.GameModule = "Kestrel";
        EXPECT_EQ(Project::NewInMemory(directory / "packaged", packaged), nullptr);
        EXPECT_NE(Project::GetLastLoadError().find("'Kestrel'"), std::string::npos) << Project::GetLastLoadError();
        EXPECT_EQ(Project::GetActive(), open);

        // And with a DIFFERENT module linked, the refusal says which one the binary has.
        GameModuleHost::ScopedModuleForTesting module(kTestGameModule, &RegisterTestGameModule);
        ASSERT_TRUE(module.IsInstalled());
        EXPECT_EQ(Project::Load(kestrel), nullptr);
        EXPECT_NE(Project::GetLastLoadError().find("'TestGame'"), std::string::npos) << Project::GetLastLoadError();
    }

    // The refusal comes before anything global changes. ProjectSerializer writes
    // the physics settings and layers process-wide; a refused project must not
    // leave them behind for the project that stays open.
    TEST(GameModuleProjectTest, ARefusedProjectLeavesTheGlobalPhysicsSettingsAlone)
    {
        RestoreProject restore;
        const PhysicsSettings before = Physics3DSystem::GetSettings();
        const fs::path directory = TempDir("refused-physics");
        const fs::path refused = WriteProject(directory, "Refused", "  GameModule: Kestrel\n");
        {
            std::ofstream out(refused, std::ios::app);
            out << "Physics:\n  Gravity: [0, -123, 0]\n  FixedTimestep: 0.01\n";
        }

        ASSERT_EQ(Project::Load(refused), nullptr);
        EXPECT_NE(Project::GetLastLoadError().find("'Kestrel'"), std::string::npos) << Project::GetLastLoadError();
        PhysicsSettings after = Physics3DSystem::GetSettings();
        EXPECT_FLOAT_EQ(after.m_Gravity.y, before.m_Gravity.y) << "the refused project's gravity was applied";
        EXPECT_FLOAT_EQ(after.m_FixedTimestep, before.m_FixedTimestep);

        // The same for a file that does not validate at all (no Name): it was
        // rejected, and before this its physics block was applied anyway.
        const fs::path malformed = directory / "Malformed.oloproj";
        {
            std::ofstream out(malformed);
            out << "Project:\n  StartScene: \"\"\n  AssetDirectory: Assets\n  ScriptModulePath: \"\"\n"
                   "Physics:\n  Gravity: [0, -123, 0]\n  FixedTimestep: 0.01\n";
        }
        ASSERT_EQ(Project::Load(malformed), nullptr);
        after = Physics3DSystem::GetSettings();
        EXPECT_FLOAT_EQ(after.m_Gravity.y, before.m_Gravity.y) << "the malformed project's gravity was applied";
        EXPECT_FLOAT_EQ(after.m_FixedTimestep, before.m_FixedTimestep);
    }

    // A shipped game has no .oloproj: OloRuntime mounts it in memory from
    // game.manifest, whose GameModule key the build pipeline writes. The mount must
    // activate the module it names when the binary has it.
    // Physics settings and layers are process-wide. Opening a project whose block is
    // missing, partial or not a map used to keep the previous project's values (the
    // block was read into the live settings field by field), so its gravity and
    // layers carried into a project that never asked for them.
    TEST(GameModuleProjectTest, EveryOpenedProjectStartsFromThePhysicsDefaults)
    {
        RestoreProject restore;
        const fs::path directory = TempDir("physics_defaults");
        const PhysicsSettings defaults = PhysicsSettings::GetDefaults();
        const auto hasSnowLayer = []
        {
            return std::ranges::any_of(PhysicsLayerManager::GetLayers(), [](const PhysicsLayer& layer)
                                       { return layer.m_Name == "Snow"; });
        };
        const fs::path custom = WriteProject(directory / "custom", "Custom",
                                             "Physics:\n  Gravity: [0, -3, 0]\n  Layers:\n    - Name: Snow\n");
        const auto openCustom = [&]
        {
            ASSERT_TRUE(Project::Load(custom)) << Project::GetLastLoadError();
            ASSERT_FLOAT_EQ(Physics3DSystem::GetSettings().m_Gravity.y, -3.0f);
            ASSERT_TRUE(hasSnowLayer());
        };

        const std::pair<const char*, std::string> cases[] = {
            { "no Physics block", "" },
            { "a partial block", "Physics:\n  FixedTimestep: 0.02\n" },
            { "a block that is not a map", "Physics: invalid\n" },
            { "a Layers value that is not a sequence", "Physics:\n  FixedTimestep: 0.02\n  Layers: oops\n" },
        };
        int index = 0;
        for (const auto& [label, block] : cases)
        {
            SCOPED_TRACE(label);
            openCustom();
            const fs::path other = WriteProject(directory / ("other" + std::to_string(index++)), "Other", block);
            ASSERT_TRUE(Project::Load(other)) << Project::GetLastLoadError();
            EXPECT_FLOAT_EQ(Physics3DSystem::GetSettings().m_Gravity.y, defaults.m_Gravity.y)
                << "the previous project's gravity carried over";
            EXPECT_FALSE(hasSnowLayer()) << "the previous project's layers carried over";
        }
    }

    TEST(GameModuleProjectTest, AnInMemoryMountActivatesTheModuleItNames)
    {
        RestoreProject restore;
        GameModuleHost::ScopedModuleForTesting module(kTestGameModule, &RegisterTestGameModule);
        ASSERT_TRUE(module.IsInstalled());
        GameModuleHost::SetRequiredModule({});
        ASSERT_EQ(GameModuleHost::GetActive(), nullptr);

        ProjectConfig packaged;
        packaged.Name = "Packaged";
        packaged.AssetDirectory = "Assets";
        packaged.GameModule = std::string(kTestGameModule);
        ASSERT_TRUE(Project::NewInMemory(TempDir("packaged"), packaged)) << Project::GetLastLoadError();
        EXPECT_EQ(GameModuleHost::GetActiveName(), kTestGameModule);
        EXPECT_TRUE(Project::GetLastLoadError().empty());
    }

    // The real descriptor: KestrelProject names its module, so this module-less
    // binary cannot open it. (That it opens with the module is Kestrel-Tests' job.)
    TEST(GameModuleProjectTest, TheKestrelProjectNamesItsModuleAndIsRefusedHere)
    {
        RestoreProject restore;
        const fs::path descriptor = fs::path{ OLO_TEST_EDITOR_ROOT } / "KestrelProject" / "Kestrel.oloproj";
        ASSERT_TRUE(fs::is_regular_file(descriptor));
        const Ref<Project> before = Project::GetActive();
        EXPECT_EQ(Project::Load(descriptor), nullptr);
        EXPECT_NE(Project::GetLastLoadError().find("'Kestrel'"), std::string::npos) << Project::GetLastLoadError();
        EXPECT_EQ(Project::GetActive(), before);
    }

    // ── Components through the engine's touch-points ────────────────────────────

    class GameModuleSceneTest : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            ASSERT_TRUE(m_Module.IsInstalled());
            m_Scene = Scene::Create();
            m_Scene->SetRenderingEnabled(false);
        }

        Entity AddCounter(f32 step)
        {
            Entity entity = m_Scene->CreateEntity("Counter");
            entity.AddComponent<GameModuleTestCounter>().Step = step;
            return entity;
        }

        GameModuleHost::ScopedModuleForTesting m_Module{ kTestGameModule, &RegisterTestGameModule };
        Ref<Scene> m_Scene;
    };

    TEST_F(GameModuleSceneTest, AGameComponentRoundTripsThroughSceneYamlAndTheSceneRecordsItsModule)
    {
        const UUID id = AddCounter(2.5f).GetUUID();
        const std::string yaml = SceneSerializer(m_Scene).SerializeToYAML();
        EXPECT_NE(yaml.find("GameModule: TestGame"), std::string::npos);
        EXPECT_NE(yaml.find("GameModuleTestCounter:"), std::string::npos);

        Ref<Scene> reloaded = Scene::Create();
        ASSERT_TRUE(SceneSerializer(reloaded).DeserializeFromYAML(yaml));
        Entity loaded = reloaded->TryGetEntityWithUUID(id).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(loaded));
        ASSERT_TRUE(loaded.HasComponent<GameModuleTestCounter>());
        EXPECT_FLOAT_EQ(loaded.GetComponent<GameModuleTestCounter>().Step, 2.5f);
        EXPECT_EQ(SceneSerializer(reloaded).SerializeToYAML(), yaml);
    }

    // The scene-level refusal. Without it the load "succeeds", the game component is
    // skipped as an unknown key, and the next save writes the scene back without it.
    TEST_F(GameModuleSceneTest, ASceneSavedWithAModuleIsRefusedWhenThatModuleIsNotActive)
    {
        AddCounter(2.5f);
        const std::string yaml = SceneSerializer(m_Scene).SerializeToYAML();

        GameModuleHost::SetRequiredModule({}); // the open project no longer names the module
        ASSERT_EQ(GameModuleHost::GetActive(), nullptr);
        Ref<Scene> reloaded = Scene::Create();
        EXPECT_FALSE(SceneSerializer(reloaded).DeserializeFromYAML(yaml));

        // ...and an engine-only scene is byte-for-byte what it was before modules existed.
        Ref<Scene> plain = Scene::Create();
        (void)plain->CreateEntity("Plain");
        EXPECT_EQ(SceneSerializer(plain).SerializeToYAML().find("GameModule:"), std::string::npos);
        GameModuleHost::SetRequiredModule(kTestGameModule);
    }

    // The same refusal on the path that is tried BEFORE the YAML loader: a fresh
    // binary sidecar must not be a way around it.
    TEST_F(GameModuleSceneTest, ASceneFileWithAFreshSidecarIsStillRefusedWithoutItsModule)
    {
        const UUID id = AddCounter(6.0f).GetUUID();
        const fs::path file = TempFile("WithModule.olo");
        ASSERT_TRUE(SceneSerializer(m_Scene).Serialize(file));

        // Loading with the module active succeeds and writes the sidecar next to the file.
        Ref<Scene> first = Scene::Create();
        ASSERT_TRUE(SceneSerializer(first).Deserialize(file));
        ASSERT_TRUE(first->TryGetEntityWithUUID(id).has_value());
        ASSERT_TRUE(first->GetEntityByUUID(id).HasComponent<GameModuleTestCounter>());
        ASSERT_TRUE(fs::is_regular_file(fs::path(file).concat(".scenebin"))) << "the first load wrote no sidecar";

        // Garbage of the same length and modification time in the .olo: the
        // sidecar still counts as fresh, and a YAML load would fail. From here
        // on only the sidecar can load the scene (SceneBinarySidecarTest's method).
        const auto mtime = fs::last_write_time(file);
        const auto size = fs::file_size(file);
        {
            const std::string garbage(static_cast<sizet>(size), '@');
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out.write(garbage.data(), static_cast<std::streamsize>(garbage.size()));
        }
        fs::last_write_time(file, mtime);

        // A second load restores from that sidecar, and the game component is still there.
        Ref<Scene> second = Scene::Create();
        ASSERT_TRUE(SceneSerializer(second).Deserialize(file)) << "the load did not come from the sidecar";
        ASSERT_TRUE(second->TryGetEntityWithUUID(id).has_value());
        EXPECT_TRUE(second->GetEntityByUUID(id).HasComponent<GameModuleTestCounter>());
        EXPECT_FLOAT_EQ(second->GetEntityByUUID(id).GetComponent<GameModuleTestCounter>().Step, 6.0f);

        // Without the module the sidecar must refuse too: it is the only path that
        // could load this file, so a missing gate would make this load succeed.
        GameModuleHost::SetRequiredModule({});
        Ref<Scene> withoutModule = Scene::Create();
        EXPECT_FALSE(SceneSerializer(withoutModule).Deserialize(file));
        GameModuleHost::SetRequiredModule(kTestGameModule);
    }

    // A cooked asset pack stores a scene as the same YAML, through
    // SceneAssetSerializer's string pair (SerializeToAssetPack /
    // DeserializeSceneFromAssetPack call exactly these). A game component must
    // reach the pack, come back out of it, and be refused without its module.
    TEST_F(GameModuleSceneTest, AGameComponentReachesACookedSceneAndBackOut)
    {
        const UUID id = AddCounter(5.5f).GetUUID();
        const SceneAssetSerializer serializer;
        const std::string cooked = serializer.SerializeToString(m_Scene);
        EXPECT_NE(cooked.find("GameModule: TestGame"), std::string::npos);
        EXPECT_NE(cooked.find("GameModuleTestCounter:"), std::string::npos);

        Ref<Scene> loaded = Scene::Create();
        ASSERT_TRUE(serializer.DeserializeFromString(cooked, loaded));
        Entity entity = loaded->TryGetEntityWithUUID(id).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(entity));
        ASSERT_TRUE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_FLOAT_EQ(entity.GetComponent<GameModuleTestCounter>().Step, 5.5f);

        GameModuleHost::SetRequiredModule({});
        Ref<Scene> withoutModule = Scene::Create();
        EXPECT_FALSE(serializer.DeserializeFromString(cooked, withoutModule));
        GameModuleHost::SetRequiredModule(kTestGameModule);
    }

    TEST_F(GameModuleSceneTest, SceneCopyAndDuplicateEntityCarryAGameComponent)
    {
        Entity original = AddCounter(4.0f);
        const UUID id = original.GetUUID();

        Ref<Scene> copy = Scene::Copy(m_Scene);
        Entity copied = copy->TryGetEntityWithUUID(id).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(copied));
        ASSERT_TRUE(copied.HasComponent<GameModuleTestCounter>());
        EXPECT_FLOAT_EQ(copied.GetComponent<GameModuleTestCounter>().Step, 4.0f);

        Entity duplicate = m_Scene->DuplicateEntity(original);
        ASSERT_TRUE(duplicate.HasComponent<GameModuleTestCounter>());
        EXPECT_FLOAT_EQ(duplicate.GetComponent<GameModuleTestCounter>().Step, 4.0f);

        // Inactive, the module contributes nothing: a copy made then leaves it behind.
        GameModuleHost::SetRequiredModule({});
        Ref<Scene> withoutModule = Scene::Copy(m_Scene);
        Entity leftBehind = withoutModule->TryGetEntityWithUUID(id).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(leftBehind));
        EXPECT_FALSE(leftBehind.HasComponent<GameModuleTestCounter>());
        GameModuleHost::SetRequiredModule(kTestGameModule);
    }

    TEST_F(GameModuleSceneTest, ASaveGameRestoresAGameComponentIncludingItsRuntimeState)
    {
        Entity counter = AddCounter(3.0f);
        counter.GetComponent<GameModuleTestCounter>().Total = 42.0f;
        const UUID id = counter.GetUUID();

        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        counter.GetComponent<GameModuleTestCounter>() = { 9.0f, 9.0f };
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, save));

        Entity restored = m_Scene->TryGetEntityWithUUID(id).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(restored));
        ASSERT_TRUE(restored.HasComponent<GameModuleTestCounter>());
        EXPECT_FLOAT_EQ(restored.GetComponent<GameModuleTestCounter>().Step, 3.0f);
        EXPECT_FLOAT_EQ(restored.GetComponent<GameModuleTestCounter>().Total, 42.0f);
    }

    // A checkpoint holding game module state that the active module cannot restore
    // (the project no longer names the module, or the save was copied into another
    // project) is refused, and the scene is left as it was. Skipping the block, as
    // the loader does for an engine type it does not know, would report success
    // with the game state gone.
    TEST_F(GameModuleSceneTest, ASaveGameWithModuleStateIsRefusedWithoutThatModule)
    {
        AddCounter(3.0f);
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        const UUID marker = m_Scene->CreateEntity("AfterTheSave").GetUUID();

        GameModuleHost::SetRequiredModule({});
        ASSERT_EQ(GameModuleHost::GetActive(), nullptr);
        EXPECT_FALSE(SaveGameSerializer::RestoreSceneState(*m_Scene, save));
        EXPECT_TRUE(m_Scene->TryGetEntityWithUUID(marker).has_value()) << "a refused load changed the scene";
        GameModuleHost::SetRequiredModule(kTestGameModule);

        // With the module active the same checkpoint loads.
        EXPECT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, save));
        EXPECT_FALSE(m_Scene->TryGetEntityWithUUID(marker).has_value());
    }

    // A component of another module with the same name has the same save-game hash
    // and possibly another layout: the checkpoint records its module, and a load
    // under a different module is refused instead of reading the bytes as its own.
    TEST(GameModuleSaveGameTest, ACheckpointFromAnotherModuleWithTheSameComponentIsRefused)
    {
        std::vector<u8> save;
        UUID marker;
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        {
            GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterTestGameModule };
            ASSERT_TRUE(module.IsInstalled());
            scene->CreateEntity("Counter").AddComponent<GameModuleTestCounter>().Step = 3.0f;
            save = SaveGameSerializer::CaptureSceneState(*scene);
            ASSERT_FALSE(save.empty());
        }
        marker = scene->CreateEntity("AfterTheSave").GetUUID();

        GameModuleHost::ScopedModuleForTesting other{ "OtherGame", &RegisterTestGameModule };
        ASSERT_TRUE(other.IsInstalled());
        EXPECT_FALSE(SaveGameSerializer::RestoreSceneState(*scene, save)) << "another module's checkpoint was restored";
        EXPECT_TRUE(scene->TryGetEntityWithUUID(marker).has_value()) << "a refused load changed the scene";
    }

    // The writer and the reader share one component-block bound, and the writer
    // counts a module block's two identifying hashes in it (#1979). Before, a
    // module serializer could capture a checkpoint the reader then refused.
    namespace
    {
        u64 s_CounterPaddingBytes = 0;

        void RegisterPaddedCounterModule(GameModuleRegistry& registry)
        {
            AddTestCounterComponent(registry);
            registry.SetSaveGameSerializer<GameModuleTestCounter>(
                [](FArchive& ar, GameModuleTestCounter& counter)
                {
                    ar << counter.Step << counter.Total;
                    std::vector<u8> padding(s_CounterPaddingBytes, 0x5A);
                    ar.Serialize(padding.data(), static_cast<i64>(padding.size()));
                    if (ar.IsLoading() && std::ranges::any_of(padding, [](u8 byte)
                                                              { return byte != 0x5A; }))
                        ar.SetError();
                });
        }
    } // namespace

    TEST(GameModuleSaveGameTest, AModuleBlockAtTheReadLimitRestoresAndOneByteMoreFailsTheCapture)
    {
        GameModuleHost::ScopedModuleForTesting module{ "PaddedGame", &RegisterPaddedCounterModule };
        ASSERT_TRUE(module.IsInstalled());
        TGuardValue<u64> resetPadding(s_CounterPaddingBytes, 0);
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        Entity counter = scene->CreateEntity("Counter");
        counter.AddComponent<GameModuleTestCounter>() = { 3.0f, 42.0f };
        const UUID id = counter.GetUUID();

        // Block bytes = module and component hashes + Step and Total + padding.
        constexpr u64 kFraming = 2 * sizeof(u32);
        constexpr u64 kFields = 2 * sizeof(f32);
        s_CounterPaddingBytes = SaveGameSerializer::kMaxComponentBlockBytes - kFraming - kFields;
        {
            const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
            ASSERT_FALSE(save.empty()) << "a block exactly at the bound is supported";
            scene->GetEntityByUUID(id).GetComponent<GameModuleTestCounter>() = { 9.0f, 9.0f };
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, save)) << "the reader refused what the writer accepted";
            EXPECT_FLOAT_EQ(scene->GetEntityByUUID(id).GetComponent<GameModuleTestCounter>().Total, 42.0f);
        }

        s_CounterPaddingBytes += 1;
        EXPECT_TRUE(SaveGameSerializer::CaptureSceneState(*scene).empty())
            << "a block one byte over the bound was captured; the reader would refuse it";
    }

    // A save records its module's save version (#1755): one written under
    // another version is refused before anything is restored. There are no
    // migrations (docs/agent-rules/binary-format-versioning.md).
    namespace
    {
        void RegisterTestGameModuleSaveVersion2(GameModuleRegistry& registry)
        {
            RegisterTestGameModule(registry);
            registry.SetSaveVersion(2);
        }

        void RegisterTestGameModuleSaveVersion3(GameModuleRegistry& registry)
        {
            RegisterTestGameModule(registry);
            registry.SetSaveVersion(3);
        }

        void RegisterTestGameModuleSaveVersion3ReadingFrom2(GameModuleRegistry& registry)
        {
            RegisterTestGameModule(registry);
            registry.SetSaveVersion(3, 2);
        }

        // A digest of every counter's total, plus a salt the test moves to make
        // the restored world digest differently from the saved one.
        u64 s_CounterDigestSalt = 0;
        u32 s_CounterDigestVersion = 1; // the recipe's

        void RegisterDigestedTestGameModule(GameModuleRegistry& registry)
        {
            RegisterTestGameModule(registry);
            registry.SetStateDigest([](const Scene& scene)
                                    {
                                        GameStateDigest digest;
                                        digest.Scheme = "test-counters";
                                        digest.Version = s_CounterDigestVersion;
                                        u64 value = s_CounterDigestSalt;
                                        for (auto [entity, counter] : scene.GetAllEntitiesWith<GameModuleTestCounter>().each())
                                            value = value * 1'000'003u + static_cast<u64>(counter.Total * 16.0f);
                                        digest.Value = value;
                                        return digest; });
        }
    } // namespace

    TEST(GameModuleSaveGameTest, ACheckpointOfAnotherModuleSaveVersionIsRefusedAndLeavesTheSceneAlone)
    {
        std::vector<u8> save;
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        {
            GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterTestGameModuleSaveVersion2 };
            ASSERT_TRUE(module.IsInstalled());
            scene->CreateEntity("Counter").AddComponent<GameModuleTestCounter>().Step = 3.0f;
            save = SaveGameSerializer::CaptureSceneState(*scene);
            ASSERT_FALSE(save.empty());
        }
        const UUID marker = scene->CreateEntity("AfterTheSave").GetUUID();

        {
            GameModuleHost::ScopedModuleForTesting newer{ kTestGameModule, &RegisterTestGameModuleSaveVersion3 };
            ASSERT_TRUE(newer.IsInstalled());
            EXPECT_EQ(SaveGameSerializer::Restore(*scene, save), SaveGameRestoreResult::IncompatibleModuleVersion);
            EXPECT_TRUE(scene->TryGetEntityWithUUID(marker).has_value()) << "a refused load changed the scene";
        }
        GameModuleHost::ScopedModuleForTesting same{ kTestGameModule, &RegisterTestGameModuleSaveVersion2 };
        ASSERT_TRUE(same.IsInstalled());
        EXPECT_EQ(SaveGameSerializer::Restore(*scene, save), SaveGameRestoreResult::Restored) << "positive control";
        EXPECT_FALSE(scene->TryGetEntityWithUUID(marker).has_value());
    }

    // A module that names the oldest version its blocks still read (SetSaveVersion) takes a save of it, and still no
    // newer one and none before.
    TEST(GameModuleSaveGameTest, ACheckpointOfAnOlderModuleSaveVersionTheModuleStillReadsIsRestored)
    {
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        scene->CreateEntity("Counter").AddComponent<GameModuleTestCounter>().Step = 3.0f;
        const auto saved = [&](GameModuleHost::RegisterFn module)
        {
            GameModuleHost::ScopedModuleForTesting writer{ kTestGameModule, module };
            EXPECT_TRUE(writer.IsInstalled());
            return SaveGameSerializer::CaptureSceneState(*scene);
        };
        const std::vector<u8> one = saved(&RegisterTestGameModule), two = saved(&RegisterTestGameModuleSaveVersion2), three = saved(&RegisterTestGameModuleSaveVersion3);
        const UUID marker = scene->CreateEntity("AfterTheSave").GetUUID();
        {
            // What a refusal says it loads.
            GameModuleRegistry range{ std::string(kTestGameModule) }, single{ std::string(kTestGameModule) };
            range.SetSaveVersion(3, 2);
            single.SetSaveVersion(3);
            EXPECT_EQ(range.DescribeLoadedSaveVersions(), "2 to 3");
            EXPECT_EQ(single.DescribeLoadedSaveVersions(), "3");
        }
        {
            GameModuleHost::ScopedModuleForTesting reader{ kTestGameModule, &RegisterTestGameModuleSaveVersion3ReadingFrom2 };
            ASSERT_TRUE(reader.IsInstalled());
            EXPECT_EQ(SaveGameSerializer::Restore(*scene, one), SaveGameRestoreResult::IncompatibleModuleVersion) << "older than the oldest";
            EXPECT_TRUE(scene->TryGetEntityWithUUID(marker).has_value()) << "a refused load changed the scene";
            EXPECT_EQ(SaveGameSerializer::Restore(*scene, three), SaveGameRestoreResult::Restored) << "its own";
            EXPECT_EQ(SaveGameSerializer::Restore(*scene, two), SaveGameRestoreResult::Restored) << "the oldest it reads";
            EXPECT_FALSE(scene->TryGetEntityWithUUID(marker).has_value());
        }
        GameModuleHost::ScopedModuleForTesting older{ kTestGameModule, &RegisterTestGameModuleSaveVersion2 };
        ASSERT_TRUE(older.IsInstalled());
        EXPECT_EQ(SaveGameSerializer::Restore(*scene, three), SaveGameRestoreResult::IncompatibleModuleVersion) << "a newer one";
    }

    // Its digest may be of an older recipe, which no restored world gives: that is no mismatch. Of the same recipe it still is.
    TEST(GameModuleSaveGameTest, AnOlderSaveIsComparedWithItsDigestOnlyIfTheRecipeIsStillTheSame)
    {
        constexpr auto older = [](GameModuleRegistry& registry)
        { RegisterDigestedTestGameModule(registry); registry.SetSaveVersion(2); };
        constexpr auto newer = [](GameModuleRegistry& registry)
        { RegisterDigestedTestGameModule(registry); registry.SetSaveVersion(3, 2); };
        TGuardValue<u64> resetSalt(s_CounterDigestSalt, 0);
        TGuardValue<u32> resetVersion(s_CounterDigestVersion, 1);
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        scene->CreateEntity("Counter").AddComponent<GameModuleTestCounter>() = { 3.0f, 42.0f };
        std::vector<u8> save;
        {
            GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, older };
            ASSERT_TRUE(module.IsInstalled());
            save = SaveGameSerializer::CaptureSceneState(*scene);
            ASSERT_FALSE(save.empty());
        }
        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, newer };
        ASSERT_TRUE(module.IsInstalled());
        s_CounterDigestSalt = 1;
        EXPECT_EQ(SaveGameSerializer::Restore(*scene, save), SaveGameRestoreResult::StateMismatch) << "the same recipe, another world";
        s_CounterDigestVersion = 2;
        EXPECT_EQ(SaveGameSerializer::Restore(*scene, save), SaveGameRestoreResult::Restored) << "another recipe";
    }

    // The payload carries the module's state digest, and the staged world must
    // reproduce it before it replaces the one in play (#1755): a restore that
    // does not is refused with the scene untouched.
    TEST(GameModuleSaveGameTest, ARestoreThatDoesNotReproduceTheSavedDigestIsRefusedAndLeavesTheSceneAlone)
    {
        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterDigestedTestGameModule };
        ASSERT_TRUE(module.IsInstalled());
        TGuardValue<u64> resetSalt(s_CounterDigestSalt, 0);
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        scene->CreateEntity("Counter").AddComponent<GameModuleTestCounter>() = { 3.0f, 42.0f };
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_FALSE(save.empty());
        const UUID marker = scene->CreateEntity("AfterTheSave").GetUUID();

        s_CounterDigestSalt = 1;
        EXPECT_EQ(SaveGameSerializer::Restore(*scene, save), SaveGameRestoreResult::StateMismatch);
        EXPECT_TRUE(scene->TryGetEntityWithUUID(marker).has_value()) << "a refused load changed the scene";

        s_CounterDigestSalt = 0;
        EXPECT_EQ(SaveGameSerializer::Restore(*scene, save), SaveGameRestoreResult::Restored) << "positive control";
        EXPECT_FALSE(scene->TryGetEntityWithUUID(marker).has_value());
    }

    // A digest may read scene state the save restores besides entities: here a
    // dialogue variable. The staged world carries it before the digest is
    // compared, so the module's own save restores (before, the staged world had
    // none and every such save was refused as a mismatch).
    namespace
    {
        void RegisterDialogueDigestTestGameModule(GameModuleRegistry& registry)
        {
            RegisterTestGameModule(registry);
            registry.SetStateDigest([](const Scene& scene)
                                    {
                                        GameStateDigest digest;
                                        digest.Scheme = "test-quest";
                                        digest.Version = 1;
                                        digest.Value = static_cast<u64>(scene.GetDialogueVariables().GetInt("quest", 0));
                                        return digest; });
        }
    } // namespace

    TEST(GameModuleSaveGameTest, ADigestOfSavedSceneStateIsComparedOnAStagedWorldThatHoldsIt)
    {
        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterDialogueDigestTestGameModule };
        ASSERT_TRUE(module.IsInstalled());
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        scene->CreateEntity("Counter").AddComponent<GameModuleTestCounter>().Step = 1.0f;
        scene->GetDialogueVariables().SetInt("quest", 7);
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_FALSE(save.empty());
        scene->GetDialogueVariables().SetInt("quest", 2);

        EXPECT_EQ(SaveGameSerializer::Validate(*scene, save), SaveGameRestoreResult::Restored);
        EXPECT_EQ(scene->GetDialogueVariables().GetInt("quest", 0), 2) << "a validation changed the scene";
        EXPECT_EQ(SaveGameSerializer::Restore(*scene, save), SaveGameRestoreResult::Restored);
        EXPECT_EQ(scene->GetDialogueVariables().GetInt("quest", 0), 7);
    }

    // ── The editor's paths ──────────────────────────────────────────────────────

    // The inspector's Add Component entry, a field edit and Remove component, as the
    // undo stack sees them. Runtime state must survive the round trip too: an undo
    // that silently reset it would be a second, wrong, source of truth.
    TEST_F(GameModuleSceneTest, EditorCommandsAddEditAndRemoveAGameComponentUndoably)
    {
        Entity entity = m_Scene->CreateEntity("Plain");
        const UUID id = entity.GetUUID();
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("GameModuleTestCounter");
        ASSERT_NE(info, nullptr);
        CommandHistory history;

        auto add = MakeAddGameComponentCommand(m_Scene, entity, *info);
        ASSERT_TRUE(add);
        history.Execute(std::move(add));
        ASSERT_TRUE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_FLOAT_EQ(entity.GetComponent<GameModuleTestCounter>().Step, 1.0f) << "an added component is default-constructed";
        EXPECT_EQ(MakeAddGameComponentCommand(m_Scene, entity, *info), nullptr) << "nothing to add twice";

        // An inspector edit: the widget already changed the value, the command records both states.
        std::shared_ptr<void> before = info->Snapshot(entity);
        entity.GetComponent<GameModuleTestCounter>() = { 7.0f, 3.0f };
        history.PushAlreadyExecuted(std::make_unique<GameComponentStateCommand>(m_Scene, id, info->Name, "Edit Test Counter",
                                                                                std::move(before), info->Snapshot(entity)));

        ASSERT_TRUE(history.Undo());
        EXPECT_FLOAT_EQ(entity.GetComponent<GameModuleTestCounter>().Step, 1.0f);
        ASSERT_TRUE(history.Undo());
        EXPECT_FALSE(entity.HasComponent<GameModuleTestCounter>());
        ASSERT_TRUE(history.Redo());
        ASSERT_TRUE(history.Redo());
        ASSERT_TRUE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_FLOAT_EQ(entity.GetComponent<GameModuleTestCounter>().Step, 7.0f);
        EXPECT_FLOAT_EQ(entity.GetComponent<GameModuleTestCounter>().Total, 3.0f);

        auto remove = MakeRemoveGameComponentCommand(m_Scene, entity, *info);
        ASSERT_TRUE(remove);
        history.Execute(std::move(remove));
        EXPECT_FALSE(entity.HasComponent<GameModuleTestCounter>());
        ASSERT_TRUE(history.Undo());
        ASSERT_TRUE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_FLOAT_EQ(entity.GetComponent<GameModuleTestCounter>().Step, 7.0f);
        EXPECT_FLOAT_EQ(entity.GetComponent<GameModuleTestCounter>().Total, 3.0f);
    }

    // Adding a module component to a prefab instance, or removing one, is recorded
    // as an added / removed override in the same undo step, so the next update from
    // the prefab neither removes the addition nor copies the removal back.
    TEST_F(GameModuleSceneTest, AddingOrRemovingOnAPrefabInstanceRecordsTheOverride)
    {
        Entity entity = m_Scene->CreateEntity("Instance");
        auto& prefab = entity.AddComponent<PrefabComponent>();
        prefab.m_PrefabID = UUID{ 4242 };
        prefab.m_PrefabEntityID = UUID{ 4343 };
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("GameModuleTestCounter");
        ASSERT_NE(info, nullptr);
        CommandHistory history;

        history.Execute(MakeAddGameComponentCommand(m_Scene, entity, *info));
        ASSERT_TRUE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_TRUE(entity.GetComponent<PrefabComponent>().IsComponentAdded("GameModuleTestCounter"));

        history.Execute(MakeRemoveGameComponentCommand(m_Scene, entity, *info));
        EXPECT_FALSE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_FALSE(entity.GetComponent<PrefabComponent>().IsComponentAdded("GameModuleTestCounter"))
            << "removing an added component clears the mark instead of marking it removed";
        EXPECT_FALSE(entity.GetComponent<PrefabComponent>().IsComponentRemoved("GameModuleTestCounter"));

        ASSERT_TRUE(history.Undo());
        EXPECT_TRUE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_TRUE(entity.GetComponent<PrefabComponent>().IsComponentAdded("GameModuleTestCounter"));
        ASSERT_TRUE(history.Undo());
        EXPECT_FALSE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_FALSE(entity.GetComponent<PrefabComponent>().HasAnyOverrides());

        // A component the prefab contains, removed from the instance: marked removed.
        entity.AddComponent<GameModuleTestCounter>();
        history.Execute(MakeRemoveGameComponentCommand(m_Scene, entity, *info));
        EXPECT_TRUE(entity.GetComponent<PrefabComponent>().IsComponentRemoved("GameModuleTestCounter"));

        // Without a history (the inspector in Play / Simulate) the command is executed
        // once and dropped: the override is still recorded.
        MakeAddGameComponentCommand(m_Scene, entity, *info)->Execute();
        EXPECT_TRUE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_FALSE(entity.GetComponent<PrefabComponent>().IsComponentRemoved("GameModuleTestCounter"));
        // Back with default values, not the prefab's: an override, so a prefab update
        // does not silently replace what the instance shows and saves.
        EXPECT_TRUE(entity.GetComponent<PrefabComponent>().IsComponentOverridden("GameModuleTestCounter"));
        MakeRemoveGameComponentCommand(m_Scene, entity, *info)->Execute();
        EXPECT_TRUE(entity.GetComponent<PrefabComponent>().IsComponentRemoved("GameModuleTestCounter"));
    }

    // An inspector edit of a module component on a prefab instance marks the
    // component overridden in the same undo step, as the engine inspector does;
    // otherwise Prefab::UpdateInstanceFromPrefab overwrites the edit.
    TEST_F(GameModuleSceneTest, AnEditOnAPrefabInstanceMarksTheComponentOverridden)
    {
        Entity entity = AddCounter(1.0f);
        auto& prefab = entity.AddComponent<PrefabComponent>();
        prefab.m_PrefabID = UUID{ 4242 };
        prefab.m_PrefabEntityID = UUID{ 4343 };
        ASSERT_TRUE(prefab.IsValid());
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("GameModuleTestCounter");
        ASSERT_NE(info, nullptr);
        CommandHistory history;

        std::shared_ptr<void> before = info->Snapshot(entity);
        entity.GetComponent<GameModuleTestCounter>().Step = 6.0f;
        history.PushAlreadyExecuted(MakeEditGameComponentCommand(m_Scene, entity, *info, std::move(before)));
        EXPECT_TRUE(entity.GetComponent<PrefabComponent>().IsComponentOverridden("GameModuleTestCounter"));

        // One undo step takes back both the value and the override mark.
        ASSERT_TRUE(history.Undo());
        EXPECT_FLOAT_EQ(entity.GetComponent<GameModuleTestCounter>().Step, 1.0f);
        EXPECT_FALSE(entity.GetComponent<PrefabComponent>().IsComponentOverridden("GameModuleTestCounter"));
        ASSERT_TRUE(history.Redo());
        EXPECT_FLOAT_EQ(entity.GetComponent<GameModuleTestCounter>().Step, 6.0f);
        EXPECT_TRUE(entity.GetComponent<PrefabComponent>().IsComponentOverridden("GameModuleTestCounter"));
    }

    // The structural automation registry (MCP add/remove component, entity mementos)
    // is built from the engine's generated type list. Without the active module's
    // entries an entity memento would silently leave a game component behind.
    TEST_F(GameModuleSceneTest, TheAutomationRegistryCarriesTheActiveModulesComponents)
    {
        const Automation::ComponentTypeEntry* transform = Automation::FindComponentType("TransformComponent");
        ASSERT_NE(transform, nullptr);

        const Automation::ComponentTypeEntry* counter = Automation::FindComponentType("GameModuleTestCounter");
        ASSERT_NE(counter, nullptr);
        EXPECT_TRUE(counter->Authored);
        EXPECT_TRUE(counter->Addable);
        EXPECT_TRUE(counter->Removable);

        Entity entity = m_Scene->CreateEntity("Plain");
        const UUID id = entity.GetUUID();
        CommandHistory history;
        history.Execute(counter->MakeAddCommand(m_Scene, id));
        ASSERT_TRUE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_TRUE(counter->Has(entity));
        entity.GetComponent<GameModuleTestCounter>().Step = 12.0f;

        // An entity memento carries the game component...
        const Automation::ComponentSnapshots captured = Automation::CaptureEntityComponents(entity);
        entity.RemoveComponent<GameModuleTestCounter>();
        for (const auto& snapshot : captured)
            snapshot->Restore(entity);
        ASSERT_TRUE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_FLOAT_EQ(entity.GetComponent<GameModuleTestCounter>().Step, 12.0f);

        // ...and a remove command puts back exactly what it took.
        history.Execute(counter->MakeRemoveCommand(m_Scene, id));
        EXPECT_FALSE(entity.HasComponent<GameModuleTestCounter>());
        ASSERT_TRUE(history.Undo());
        ASSERT_TRUE(entity.HasComponent<GameModuleTestCounter>());
        EXPECT_FLOAT_EQ(entity.GetComponent<GameModuleTestCounter>().Step, 12.0f);

        // With the module inactive its type is hidden and does nothing, but no entry
        // moves or dies: callers (undo mementos) hold pointers to them.
        GameModuleHost::SetRequiredModule({});
        EXPECT_EQ(Automation::FindComponentType("GameModuleTestCounter"), nullptr);
        EXPECT_EQ(Automation::FindComponentType("TransformComponent"), transform);
        EXPECT_FALSE(Automation::IsComponentTypeAvailable(*counter));
        EXPECT_FALSE(counter->Has(entity)) << "an inactive module's entry must not report its component";
        GameModuleHost::SetRequiredModule(kTestGameModule);
        EXPECT_EQ(Automation::FindComponentType("GameModuleTestCounter"), counter) << "the entry was recreated, not kept";
        EXPECT_EQ(Automation::FindComponentType("TransformComponent"), transform);
    }

    // Restoring a save replaces the world, so the commands queued against the old
    // one and the views published from it go with it.
    TEST_F(GameModuleSceneTest, RestoringASaveGameDropsTheReplacedWorldsCommandsAndViews)
    {
        Entity counter = AddCounter(1.0f);
        // Read before the restore: it swaps the registry, so `counter`'s handle
        // no longer names the saved entity afterwards.
        const UUID counterId = counter.GetUUID();
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());

        GameSceneState& before = m_Scene->GetGameState();
        const GameCommandReceipt queued = before.Commands.Submit(*m_Scene, kTestGameCommand, GameModuleTestSetStep{ counter.GetUUID(), 9.0f, 0 });
        ASSERT_TRUE(queued.Accepted);
        {
            auto writer = before.Views.BeginPublish(kTestGameView, 1);
            ASSERT_TRUE(writer.IsValid());
        }
        ASSERT_EQ(before.Views.GetVersion(kTestGameView), 1u);

        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, save));

        GameSceneState& after = m_Scene->GetGameState();
        EXPECT_EQ(after.Commands.GetPendingCount(), 0u) << "a command queued against the replaced world survived the load";
        EXPECT_EQ(after.Views.GetVersion(kTestGameView), 0u) << "a view published from the replaced world survived the load";
        // The caller was told "accepted"; it learns why the command never applied.
        const GameCommandOutcome dropped = after.Commands.GetOutcome(queued.Id);
        EXPECT_EQ(dropped.Status, GameCommandStatus::Refused);
        EXPECT_NE(dropped.Reason.find("replaced"), std::string::npos) << dropped.Reason;
        m_Scene->ApplyGameCommands();
        Entity restored = m_Scene->TryGetEntityWithUUID(counterId).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(restored));
        EXPECT_FLOAT_EQ(restored.GetComponent<GameModuleTestCounter>().Step, 1.0f);
    }

    // A module command may load a checkpoint (a "retry" or "load game" button), so a
    // save-game restore can run from inside the queue's own ApplyPending. The
    // restore must not free the queue that is applying the command, and the rest of
    // that batch, issued against the replaced world, must not land on the new one.
    namespace
    {
        struct TestCheckpointCommand
        {
            u32 Reserved = 0;
        };
        std::vector<u8> s_TestCheckpoint;
        u32 s_MarksApplied = 0;
        constexpr std::string_view kLoadCheckpoint = "TestGame.LoadCheckpoint";
        constexpr std::string_view kMark = "TestGame.Mark";
        constexpr std::string_view kSecondView = "TestGame.Second";

        void RegisterTestGameModuleWithCheckpoints(GameModuleRegistry& registry)
        {
            RegisterTestGameModule(registry);
            registry.AddCommand<TestCheckpointCommand>(
                std::string(kLoadCheckpoint), [](const Scene&, const TestCheckpointCommand&)
                { return GameCommandVerdict::Accept(); },
                [](Scene& scene, const TestCheckpointCommand&)
                { ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(scene, s_TestCheckpoint)); });
            registry.AddCommand<TestCheckpointCommand>(
                std::string(kMark), [](const Scene&, const TestCheckpointCommand&)
                { return GameCommandVerdict::Accept(); },
                [](Scene&, const TestCheckpointCommand&)
                { ++s_MarksApplied; });
            registry.AddStateView({ std::string(kSecondView),
                                    { { "Value", GameViewColumnType::F32 }, { "Signed", GameViewColumnType::I64 } } });
        }
    } // namespace

    TEST(GameModuleCommandTest, ACommandThatRestoresASaveGameEndsItsBatch)
    {
        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterTestGameModuleWithCheckpoints };
        ASSERT_TRUE(module.IsInstalled());
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        scene->CreateEntity("Saved");
        s_TestCheckpoint = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_FALSE(s_TestCheckpoint.empty());
        s_MarksApplied = 0;

        GameCommandQueue& commands = scene->GetGameState().Commands;
        const GameCommandReceipt load = commands.Submit(*scene, kLoadCheckpoint, TestCheckpointCommand{});
        const GameCommandReceipt mark = commands.Submit(*scene, kMark, TestCheckpointCommand{});
        ASSERT_TRUE(load.Accepted && mark.Accepted);

        // Before the fix the restore destroyed the queue this call runs on.
        EXPECT_EQ(scene->GetGameState().Commands.ApplyPending(*scene), 1u);

        GameCommandQueue& after = scene->GetGameState().Commands;
        EXPECT_EQ(&after, &commands) << "the restore replaced the queue object";
        EXPECT_EQ(after.GetOutcome(load.Id).Status, GameCommandStatus::Applied);
        const GameCommandOutcome refused = after.GetOutcome(mark.Id);
        EXPECT_EQ(refused.Status, GameCommandStatus::Refused);
        EXPECT_NE(refused.Reason.find("replaced"), std::string::npos) << refused.Reason;
        EXPECT_EQ(s_MarksApplied, 0u) << "a command issued against the replaced world was applied to the restored one";
        s_TestCheckpoint.clear();
    }

    // Two Parallelizable module systems may publish different views at once; the
    // first publish of each inserts into the store's map.
    TEST(GameModuleCommandTest, TwoViewsCanBePublishedForTheFirstTimeAtOnce)
    {
        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterTestGameModuleWithCheckpoints };
        ASSERT_TRUE(module.IsInstalled());
        for (int round = 0; round < 200; ++round)
        {
            GameStateViewStore store;
            const auto publish = [&store](std::string_view view)
            {
                auto writer = store.BeginPublish(view, 4);
                EXPECT_TRUE(writer.IsValid()) << view;
            };
            std::thread first(publish, kTestGameView);
            std::thread second(publish, kSecondView);
            first.join();
            second.join();
            ASSERT_EQ(store.GetVersion(kTestGameView), 1u);
            ASSERT_EQ(store.GetVersion(kSecondView), 1u);
        }
    }

    // A signed 64-bit column carries values a u64 or i32 column cannot (money in
    // minor units, negative balances) and is a distinct type: a typed read as u64
    // gives nothing rather than reinterpreting the sign bit.
    TEST(GameModuleCommandTest, AnI64ColumnRoundTripsNegativeAndLargeValues)
    {
        GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterTestGameModuleWithCheckpoints };
        ASSERT_TRUE(module.IsInstalled());
        EXPECT_EQ(GameViewColumnStride(GameViewColumnType::I64), sizeof(i64));

        GameStateViewStore store;
        {
            auto writer = store.BeginPublish(kSecondView, 3);
            const auto signedColumn = writer.Column<i64>("Signed");
            ASSERT_EQ(signedColumn.size(), 3u);
            signedColumn[0] = -1;
            signedColumn[1] = std::numeric_limits<i64>::min();
            signedColumn[2] = std::numeric_limits<i64>::max();
            EXPECT_TRUE(writer.Column<u64>("Signed").empty()) << "an i64 column must not be writable as u64";
        }
        const auto read = store.GetColumn<i64>(kSecondView, "Signed");
        ASSERT_EQ(read.size(), 3u);
        EXPECT_EQ(read[0], -1);
        EXPECT_EQ(read[1], std::numeric_limits<i64>::min());
        EXPECT_EQ(read[2], std::numeric_limits<i64>::max());
        EXPECT_TRUE(store.GetColumn<u64>(kSecondView, "Signed").empty()) << "a typed read of another type must give nothing";
    }

    // ── Systems ─────────────────────────────────────────────────────────────────

    // The process-wide schedule is built once and this binary has no linked module,
    // so the system is appended to a private scheduler: the same AppendSystems call
    // Scene::GetGameplayScheduler makes.
    TEST_F(GameModuleSceneTest, AModuleSystemRunsOnlyWhileItsModuleIsActive)
    {
        Entity counter = AddCounter(1.0f);
        SystemScheduler scheduler;
        GameModuleHost::AppendSystems(scheduler);
        ASSERT_EQ(scheduler.SystemCount(), 1u);

        scheduler.Execute(*m_Scene, Timestep{ 0.016f });
        scheduler.Execute(*m_Scene, Timestep{ 0.016f });
        EXPECT_FLOAT_EQ(counter.GetComponent<GameModuleTestCounter>().Total, 2.0f);

        // The open project stops naming the module (an editor switching to another
        // project): the frozen schedule still holds the system, and it must not run.
        GameModuleHost::SetRequiredModule({});
        scheduler.Execute(*m_Scene, Timestep{ 0.016f });
        EXPECT_FLOAT_EQ(counter.GetComponent<GameModuleTestCounter>().Total, 2.0f);

        GameModuleHost::SetRequiredModule(kTestGameModule);
        scheduler.Execute(*m_Scene, Timestep{ 0.016f });
        EXPECT_FLOAT_EQ(counter.GetComponent<GameModuleTestCounter>().Total, 3.0f);
    }

    // ── Commands and state views ────────────────────────────────────────────────

    TEST_F(GameModuleSceneTest, ACommandIsValidatedQueuedAndApplied)
    {
        Entity counter = AddCounter(1.0f);
        GameCommandQueue& commands = m_Scene->GetGameState().Commands;

        const GameCommandReceipt refused =
            commands.Submit(*m_Scene, kTestGameCommand, GameModuleTestSetStep{ counter.GetUUID(), -3.0f, 0 });
        EXPECT_FALSE(refused.Accepted);
        EXPECT_EQ(refused.Id, 0u);
        EXPECT_NE(refused.Reason.find("non-negative"), std::string::npos) << refused.Reason;

        const GameCommandReceipt first =
            commands.Submit(*m_Scene, kTestGameCommand, GameModuleTestSetStep{ counter.GetUUID(), 8.0f, 0 });
        const GameCommandReceipt second =
            commands.Submit(*m_Scene, kTestGameCommand, GameModuleTestSetStep{ counter.GetUUID(), 5.0f, 0 });
        ASSERT_TRUE(first.Accepted) << first.Reason;
        ASSERT_TRUE(second.Accepted) << second.Reason;
        EXPECT_NE(first.Id, second.Id);
        EXPECT_EQ(commands.GetOutcome(first.Id).Status, GameCommandStatus::Queued);
        EXPECT_EQ(commands.GetPendingCount(), 2u);
        EXPECT_FLOAT_EQ(counter.GetComponent<GameModuleTestCounter>().Step, 1.0f) << "submit must not change state";

        m_Scene->ApplyGameCommands();
        EXPECT_EQ(commands.GetOutcome(first.Id).Status, GameCommandStatus::Applied);
        EXPECT_EQ(commands.GetOutcome(second.Id).Status, GameCommandStatus::Applied);
        EXPECT_FLOAT_EQ(counter.GetComponent<GameModuleTestCounter>().Step, 5.0f) << "commands apply in submission order";
        EXPECT_EQ(commands.GetPendingCount(), 0u);
        EXPECT_EQ(commands.GetAppliedCount(), 2u);
        EXPECT_EQ(commands.GetRefusedCount(), 1u);
    }

    // The outcome ring holds finished outcomes only (issue #1849): any number of
    // queued commands report Queued, and after they finish the newest
    // kOutcomeHistory keep their outcome.
    TEST_F(GameModuleSceneTest, MoreQueuedCommandsThanTheOutcomeHistoryAllReportQueued)
    {
        Entity counter = AddCounter(1.0f);
        GameCommandQueue& commands = m_Scene->GetGameState().Commands;
        constexpr u32 kCount = GameCommandQueue::kOutcomeHistory + 476;
        std::vector<u64> ids;
        for (u32 i = 0; i < kCount; ++i)
        {
            const auto receipt = commands.Submit(*m_Scene, kTestGameCommand, GameModuleTestSetStep{ counter.GetUUID(), static_cast<f32>(i), 0 });
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            ids.push_back(receipt.Id);
        }
        for (const u64 id : ids)
            ASSERT_EQ(commands.GetOutcome(id).Status, GameCommandStatus::Queued) << id;

        // Mid-batch, what is left of the batch is still queued.
        u64 seen = 0;
        const u64 observer = commands.AddObserver([&](const Scene&, const GameCommandRecord& record)
                                                  {
                                 ++seen;
                                 if (record.Id == ids[100])
                                 {
                                     EXPECT_EQ(commands.GetOutcome(ids[99]).Status, GameCommandStatus::Applied);
                                     EXPECT_EQ(commands.GetOutcome(ids[101]).Status, GameCommandStatus::Queued);
                                 } });
        m_Scene->ApplyGameCommands();
        commands.RemoveObserver(observer);
        EXPECT_EQ(seen, kCount);
        for (u32 i = 0; i < kCount; ++i)
        {
            const auto expected = i < kCount - GameCommandQueue::kOutcomeHistory ? GameCommandStatus::Unknown : GameCommandStatus::Applied;
            ASSERT_EQ(commands.GetOutcome(ids[i]).Status, expected) << i;
        }
        EXPECT_FLOAT_EQ(counter.GetComponent<GameModuleTestCounter>().Step, static_cast<f32>(kCount - 1));
    }

    // The journal: what the observer sees at a command point.
    TEST_F(GameModuleSceneTest, TheCommandObserverSeesEachCommandItsPayloadVerdictAndPoint)
    {
        Entity counter = AddCounter(1.0f);
        GameCommandQueue& commands = m_Scene->GetGameState().Commands;
        struct Seen
        {
            u64 Id;
            u64 Point;
            bool Stepped;
            GameCommandStatus Status;
            std::vector<std::byte> Payload;
            std::string Reason;
        };
        std::vector<Seen> seen;
        const u64 observer = commands.AddObserver([&](const Scene&, const GameCommandRecord& record)
                                                  { seen.push_back({ record.Id, record.Point, record.Stepped, record.Status, { record.Payload.begin(), record.Payload.end() }, std::string(record.Reason) }); });
        const GameModuleTestSetStep payload{ counter.GetUUID(), 2.0f, 0 };
        const auto first = commands.Submit(*m_Scene, kTestGameCommand, payload);
        m_Scene->ApplyGameCommands(/*stepped=*/false);
        // Accepted at submit, refused at its command point: the entity is gone.
        const auto second = commands.Submit(*m_Scene, kTestGameCommand, payload);
        m_Scene->DestroyEntity(counter);
        m_Scene->ApplyGameCommands();
        m_Scene->ApplyGameCommands(); // nothing queued: not a command point
        commands.RemoveObserver(observer);

        ASSERT_EQ(seen.size(), 2u);
        EXPECT_EQ(seen[0].Id, first.Id);
        EXPECT_EQ(seen[0].Point, 1u);
        EXPECT_FALSE(seen[0].Stepped);
        EXPECT_EQ(seen[0].Status, GameCommandStatus::Applied);
        const auto bytes = std::as_bytes(std::span(&payload, 1));
        EXPECT_TRUE(std::ranges::equal(seen[0].Payload, bytes));
        EXPECT_EQ(seen[1].Id, second.Id);
        EXPECT_EQ(seen[1].Point, 2u);
        EXPECT_TRUE(seen[1].Stepped);
        EXPECT_EQ(seen[1].Status, GameCommandStatus::Refused);
        EXPECT_NE(seen[1].Reason.find("no counter"), std::string::npos) << seen[1].Reason;
    }

    // While a replay drives the world it is the only submitter: what was queued
    // before is refused, and so is anything a script submits meanwhile.
    TEST_F(GameModuleSceneTest, AReplayIsTheOnlySourceOfCommandsWhileItDrives)
    {
        Entity counter = AddCounter(1.0f);
        GameCommandQueue& commands = m_Scene->GetGameState().Commands;
        const GameModuleTestSetStep payload{ counter.GetUUID(), 4.0f, 0 };
        const auto before = commands.Submit(*m_Scene, kTestGameCommand, payload);
        ASSERT_TRUE(before.Accepted);
        commands.SetReplayOnly(true);
        EXPECT_EQ(commands.GetOutcome(before.Id).Status, GameCommandStatus::Refused);
        EXPECT_EQ(commands.GetPendingCount(), 0u);
        const auto script = commands.Submit(*m_Scene, kTestGameCommand, payload);
        EXPECT_FALSE(script.Accepted);
        EXPECT_NE(script.Reason.find("replay"), std::string::npos) << script.Reason;
        const auto replayed = commands.SubmitReplayed(*m_Scene, kTestGameCommand, std::as_bytes(std::span(&payload, 1)));
        ASSERT_TRUE(replayed.Accepted) << replayed.Reason;
        m_Scene->ApplyGameCommands();
        EXPECT_FLOAT_EQ(counter.GetComponent<GameModuleTestCounter>().Step, 4.0f);
        commands.SetReplayOnly(false);
        EXPECT_TRUE(commands.Submit(*m_Scene, kTestGameCommand, payload).Accepted);
    }

    // Observers are told after the outcome is committed, any number of them; one
    // that throws leaves no command of its batch reporting Queued.
    TEST_F(GameModuleSceneTest, ObserversSeeCommittedOutcomesAndAThrowingOneEndsTheBatchCleanly)
    {
        Entity counter = AddCounter(1.0f);
        GameCommandQueue& commands = m_Scene->GetGameState().Commands;
        const GameModuleTestSetStep payload{ counter.GetUUID(), 3.0f, 0 };
        u32 seenA = 0;
        u32 seenB = 0;
        const u64 a = commands.AddObserver([&](const Scene&, const GameCommandRecord& record)
                                           {
                                               ++seenA;
                                               EXPECT_EQ(commands.GetOutcome(record.Id).Status, record.Status); });
        const u64 b = commands.AddObserver([&](const Scene&, const GameCommandRecord&)
                                           { ++seenB; });
        (void)commands.Submit(*m_Scene, kTestGameCommand, payload);
        m_Scene->ApplyGameCommands();
        EXPECT_EQ(seenA, 1u);
        EXPECT_EQ(seenB, 1u);
        commands.RemoveObserver(a);
        commands.RemoveObserver(b);

        const u64 thrower = commands.AddObserver([](const Scene&, const GameCommandRecord&)
                                                 { throw std::runtime_error("observer failed"); });
        const auto first = commands.Submit(*m_Scene, kTestGameCommand, payload);
        const auto second = commands.Submit(*m_Scene, kTestGameCommand, payload);
        EXPECT_THROW(m_Scene->ApplyGameCommands(), std::runtime_error);
        commands.RemoveObserver(thrower);
        EXPECT_EQ(commands.GetOutcome(first.Id).Status, GameCommandStatus::Applied) << "its verdict was committed before the observer ran";
        const auto rest = commands.GetOutcome(second.Id);
        EXPECT_EQ(rest.Status, GameCommandStatus::Refused);
        EXPECT_NE(rest.Reason.find("interrupted"), std::string::npos) << rest.Reason;
        EXPECT_EQ(commands.GetPendingCount(), 0u);
    }

    TEST_F(GameModuleSceneTest, ACommandIsRefusedWithAReasonWhenNothingCanHandleIt)
    {
        Entity counter = AddCounter(1.0f);
        GameCommandQueue& commands = m_Scene->GetGameState().Commands;
        const GameModuleTestSetStep payload{ counter.GetUUID(), 5.0f, 0 };

        const GameCommandReceipt unknown = commands.Submit(*m_Scene, "TestGame.NoSuchCommand", payload);
        EXPECT_FALSE(unknown.Accepted);
        EXPECT_NE(unknown.Reason.find("TestGame.NoSuchCommand"), std::string::npos) << unknown.Reason;

        // What a drifted managed mirror struct would send: the right command, the wrong size.
        const u8 wrongSize[3] = {};
        const GameCommandReceipt mismatched = commands.SubmitBytes(*m_Scene, kTestGameCommand, std::as_bytes(std::span(wrongSize)));
        EXPECT_FALSE(mismatched.Accepted);
        EXPECT_NE(mismatched.Reason.find("3 bytes"), std::string::npos) << mismatched.Reason;

        // Accepted, then what it depends on goes away before the command point:
        // refused there, with a reason the caller can still look up.
        const GameCommandReceipt accepted = commands.Submit(*m_Scene, kTestGameCommand, payload);
        ASSERT_TRUE(accepted.Accepted);
        counter.RemoveComponent<GameModuleTestCounter>();
        EXPECT_EQ(commands.ApplyPending(*m_Scene), 0u);
        EXPECT_EQ(commands.GetOutcome(accepted.Id).Status, GameCommandStatus::Refused);
        EXPECT_NE(commands.GetOutcome(accepted.Id).Reason.find("no counter"), std::string::npos);

        GameModuleHost::SetRequiredModule({});
        const GameCommandReceipt noModule = commands.Submit(*m_Scene, kTestGameCommand, payload);
        EXPECT_FALSE(noModule.Accepted);
        EXPECT_NE(noModule.Reason.find("no game module"), std::string::npos) << noModule.Reason;
        GameModuleHost::SetRequiredModule(kTestGameModule);

        EXPECT_EQ(commands.GetOutcome(987654321).Status, GameCommandStatus::Unknown);
    }

    TEST_F(GameModuleSceneTest, AStateViewIsPublishedAndReadBackByColumn)
    {
        GameStateViewStore& views = m_Scene->GetGameState().Views;
        EXPECT_EQ(views.GetVersion(kTestGameView), 0u);
        EXPECT_TRUE(views.GetColumn<f32>(kTestGameView, "Total").empty());

        {
            auto writer = views.BeginPublish(kTestGameView, 3);
            ASSERT_TRUE(writer.IsValid());
            const auto ids = writer.Column<u64>("EntityId");
            const auto totals = writer.Column<f32>("Total");
            ASSERT_EQ(ids.size(), 3u);
            ASSERT_EQ(totals.size(), 3u);
            for (u32 i = 0; i < 3; ++i)
            {
                ids[i] = 100 + i;
                totals[i] = 0.5f * static_cast<f32>(i);
            }
            // A column of the wrong type, or one the view does not declare, is not handed out.
            EXPECT_TRUE(writer.Column<u32>("Total").empty());
            EXPECT_TRUE(writer.Column<f32>("Undeclared").empty());
            // Not visible until the writer is done.
            EXPECT_TRUE(views.GetColumn<f32>(kTestGameView, "Total").empty());
        }

        EXPECT_EQ(views.GetVersion(kTestGameView), 1u);
        EXPECT_EQ(views.GetRowCount(kTestGameView), 3u);
        const auto totals = views.GetColumn<f32>(kTestGameView, "Total");
        ASSERT_EQ(totals.size(), 3u);
        EXPECT_FLOAT_EQ(totals[2], 1.0f);
        EXPECT_EQ(views.GetColumn<u64>(kTestGameView, "EntityId")[1], 101u);
        EXPECT_TRUE(views.GetColumn<u32>(kTestGameView, "Total").empty()) << "a typed read of another type must give nothing";

        GameStateViewColumn raw;
        ASSERT_TRUE(views.TryGetColumn(kTestGameView, "Total", raw));
        EXPECT_EQ(raw.Stride, 4u);
        EXPECT_EQ(raw.RowCount, 3u);

        // A republish with fewer rows replaces the view; an untaken column reads as zeros.
        {
            auto writer = views.BeginPublish(kTestGameView, 1);
            writer.Column<u64>("EntityId")[0] = 7;
        }
        EXPECT_EQ(views.GetVersion(kTestGameView), 2u);
        ASSERT_EQ(views.GetColumn<f32>(kTestGameView, "Total").size(), 1u);
        EXPECT_FLOAT_EQ(views.GetColumn<f32>(kTestGameView, "Total")[0], 0.0f);

        // A view the module never declared cannot be published.
        EXPECT_FALSE(views.BeginPublish("TestGame.Undeclared", 4).IsValid());
        EXPECT_EQ(views.GetVersion("TestGame.Undeclared"), 0u);

        // A restore clears the store. The version reads 0 until the new world
        // publishes, then continues from the old count: a reader that cached 1 or
        // 2 cannot mistake the restored world's first publish for one it has read.
        views.Clear();
        EXPECT_EQ(views.GetVersion(kTestGameView), 0u);
        EXPECT_EQ(views.GetRowCount(kTestGameView), 0u);
        EXPECT_TRUE(views.GetColumn<u64>(kTestGameView, "EntityId").empty());
        {
            auto writer = views.BeginPublish(kTestGameView, 2);
            ASSERT_TRUE(writer.IsValid());
        }
        EXPECT_EQ(views.GetVersion(kTestGameView), 3u);
        EXPECT_EQ(views.GetRowCount(kTestGameView), 2u);
    }

    // ── The boundary ────────────────────────────────────────────────────────────

    // ADR 0027 §3-§4: no game type in the engine's generated sources or in
    // OloEngine-ScriptCore. A game module's generated code has an output root of its
    // own; this pins the engine's side of that, in the configuration every CI job
    // builds. (Kestrel-Tests checks the same files against the module's real
    // component names.)
    TEST(GameModuleBoundaryTest, NoGameNameReachesTheEnginesGeneratedSourcesOrScriptCore)
    {
        const fs::path repo = fs::path{ OLO_TEST_EDITOR_ROOT }.parent_path();
        sizet scanned = 0;
        for (const fs::path& directory : {
                 repo / "OloEngine/src/OloEngine/Scene/Generated",
                 repo / "OloEngine/src/OloEngine/SaveGame/Generated",
                 repo / "OloEngine/src/OloEngine/Scripting/C#/Generated",
                 repo / "OloEngine/src/OloEngine/Scripting/VisualScript/Generated",
                 repo / "OloEditor/src/MCP/Generated",
                 repo / "OloEngine-ScriptCore/src",
             })
        {
            ASSERT_TRUE(fs::is_directory(directory)) << directory << " moved: update this list";
            for (const auto& entry : fs::recursive_directory_iterator(directory))
            {
                if (!entry.is_regular_file())
                    continue;
                ++scanned;
                EXPECT_EQ(ReadFile(entry.path()).find("Kestrel"), std::string::npos) << entry.path() << " mentions Kestrel";
            }
        }
        EXPECT_GT(scanned, 20u) << "the scan found almost nothing; the directories above are wrong";
    }
} // namespace OloEngine::Tests
