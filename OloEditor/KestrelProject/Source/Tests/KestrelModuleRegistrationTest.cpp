// What the Kestrel module registers, and how the project file ties a binary to it.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/KestrelModule.h"
#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Probe/KestrelProbeSystem.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scene/SystemScheduler.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <string>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    TEST(KestrelModuleRegistration, TheLinkedModuleIsActiveForKestrelProject)
    {
        ASSERT_NE(GameModuleHost::GetLinked(), nullptr);
        EXPECT_EQ(GameModuleHost::GetLinkedName(), kModuleName);
        // Active because main() opened Kestrel.oloproj, whose GameModule key names it.
        ASSERT_NE(Project::GetActive(), nullptr);
        EXPECT_EQ(Project::GetActive()->GetConfig().GameModule, kModuleName);
        EXPECT_EQ(GameModuleHost::GetActive(), GameModuleHost::GetLinked());
    }

    TEST(KestrelModuleRegistration, TheProbeComponentIsRegisteredWithItsFieldTable)
    {
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelProbeComponent");
        ASSERT_NE(info, nullptr);
        EXPECT_EQ(info->ManagedNamespace, "Kestrel");
        EXPECT_TRUE(static_cast<bool>(info->SerializeSaveGame)) << "the probe is part of save-games";

        const auto field = [info](std::string_view name) -> const GameFieldInfo*
        {
            const auto it = std::ranges::find_if(info->Fields, [name](const GameFieldInfo& candidate)
                                                 { return candidate.Name == name; });
            return it != info->Fields.end() ? &*it : nullptr;
        };

        const GameFieldInfo* rate = field("Rate");
        ASSERT_NE(rate, nullptr);
        EXPECT_EQ(rate->Type, GameFieldType::Float);
        EXPECT_FALSE(rate->ReadOnly);
        ASSERT_TRUE(rate->HasMin && rate->HasMax);
        EXPECT_DOUBLE_EQ(rate->Min, static_cast<f64>(Probe::kMinRate));
        EXPECT_DOUBLE_EQ(rate->Max, static_cast<f64>(Probe::kMaxRate));

        // The field accessor reaches the real member.
        KestrelProbeComponent probe;
        probe.Rate = 42.0f;
        ASSERT_NE(rate->Access, nullptr);
        EXPECT_EQ(rate->Access(&probe), static_cast<void*>(&probe.Rate));

        // Runtime state is shown, never edited, never saved with the scene.
        for (const char* runtimeField : { "Accumulated", "Ticks" })
        {
            const GameFieldInfo* runtime = field(runtimeField);
            ASSERT_NE(runtime, nullptr) << runtimeField;
            EXPECT_TRUE(runtime->ReadOnly) << runtimeField;
        }
    }

    TEST(KestrelModuleRegistration, TheProbeSystemsAreInTheGameplayScheduleInDataFlowOrder)
    {
        SystemScheduler& schedule = Scene::GetGameplayScheduler();
        // An edge, not a position: the publish must depend on the simulate through
        // the declared channel, so it holds under the parallel executor too.
        EXPECT_TRUE(schedule.DependsOn(Probe::kPublishSystem, Probe::kSimulateSystem));
        EXPECT_FALSE(schedule.DependsOn(Probe::kSimulateSystem, Probe::kPublishSystem));
    }

    // The process-wide schedule is built once, from the module registered at
    // start-up. A module a test installs for its own lifetime must neither enter it
    // (it would outlive the test there) nor keep the real module out of it when the
    // schedule happens to be built inside that test. ctest runs this case alone in
    // its own process, where the schedule IS first built inside the scope.
    TEST(KestrelModuleRegistration, AScopedTestModuleDoesNotKeepKestrelOutOfTheSchedule)
    {
        GameModuleHost::ScopedModuleForTesting other("OtherGame", [](GameModuleRegistry& registry)
                                                     { registry.AddSystem("OtherGame.Tick", [](Scene&, Timestep) {}); });
        ASSERT_TRUE(other.IsInstalled());

        SystemScheduler& schedule = Scene::GetGameplayScheduler();
        EXPECT_TRUE(schedule.DependsOn(Probe::kPublishSystem, Probe::kSimulateSystem));
        EXPECT_THROW((void)schedule.DependsOn("OtherGame.Tick", Probe::kSimulateSystem), SystemSchedulerError)
            << "a test-scoped module's system entered the process-wide schedule";
    }

    TEST(KestrelModuleRegistration, TheCommandAndTheStateViewAreDeclared)
    {
        const GameModuleRegistry* module = GameModuleHost::GetActive();
        ASSERT_NE(module, nullptr);

        const GameCommandInfo* command = module->FindCommand(Probe::kSetRateCommand);
        ASSERT_NE(command, nullptr);
        EXPECT_EQ(command->PayloadSize, sizeof(SetProbeRateCommand));

        const GameStateViewDecl* view = module->FindStateView(Probe::kView);
        ASSERT_NE(view, nullptr);
        ASSERT_EQ(view->Columns.size(), 4u);
        EXPECT_EQ(view->Columns[0].Name, Probe::kViewEntityId);
        EXPECT_EQ(view->Columns[0].Type, GameViewColumnType::U64);
    }

    // The other half of the project-file contract: this binary has the Kestrel
    // module, so a project that asks for a different one is refused by name. (The
    // refusal of Kestrel.oloproj by a binary with NO module is an engine test,
    // GameModuleProject, and a live check of the default-configured apps.)
    TEST(KestrelModuleRegistration, AProjectThatNamesAnotherModuleIsRefusedAndTheOpenProjectStays)
    {
        const Ref<Project> before = Project::GetActive();
        const auto directory = std::filesystem::path(::testing::TempDir()) / "KestrelModuleRegistration_OtherModule";
        std::filesystem::create_directories(directory / "Assets");
        const auto descriptor = directory / "Other.oloproj";
        {
            std::ofstream out(descriptor);
            out << "Project:\n  Name: Other\n  StartScene: \"\"\n  AssetDirectory: Assets\n  ScriptModulePath: \"\"\n"
                   "  GameModule: SomeOtherGame\n";
        }

        EXPECT_EQ(Project::Load(descriptor), nullptr);
        const std::string& error = Project::GetLastLoadError();
        EXPECT_NE(error.find("SomeOtherGame"), std::string::npos) << error;
        EXPECT_NE(error.find("Kestrel"), std::string::npos) << "the refusal says what the binary has instead: " << error;
        EXPECT_EQ(Project::GetActive(), before);
        EXPECT_EQ(GameModuleHost::GetActive(), GameModuleHost::GetLinked());

        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
    }
} // namespace Kestrel::Tests
