// OLO_TEST_LAYER: integration
#include "OloEnginePCH.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "TestPaths.h"
#include <gtest/gtest.h>
#include <filesystem>

#if OLO_ENABLE_CSHARP_SCRIPTING
#include <mono/metadata/mono-gc.h>
#include <mono/metadata/object.h>
#endif

// =============================================================================
// ScriptInstanceGcTest — a script instance survives a garbage collection.
//
// ScriptInstance keeps its managed object as a raw MonoObject*. SGen moves
// objects and never scans the C++ heap, so without a GC handle the first
// nursery collection after Play left that pointer at dead memory, and the
// next allocations overwrote it: the editor crashed 23-75 s into every KESTREL
// Play session once the HUD allocated a few strings a frame (#1753). The check
// collects the nursery, refills it, and asks the object for its class.
//
// Mono's root domain has process lifetime, so like the other managed checks
// this runs only when its variable is set, in its own process:
// OLO_SCRIPT_GC_SMOKE=1.
// =============================================================================

namespace OloEngine::Tests
{
#if OLO_ENABLE_CSHARP_SCRIPTING
    namespace
    {
        // SGen scans native stacks conservatively: a MonoObject* (or its bare
        // address) in this test's frame would pin the object and hide the bug.
        // The instance is made in its own frame and the address kept masked.
        constexpr uintptr_t kMask = 0x5A5A5A5A5A5A5A5Au;

        OLO_NOINLINE Ref<ScriptInstance> MakeInstance(Scene& scene, uintptr_t& maskedAddress,
                                                      MonoClass*& klass)
        {
            const Ref<ScriptClass> scriptClass = ScriptEngine::GetEntityClass("Sandbox.CameraFollow");
            if (!scriptClass)
                return nullptr;
            Entity owner = scene.CreateEntity("Owner");
            auto instance = Ref<ScriptInstance>::Create(scriptClass, owner);
            maskedAddress = reinterpret_cast<uintptr_t>(instance->GetManagedObject()) ^ kMask;
            klass = ::mono_object_get_class(instance->GetManagedObject());
            return instance;
        }

        OLO_NOINLINE void CollectAndRefillTheNursery()
        {
            ::mono_gc_collect(0);
            for (int i = 0; i < 200000; ++i)
            {
                (void)ScriptEngine::CreateString("refill the nursery over whatever the collection left behind");
            }
            ::mono_gc_collect(0);
        }

        OLO_NOINLINE bool StillTheSameObject(Ref<ScriptInstance> instance, uintptr_t maskedAddress,
                                             MonoClass* klass)
        {
            MonoObject* object = instance->GetManagedObject();
            return reinterpret_cast<uintptr_t>(object) == (maskedAddress ^ kMask) && ::mono_object_get_class(object) == klass;
        }
    } // namespace
#endif

    TEST(ScriptInstanceGc, AnInstanceStaysValidAcrossANurseryCollection)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        if (!Env::Get("OLO_SCRIPT_GC_SMOKE"))
            GTEST_SKIP() << "Set OLO_SCRIPT_GC_SMOKE=1 for the isolated script GC check";

        struct RestoreWorkingDirectory
        {
            std::filesystem::path Original = std::filesystem::current_path();
            ~RestoreWorkingDirectory()
            {
                std::error_code ignored;
                std::filesystem::current_path(Original, ignored);
            }
        } workingDirectory;
        std::filesystem::current_path(OLO_TEST_EDITOR_ROOT);
        const std::filesystem::path sandbox = "SandboxProject/Assets/Scripts/Binaries/Sandbox-Scripting.dll";
        ASSERT_TRUE(std::filesystem::is_regular_file(sandbox)) << "build the OloProjectScripts target first";

        auto scene = Scene::Create();
        ScriptEngine::Init(false);
        struct Shutdown
        {
            ~Shutdown()
            {
                ScriptEngine::OnRuntimeStop();
                ScriptEngine::Shutdown();
            }
        } shutdown;
        ASSERT_TRUE(ScriptEngine::SetProjectAssembly(sandbox));
        ScriptEngine::OnRuntimeStart(scene.Raw());

        // Nothing managed references the object: only the engine's pointer does.
        uintptr_t maskedAddress = 0;
        MonoClass* klass = nullptr;
        auto instance = MakeInstance(*scene, maskedAddress, klass);
        ASSERT_TRUE(instance);
        ASSERT_NE(klass, nullptr);
        CollectAndRefillTheNursery();
        EXPECT_TRUE(StillTheSameObject(instance, maskedAddress, klass))
            << "the instance moved or its memory was reused: it is not rooted";

        // A destroyed entity's instance is dropped (and its handle freed) at once,
        // not kept rooted until Play stops: through the real Scene::DestroyEntity hook.
        scene->SetRunning(true); // the hook runs only for a running scene
        Entity scripted = scene->CreateEntity("Scripted");
        scripted.AddComponent<ScriptComponent>().ClassName = "Sandbox.CameraFollow";
        ScriptEngine::OnCreateEntity(scripted);
        const UUID scriptedId = scripted.GetUUID();
        ASSERT_TRUE(ScriptEngine::GetEntityScriptInstance(scriptedId));
        scene->DestroyEntity(scripted);
        EXPECT_FALSE(ScriptEngine::GetEntityScriptInstance(scriptedId));
        scene->SetRunning(false);
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace OloEngine::Tests
