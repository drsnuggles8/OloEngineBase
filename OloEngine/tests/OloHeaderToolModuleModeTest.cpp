// =============================================================================
// OloHeaderToolModuleModeTest.cpp
//
// OloHeaderTool's module mode (issue #1731): the built tool is run as a process
// on small fixture trees, and the test reads what it wrote and what it refused.
//
// Why the tool is run rather than linked
// --------------------------------------
//   What module mode promises is a property of the PROCESS, not of a function:
//   which files it writes and where, that it writes none of them when it refuses
//   a component, its exit code, and that engine mode and module mode never write
//   each other's outputs. The classifier library that OloHeaderToolClassifierTest
//   links can show none of that.
//
// What is pinned
// --------------
//   * a native game module's components get a registration translation unit,
//     scene-YAML serializers and getter-only C# classes, in the module's own
//     output roots;
//   * C# gets NO way to write a module component: no `set` accessor, no `_Set`
//     internal call, no native setter. A module's authoritative state changes
//     only through commands;
//   * a component the generated serializer cannot round-trip is refused by name
//     (module mode has no hand-written fallback), as is one whose name collides
//     with an engine component, one declared outside the module's namespace, one
//     with a base class and an empty struct;
//   * the engine tree is type context only: nothing is written into it, and
//     engine mode never sees the module tree.
//
// The emitted C++ is checked as text. That it compiles against
// Project/GameModule/GameModule.h is proved by the game module build itself.
//
// OLO_TEST_LAYER: unit
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "ComponentClassifier.h"
#include "TestProcessLaunch.h"
#include "TestTempDir.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef OLO_TEST_HEADERTOOL_EXE
#error "OLO_TEST_HEADERTOOL_EXE must be defined by OloEngine/tests/CMakeLists.txt"
#endif

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        // A run on a three-file fixture takes milliseconds; this only fires on a hang.
        constexpr unsigned kToolTimeoutMs = 60000;

        // The fixture's stand-in for OloEngine/src: one enum a module component can
        // use as a member type, and one component.
        constexpr std::string_view kEngineHeader = R"HDR(#pragma once

namespace OloEngine
{
    enum class FixtureBlend : u8
    {
        Opaque,
        Alpha,
    };

    struct FixtureEngineComponent
    {
        f32 Value = 0.0f;
    };
} // namespace OloEngine
)HDR";

        // One authored field with a range, and two runtime fields exposed to scripts.
        constexpr std::string_view kProbeHeader = R"HDR(#pragma once

namespace Kestrel
{
    struct KestrelProbeComponent
    {
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 Rate = 1.0f;

        OLO_PROPERTY()
        OLO_SERIALIZE(Skip)
        f32 Accumulated = 0.0f;

