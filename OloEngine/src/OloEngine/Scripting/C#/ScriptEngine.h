#pragma once
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/Entity.h"

#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>

#if OLO_ENABLE_CSHARP_SCRIPTING
extern "C"
{
    using MonoClass = struct _MonoClass;
    using MonoObject = struct _MonoObject;
    using MonoMethod = struct _MonoMethod;
    using MonoAssembly = struct _MonoAssembly;
    using MonoImage = struct _MonoImage;
    using MonoClassField = struct _MonoClassField;
    using MonoString = struct _MonoString;
}
#else
// Opaque stubs so the API compiles without Mono headers
using MonoClass = void;
using MonoObject = void;
using MonoMethod = void;
using MonoAssembly = void;
using MonoImage = void;
using MonoClassField = void;
using MonoString = void;
#endif

namespace OloEngine
{

    enum class ScriptFieldType
    {
        None = 0,
        Float,
        Double,
        Bool,
        Char,
        Byte,
        Short,
        Int,
        Long,
        UByte,
        UShort,
        UInt,
        ULong,
        Vector2,
        Vector3,
        Vector4,
        Entity
    };

    struct ScriptField
    {
        ScriptFieldType Type;
        std::string Name;

        MonoClassField* ClassField;
    };

    struct ScriptFieldInstance
    {
        ScriptField Field;

        ScriptFieldInstance()
        {
            ::memset(m_Buffer, 0, sizeof(m_Buffer));
        }

        template<typename T>
        T GetValue()
        {
            static_assert(sizeof(T) <= 16, "Type too large!");
            return *(T*)m_Buffer;
        }

        template<typename T>
        void SetValue(T value)
        {
            static_assert(sizeof(T) <= 16, "Type too large!");
            ::memcpy(m_Buffer, &value, sizeof(T));
        }

      private:
        u8 m_Buffer[16];

        friend class ScriptEngine;
        friend class ScriptInstance;
    };

    using ScriptFieldMap = std::unordered_map<std::string, ScriptFieldInstance>;

    class ScriptClass : public RefCounted
    {
      public:
        ScriptClass() = default;
        ScriptClass(const std::string& classNamespace, const std::string& className, bool isCore = false);

        MonoObject* Instantiate() const;
        [[nodiscard("Store this!")]] MonoClass* GetMonoClass() const
        {
            return m_MonoClass;
        }
        MonoMethod* GetMethod(const std::string& name, int parameterCount) const;
        /// `outThrew` (optional) reports whether the managed call raised an
        /// unhandled exception. The return value cannot answer that — a void
        /// method returns nullptr on success too — so a caller that needs to
        /// report success/failure must pass this.
        MonoObject* InvokeMethod(MonoObject* instance, MonoMethod* method, void** params = nullptr, bool* outThrew = nullptr);

        /// Whether `method` is static. Callers that invoke with a null instance
        /// MUST check this first: mono_runtime_invoke with a null `this` on an
        /// instance method is undefined behaviour, not a catchable error. Lives
        /// here so callers do not have to include the Mono headers themselves.
        [[nodiscard("Store this!")]] static bool IsMethodStatic(MonoMethod* method);

        /// True only for a method taking exactly one `float`. GetMethod matches on
        /// ARITY alone, so a one-argument overload taking anything else — int,
        /// string, a struct — comes back happily and then reinterprets the caller's
        /// `f32*` as that type inside mono_runtime_invoke. That is memory
        /// corruption, not a managed exception, so it has to be refused up front.
        [[nodiscard("Store this!")]] static bool IsMethodSingleFloatParameter(MonoMethod* method);

        [[nodiscard("Store this!")]] const std::map<std::string, ScriptField>& GetFields() const
        {
            return m_Fields;
        }

      private:
        std::string m_ClassNamespace;
        std::string m_ClassName;

        std::map<std::string, ScriptField> m_Fields;

        MonoClass* m_MonoClass = nullptr;

        friend class ScriptEngine;
    };

    class ScriptInstance : public RefCounted
    {
      public:
        ScriptInstance(const Ref<ScriptClass>& scriptClass, Entity entity);
        ~ScriptInstance() override;
        ScriptInstance(const ScriptInstance&) = delete;
        ScriptInstance& operator=(const ScriptInstance&) = delete;

        void InvokeOnCreate();
        void InvokeOnUpdate(f32 ts);

        // One binding per entity. Cache the class lookup (including misses)
        // only for this instance's lifetime in its assembly domain.
        [[nodiscard]] MonoClassField* GetAutoPropertyField(const std::string& name);

        [[nodiscard("Store this!")]] Ref<ScriptClass> GetScriptClass() const
        {
            return m_ScriptClass;
        }

        template<typename T>
        T GetFieldValue(const std::string& name)
        {
            static_assert(sizeof(T) <= 16, "Type too large!");

            if (bool success = GetFieldValueInternal(name, s_FieldValueBuffer); !success)
            {
                return T();
            }

            return *(T*)s_FieldValueBuffer;
        }

        template<typename T>
        void SetFieldValue(const std::string& name, T value)
        {
            static_assert(sizeof(T) <= 16, "Type too large!");

            SetFieldValueInternal(name, &value);
        }

        [[nodiscard("Store this!")]] MonoObject* GetManagedObject()
        {
            return m_Instance;
        }

      private:
        bool GetFieldValueInternal(const std::string& name, void* buffer);
        bool SetFieldValueInternal(const std::string& name, const void* value);

      private:
        Ref<ScriptClass> m_ScriptClass;
        std::string m_PropertyName;
        MonoClassField* m_PropertyField = nullptr;

