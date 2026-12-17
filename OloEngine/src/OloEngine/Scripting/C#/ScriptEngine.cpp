#include "OloEnginePCH.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#if OLO_ENABLE_CSHARP_SCRIPTING

#include "OloEngine/Scripting/C#/ScriptGlue.h"
#include "OloEngine/Scripting/ScriptError.h"
#include "OloEngine/Debug/DiagnosticsEventLog.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/Buffer.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/Timer.h"
#include "OloEngine/Networking/RPC/RpcRegistry.h"
#include "OloEngine/Task/NamedThreads.h"

#include <mono/jit/jit.h>
#include <mono/metadata/assembly.h>
#include <mono/metadata/attrdefs.h>
#include <mono/metadata/blob.h>
#include <mono/metadata/class.h>
#include <mono/metadata/loader.h>
#include <mono/metadata/metadata.h>
#include <mono/metadata/object.h>
#include <mono/metadata/tokentype.h>
#include "mono/metadata/tabledefs.h"
#include "mono/metadata/mono-debug.h"
#include "mono/metadata/threads.h"
#include "mono/metadata/debug-helpers.h"
#include <mono/utils/mono-logger.h>
#include <atomic>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4068) // unknown pragma 'mark'
#endif
#include "FileWatch.hpp"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace OloEngine
{

    static std::unordered_map<std::string, ScriptFieldType> s_ScriptFieldTypeMap = {
        { "System.Single", ScriptFieldType::Float },
        { "System.Double", ScriptFieldType::Double },
        { "System.Boolean", ScriptFieldType::Bool },
        { "System.Char", ScriptFieldType::Char },
        { "System.Int16", ScriptFieldType::Short },
        { "System.Int32", ScriptFieldType::Int },
        { "System.Int64", ScriptFieldType::Long },
        { "System.Byte", ScriptFieldType::Byte },
        { "System.UInt16", ScriptFieldType::UShort },
        { "System.UInt32", ScriptFieldType::UInt },
        { "System.UInt64", ScriptFieldType::ULong },

        { "OloEngine.Vector2", ScriptFieldType::Vector2 },
        { "OloEngine.Vector3", ScriptFieldType::Vector3 },
        { "OloEngine.Vector4", ScriptFieldType::Vector4 },

        { "OloEngine.Entity", ScriptFieldType::Entity },
    };

    namespace Utils
    {

        static MonoAssembly* LoadMonoAssembly(const std::filesystem::path& assemblyPath, bool loadPDB = false)
        {
            if (!std::filesystem::exists(assemblyPath))
            {
                OLO_CORE_WARN("[ScriptEngine] Assembly not found: {}", assemblyPath.string());
                return nullptr;
            }

            ScopedBuffer fileData = FileSystem::ReadFileBinary(assemblyPath);
            if (fileData.Size() == 0)
            {
                OLO_CORE_WARN("[ScriptEngine] Assembly is empty or unreadable: {}", assemblyPath.string());
                return nullptr;
            }

            // NOTE: We can't use this image for anything other than loading the assembly because this image doesn't have a reference to the assembly
            MonoImageOpenStatus status;
            MonoImage* image = ::mono_image_open_from_data_full(fileData.As<char>(), static_cast<u32>(fileData.Size()), 1, &status, 0);

            if (status != MONO_IMAGE_OK)
            {
                const char* errorMessage = ::mono_image_strerror(status);
                OLO_CORE_ERROR("[ScriptEngine] Error detected! {0}", errorMessage);
                return nullptr;
            }

            if (loadPDB)
            {
                std::filesystem::path pdbPath = assemblyPath;
                pdbPath.replace_extension(".pdb");

                if (std::filesystem::exists(pdbPath))
                {
                    ScopedBuffer pdbFileData = FileSystem::ReadFileBinary(pdbPath);
                    // Mono reads portable PDBs only, and mono_debug_open_image_from_memory returns
                    // nothing, so it drops a Windows (MSF) PDB without a word: no breakpoints, no
                    // line numbers in script exceptions. Check the portable-PDB metadata signature
                    // here so that case is logged. The csproj builds portable PDBs (#1405).
                    constexpr std::array<u8, 4> portablePdbSignature{ 'B', 'S', 'J', 'B' };
                    const bool isPortablePdb = pdbFileData.Size() >= portablePdbSignature.size() &&
                                               std::equal(portablePdbSignature.begin(), portablePdbSignature.end(), pdbFileData.As<const u8>());
                    if (pdbFileData.Size() == 0)
                    {
                        OLO_CORE_WARN("[ScriptEngine] Could not read {} (empty, locked, or still being written); "
                                      "C# debugging is unavailable for this assembly until it is reloaded.",
                                      pdbPath.string());
                    }
                    else if (isPortablePdb)
                    {
                        ::mono_debug_open_image_from_memory(image, pdbFileData.As<const mono_byte>(), static_cast<int>(pdbFileData.Size()));
                        OLO_CORE_INFO("Loaded PDB {}", pdbPath);
                    }
                    else
                    {
                        OLO_CORE_WARN("[ScriptEngine] {} is not a portable PDB, which is the only format Mono reads; "
                                      "C# debugging is unavailable for this assembly. Rebuild it with <DebugType>portable</DebugType>.",
                                      pdbPath.string());
                    }
                }
            }

            std::string pathString = assemblyPath.string();
            MonoAssembly* assembly = ::mono_assembly_load_from_full(image, pathString.c_str(), &status, 0);
            ::mono_image_close(image);

            return assembly;
        }

        void PrintAssemblyTypes(MonoAssembly* assembly)
        {
            MonoImage* image = ::mono_assembly_get_image(assembly);
            const MonoTableInfo* typeDefinitionsTable = ::mono_image_get_table_info(image, MONO_TABLE_TYPEDEF);
            i32 numTypes = ::mono_table_info_get_rows(typeDefinitionsTable);

            for (i32 i = 0; i < numTypes; ++i)
            {
                u32 cols[MONO_TYPEDEF_SIZE];
                ::mono_metadata_decode_row(typeDefinitionsTable, i, cols, MONO_TYPEDEF_SIZE);

                const char* nameSpace = ::mono_metadata_string_heap(image, cols[MONO_TYPEDEF_NAMESPACE]);
                const char* name = ::mono_metadata_string_heap(image, cols[MONO_TYPEDEF_NAME]);
                OLO_CORE_TRACE("{}.{}", nameSpace, name);
            }
        }

        ScriptFieldType MonoTypeToScriptFieldType(MonoType* monoType)
        {
            std::string typeName = ::mono_type_get_name(monoType);

            if (!s_ScriptFieldTypeMap.contains(typeName))
            {
                OLO_CORE_ERROR("Unknown type: {}", typeName);
                return ScriptFieldType::None;
            }

            auto it = s_ScriptFieldTypeMap.find(typeName);
            return it->second;
        }
    } // namespace Utils

    struct ScriptEngineData
    {
        MonoDomain* RootDomain = nullptr;
        MonoDomain* AppDomain = nullptr;

        MonoAssembly* CoreAssembly = nullptr;
        MonoImage* CoreAssemblyImage = nullptr;

        MonoAssembly* AppAssembly = nullptr;
        MonoImage* AppAssemblyImage = nullptr;

        std::filesystem::path CoreAssemblyFilepath;
        std::filesystem::path AppAssemblyFilepath;

        Ref<ScriptClass> EntityClass;

        std::unordered_map<std::string, Ref<ScriptClass>> EntityClasses;
        std::unordered_map<UUID, Ref<ScriptInstance>> EntityInstances;
        std::unordered_map<UUID, ScriptFieldMap> EntityScriptFields;

        Scope<filewatch::FileWatch<std::string>> AppAssemblyFileWatcher;
        std::atomic<bool> AssemblyReloadPending = false;
        u64 AssemblyWatchGeneration = 0;
        bool ReloadOnSceneStop = false;

        bool EnableDebugging = false;

        // Runtime
        Scene* SceneContext = nullptr;
    };

    static ScriptEngineData* s_Data = nullptr;
    static Scene* s_TestSceneContext = nullptr;
    // Field values for an engine that was never initialised: they still
    // round-trip through the scene (serialisation, undo) as the engine-less
    // build's stub keeps them. Cleared by Shutdown, like s_Data's own map.
    static std::unordered_map<UUID, ScriptFieldMap> s_FieldsWithoutEngine;

    static void QueueAssemblyReload(u64 generation)
    {
        Tasks::EnqueueGameThreadTask([generation]()
                                     {
            if (!s_Data || s_Data->AssemblyWatchGeneration != generation)
                return;
            if (s_Data->SceneContext)
            {
                s_Data->ReloadOnSceneStop = true;
                return;
            }
            s_Data->AssemblyReloadPending = false;
            ScriptEngine::ReloadAssembly(); }, "ScriptAssemblyReload");
    }

    void ScriptEngine::Init(bool enableDebugging)
    {
        OLO_PROFILE_FUNCTION();
        OLO_CORE_TRACE("[ScriptEngine] Initializing.");

        s_Data = new ScriptEngineData();
        s_Data->EnableDebugging = enableDebugging;
        OLO_CORE_INFO("[ScriptEngine] Mono debugging {}", s_Data->EnableDebugging ? "enabled (127.0.0.1:2550)" : "disabled");

        InitMono();
        ScriptGlue::RegisterFunctions();

        if (bool status = LoadAssembly("Resources/Scripts/OloEngine-ScriptCore.dll"); !status)
        {
            OLO_CORE_WARN("[ScriptEngine] OloEngine-ScriptCore assembly unavailable; C# scripting disabled for this session. "
                          "Build the 'OloEngine-ScriptCore' CMake target (a dependency of OloEditor whenever "
                          "OLO_WITH_CSHARP is ON; needs the .NET SDK) to produce Resources/Scripts/OloEngine-ScriptCore.dll.");
            return;
        }

        ScriptGlue::RegisterComponents();

        // Retrieve and instantiate class
        s_Data->EntityClass = Ref<ScriptClass>::Create("OloEngine", "Entity", true);
    }

    void ScriptEngine::Shutdown()
    {
        OLO_CORE_TRACE("[ScriptEngine] Shutting down.");
        s_TestSceneContext = nullptr;
        s_FieldsWithoutEngine.clear();
        if (!s_Data || !s_Data->RootDomain)
        {
            delete s_Data;
            s_Data = nullptr;
            return;
        }
        ShutdownMono();
        delete s_Data;
        s_Data = nullptr;
    }

    static void MonoPrintCallback(const char* string, mono_bool is_stdout)
    {
        if (is_stdout)
        {
            OLO_CORE_INFO("[C#] {}", string);
        }
        else
        {
            OLO_CORE_ERROR("[C#] {}", string);
        }
    }

    void ScriptEngine::InitMono()
    {
        OLO_PROFILE_FUNCTION();
        // mono/lib alone holds no class library: Mono special-cases only corlib into
        // mono/lib/mono/4.5, so System.dll and System.Core.dll (HashSet<T>, LINQ, ...)
        // were never found and a script field of such a type threw TypeLoadException.
        // The framework directory goes on the search path too; Facades stay reachable
        // through corlib's directory as before.
#ifdef OLO_PLATFORM_WINDOWS
        ::mono_set_assemblies_path("mono/lib;mono/lib/mono/4.5");
#else
        ::mono_set_assemblies_path("mono/lib:mono/lib/mono/4.5");
#endif

        ::mono_trace_set_print_handler(MonoPrintCallback);
        ::mono_trace_set_printerr_handler(MonoPrintCallback);

        if (s_Data->EnableDebugging)
        {
            std::string debuggerAgentArguments = "--debugger-agent=transport=dt_socket,address=127.0.0.1:2550,server=y,suspend=n,loglevel=3,logfile=MonoDebugger.log";

            // Enable mono soft debugger
            const char* options[2] = {
                debuggerAgentArguments.c_str(),
                "--soft-breakpoints"
            };

            ::mono_jit_parse_options(2, (char**)options);
            ::mono_debug_init(MONO_DEBUG_FORMAT_MONO);
        }

        MonoDomain* rootDomain = ::mono_jit_init("OloEngineJITRuntime");
        OLO_CORE_ASSERT(rootDomain, "Unable to initialize MONO JIT");

        // Store the root domain pointer
        s_Data->RootDomain = rootDomain;

        if (s_Data->EnableDebugging)
        {
            ::mono_debug_domain_create(s_Data->RootDomain);
        }

        ::mono_thread_set_main(::mono_thread_current());
    }

    void ScriptEngine::ShutdownMono()
    {
        s_Data->AppAssemblyFileWatcher.reset();
        // Drop the C#-owned RPC handlers before the domain that backs them goes
        // away — a registered C# RPC's native handler resolves and invokes a managed
        // method, which is a use-after-unload once the app domain is gone. Scoped to
        // CSharp: Lua's registrations belong to a VM that is still alive.
        RpcRegistry::ClearOwnedBy(ERpcOwner::CSharp);

        ::mono_domain_set(::mono_get_root_domain(), false);

        ::mono_domain_unload(s_Data->AppDomain);
        s_Data->AppDomain = nullptr;

        ::mono_jit_cleanup(s_Data->RootDomain);
        s_Data->RootDomain = nullptr;
    }

    bool ScriptEngine::LoadAssembly(const std::filesystem::path& filepath)
    {
        // Create an App Domain
        char domainName[] = "OloEngineScriptRuntime";
        s_Data->AppDomain = ::mono_domain_create_appdomain(domainName, nullptr);
        ::mono_domain_set(s_Data->AppDomain, true);

        s_Data->CoreAssemblyFilepath = filepath;
        s_Data->CoreAssembly = Utils::LoadMonoAssembly(filepath, s_Data->EnableDebugging);
        if (s_Data->CoreAssembly == nullptr)
        {
            return false;
        }

        s_Data->CoreAssemblyImage = ::mono_assembly_get_image(s_Data->CoreAssembly);
        return true;
    }

    bool ScriptEngine::LoadAppAssembly(const std::filesystem::path& filepath)
    {
        s_Data->AppAssembly = Utils::LoadMonoAssembly(filepath, s_Data->EnableDebugging);
        if (s_Data->AppAssembly == nullptr)
        {
            return false;
        }

        s_Data->AppAssemblyImage = ::mono_assembly_get_image(s_Data->AppAssembly);

        const auto generation = ++s_Data->AssemblyWatchGeneration;
        s_Data->AppAssemblyFileWatcher = CreateScope<filewatch::FileWatch<std::string>>(
            filepath.string(), [generation](const std::string&, filewatch::Event change)
            {
                if (change == filewatch::Event::modified && !s_Data->AssemblyReloadPending.exchange(true))
                    QueueAssemblyReload(generation); });
        OLO_CORE_INFO("[ScriptEngine] Loaded project assembly: {}", filepath.string());
        return true;
    }

    bool ScriptEngine::SetProjectAssembly(const std::filesystem::path& filepath)
    {
        if (!s_Data || !s_Data->RootDomain || s_Data->SceneContext)
        {
            OLO_CORE_ERROR("[ScriptEngine] Cannot change project assembly to '{}' while scripting is unavailable or a scene is running",
                           filepath.string());
            return false;
        }
        if (filepath.empty() && s_Data->AppAssemblyFilepath.empty())
            return true;
        s_Data->AppAssemblyFilepath = filepath;
        s_Data->EntityScriptFields.clear();
        return RebuildAssemblyDomain();
    }

    namespace
    {
        // The automation event bus (#1131): a script assembly reload is a
        // "compile finished" from an agent's point of view, whichever of the
        // three editor paths (menu, Ctrl+R, olo_reload_script) triggered it.
        void RecordAssemblyReload(const std::filesystem::path& assembly, bool ok, f64 seconds)
        {
            // Mono reports no error/warning counts for a reload; 0 is "not measured".
            DiagnosticsEventLog::Get().RecordCompileFinished("script", assembly.filename().string(), ok, 0, 0, seconds);
        }
    } // namespace

    bool ScriptEngine::ReloadAssembly()
    {
        if (!s_Data || s_Data->AppAssemblyFilepath.empty() || s_Data->SceneContext)
        {
            OLO_CORE_WARN("[ScriptEngine] Assembly reload requires a configured project assembly and a stopped scene");
            return false;
        }
        const auto reloadStart = std::chrono::steady_clock::now();
        const bool ok = RebuildAssemblyDomain();
        const auto elapsedSeconds = std::chrono::duration<f64>(std::chrono::steady_clock::now() - reloadStart).count();
        RecordAssemblyReload(s_Data->AppAssemblyFilepath, ok, elapsedSeconds);
        return ok;
    }

    bool ScriptEngine::RebuildAssemblyDomain()
    {
        s_Data->AppAssemblyFileWatcher.reset();
        ++s_Data->AssemblyWatchGeneration;
        s_Data->AssemblyReloadPending = false;
        s_Data->ReloadOnSceneStop = false;
        s_Data->EntityClasses.clear();
        s_Data->EntityClass = nullptr;

        // Same reasoning as ShutdownMono: the outgoing domain's RPC handlers must
        // not survive it. Scripts re-register on load. Lua's are untouched.
        RpcRegistry::ClearOwnedBy(ERpcOwner::CSharp);

        ::mono_domain_set(::mono_get_root_domain(), false);

        ::mono_domain_unload(s_Data->AppDomain);

        // Reset stale image pointers before loading — LoadAssembly/LoadAppAssembly
        // will set fresh ones.  Without this, a failed reload leaves dangling pointers.
        s_Data->CoreAssemblyImage = nullptr;
        s_Data->AppAssemblyImage = nullptr;
        s_Data->AppAssembly = nullptr;

        if (!LoadAssembly(s_Data->CoreAssemblyFilepath))
        {
            OLO_CORE_ERROR("[ScriptEngine] Failed to load the core assembly for project assembly '{}'",
                           s_Data->AppAssemblyFilepath.string());
            return false;
        }

        ScriptGlue::RegisterComponents();
        s_Data->EntityClass = Ref<ScriptClass>::Create("OloEngine", "Entity", true);
        if (s_Data->AppAssemblyFilepath.empty())
            return true;
        if (!LoadAppAssembly(s_Data->AppAssemblyFilepath))
        {
            OLO_CORE_ERROR("[ScriptEngine] Failed to load project assembly: {}", s_Data->AppAssemblyFilepath.string());
            return false;
        }
        // After RegisterComponents (which clears the managed-type map) and with the
        // project image loaded: the game module's managed classes live in it.
        ScriptGlue::RegisterGameModule();
        LoadAssemblyClasses();
        return true;
    }

    void ScriptEngine::OnRuntimeStart(Scene* scene)
    {
        // A host that never initialised C# scripting (a tool, the
        // renderer-attached test process: #1796) still starts scenes. Their
        // scripts cannot run, but the shared scene context the Lua bindings
        // read through GetSceneContext must still name the running scene.
        if (!s_Data)
        {
            s_TestSceneContext = scene;
            return;
        }
        s_Data->SceneContext = scene;
        s_TestSceneContext = nullptr;
    }

    bool ScriptEngine::EntityClassExists(const std::string& fullClassName)
    {
        // As GetEntityClass: an engine that was never initialised has no class,
        // so a host without C# starts a scene whose scripts simply do not run.
        return s_Data && s_Data->EntityClasses.contains(fullClassName);
    }

    void ScriptEngine::RebindStartupInstance(UUID owner, const Ref<ScriptInstance>& instance)
    {
        if (!s_Data || !s_Data->SceneContext)
            return;
        const auto entity = s_Data->SceneContext->TryGetEntityWithUUID(owner);
        if (entity && entity->HasComponent<ScriptComponent>() &&
            GetEntityClass(entity->GetComponent<ScriptComponent>().ClassName) == instance->GetScriptClass())
            s_Data->EntityInstances[owner] = instance;
    }

    void ScriptEngine::OnCreateEntity(Entity entity)
    {
        const auto& sc = entity.GetComponent<ScriptComponent>();
        if (ScriptEngine::EntityClassExists(sc.ClassName))
        {
            UUID entityID = entity.GetUUID();

            Ref<ScriptInstance> instance = Ref<ScriptInstance>::Create(s_Data->EntityClasses[sc.ClassName], entity);
            s_Data->EntityInstances[entityID] = instance;

            // Copy field values
            if (s_Data->EntityScriptFields.contains(entityID))
            {
                const ScriptFieldMap& fieldMap = s_Data->EntityScriptFields.at(entityID);
                for (const auto& [name, fieldInstance] : fieldMap)
                {
                    instance->SetFieldValueInternal(name, fieldInstance.m_Buffer);
                }
            }

            instance->InvokeOnCreate();
        }
    }

    void ScriptEngine::OnDestroyEntity(UUID entityID)
    {
        if (s_Data)
            s_Data->EntityInstances.erase(entityID);
    }

    void ScriptEngine::OnUpdateEntity(Entity entity, Timestep ts)
    {
        if (!s_Data)
            return; // no engine, no instance: OnCreateEntity created none
        UUID entityUUID = entity.GetUUID();

        if (s_Data->EntityInstances.contains(entityUUID))
        {
            Ref<ScriptInstance> instance = s_Data->EntityInstances[entityUUID];
            instance->InvokeOnUpdate(static_cast<f32>(ts));
        }
        else
        {
            OLO_CORE_ERROR("Could not find ScriptInstance for entity {}", entityUUID);
        }
    }

    Scene* ScriptEngine::GetSceneContext()
    {
        if (s_Data && s_Data->SceneContext)
            return s_Data->SceneContext;
        return s_TestSceneContext;
    }

    void ScriptEngine::SetSceneContextForTesting(Scene* scene)
    {
        s_TestSceneContext = scene;
    }

    Ref<ScriptInstance> ScriptEngine::GetEntityScriptInstance(UUID entityID)
    {
        if (!s_Data || !s_Data->EntityInstances.contains(entityID))
        {
            return nullptr;
        }

        auto it = s_Data->EntityInstances.find(entityID);
        return it->second;
    }

    TArray<UUID> ScriptEngine::GetEntityInstanceIDs()
    {
        TArray<UUID> ids;
        if (!s_Data)
            return ids;
        ids.Reserve(static_cast<i32>(s_Data->EntityInstances.size()));
        for (const auto& [id, instance] : s_Data->EntityInstances)
            ids.Add(id);
        return ids;
    }

    Ref<ScriptClass> ScriptEngine::GetEntityClass(const std::string& name)
    {
        // s_Data is null until ScriptEngine::Init() runs. Callers on the
        // headless deserialise path (tests, offline tools, a scripting-disabled
        // runtime) legitimately query for a class before scripting is up —
        // treat "engine not initialised" as "class not found" instead of
        // dereferencing null. SceneSerializer relies on this nullptr to skip a
        // ScriptComponent's field block when the C# engine isn't running.
        if (!s_Data || !s_Data->EntityClasses.contains(name))
        {
            return nullptr;
        }

        return s_Data->EntityClasses.at(name);
    }

    void ScriptEngine::OnRuntimeStop()
    {
        s_TestSceneContext = nullptr;
        if (!s_Data)
            return;
        s_Data->SceneContext = nullptr;

        s_Data->EntityInstances.clear();
        if (s_Data->ReloadOnSceneStop)
        {
            s_Data->ReloadOnSceneStop = false;
            QueueAssemblyReload(s_Data->AssemblyWatchGeneration);
        }
    }

    ScriptFieldMap& ScriptEngine::GetScriptFieldMap(Entity entity)
    {
        OLO_CORE_ASSERT(entity, "ScriptEngine::GetScriptFieldMap called with invalid entity");

        UUID entityID = entity.GetUUID();
        if (!s_Data)
            return s_FieldsWithoutEngine[entityID];
        return s_Data->EntityScriptFields[entityID];
    }

    std::unordered_map<std::string, Ref<ScriptClass>> ScriptEngine::GetEntityClasses()
    {
        if (!s_Data)
            return {};
        return s_Data->EntityClasses;
    }

    void ScriptEngine::LoadAssemblyClasses()
    {
        s_Data->EntityClasses.clear();

        if (!s_Data->AppAssemblyImage)
        {
            OLO_CORE_WARN("[ScriptEngine] No app assembly loaded — skipping class discovery");
            return;
        }

        const MonoTableInfo* typeDefinitionsTable = ::mono_image_get_table_info(s_Data->AppAssemblyImage, MONO_TABLE_TYPEDEF);
        i32 numTypes = ::mono_table_info_get_rows(typeDefinitionsTable);
        MonoClass* entityClass = ::mono_class_from_name(s_Data->CoreAssemblyImage, "OloEngine", "Entity");

        for (i32 i = 0; i < numTypes; ++i)
        {
            u32 cols[MONO_TYPEDEF_SIZE];
            ::mono_metadata_decode_row(typeDefinitionsTable, i, cols, MONO_TYPEDEF_SIZE);

            const char* nameSpace = ::mono_metadata_string_heap(s_Data->AppAssemblyImage, cols[MONO_TYPEDEF_NAMESPACE]);
            const char* className = ::mono_metadata_string_heap(s_Data->AppAssemblyImage, cols[MONO_TYPEDEF_NAME]);

            std::string fullName;
            if (std::strlen(nameSpace) != 0)
            {
                fullName = fmt::format("{}.{}", nameSpace, className);
            }
            else
            {
                fullName = className;
            }

            // Resolve the row by its own TypeDef token. A nested type (a helper class
            // inside a script, or the closure class the C# compiler emits for a
            // lambda) has an empty namespace and its bare name, so a namespace + name
            // lookup returns null and mono_class_is_subclass_of(null) aborts the
            // process on Mono's `klass` assertion. Entity scripts are addressed as
            // Namespace.Name, so a nested type is never one: skip it.
            MonoClass* monoClass = ::mono_class_get(s_Data->AppAssemblyImage, MONO_TOKEN_TYPE_DEF | static_cast<u32>(i + 1));
            if (monoClass == nullptr || ::mono_class_get_nesting_type(monoClass) != nullptr || monoClass == entityClass)
            {
                continue;
            }

            if (bool isEntity = ::mono_class_is_subclass_of(monoClass, entityClass, false); !isEntity)
                continue;

            Ref<ScriptClass> scriptClass = Ref<ScriptClass>::Create(nameSpace, className);
            s_Data->EntityClasses[fullName] = scriptClass;

            // This routine is an iterator routine for retrieving the fields in a class.
            // You must pass a gpointer that points to zero and is treated as an opaque handle
            // to iterate over all of the elements. When no more values are available, the return value is NULL.

            int fieldCount = ::mono_class_num_fields(monoClass);
            OLO_CORE_TRACE("{} has {} fields:", className, fieldCount);
            void* iterator = nullptr;
            while (MonoClassField* field = ::mono_class_get_fields(monoClass, &iterator))
            {
                const char* fieldName = ::mono_field_get_name(field);
                u32 flags = ::mono_field_get_flags(field);
                if (flags & FIELD_ATTRIBUTE_PUBLIC)
                {
                    MonoType* type = ::mono_field_get_type(field);
                    ScriptFieldType fieldType = Utils::MonoTypeToScriptFieldType(type);
                    OLO_CORE_TRACE("  {} ({})", fieldName, Utils::ScriptFieldTypeToString(fieldType));

                    scriptClass->m_Fields[fieldName] = { fieldType, fieldName, field };
                }
            }
        }

        // TODO(olbu): Find out why Cherno has that line below, seems unnecessary
        // auto const& entityClasses = s_Data->EntityClasses;
        // mono_field_get_value()
    }

    MonoImage* ScriptEngine::GetCoreAssemblyImage()
    {
        return s_Data ? s_Data->CoreAssemblyImage : nullptr;
    }

    MonoImage* ScriptEngine::GetAppAssemblyImage()
    {
        return s_Data ? s_Data->AppAssemblyImage : nullptr;
    }

    MonoObject* ScriptEngine::GetManagedInstance(UUID uuid)
    {
        auto instance = GetEntityScriptInstance(uuid);
        return instance ? instance->GetManagedObject() : nullptr;
    }

    MonoString* ScriptEngine::CreateString(const char* string)
    {
        if (!s_Data || !s_Data->AppDomain)
            return nullptr;
        return ::mono_string_new(s_Data->AppDomain, string);
    }

    MonoObject* ScriptEngine::InstantiateClass(MonoClass* monoClass)
    {
        MonoObject* instance = ::mono_object_new(s_Data->AppDomain, monoClass);
        ::mono_runtime_object_init(instance);
        return instance;
    }

    ScriptClass::ScriptClass(const std::string& classNamespace, const std::string& className, bool isCore)
        : m_ClassNamespace(classNamespace), m_ClassName(className)
    {
        m_MonoClass = ::mono_class_from_name(isCore ? s_Data->CoreAssemblyImage : s_Data->AppAssemblyImage, classNamespace.c_str(), className.c_str());
    }

    MonoObject* ScriptClass::Instantiate() const
    {
        return ScriptEngine::InstantiateClass(m_MonoClass);
    }

    MonoMethod* ScriptClass::GetMethod(const std::string& name, int parameterCount) const
    {
        return ::mono_class_get_method_from_name(m_MonoClass, name.c_str(), parameterCount);
    }

    bool ScriptClass::IsMethodStatic(MonoMethod* method)
    {
        // METHOD_ATTRIBUTE_STATIC, from mono/metadata/tabledefs.h — the ECMA-335
        // method attribute name, not a MONO_-prefixed one.
        return method != nullptr && (::mono_method_get_flags(method, nullptr) & METHOD_ATTRIBUTE_STATIC) != 0;
    }

    bool ScriptClass::IsMethodSingleFloatParameter(MonoMethod* method)
    {
        if (method == nullptr)
        {
            return false;
        }
        MonoMethodSignature* signature = ::mono_method_signature(method);
        if (signature == nullptr || ::mono_signature_get_param_count(signature) != 1)
        {
            return false;
        }
        void* iterator = nullptr;
        const MonoType* parameter = ::mono_signature_get_params(signature, &iterator);
        // MONO_TYPE_R4 is `float`; MONO_TYPE_R8 (`double`) is deliberately refused
        // too, because the caller passes the address of an f32.
        return parameter != nullptr && ::mono_type_get_type(const_cast<MonoType*>(parameter)) == MONO_TYPE_R4;
    }

    MonoObject* ScriptClass::InvokeMethod(MonoObject* instance, MonoMethod* method, void** params, bool* outThrew)
    {
        MonoObject* exception = nullptr;
        MonoObject* result = ::mono_runtime_invoke(method, instance, params, &exception);
        if (outThrew != nullptr)
        {
            *outThrew = exception != nullptr;
        }

        // Previously the exception out-param was ignored, so C# script errors were
        // silently swallowed. Capture them: log + record in the script-error ring
        // buffer so olo_script_get_last_errors (MCP, #285) can surface them.
        if (exception != nullptr)
        {
            std::string message = "Unhandled C# exception";
            if (MonoString* monoStr = ::mono_object_to_string(exception, nullptr); monoStr != nullptr)
            {
                if (char* utf8 = ::mono_string_to_utf8(monoStr); utf8 != nullptr)
                {
                    message = utf8;
                    ::mono_free(utf8);
                }
            }

            std::string scriptName;
            if (char* fullName = ::mono_method_full_name(method, 1); fullName != nullptr)
            {
                scriptName = fullName;
                ::mono_free(fullName);
            }

            OLO_CORE_ERROR_TAG("Script", "C# exception in {}: {}", scriptName, message);
            ScriptErrorBuffer::Get().Push(
                ScriptError{ ScriptError::Language::CSharp, scriptName, 0, message, std::string{}, 0.0 });
        }

        return result;
    }

    ScriptInstance::ScriptInstance(const Ref<ScriptClass>& scriptClass, Entity entity)
        : m_ScriptClass(scriptClass)
    {
        // Allocate, root and pin, and only then run managed code: the default
        // constructor and field initializers (and OnCreate later) can allocate
        // enough to trigger a collection.
        m_Instance = ::mono_object_new(s_Data->AppDomain, scriptClass->GetMonoClass());
        if (m_Instance != nullptr)
        {
            m_GCHandle = ::mono_gchandle_new_v2(m_Instance, true);
            m_GCHandleDomain = s_Data->AppDomain;
            ::mono_runtime_object_init(m_Instance);
        }

        m_Constructor = s_Data->EntityClass->GetMethod(".ctor", 1);
        m_OnCreateMethod = scriptClass->GetMethod("OnCreate", 0);
        m_OnUpdateMethod = scriptClass->GetMethod("OnUpdate", 1);

        // Call Entity constructor
        {
            UUID entityID = entity.GetUUID();
            void* param = &entityID;
            m_ScriptClass->InvokeMethod(m_Instance, m_Constructor, &param);
        }
    }

    ScriptInstance::~ScriptInstance()
    {
        // A handle belongs to the domain it was made in; once that domain is
        // unloaded (shutdown or an assembly reload) there is nothing left to free.
        if (m_GCHandle != nullptr && s_Data != nullptr && s_Data->AppDomain != nullptr &&
            s_Data->AppDomain == m_GCHandleDomain)
        {
            ::mono_gchandle_free_v2(m_GCHandle);
        }
        m_GCHandle = nullptr;
        m_Instance = nullptr;
    }

    MonoClassField* ScriptInstance::GetAutoPropertyField(const std::string& name)
    {
        if (name == m_PropertyName)
            return m_PropertyField;
        m_PropertyName = name;
        m_PropertyField = nullptr;
        auto* property = mono_class_get_property_from_name(m_ScriptClass->GetMonoClass(), name.c_str());
        auto* getter = property ? mono_property_get_get_method(property) : nullptr;
        if (!getter || (mono_method_get_flags(getter, nullptr) & MONO_METHOD_ATTR_ACCESS_MASK) != MONO_METHOD_ATTR_PUBLIC)
            return nullptr;
        // Read storage only. Invoking a getter could mutate the world or destroy this entity.
        auto* field = mono_class_get_field_from_name(mono_property_get_parent(property), ("<" + name + ">k__BackingField").c_str());
        if (field && (mono_field_get_flags(field) & MONO_FIELD_ATTR_STATIC) == 0)
            m_PropertyField = field;
        return m_PropertyField;
    }

    void ScriptInstance::InvokeOnCreate()
    {
        if (m_OnCreateMethod)
        {
            m_ScriptClass->InvokeMethod(m_Instance, m_OnCreateMethod);
        }
    }

    void ScriptInstance::InvokeOnUpdate(f32 ts)
    {
        if (m_OnUpdateMethod)
        {
            void* param = &ts;
            m_ScriptClass->InvokeMethod(m_Instance, m_OnUpdateMethod, &param);
        }
    }

    bool ScriptInstance::GetFieldValueInternal(const std::string& name, void* buffer)
    {
        const auto& fields = m_ScriptClass->GetFields();
        if (!fields.contains(name))
        {
            return false;
        }

        auto it = fields.find(name);
        const ScriptField& field = it->second;
        ::mono_field_get_value(m_Instance, field.ClassField, buffer);
        return true;
    }

    bool ScriptInstance::SetFieldValueInternal(const std::string& name, const void* value)
    {
        const auto& fields = m_ScriptClass->GetFields();
        if (!fields.contains(name))
        {
            return false;
        }

        auto it = fields.find(name);
        const ScriptField& field = it->second;
        ::mono_field_set_value(m_Instance, field.ClassField, (void*)value);
        return true;
    }
} // namespace OloEngine

