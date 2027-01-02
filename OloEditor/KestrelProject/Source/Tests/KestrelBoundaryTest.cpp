// The engine/game boundary, checked on the files themselves (ADR 0027 §3-§4,
// issue #1731):
//
//   * no Kestrel type reaches the engine's generated sources or
//     OloEngine-ScriptCore: the module's generated code goes to an output root of
//     its own;
//   * no C# path writes the module's authoritative state: the generated component
//     classes are getter-only, every script binding the module registers is a
//     getter, the engine's script API has no generic way to add or remove a
//     component, and a script cannot destroy, or spawn from a prefab, an entity
//     carrying a module component (KestrelProbeScene.*ScriptCannot*);
//   * the module's log lines carry the game's name, not the engine's.
//
// These read the repository as text, like the engine's own codegen coverage tests:
// neither side is reachable as a symbol from here.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        namespace fs = std::filesystem;

        std::string ReadFile(const fs::path& path)
        {
            std::ifstream in(path, std::ios::binary);
            std::ostringstream contents;
            contents << in.rdbuf();
            return contents.str();
        }

        std::vector<fs::path> FilesUnder(const fs::path& root, std::initializer_list<const char*> extensions)
        {
            std::vector<fs::path> files;
            if (!fs::is_directory(root))
                return files;
            for (const auto& entry : fs::recursive_directory_iterator(root))
            {
                if (!entry.is_regular_file())
                    continue;
                const std::string extension = entry.path().extension().string();
                for (const char* wanted : extensions)
                {
                    if (extension == wanted)
                    {
                        files.push_back(entry.path());
                        break;
                    }
                }
            }
            return files;
        }

        // Every directory OloHeaderTool writes ENGINE output to, plus the engine's
        // script assembly sources.
        std::vector<fs::path> EngineOwnedGeneratedAndScriptFiles()
        {
            const fs::path repo = RepositoryRoot();
            std::vector<fs::path> files;
            for (const fs::path& directory : {
                     repo / "OloEngine/src/OloEngine/Scene/Generated",
                     repo / "OloEngine/src/OloEngine/SaveGame/Generated",
                     repo / "OloEngine/src/OloEngine/Scripting/C#/Generated",
                     repo / "OloEngine/src/OloEngine/Scripting/VisualScript/Generated",
                     repo / "OloEditor/src/MCP/Generated",
                     repo / "OloEngine-ScriptCore/src",
                 })
            {
                EXPECT_TRUE(fs::is_directory(directory)) << directory << " moved: update this list";
                const auto found = FilesUnder(directory, { ".inl", ".cs", ".h", ".cpp" });
                files.insert(files.end(), found.begin(), found.end());
            }
            return files;
        }
    } // namespace

    TEST(KestrelBoundary, NoKestrelTypeReachesTheEnginesGeneratedSourcesOrScriptCore)
    {
        const GameModuleRegistry* module = GameModuleHost::GetActive();
        ASSERT_NE(module, nullptr);
        ASSERT_FALSE(module->GetComponents().empty());

        const auto files = EngineOwnedGeneratedAndScriptFiles();
        ASSERT_GT(files.size(), 20u) << "the scan found almost nothing; the directories above are wrong";
        for (const fs::path& file : files)
        {
            const std::string text = ReadFile(file);
            EXPECT_EQ(text.find("Kestrel"), std::string::npos) << file << " mentions Kestrel";
            for (const GameComponentInfo& component : module->GetComponents())
                EXPECT_EQ(text.find(component.Name), std::string::npos) << file << " names the game component " << component.Name;
        }
    }

    TEST(KestrelBoundary, TheGeneratedCSharpComponentClassesAreReadOnly)
    {
        const GameModuleRegistry* module = GameModuleHost::GetActive();
        ASSERT_NE(module, nullptr);

        const fs::path generated = ProjectDirectory() / "Assets/Scripts/Source/Generated";
        const std::string components = ReadFile(generated / "Components.Generated.cs");
        const std::string internalCalls = ReadFile(generated / "InternalCalls.Generated.cs");
        ASSERT_FALSE(components.empty()) << "missing " << (generated / "Components.Generated.cs");
        ASSERT_FALSE(internalCalls.empty()) << "missing " << (generated / "InternalCalls.Generated.cs");

        // Every component has its class (so Entity.HasComponent<T>() can be asked)...
        for (const GameComponentInfo& component : module->GetComponents())
            EXPECT_NE(components.find("class " + component.Name), std::string::npos) << component.Name;

        // ...and none of them can be written through. Counted, not just looked for.
        const std::regex setAccessor(R"(\bset\b)");
        const auto setAccessors = std::distance(std::sregex_iterator(components.begin(), components.end(), setAccessor),
                                                std::sregex_iterator());
        EXPECT_EQ(setAccessors, 0) << "a generated game component class has a property setter";
        const std::regex setCall(R"(_Set[A-Z])");
        for (const std::string* text : { &components, &internalCalls })
        {
            const auto setCalls = std::distance(std::sregex_iterator(text->begin(), text->end(), setCall), std::sregex_iterator());
            EXPECT_EQ(setCalls, 0) << "a generated game binding writes a component";
        }
    }

    TEST(KestrelBoundary, EveryScriptBindingTheModuleRegistersIsAGetter)
    {
        // Presentation-only build preview bindings (#2287): these only create, move or
        // destroy runtime-owned preview entities, never saved or digested, and never
        // write authoritative module state. The same holds for the view that follows somebody
        // (#2370): it only moves what is shown (KestrelFollowCamera's twin resort proves that no
        // state, save or digest knows of it). Any other non-getter must still fail.
        constexpr std::array<std::string_view, 9> kAllowedPreviewBindings{
            "Kestrel.InternalCalls::BuildPreview_ShowBuilding",
            "Kestrel.InternalCalls::BuildPreview_HideBuilding",
            "Kestrel.InternalCalls::BuildPreview_BeginLift",
            "Kestrel.InternalCalls::BuildPreview_AddLiftSupport",
            "Kestrel.InternalCalls::BuildPreview_CommitLift",
            "Kestrel.InternalCalls::BuildPreview_HideLift",
            "Kestrel.InternalCalls::Follow_Start",
            "Kestrel.InternalCalls::Follow_Stop",
            "Kestrel.InternalCalls::Follow_ShowEyes",
        };
        const GameModuleRegistry* module = GameModuleHost::GetActive();
        ASSERT_NE(module, nullptr);
        ASSERT_FALSE(module->GetScriptBindings().empty());
        for (const GameScriptBinding& binding : module->GetScriptBindings())
        {
            EXPECT_EQ(binding.QualifiedName.rfind("Kestrel.InternalCalls::", 0), 0u) << binding.QualifiedName;
            EXPECT_EQ(binding.QualifiedName.find("_Set"), std::string::npos) << binding.QualifiedName << " writes module state";
            const bool isAllowedPreview = std::ranges::find(kAllowedPreviewBindings, binding.QualifiedName) != kAllowedPreviewBindings.end();
            if (!isAllowedPreview)
                EXPECT_NE(binding.QualifiedName.find("_Get"), std::string::npos) << binding.QualifiedName << " is not a read accessor";
        }
    }

    // The generated classes being read-only is only half of "no C# write path": a
    // generic add or remove would be another. The engine's script API has neither
    // today; this fails the day one appears, which is when game components need an
    // explicit refusal in it.
    TEST(KestrelBoundary, TheEngineScriptApiCannotAddOrRemoveAComponentGenerically)
    {
        const fs::path scriptCore = RepositoryRoot() / "OloEngine-ScriptCore/src";
        const auto files = FilesUnder(scriptCore, { ".cs" });
        ASSERT_FALSE(files.empty());
        const std::regex structuralCall(R"(Entity_(Add|Remove)Component\b|\b(Add|Remove)Component\s*<)");
        for (const fs::path& file : files)
        {
            const std::string text = ReadFile(file);
            EXPECT_FALSE(std::regex_search(text, structuralCall))
                << file << " adds or removes components generically; game module components must be excluded from it";
        }
    }

    // The log says of each line whether the game or the engine wrote it. Both macros work here, and
    // 120 of the game's lines were once the engine's.
    TEST(KestrelBoundary, TheGameLogsUnderItsOwnName)
    {
        const auto files = FilesUnder(ProjectDirectory() / "Source/Kestrel", { ".cpp", ".h" });
        ASSERT_FALSE(files.empty());
        const std::regex engineLog(R"(\bOLO_CORE_(TRACE|INFO|WARN|ERROR|CRITICAL|FATAL)(_TAG)?\b)");
        for (const fs::path& file : files)
            EXPECT_FALSE(std::regex_search(ReadFile(file), engineLog)) << file << " logs as the engine; use OLO_INFO and its kin";
    }
} // namespace Kestrel::Tests