        MonoObject* m_Instance = nullptr;
        // Pinned GC handle on m_Instance. SGen is a moving collector and never scans
        // the C++ heap: without a handle the first collection after Play moves or
        // frees the script object and m_Instance dangles (MonoGCHandle, a void*).
        void* m_GCHandle = nullptr;
        // The app domain the handle lives in; a reload replaces the domain.
        void* m_GCHandleDomain = nullptr;
        MonoMethod* m_Constructor = nullptr;
        MonoMethod* m_OnCreateMethod = nullptr;
        MonoMethod* m_OnUpdateMethod = nullptr;

        inline static char s_FieldValueBuffer[16];

        friend class ScriptEngine;
        friend struct ScriptFieldInstance;
    };

    class ScriptEngine
    {
      public:
        // Fixed before Mono starts; assembly loading and reload share this policy.
        // Direct hosts (including tests) default to no debugger agent or PDB lookup.
        static void Init(bool enableDebugging = false);
        static void Shutdown();

        // Switch project assemblies before deserializing the first scene.
        // An empty path clears the old project and leaves the core loaded.
        static bool SetProjectAssembly(const std::filesystem::path& filepath);

        // Reload the app (and core) assemblies into a fresh app domain. Returns true
        // on a clean reload, false if an assembly failed to load (the app domain is
        // then left without a usable app assembly — see the engine log). The editor's
        // Ctrl+R menu discards the result; olo_reload_script surfaces it.
        static bool ReloadAssembly();

        static void OnRuntimeStart(Scene* scene);
        static void RebindStartupInstance(UUID owner, const Ref<ScriptInstance>& instance);
        static void OnRuntimeStop();

        static bool EntityClassExists(const std::string& fullClassName);
        static void OnCreateEntity(Entity entity);
        static void OnUpdateEntity(Entity entity, Timestep ts);
        // Drop the entity's script instance, releasing its GC handle. A callback that
        // is running holds its own Ref, so the object lives until it returns.
        static void OnDestroyEntity(UUID entityID);

        [[nodiscard("Store this!")]] static Scene* GetSceneContext();

        // Test-only: sets scene context without requiring Mono initialization.
        // Production code should use OnRuntimeStart() instead.
        static void SetSceneContextForTesting(Scene* scene);

        [[nodiscard("Store this!")]] static Ref<ScriptInstance> GetEntityScriptInstance(UUID entityID);
        // The entities that hold a live script instance, in no particular order.
        [[nodiscard("Store this!")]] static TArray<UUID> GetEntityInstanceIDs();
        [[nodiscard("Store this!")]] static Ref<ScriptClass> GetEntityClass(const std::string& name);
        [[nodiscard("Store this!")]] static std::unordered_map<std::string, Ref<ScriptClass>> GetEntityClasses();
        [[nodiscard("Store this!")]] static ScriptFieldMap& GetScriptFieldMap(Entity entity);

        [[nodiscard("Store this!")]] static MonoImage* GetCoreAssemblyImage();
        // The project (app) assembly's image, or null when none is loaded. A native
        // game module's managed component classes live there (issue #1731).
        [[nodiscard("Store this!")]] static MonoImage* GetAppAssemblyImage();

        [[nodiscard("Store this!")]] static MonoObject* GetManagedInstance(UUID uuid);

        static MonoString* CreateString(const char* string);

      private:
        static void InitMono();
        static void ShutdownMono();
        static bool LoadAssembly(const std::filesystem::path& filepath);
        static bool LoadAppAssembly(const std::filesystem::path& filepath);
        static bool RebuildAssemblyDomain();

        static MonoObject* InstantiateClass(MonoClass* monoClass);
        static void LoadAssemblyClasses();

        friend class ScriptClass;
        friend class ScriptGlue;
    };

    namespace Utils
    {

        inline const char* ScriptFieldTypeToString(ScriptFieldType fieldType)
        {
            switch (fieldType)
            {
                using enum OloEngine::ScriptFieldType;
                case None:
                    return "None";
                case Float:
                    return "Float";
                case Double:
                    return "Double";
                case Bool:
                    return "Bool";
                case Char:
                    return "Char";
                case Byte:
                    return "Byte";
                case Short:
                    return "Short";
                case Int:
                    return "Int";
                case Long:
                    return "Long";
                case UByte:
                    return "UByte";
                case UShort:
                    return "UShort";
                case UInt:
                    return "UInt";
                case ULong:
                    return "ULong";
                case Vector2:
                    return "Vector2";
                case Vector3:
                    return "Vector3";
                case Vector4:
                    return "Vector4";
                case Entity:
                    return "Entity";
            }
            OLO_CORE_ASSERT(false, "Unknown ScriptFieldType");
            return "None";
        }

        inline ScriptFieldType ScriptFieldTypeFromString(std::string_view fieldType)
        {
            using enum OloEngine::ScriptFieldType;
            if (fieldType == "None")
                return None;
            if (fieldType == "Float")
                return Float;
            if (fieldType == "Double")
                return Double;
            if (fieldType == "Bool")
                return Bool;
            if (fieldType == "Char")
                return Char;
            if (fieldType == "Byte")
                return Byte;
            if (fieldType == "Short")
                return Short;
            if (fieldType == "Int")
                return Int;
            if (fieldType == "Long")
                return Long;
            if (fieldType == "UByte")
                return UByte;
            if (fieldType == "UShort")
                return UShort;
            if (fieldType == "UInt")
                return UInt;
            if (fieldType == "ULong")
                return ULong;
            if (fieldType == "Vector2")
                return Vector2;
            if (fieldType == "Vector3")
                return Vector3;
            if (fieldType == "Vector4")
                return Vector4;
            if (fieldType == "Entity")
                return Entity;

            OLO_CORE_ASSERT(false, "Unknown ScriptFieldType");
            return None;
        }
    } // namespace Utils
} // namespace OloEngine