#else // !OLO_ENABLE_CSHARP_SCRIPTING — stub implementation

namespace OloEngine
{
    // Minimal scene-context management so LuaScriptGlue can call GetSceneContext()
    static Scene* s_SceneContext = nullptr;
    static std::unordered_map<u64, ScriptFieldMap> s_EntityFieldMaps;

    void ScriptEngine::Init(bool /*enableDebugging*/)
    {
        OLO_CORE_INFO("[ScriptEngine] C# scripting disabled (Mono not available on this platform)");
    }
    void ScriptEngine::Shutdown()
    {
        s_SceneContext = nullptr;
        s_EntityFieldMaps.clear();
    }
    bool ScriptEngine::SetProjectAssembly(const std::filesystem::path& filepath)
    {
        if (!filepath.empty())
            OLO_CORE_WARN("[ScriptEngine] Project assembly '{}' requires a build with Mono", filepath.string());
        return filepath.empty();
    }
    bool ScriptEngine::ReloadAssembly()
    {
        return false;
    }
    void ScriptEngine::OnRuntimeStart(Scene* scene)
    {
        s_SceneContext = scene;
    }
    void ScriptEngine::OnRuntimeStop()
    {
        s_SceneContext = nullptr;
    }
    bool ScriptEngine::EntityClassExists(const std::string&)
    {
        return false;
    }
    void ScriptEngine::RebindStartupInstance(UUID, const Ref<ScriptInstance>&) {}
    void ScriptEngine::OnCreateEntity(Entity) {}
    void ScriptEngine::OnUpdateEntity(Entity, Timestep) {}
    void ScriptEngine::OnDestroyEntity(UUID) {}
    Scene* ScriptEngine::GetSceneContext()
    {
        return s_SceneContext;
    }
    void ScriptEngine::SetSceneContextForTesting(Scene* scene)
    {
        s_SceneContext = scene;
    }
    Ref<ScriptInstance> ScriptEngine::GetEntityScriptInstance(UUID)
    {
        return nullptr;
    }
    TArray<UUID> ScriptEngine::GetEntityInstanceIDs()
    {
        return {};
    }
    Ref<ScriptClass> ScriptEngine::GetEntityClass(const std::string&)
    {
        return nullptr;
    }
    std::unordered_map<std::string, Ref<ScriptClass>> ScriptEngine::GetEntityClasses()
    {
        return {};
    }
    ScriptFieldMap& ScriptEngine::GetScriptFieldMap(Entity entity)
    {
        OLO_CORE_ASSERT(entity, "ScriptEngine::GetScriptFieldMap called with invalid entity");

        return s_EntityFieldMaps[static_cast<u64>(entity.GetUUID())];
    }
    MonoImage* ScriptEngine::GetCoreAssemblyImage()
    {
        return nullptr;
    }
    MonoImage* ScriptEngine::GetAppAssemblyImage()
    {
        return nullptr;
    }
    MonoObject* ScriptEngine::GetManagedInstance(UUID)
    {
        return nullptr;
    }
    MonoString* ScriptEngine::CreateString(const char*)
    {
        return nullptr;
    }
    void ScriptEngine::InitMono() {}
    void ScriptEngine::ShutdownMono() {}
    MonoObject* ScriptEngine::InstantiateClass(MonoClass*)
    {
        return nullptr;
    }
    void ScriptEngine::LoadAssemblyClasses() {}