        OLO_PROPERTY()
        OLO_SERIALIZE(Skip)
        u32 Ticks = 0;
    };
} // namespace Kestrel
)HDR";

        void WriteText(const fs::path& path, std::string_view text)
        {
            fs::create_directories(path.parent_path());
            std::ofstream out(path, std::ios::binary);
            out << text;
        }

        std::string ReadText(const fs::path& path)
        {
            std::ifstream in(path, std::ios::binary);
            std::ostringstream buffer;
            buffer << in.rdbuf();
            return buffer.str();
        }

        std::size_t CountOccurrences(std::string_view text, std::string_view needle)
        {
            std::size_t count = 0;
            for (std::size_t pos = text.find(needle); pos != std::string_view::npos; pos = text.find(needle, pos + needle.size()))
                ++count;
            return count;
        }

        // `set` as a word of its own: a C# accessor, as opposed to the letters inside
        // another identifier.
        std::size_t CountSetAccessors(const std::string& text)
        {
            static const std::regex setWord(R"(\bset\b)");
            return static_cast<std::size_t>(std::distance(std::sregex_iterator(text.begin(), text.end(), setWord),
                                                          std::sregex_iterator()));
        }

        // Every regular file under `root`: path relative to it (forward slashes) -> bytes.
        std::map<std::string, std::string> Snapshot(const fs::path& root)
        {
            std::map<std::string, std::string> files;
            if (!fs::exists(root))
                return files;
            for (const auto& entry : fs::recursive_directory_iterator(root))
            {
                if (entry.is_regular_file())
                    files.emplace(entry.path().lexically_relative(root).generic_string(), ReadText(entry.path()));
            }
            return files;
        }

        std::set<std::string> FileNames(const std::map<std::string, std::string>& files)
        {
            std::set<std::string> names;
            for (const auto& [name, content] : files)
                names.insert(name);
            return names;
        }

        // Runs the tool and returns what it did. A launch failure or a hang is
        // reported here, once, so every caller's exit-code assertion stays readable.
        LaunchResult RunTool(const std::vector<std::string>& args)
        {
            const LaunchResult result = RunProcessWithTimeout(OLO_TEST_HEADERTOOL_EXE, args, {}, kToolTimeoutMs, 0);
            EXPECT_TRUE(result.Launched) << "Failed to launch " << OLO_TEST_HEADERTOOL_EXE << ": " << result.Error;
            EXPECT_FALSE(result.TimedOut) << "OloHeaderTool did not exit within " << kToolTimeoutMs << " ms.\n"
                                          << result.Output;
            return result;
        }
    } // namespace

    class OloHeaderToolModuleMode : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            ASSERT_TRUE(fs::exists(OLO_TEST_HEADERTOOL_EXE))
                << "OloHeaderTool is not built at " << OLO_TEST_HEADERTOOL_EXE
                << ". OloEngine-Tests depends on the OloHeaderTool target (OloEngine/tests/CMakeLists.txt).";

            m_Root = TempDir("fixture");
            m_EngineRoot = m_Root / "engine";
            m_ModuleRoot = m_Root / "module";
            m_CppOut = m_Root / "generated" / "cpp";
            m_CsOut = m_Root / "generated" / "cs";
            WriteText(m_EngineRoot / "Scene" / "Components.h", kEngineHeader);
            fs::create_directories(m_ModuleRoot);
        }

        [[nodiscard]] std::vector<std::string> ModuleArgs() const
        {
            return { "--module", "Kestrel",
                     "--namespace", "Kestrel",
                     "--engine-scan", m_EngineRoot.string(),
                     "--module-scan", m_ModuleRoot.string(),
                     "--cpp-out", m_CppOut.string(),
                     "--cs-out", m_CsOut.string() };
        }

        [[nodiscard]] fs::path RegistrationPath() const
        {
            return m_CppOut / "GameModuleComponents.Generated.cpp";
        }
        [[nodiscard]] fs::path CsComponentsPath() const
        {
            return m_CsOut / "Components.Generated.cs";
        }
        [[nodiscard]] fs::path CsInternalCallsPath() const
        {
            return m_CsOut / "InternalCalls.Generated.cs";
        }

        void ExpectNoOutputWritten() const
        {
            EXPECT_FALSE(fs::exists(RegistrationPath())) << RegistrationPath();
            EXPECT_FALSE(fs::exists(CsComponentsPath())) << CsComponentsPath();
            EXPECT_FALSE(fs::exists(CsInternalCallsPath())) << CsInternalCallsPath();
        }

        fs::path m_Root;
        fs::path m_EngineRoot;
        fs::path m_ModuleRoot;
        fs::path m_CppOut;
        fs::path m_CsOut;
    };

    TEST_F(OloHeaderToolModuleMode, WritesTheRegistrationAndTheManagedClasses)
    {
        WriteText(m_ModuleRoot / "Probe" / "KestrelProbeComponent.h", kProbeHeader);

        const LaunchResult result = RunTool(ModuleArgs());
        ASSERT_EQ(result.ExitCode, 0) << result.Output;

        ASSERT_TRUE(fs::exists(RegistrationPath())) << result.Output;
        ASSERT_TRUE(fs::exists(CsComponentsPath())) << result.Output;
        ASSERT_TRUE(fs::exists(CsInternalCallsPath())) << result.Output;

        const std::string cpp = ReadText(RegistrationPath());
        // The engine's precompiled header comes before any other include, as in every
        // engine translation unit: on Windows the engine's headers parse only in the
        // order it establishes.
        const auto firstInclude = cpp.find("#include ");
        ASSERT_NE(firstInclude, std::string::npos) << cpp;
        EXPECT_EQ(cpp.compare(firstInclude, std::string_view("#include \"OloEnginePCH.h\"").size(), "#include \"OloEnginePCH.h\""), 0)
            << cpp;
        // The header is included by its path under the module scan root, which is
        // the module target's include root.
        EXPECT_NE(cpp.find("#include \"Probe/KestrelProbeComponent.h\""), std::string::npos) << cpp;
        EXPECT_NE(cpp.find("void RegisterGeneratedGameComponents(GameModuleRegistry& registry)"), std::string::npos) << cpp;
        EXPECT_NE(cpp.find("MakeGameComponentInfo<::Kestrel::KestrelProbeComponent>(\"KestrelProbeComponent\", \"Kestrel Probe\")"),
                  std::string::npos)
            << cpp;
        EXPECT_NE(cpp.find("info.ManagedNamespace = \"Kestrel\";"), std::string::npos) << cpp;
        EXPECT_NE(cpp.find("void SerializeYaml_KestrelProbeComponent(YAML::Emitter& out, Entity entity)"), std::string::npos) << cpp;
        EXPECT_NE(cpp.find("void DeserializeYaml_KestrelProbeComponent(const YAML::Node& entity, Entity& deserializedEntity)"),
                  std::string::npos)
            << cpp;
        EXPECT_NE(cpp.find("info.SerializeYaml = &SerializeYaml_KestrelProbeComponent;"), std::string::npos) << cpp;
        EXPECT_NE(cpp.find("info.DeserializeYaml = &DeserializeYaml_KestrelProbeComponent;"), std::string::npos) << cpp;
        // AddComponent<T> / RemoveComponent<T> link only against these two.
        EXPECT_NE(cpp.find("void Scene::OnComponentAdded<::Kestrel::KestrelProbeComponent>("), std::string::npos) << cpp;
        EXPECT_NE(cpp.find("void Scene::OnComponentRemoved<::Kestrel::KestrelProbeComponent>("), std::string::npos) << cpp;

        // Only the authored field is serialized, and its Clamp reaches the loader.
        EXPECT_NE(cpp.find("out << YAML::Key << \"Rate\""), std::string::npos) << cpp;
        EXPECT_NE(cpp.find("std::clamp(v, static_cast<f32>(0.0f), static_cast<f32>(1000.0f))"), std::string::npos) << cpp;
        EXPECT_EQ(cpp.find("YAML::Key << \"Accumulated\""), std::string::npos) << "an OLO_SERIALIZE(Skip) field was serialized";
        EXPECT_EQ(cpp.find("YAML::Key << \"Ticks\""), std::string::npos) << "an OLO_SERIALIZE(Skip) field was serialized";

        // The inspector table lists all three: the authored one editable with its
        // bounds, the two runtime ones read-only.
        EXPECT_EQ(CountOccurrences(cpp, "info.Fields.push_back("), 3u) << cpp;
        EXPECT_EQ(CountOccurrences(cpp, "field.ReadOnly = false;"), 1u) << cpp;
        EXPECT_EQ(CountOccurrences(cpp, "field.ReadOnly = true;"), 2u) << cpp;
        EXPECT_NE(cpp.find("field.Min = static_cast<f64>(0.0f);"), std::string::npos) << cpp;
        EXPECT_NE(cpp.find("field.Max = static_cast<f64>(1000.0f);"), std::string::npos) << cpp;

        // One script binding per OLO_PROPERTY, under the name Mono resolves the C#
        // declaration by.
        EXPECT_EQ(CountOccurrences(cpp, "registry.AddScriptBinding("), 3u) << cpp;
        for (const char* property : { "Rate", "Accumulated", "Ticks" })
        {
            const std::string managedName = std::string("\"Kestrel.InternalCalls::KestrelProbeComponent_Get") + property + "\"";
            EXPECT_EQ(CountOccurrences(cpp, managedName), 1u) << managedName << "\n"
                                                              << cpp;
        }

        const std::string components = ReadText(CsComponentsPath());
        EXPECT_NE(components.find("namespace Kestrel"), std::string::npos) << components;
        EXPECT_NE(components.find("public partial class KestrelProbeComponent : OloEngine.Component"), std::string::npos)
            << components;
        EXPECT_NE(components.find("public float Rate => InternalCalls.KestrelProbeComponent_GetRate(Entity.ID);"),
                  std::string::npos)
            << components;
        EXPECT_NE(components.find("public float Accumulated => InternalCalls.KestrelProbeComponent_GetAccumulated(Entity.ID);"),
                  std::string::npos)
            << components;
        EXPECT_NE(components.find("public uint Ticks => InternalCalls.KestrelProbeComponent_GetTicks(Entity.ID);"),
                  std::string::npos)
            << components;

        const std::string internalCalls = ReadText(CsInternalCallsPath());
        EXPECT_NE(internalCalls.find("internal static partial class InternalCalls"), std::string::npos) << internalCalls;
        EXPECT_NE(internalCalls.find("internal static extern float KestrelProbeComponent_GetRate(ulong entityID);"),
                  std::string::npos)
            << internalCalls;
        EXPECT_EQ(CountOccurrences(internalCalls, "[MethodImpl(MethodImplOptions.InternalCall)]"), 3u) << internalCalls;
    }

    // Issue #1731's amendment: C# reads a game module's state and submits commands; it
    // never writes a component. Counted in all three files, with a getter count beside
    // each so that an empty or renamed output cannot pass as "no setter".
    TEST_F(OloHeaderToolModuleMode, GeneratesNoSetterAnywhere)
    {
        WriteText(m_ModuleRoot / "Probe" / "KestrelProbeComponent.h", kProbeHeader);
        // A vector property takes the out-parameter getter shape, the one engine mode
        // pairs with a `set => ...(ref value)` accessor; and a custom Set expression
        // must be dropped, not emitted.
        WriteText(m_ModuleRoot / "World" / "KestrelWindComponent.h", R"HDR(#pragma once

namespace Kestrel
{
    struct KestrelWindComponent
    {
        OLO_PROPERTY()
        glm::vec3 Direction{ 0.0f };

        OLO_PROPERTY(Name = "Gust", Type = "float", Get = "comp.ReadGust()", Set = "comp.ApplyGust({v})")
        f32 m_Gust = 0.0f;
    };
} // namespace Kestrel
)HDR");

        const LaunchResult result = RunTool(ModuleArgs());
        ASSERT_EQ(result.ExitCode, 0) << result.Output;

        const std::string components = ReadText(CsComponentsPath());
        EXPECT_EQ(CountSetAccessors(components), 0u) << components;
        EXPECT_EQ(CountOccurrences(components, "_Set"), 0u) << components;
        EXPECT_EQ(CountOccurrences(components, "_Get"), 5u) << components;
        EXPECT_NE(components.find("InternalCalls.KestrelWindComponent_GetDirection(Entity.ID, out OloEngine.Vector3 value);"),
                  std::string::npos)
            << components;

        const std::string internalCalls = ReadText(CsInternalCallsPath());
        EXPECT_EQ(CountSetAccessors(internalCalls), 0u) << internalCalls;
        EXPECT_EQ(CountOccurrences(internalCalls, "_Set"), 0u) << internalCalls;
        EXPECT_EQ(CountOccurrences(internalCalls, "_Get"), 5u) << internalCalls;
        EXPECT_EQ(CountOccurrences(internalCalls, " ref "), 0u) << internalCalls;

        const std::string cpp = ReadText(RegistrationPath());
        EXPECT_EQ(CountOccurrences(cpp, "_Set"), 0u) << cpp;
        EXPECT_EQ(CountOccurrences(cpp, "ApplyGust"), 0u) << "the custom Set expression was emitted\n"
                                                          << cpp;
        EXPECT_EQ(CountOccurrences(cpp, "return comp.ReadGust();"), 1u) << cpp;
        EXPECT_EQ(CountOccurrences(cpp, "registry.AddScriptBinding("), 5u) << cpp;
    }

    // Module mode has no hand-written serializer to fall back to, so a member the
    // generated one cannot round-trip is an error that names it, and a refusal
    // writes nothing: not even the files for the component that was fine.
    TEST_F(OloHeaderToolModuleMode, RefusesANonTrivialComponentAndWritesNothing)
    {
        WriteText(m_ModuleRoot / "Probe" / "KestrelProbeComponent.h", kProbeHeader);
        WriteText(m_ModuleRoot / "Probe" / "KestrelBadComponent.h", R"HDR(#pragma once

namespace Kestrel
{
    struct KestrelBadComponent
    {
        f32 Fine = 0.0f;
        std::array<f32, 4> Weights{};
    };
} // namespace Kestrel
)HDR");

        const LaunchResult result = RunTool(ModuleArgs());
        EXPECT_NE(result.ExitCode, 0) << result.Output;
        EXPECT_NE(result.Output.find("ERROR:"), std::string::npos) << result.Output;
        EXPECT_NE(result.Output.find("KestrelBadComponent"), std::string::npos) << result.Output;
        EXPECT_NE(result.Output.find("Weights"), std::string::npos) << "the offending member is not named\n"
                                                                    << result.Output;
        EXPECT_NE(result.Output.find("OLO_SERIALIZE(Skip)"), std::string::npos) << "the fix is not named\n"
                                                                                << result.Output;
        ExpectNoOutputWritten();

        // The same member marked as runtime state is accepted: the refusal above is
        // about that member, not about the component or the fixture.
        WriteText(m_ModuleRoot / "Probe" / "KestrelBadComponent.h", R"HDR(#pragma once

namespace Kestrel
{
    struct KestrelBadComponent
    {
        f32 Fine = 0.0f;
        OLO_SERIALIZE(Skip)
        std::array<f32, 4> Weights{};
    };
} // namespace Kestrel
)HDR");
        const LaunchResult fixed = RunTool(ModuleArgs());
        EXPECT_EQ(fixed.ExitCode, 0) << fixed.Output;
        EXPECT_TRUE(fs::exists(RegistrationPath())) << fixed.Output;
    }

    // Two types with one name would share a scene-YAML key and a save-game hash.
    TEST_F(OloHeaderToolModuleMode, RefusesANameCollisionWithAnEngineComponent)
    {
        WriteText(m_EngineRoot / "Scene" / "Transform.h", R"HDR(#pragma once

namespace OloEngine
{
    struct TransformComponent
    {
        glm::vec3 Translation{ 0.0f };
    };
} // namespace OloEngine
)HDR");
        WriteText(m_ModuleRoot / "World" / "Transform.h", R"HDR(#pragma once

namespace Kestrel
{
    struct TransformComponent
    {
        f32 Heading = 0.0f;
    };
} // namespace Kestrel
)HDR");

        const LaunchResult result = RunTool(ModuleArgs());
        EXPECT_NE(result.ExitCode, 0) << result.Output;
        EXPECT_NE(result.Output.find("ERROR:"), std::string::npos) << result.Output;
        EXPECT_NE(result.Output.find("TransformComponent"), std::string::npos) << result.Output;
        EXPECT_NE(result.Output.find("engine component"), std::string::npos) << result.Output;
        ExpectNoOutputWritten();
    }

    // The generated file spells every type as ::<namespace>::<Name>, so a component
    // declared anywhere else is refused here rather than failing to compile there.
    TEST_F(OloHeaderToolModuleMode, RefusesAComponentOutsideTheModuleNamespace)
    {
        WriteText(m_ModuleRoot / "World" / "Stray.h", R"HDR(#pragma once

namespace Kestrel::Sim
{
    struct KestrelStrayComponent
    {
        f32 Value = 0.0f;
    };
} // namespace Kestrel::Sim
)HDR");

        const LaunchResult result = RunTool(ModuleArgs());
        EXPECT_NE(result.ExitCode, 0) << result.Output;
        EXPECT_NE(result.Output.find("KestrelStrayComponent"), std::string::npos) << result.Output;
        EXPECT_NE(result.Output.find("Kestrel::Sim"), std::string::npos) << result.Output;
        ExpectNoOutputWritten();
    }

    // The field scan reads a struct's own body, in both modes. Engine mode can leave
    // an inherited member to a hand-written block; module mode would drop it from
    // the scene file without a word, so it refuses the base class instead.
    TEST_F(OloHeaderToolModuleMode, RefusesAComponentWithABaseClass)
    {
        WriteText(m_ModuleRoot / "World" / "Derived.h", R"HDR(#pragma once

namespace Kestrel
{
    struct LiftCommon
    {
        f32 Speed = 0.0f;
    };

    struct KestrelLiftComponent
        : LiftCommon
    {
        f32 Length = 0.0f;
    };
} // namespace Kestrel
)HDR");

        const LaunchResult result = RunTool(ModuleArgs());
        EXPECT_NE(result.ExitCode, 0) << result.Output;
        EXPECT_NE(result.Output.find("KestrelLiftComponent"), std::string::npos) << result.Output;
        EXPECT_NE(result.Output.find("base class"), std::string::npos) << result.Output;
        ExpectNoOutputWritten();
    }

    // A component with nothing to serialize and nothing the classifier rejected.
    // Engine mode leaves such a component to hand-written code; module mode has
    // none, so it must accept it and round-trip its presence as an empty map.
    //
    // The marker carries one runtime member because a struct with NO member cannot
    // be an ECS component in this engine: EnTT stores no instance for an empty
    // type, so Entity::AddComponent<T> / GetComponent<T> (which return a T&) do not
    // compile for one. The tool says so by name instead of emitting a registration
    // that fails three headers deep; that refusal is the first half of this test.
    TEST_F(OloHeaderToolModuleMode, AcceptsAPresenceOnlyComponentAndRefusesAnEmptyStruct)
    {
        const fs::path header = m_ModuleRoot / "World" / "KestrelMarkerComponent.h";
        WriteText(header, R"HDR(#pragma once

namespace Kestrel
{
    struct KestrelMarkerComponent {};
} // namespace Kestrel
)HDR");

        const LaunchResult empty = RunTool(ModuleArgs());
        EXPECT_NE(empty.ExitCode, 0) << empty.Output;
        EXPECT_NE(empty.Output.find("KestrelMarkerComponent"), std::string::npos) << empty.Output;
        EXPECT_NE(empty.Output.find("declares no data member"), std::string::npos) << empty.Output;
        ExpectNoOutputWritten();

        WriteText(header, R"HDR(#pragma once

namespace Kestrel
{
    struct KestrelMarkerComponent
    {
        OLO_SERIALIZE(Skip)
        u8 Tag = 0;
    };
} // namespace Kestrel
)HDR");

        const LaunchResult result = RunTool(ModuleArgs());
        ASSERT_EQ(result.ExitCode, 0) << result.Output;

        const std::string cpp = ReadText(RegistrationPath());
        EXPECT_NE(cpp.find("MakeGameComponentInfo<::Kestrel::KestrelMarkerComponent>(\"KestrelMarkerComponent\", \"Kestrel Marker\")"),
                  std::string::npos)
            << cpp;
        EXPECT_NE(cpp.find("out << YAML::Key << \"KestrelMarkerComponent\";"), std::string::npos) << cpp;
        EXPECT_EQ(CountOccurrences(cpp, "out << YAML::BeginMap;"), 1u) << cpp;
        EXPECT_EQ(CountOccurrences(cpp, "out << YAML::EndMap;"), 1u) << cpp;
        EXPECT_NE(cpp.find("deserializedEntity.AddComponent<::Kestrel::KestrelMarkerComponent>();"), std::string::npos) << cpp;
        EXPECT_EQ(CountOccurrences(cpp, "info.Fields.push_back("), 0u) << cpp;

        // It still gets a managed class, so Entity.HasComponent<T>() works for it.
        const std::string components = ReadText(CsComponentsPath());
        EXPECT_NE(components.find("public partial class KestrelMarkerComponent : OloEngine.Component"), std::string::npos)
            << components;
    }

    // The engine tree is read so that a module component can use an engine type as a
    // member. The control is the same component naming an enum NO tree defines: if
    // the first run passed for any reason other than the engine header, so would the
    // second.
    TEST_F(OloHeaderToolModuleMode, ReadsTheEngineTreeForTypeContext)
    {
        const fs::path header = m_ModuleRoot / "World" / "KestrelBlendComponent.h";
        WriteText(header, R"HDR(#pragma once

namespace Kestrel
{
    struct KestrelBlendComponent
    {
        OloEngine::FixtureBlend Blend = OloEngine::FixtureBlend::Opaque;
    };
} // namespace Kestrel
)HDR");

        const LaunchResult result = RunTool(ModuleArgs());
        ASSERT_EQ(result.ExitCode, 0) << result.Output;
        const std::string cpp = ReadText(RegistrationPath());
        EXPECT_NE(cpp.find("out << YAML::Key << \"Blend\" << YAML::Value << static_cast<int>(comp.Blend);"), std::string::npos)
            << cpp;
        // Nothing is generated FOR the engine's own component.
        EXPECT_EQ(CountOccurrences(cpp, "FixtureEngineComponent"), 0u) << cpp;
        EXPECT_EQ(CountOccurrences(ReadText(CsComponentsPath()), "FixtureEngineComponent"), 0u);

        fs::remove(RegistrationPath());
        WriteText(header, R"HDR(#pragma once

namespace Kestrel
{
    struct KestrelBlendComponent
    {
        OloEngine::UndefinedBlend Blend{};
    };
} // namespace Kestrel
)HDR");
        const LaunchResult control = RunTool(ModuleArgs());
        EXPECT_NE(control.ExitCode, 0) << control.Output;
        EXPECT_NE(control.Output.find("KestrelBlendComponent"), std::string::npos) << control.Output;
        EXPECT_FALSE(fs::exists(RegistrationPath())) << control.Output;
    }

    // Everything module mode writes is under --cpp-out / --cs-out, or is the depfile
    // or the stamp it was told to write. Both scan roots are compared byte for byte.
    TEST_F(OloHeaderToolModuleMode, WritesNothingOutsideItsOutputRoots)
    {
        WriteText(m_ModuleRoot / "Probe" / "KestrelProbeComponent.h", kProbeHeader);
        const auto engineBefore = Snapshot(m_EngineRoot);
        const auto moduleBefore = Snapshot(m_ModuleRoot);
        ASSERT_EQ(engineBefore.size(), 1u);
        ASSERT_EQ(moduleBefore.size(), 1u);

        std::vector<std::string> args = ModuleArgs();
        const fs::path depfile = m_Root / "graph" / "module.d";
        const fs::path stamp = m_Root / "graph" / "module.stamp";
        args.emplace_back("--depfile");
        args.push_back(depfile.string());
        args.emplace_back("--stamp");
        args.push_back(stamp.string());

        const LaunchResult result = RunTool(args);
        ASSERT_EQ(result.ExitCode, 0) << result.Output;

        EXPECT_EQ(Snapshot(m_EngineRoot), engineBefore) << "module mode changed the engine scan root";
        EXPECT_EQ(Snapshot(m_ModuleRoot), moduleBefore) << "module mode wrote into the module scan root";

        const std::set<std::string> expected = {
            "engine/Scene/Components.h",
            "module/Probe/KestrelProbeComponent.h",
            "generated/cpp/GameModuleComponents.Generated.cpp",
            "generated/cs/Components.Generated.cs",
            "generated/cs/InternalCalls.Generated.cs",
            "graph/module.d",
            "graph/module.stamp",
        };
        EXPECT_EQ(FileNames(Snapshot(m_Root)), expected);

        // An engine enum edit can change module output, so the depfile names the
        // headers of BOTH roots.
        const std::string deps = ReadText(depfile);
        EXPECT_NE(deps.find("engine/Scene/Components.h"), std::string::npos) << deps;
        EXPECT_NE(deps.find("module/Probe/KestrelProbeComponent.h"), std::string::npos) << deps;
    }

    // The other direction: engine mode (positional arguments) is given the engine
    // root only, and no file it generates may name a game type. The engine
    // component's presence in the same files shows the scan itself ran.
    TEST_F(OloHeaderToolModuleMode, EngineModeNeverReadsTheModuleRoot)
    {
        WriteText(m_ModuleRoot / "Probe" / "KestrelProbeComponent.h", kProbeHeader);
        const auto moduleBefore = Snapshot(m_ModuleRoot);

        const fs::path out = m_Root / "engine-generated";
        const LaunchResult result = RunTool({ m_EngineRoot.string(),
                                              (out / "cpp").string(),
                                              (out / "cs").string(),
                                              (out / "scene").string(),
                                              (out / "savegame").string(),
                                              (out / "mcp").string(),
                                              (out / "vs").string() });
        ASSERT_EQ(result.ExitCode, 0) << result.Output;

        const auto generated = Snapshot(out);
        ASSERT_GE(generated.size(), 15u) << "engine mode wrote fewer files than OHT_GENERATED_FILES lists\n"
                                         << result.Output;
        std::size_t filesNamingTheEngineComponent = 0;
        for (const auto& [name, content] : generated)
        {
            EXPECT_EQ(CountOccurrences(content, "KestrelProbeComponent"), 0u) << name << " names a game module type";
            if (content.find("FixtureEngineComponent") != std::string::npos)
                ++filesNamingTheEngineComponent;
        }
        EXPECT_GT(filesNamingTheEngineComponent, 0u) << "the engine scan found nothing, so the check above proves nothing";

        // And engine mode writes none of module mode's files, anywhere.
        EXPECT_EQ(generated.count("cpp/GameModuleComponents.Generated.cpp"), 0u);
        EXPECT_EQ(Snapshot(m_ModuleRoot), moduleBefore) << "engine mode wrote into the module scan root";
        ExpectNoOutputWritten();
    }

    // All six module options are required, and module mode takes options only.
    TEST_F(OloHeaderToolModuleMode, RejectsAnIncompleteOrMixedCommandLine)
    {
        WriteText(m_ModuleRoot / "Probe" / "KestrelProbeComponent.h", kProbeHeader);

        std::vector<std::string> missing = ModuleArgs();
        missing.resize(missing.size() - 2); // drop "--cs-out <dir>"
        const LaunchResult missingResult = RunTool(missing);
        EXPECT_NE(missingResult.ExitCode, 0) << missingResult.Output;
        EXPECT_NE(missingResult.Output.find("--cs-out"), std::string::npos) << missingResult.Output;
        EXPECT_NE(missingResult.Output.find("Usage:"), std::string::npos) << missingResult.Output;

        std::vector<std::string> unknown = ModuleArgs();
        unknown.emplace_back("--scene-out");
        unknown.push_back((m_Root / "scene").string());
        const LaunchResult unknownResult = RunTool(unknown);
        EXPECT_NE(unknownResult.ExitCode, 0) << unknownResult.Output;
        EXPECT_NE(unknownResult.Output.find("Unknown option '--scene-out'"), std::string::npos) << unknownResult.Output;
        EXPECT_NE(unknownResult.Output.find("Usage:"), std::string::npos) << unknownResult.Output;

        std::vector<std::string> positional = ModuleArgs();
        positional.push_back(m_EngineRoot.string());
        const LaunchResult positionalResult = RunTool(positional);
        EXPECT_NE(positionalResult.ExitCode, 0) << positionalResult.Output;
        EXPECT_NE(positionalResult.Output.find("Usage:"), std::string::npos) << positionalResult.Output;

        ExpectNoOutputWritten();
    }

    // The field scan steps over some data members without classifying them and
    // without marking the component non-trivial (ComponentSerInfo::unscanned). In
    // engine mode such a component is still generated, minus that member. Module
    // mode must not do the same: the member would vanish from every saved scene.
    TEST_F(OloHeaderToolModuleMode, RefusesAMemberTheFieldScanStepsOver)
    {
        WriteText(m_ModuleRoot / "World" / "KestrelGateComponent.h", R"HDR(#pragma once

namespace Kestrel
{
    struct KestrelGateComponent
    {
        f32 Width = 1.0f;
        std::function<void()> OnArrive;
    };
} // namespace Kestrel
)HDR");

        const LaunchResult result = RunTool(ModuleArgs());
        EXPECT_NE(result.ExitCode, 0) << result.Output;
        EXPECT_NE(result.Output.find("KestrelGateComponent"), std::string::npos) << result.Output;
        EXPECT_NE(result.Output.find("OnArrive"), std::string::npos) << result.Output;
        ExpectNoOutputWritten();
    }

    // Shapes the line-based scan used to misread, each refused with the component's
    // name before anything is written (CodeRabbit review of #1948).
    TEST_F(OloHeaderToolModuleMode, RefusesComponentsTheScanCannotPlace)
    {
        const auto expectRefusal = [this](std::string_view header, std::string_view needle)
        {
            fs::remove_all(m_ModuleRoot);
            WriteText(m_ModuleRoot / "World" / "Shapes.h", header);
            const LaunchResult result = RunTool(ModuleArgs());
            EXPECT_NE(result.ExitCode, 0) << header << "\n"
                                          << result.Output;
            EXPECT_NE(result.Output.find(needle), std::string::npos) << result.Output;
            ExpectNoOutputWritten();
        };

        // A definition on its namespace's line would be classified but never registered.
        expectRefusal("#pragma once\nnamespace Kestrel { struct KestrelLiftComponent { f32 Capacity = 1.0f; }; }\n",
                      "KestrelLiftComponent");
        // A component in a branch the build may exclude would register a type the
        // compiler never declares.
        expectRefusal("#pragma once\nnamespace Kestrel\n{\n#if 0\n    struct KestrelRetiredComponent\n    {\n"
                      "        f32 Value = 0.0f;\n    };\n#endif\n}\n",
                      "KestrelRetiredComponent");
        // Two members saved under one key.
        expectRefusal("#pragma once\nnamespace Kestrel\n{\n    struct KestrelRateComponent\n    {\n"
                      "        f32 Rate = 0.0f;\n        f32 m_Rate = 0.0f;\n    };\n}\n",
                      "'Rate'");
        // A C# keyword cannot name the generated property.
        expectRefusal("#pragma once\nnamespace Kestrel\n{\n    struct KestrelEventComponent\n    {\n"
                      "        OLO_PROPERTY(Name = \"event\")\n        f32 Value = 0.0f;\n    };\n}\n",
                      "C# keyword");
        // A property that would hide the base Component's Entity.
        expectRefusal("#pragma once\nnamespace Kestrel\n{\n    struct KestrelHidingComponent\n    {\n"
                      "        OLO_PROPERTY(Name = \"Entity\")\n        f32 Value = 0.0f;\n    };\n}\n",
                      "Entity");
        expectRefusal("#pragma once\nnamespace Kestrel\n{\n    struct KestrelCallsComponent\n    {\n"
                      "        OLO_PROPERTY(Name = \"InternalCalls\")\n        f32 Value = 0.0f;\n    };\n}\n",
                      "InternalCalls");
        // Two components whose accessor names concatenate alike.
        expectRefusal("#pragma once\nnamespace Kestrel\n{\n    struct LiftComponent\n    {\n"
                      "        OLO_PROPERTY(Name = \"DoorComponent_GetRate\")\n        f32 Speed = 0.0f;\n    };\n"
                      "    struct LiftComponent_GetDoorComponent\n    {\n        OLO_PROPERTY()\n        f32 Rate = 0.0f;\n"
                      "    };\n}\n",
                      "LiftComponent_GetDoorComponent_GetRate");

        // An include guard is not a conditional the build might drop.
        fs::remove_all(m_ModuleRoot);
        WriteText(m_ModuleRoot / "World" / "Guarded.h",
                  "#ifndef KESTREL_GUARDED_H\n#define KESTREL_GUARDED_H\nnamespace Kestrel\n{\n"
                  "    struct KestrelGuardedComponent\n    {\n        f32 Value = 0.0f;\n    };\n}\n#endif\n");
        const LaunchResult guarded = RunTool(ModuleArgs());
        EXPECT_EQ(guarded.ExitCode, 0) << guarded.Output;
        EXPECT_NE(ReadText(RegistrationPath()).find("KestrelGuardedComponent"), std::string::npos);
    }

    // A module's C# surface is read-only: even a custom Get= expression receives the
    // component const, so `Get = "++comp.Rate"` does not compile instead of writing
    // state on every property read.
    TEST_F(OloHeaderToolModuleMode, GettersSeeTheComponentConst)
    {
        WriteText(m_ModuleRoot / "Probe" / "KestrelProbeComponent.h", kProbeHeader);
        const LaunchResult result = RunTool(ModuleArgs());
        ASSERT_EQ(result.ExitCode, 0) << result.Output;
        const std::string cpp = ReadText(RegistrationPath());
        EXPECT_NE(cpp.find("auto const& comp = entity.GetComponent<::Kestrel::KestrelProbeComponent>();"), std::string::npos) << cpp;
        EXPECT_EQ(cpp.find("    auto& comp = entity.GetComponent<"), std::string::npos) << "a getter binds the component mutably";
    }

    // The module's output never lands in the engine's tree: a module
    // InternalCalls.Generated.cs over ScriptCore's would replace the engine's.
    TEST_F(OloHeaderToolModuleMode, RefusesAnOutputRootInsideTheEngine)
    {
        WriteText(m_ModuleRoot / "Probe" / "KestrelProbeComponent.h", kProbeHeader);
        std::vector<std::string> args = ModuleArgs();
        const auto csOut = std::ranges::find(args, "--cs-out");
        ASSERT_NE(csOut, args.end());
        *(csOut + 1) = (m_EngineRoot / "Generated").string();
        const LaunchResult result = RunTool(args);
        EXPECT_NE(result.ExitCode, 0) << result.Output;
        EXPECT_NE(result.Output.find("--cs-out"), std::string::npos) << result.Output;
        EXPECT_FALSE(fs::exists(m_EngineRoot / "Generated")) << "the tool wrote into the engine tree";

        // The same for the stamp (and the depfile beside it).
        std::vector<std::string> stampArgs = ModuleArgs();
        stampArgs.insert(stampArgs.end(), { "--depfile", (m_Root / "module.d").string(), "--stamp",
                                            (m_EngineRoot / "Scene" / "Components.h").string() });
        const std::string engineHeader = ReadText(m_EngineRoot / "Scene" / "Components.h");
        const LaunchResult stamp = RunTool(stampArgs);
        EXPECT_NE(stamp.ExitCode, 0) << stamp.Output;
        EXPECT_NE(stamp.Output.find("--stamp"), std::string::npos) << stamp.Output;
        EXPECT_EQ(ReadText(m_EngineRoot / "Scene" / "Components.h"), engineHeader) << "the stamp overwrote an engine file";

        // A C# keyword cannot be the module's namespace.
        std::vector<std::string> keywordArgs = ModuleArgs();
        *(std::ranges::find(keywordArgs, "--namespace") + 1) = "event";
        const LaunchResult keyword = RunTool(keywordArgs);
        EXPECT_NE(keyword.ExitCode, 0) << keyword.Output;
        EXPECT_NE(keyword.Output.find("C# keyword"), std::string::npos) << keyword.Output;
    }

    // The classifier results module mode's refusals are built from, in process.
    // Engine mode reads none of them: what it reads (`trivial`, `fields`) is pinned
    // by OloHeaderToolClassifierTest, and all three of the first cases look the
    // same there (`trivial == false`). Module mode has to tell them apart, because
    // it refuses the first, accepts the second and refuses the third for a
    // different reason.
    TEST(OloHeaderToolModuleModeClassification, TellsRejectedRuntimeOnlyAndEmptyApart)
    {
        const std::string_view source = R"HDR(
            struct RejectedComponent { f32 Fine = 0.0f; std::array<f32, 4> Weights{}; };
            struct RuntimeOnlyComponent { OLO_SERIALIZE(Skip) f32 Cached = 0.0f; OLO_SERIALIZE(Skip) u32 Ticks = 0; };
            struct EmptyComponent {};
        )HDR";
        const std::array sources{ source };
        const auto result = OloHeaderTool::ClassifyComponents(sources);

        const auto& rejected = result.at("RejectedComponent");
        EXPECT_FALSE(rejected.trivial);
        ASSERT_EQ(rejected.rejected.size(), 1u);
        EXPECT_EQ(rejected.rejected.front().declaration, "std::array<f32, 4> Weights");
        EXPECT_FALSE(rejected.rejected.front().reason.empty());
        EXPECT_EQ(rejected.skippedMembers, 0u);

        const auto& runtimeOnly = result.at("RuntimeOnlyComponent");
        EXPECT_FALSE(runtimeOnly.trivial);
        EXPECT_TRUE(runtimeOnly.fields.empty());
        EXPECT_TRUE(runtimeOnly.rejected.empty());
        EXPECT_EQ(runtimeOnly.skippedMembers, 2u);

        const auto& empty = result.at("EmptyComponent");
        EXPECT_FALSE(empty.trivial);
        EXPECT_TRUE(empty.fields.empty());
        EXPECT_TRUE(empty.rejected.empty());
        EXPECT_EQ(empty.skippedMembers, 0u);
    }

    // A member the field scan steps over makes the component non-trivial in both
    // modes, as an unknown type does: generating it would silently leave the member
    // out of the scene. A method is not a member and is not listed; an
    // OLO_SERIALIZE(Skip) member is skipped on purpose and keeps it trivial.
    TEST(OloHeaderToolModuleModeClassification, ASteppedOverMemberMakesTheComponentNonTrivial)
    {
        const std::string_view source = R"HDR(
            struct OverlookedComponent
            {
                f32 Fine = 0.0f;
                mutable f32 Cache = 0.0f;
                std::function<void()> Callback;
                void Reset() { Fine = 0.0f; }
                std::function<void()> MakeCallback() const;
            };
            struct AnnotatedComponent
            {
                f32 Fine = 0.0f;
                OLO_SERIALIZE(Skip)
                mutable f32 Cache = 0.0f;
                OLO_SERIALIZE(Skip)
                std::function<void()> Callback;
            };
        )HDR";
        const std::array sources{ source };
        const auto result = OloHeaderTool::ClassifyComponents(sources);

        const auto& overlooked = result.at("OverlookedComponent");
        EXPECT_FALSE(overlooked.trivial);
        EXPECT_TRUE(overlooked.rejected.empty());
        ASSERT_EQ(overlooked.fields.size(), 1u);
        EXPECT_EQ(overlooked.fields.front().member, "Fine");
        ASSERT_EQ(overlooked.unscanned.size(), 2u);
        EXPECT_EQ(overlooked.unscanned[0].declaration, "mutable f32 Cache");
        EXPECT_EQ(overlooked.unscanned[1].declaration, "std::function<void()> Callback");

        const auto& annotated = result.at("AnnotatedComponent");
        EXPECT_TRUE(annotated.trivial);
        EXPECT_TRUE(annotated.unscanned.empty());
        EXPECT_EQ(annotated.skippedMembers, 2u);
        ASSERT_EQ(annotated.fields.size(), 1u);
    }

    // Declarations the field scan used to misclassify (CodeRabbit review of #1948):
    // a pointer to a member function and an elaborated type name are data members,
    // a parameter of qualified pointer type is not; a sequence refused for its
    // element names the element's offending member; a qualified type whose leaf
    // names two different structs is refused rather than resolved to either.
    TEST(OloHeaderToolModuleModeClassification, ReadsMemberPointersElaboratedTypesAndAmbiguousNames)
    {
        const std::string_view source = R"HDR(
            namespace Game { struct Settings { f32 Speed = 0.0f; }; }
            namespace OloEngine { struct Settings { f32 Speed = 0.0f; f32 Height = 0.0f; }; }
            struct Target { int Run(); };
            struct Payload { f32 Value = 0.0f; };
            struct Slot { f32 Value = 0.0f; mutable int Cache = 0; };
            struct DeclarationsComponent
            {
                f32 Fine = 0.0f;
                int (Target::*Callback)() = nullptr;
                struct Payload Data;
                struct Payload Braced{};
                alignas(16) f32 Aligned = 0.0f;
                [[maybe_unused]] alignas(16) f32 Attributed = 0.0f;
                int (Outer<int>::*Templated)() = nullptr;
                decltype(0.0f) Typed{};
                struct Payload Samples[2];
                void Set(OloEngine::Payload* p);
                decltype(auto) Compute() const;
                int (Outer<void(int)>::*Nested)() = nullptr;
                volatile decltype(0.0f) Qualified{};
                decltype(1 == 1) Ready() const;
                void Bind(int Target::*field);
                int (Target::*const ConstCallback)() = nullptr;
                int (Target::*Table[2])() = {};
                [[deprecated("old")]] decltype(0.0f) Attributed2{};
                decltype(0.0f) (*TypedCallback)() = nullptr;
            };
            struct SlotsComponent
            {
                std::vector<Slot> Slots;
            };
            struct QualifiedComponent
            {
                OloEngine::Settings Data;
            };
        )HDR";
        const std::array sources{ source };
        const auto result = OloHeaderTool::ClassifyComponents(sources);

        const auto& declarations = result.at("DeclarationsComponent");
        EXPECT_FALSE(declarations.trivial);
        ASSERT_EQ(declarations.unscanned.size(), 14u);
        EXPECT_EQ(declarations.unscanned[0].declaration, "int (Target::*Callback)()");
        EXPECT_EQ(declarations.unscanned[1].declaration, "struct Payload Data");
        EXPECT_EQ(declarations.unscanned[2].declaration, "struct Payload Braced");
        EXPECT_EQ(declarations.unscanned[3].declaration, "alignas(16) f32 Aligned");
        EXPECT_EQ(declarations.unscanned[4].declaration, "[[maybe_unused]] alignas(16) f32 Attributed");
        EXPECT_EQ(declarations.unscanned[5].declaration, "int (Outer<int>::*Templated)()");
        EXPECT_EQ(declarations.unscanned[6].declaration, "decltype(0.0f) Typed");
        EXPECT_EQ(declarations.unscanned[7].declaration, "struct Payload Samples[2]");
        EXPECT_EQ(declarations.unscanned[8].declaration, "int (Outer<void(int)>::*Nested)()");
        EXPECT_EQ(declarations.unscanned[9].declaration, "volatile decltype(0.0f) Qualified");
        EXPECT_EQ(declarations.unscanned[10].declaration, "int (Target::*const ConstCallback)()");
        EXPECT_EQ(declarations.unscanned[11].declaration, "int (Target::*Table[2])()");
        EXPECT_EQ(declarations.unscanned[12].declaration, "[[deprecated(\"old\")]] decltype(0.0f) Attributed2");
        EXPECT_EQ(declarations.unscanned[13].declaration, "decltype(0.0f) (*TypedCallback)()");

        const auto& slots = result.at("SlotsComponent");
        EXPECT_FALSE(slots.trivial);
        ASSERT_FALSE(slots.unscanned.empty());
        EXPECT_NE(slots.unscanned.front().declaration.find("Cache"), std::string::npos) << slots.unscanned.front().declaration;

        const auto& qualified = result.at("QualifiedComponent");
        EXPECT_FALSE(qualified.trivial);
        ASSERT_EQ(qualified.rejected.size(), 1u);
        EXPECT_NE(qualified.rejected.front().reason.find("more than one struct"), std::string::npos);
    }

    // The registry prefers a struct over a class of the same leaf name. Replacing the
    // class record must keep the name marked ambiguous: the class is still a
    // definition a qualified member may mean. Scalar and sequence members both.
    TEST(OloHeaderToolModuleModeClassification, AStructReplacingAClassOfTheSameNameStaysAmbiguous)
    {
        const std::string_view source = R"HDR(
            namespace Game { class Config { public: f32 Speed = 0.0f; f32 Height = 0.0f; }; }
            namespace OloEngine { struct Config { f32 Speed = 0.0f; }; }
            struct ScalarConfigComponent
            {
                Game::Config Data;
            };
            struct SequenceConfigComponent
            {
                std::vector<Game::Config> Items;
            };
            struct UnqualifiedConfigComponent
            {
                Config Data;
            };
            namespace Game { class Same { f32 Speed = 0.0f; }; }
            namespace OloEngine { struct Same { f32 Speed = 0.0f; }; }
            struct SameBodyComponent
            {
                Game::Same Data;
            };
        )HDR";
        const std::array sources{ source };
        const auto result = OloHeaderTool::ClassifyComponents(sources);
        for (const char* name : { "ScalarConfigComponent", "SequenceConfigComponent", "UnqualifiedConfigComponent", "SameBodyComponent" })
        {
            SCOPED_TRACE(name);
            const auto& info = result.at(name);
            EXPECT_FALSE(info.trivial);
            ASSERT_EQ(info.rejected.size(), 1u);
            EXPECT_NE(info.rejected.front().reason.find("more than one struct"), std::string::npos) << info.rejected.front().reason;
        }
    }

    // A game module's components are not declared inside namespace OloEngine, so
    // they spell the engine's handle and array types qualified.
    TEST(OloHeaderToolModuleModeClassification, AcceptsNamespaceQualifiedEngineTypes)
    {
        const std::string_view source = R"HDR(
            struct HandleComponent
            {
                OloEngine::AssetHandle Icon = 0;
                OloEngine::UUID Owner = 0;
                OloEngine::TArray<i32> Counts;
            };
        )HDR";
        const std::array sources{ source };
        const auto result = OloHeaderTool::ClassifyComponents(sources);

        const auto& handles = result.at("HandleComponent");
        EXPECT_TRUE(handles.trivial);
        EXPECT_TRUE(handles.rejected.empty());
        ASSERT_EQ(handles.fields.size(), 3u);
        EXPECT_EQ(handles.fields[0].member, "Icon");
        EXPECT_EQ(handles.fields[0].type, OloHeaderTool::PropType::AssetHandle);
        EXPECT_EQ(handles.fields[1].member, "Owner");
        EXPECT_EQ(handles.fields[1].type, OloHeaderTool::PropType::AssetHandle);
        EXPECT_EQ(handles.fields[2].member, "Counts");
        EXPECT_EQ(handles.fields[2].type, OloHeaderTool::PropType::Int);
        EXPECT_TRUE(handles.fields[2].isVector);
        EXPECT_TRUE(handles.fields[2].isTArray);
    }
} // namespace OloEngine::Tests