    ScriptClass::ScriptClass(const std::string&, const std::string&, bool) {}
    MonoObject* ScriptClass::Instantiate() const
    {
        return nullptr;
    }
    MonoMethod* ScriptClass::GetMethod(const std::string&, int) const
    {
        return nullptr;
    }
    bool ScriptClass::IsMethodStatic(MonoMethod*)
    {
        // Scripting-disabled build: no method is ever invoked, so refuse rather
        // than claim a property we cannot check.
        return false;
    }

    bool ScriptClass::IsMethodSingleFloatParameter(MonoMethod*)
    {
        // Same reasoning as IsMethodStatic: refuse rather than claim a signature
        // property that cannot be inspected without Mono.
        return false;
    }

    MonoObject* ScriptClass::InvokeMethod(MonoObject*, MonoMethod*, void**, bool* outThrew)
    {
        // Scripting-disabled build: nothing ran, so nothing threw.
        if (outThrew != nullptr)
        {
            *outThrew = false;
        }
        return nullptr;
    }

    ScriptInstance::ScriptInstance(const Ref<ScriptClass>&, Entity) {}
    ScriptInstance::~ScriptInstance() = default;
    MonoClassField* ScriptInstance::GetAutoPropertyField(const std::string&)
    {
        return nullptr;
    }
    void ScriptInstance::InvokeOnCreate() {}
    void ScriptInstance::InvokeOnUpdate(f32) {}
    bool ScriptInstance::GetFieldValueInternal(const std::string&, void*)
    {
        return false;
    }
    bool ScriptInstance::SetFieldValueInternal(const std::string&, const void*)
    {
        return false;
    }
} // namespace OloEngine

#endif // OLO_ENABLE_CSHARP_SCRIPTING
