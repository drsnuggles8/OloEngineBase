#include "OloEnginePCH.h"
#include "LuaScriptEngine.h"
#include "LuaScriptGlue.h"
#include "OloEngine/Core/FileSystem.h"

#include "OloEngine/Networking/RPC/RpcRegistry.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scripting/ScriptError.h"

#define SOL_ALL_SAFETIES_ON 1
#include <sol/sol.hpp>
#include "lstate.h"
#include "setjmp.h"

#include <optional>
#include <unordered_map>

namespace OloEngine
{
    struct LuaScriptEngineData
    {
        sol::state* LuaState = nullptr;
        Scene* SceneContext = nullptr;

        // Per-entity script instance: UUID → table returned by dofile
        std::unordered_map<u64, sol::table> EntityScriptInstances;
    };

    static LuaScriptEngineData s_LuaData;

    namespace Scripting
    {
        [[nodiscard("Store this!")]] sol::state* GetState()
        {
            return s_LuaData.LuaState;
        }
    } // namespace Scripting

    static jmp_buf s_LuaPanicJump;

    static int Lua_AtPanicHandler(lua_State*)
    {
        ::longjmp(s_LuaPanicJump, 1);
    }

    void LuaScriptEngine::Init()
    {
        OLO_PROFILE_FUNCTION();
        // Once per process: a second Init would leak the first state and every
        // script table in it. Harnesses that start Lua for more than one
        // fixture (#1559) may call it freely.
        if (s_LuaData.LuaState != nullptr)
        {
            return;
        }
        OLO_CORE_TRACE("[LuaScriptEngine] Initializing.");

        s_LuaData.LuaState = new sol::state();
        s_LuaData.LuaState->open_libraries(sol::lib::base, sol::lib::math, sol::lib::string, sol::lib::table);

        lua_State* L = s_LuaData.LuaState->lua_state();
        L->l_G->panic = [](lua_State*)
        {
            OLO_CORE_CRITICAL("[ScriptEngine] PANIC!!! We should never reach this line!");
            return 0;
        };

        ::lua_atpanic(L, &Lua_AtPanicHandler);

        LuaScriptGlue::RegisterAllTypes();
    }

    void LuaScriptEngine::Shutdown()
    {
        OLO_CORE_TRACE("[LuaScriptEngine] Shutting down.");

        s_LuaData.EntityScriptInstances.clear();
        s_LuaData.SceneContext = nullptr;

        // Drop RPC handlers the Lua VM owns BEFORE the state dies. A registered
        // handler is a std::function capturing a sol::protected_function; left in
        // the process-wide registry it would outlive its sol::state, and the next
        // incoming RPC would call into freed VM memory.
        RpcRegistry::ClearOwnedBy(ERpcOwner::Lua);

        delete s_LuaData.LuaState;
        s_LuaData.LuaState = nullptr;
    }

    void LuaScriptEngine::LoadEntityScript(const std::string& file)
    {
        OLO_CORE_TRACE("[LuaScriptEngine] Running file {0}", file);

        sol::load_result loadResult = s_LuaData.LuaState->load_file(file);
        if (!loadResult.valid())
        {
            sol::error error = loadResult;
            OLO_CORE_ERROR("[LuaScriptEngine] Lua error: {0}", error.what());
        }
        else
        {
            sol::protected_function_result functionResult = loadResult();
            if (!functionResult.valid())
            {
                sol::error error = functionResult;
                OLO_CORE_ERROR("[LuaScriptEngine] Lua error: {0}", error.what());
            }
        }
    }

    void LuaScriptEngine::ExecuteScript(const std::string& file)
    {
        LoadEntityScript(file);
    }

    void LuaScriptEngine::LoadScript(const std::string& file)
    {
        LoadEntityScript(file);
    }

    void LuaScriptEngine::OnRuntimeStart(Scene* scene)
    {
        s_LuaData.SceneContext = scene;
        s_LuaData.EntityScriptInstances.clear();

        // Expose the scene context to the Lua state for Scene table APIs
        auto& lua = *s_LuaData.LuaState;
        lua["__scene_context"] = scene;
    }

    void LuaScriptEngine::OnRuntimeStop()
    {
        // A GOAP agent authored from Lua (goap:AddAction{...}) stores the
        // perform/onEnter/isUsable callbacks as sol::protected_functions inside
        // GoapAgentComponent::RuntimeAgent — an engine object that lives on the
        // scene, not in EntityScriptInstances. Release those agents now, while
        // the Lua state is still alive, so their captured references unref here
        // instead of when the component is destroyed later (which can happen
        // after lua_close — e.g. closing the editor mid-play — and crashes in
        // luaL_unref). The agent is rebuilt by the script's OnCreate on the next
        // runtime start, exactly like the per-entity script tables cleared below.
        if (s_LuaData.SceneContext)
        {
            auto view = s_LuaData.SceneContext->GetAllEntitiesWith<GoapAgentComponent>();
            for (const auto e : view)
                view.get<GoapAgentComponent>(e).RuntimeAgent = nullptr;
        }

        s_LuaData.EntityScriptInstances.clear();
        s_LuaData.SceneContext = nullptr;

        auto& lua = *s_LuaData.LuaState;
        lua["__scene_context"] = sol::nil;
    }

    TArray<UUID> LuaScriptEngine::GetEntityInstanceIDs()
    {
        TArray<UUID> ids;
        ids.Reserve(static_cast<i32>(s_LuaData.EntityScriptInstances.size()));
        for (const auto& [id, instance] : s_LuaData.EntityScriptInstances)
            ids.Add(UUID(id));
        return ids;
    }

    void LuaScriptEngine::OnCreateEntity(Entity entity, const std::string& scriptFile)
    {
        if (!s_LuaData.LuaState || scriptFile.empty())
            return;

        auto& lua = *s_LuaData.LuaState;
        auto entityID = static_cast<u64>(entity.GetUUID());
        auto* scene = entity.GetScene();
        const auto source = entity.HasComponent<LuaScriptComponent>()
                                ? std::optional(entity.GetComponent<LuaScriptComponent>().ScriptFile)
                                : std::nullopt;

        // Load the script file — it should return a table
        sol::load_result loadResult = lua.load_file(scriptFile);
        if (!loadResult.valid())
        {
            sol::error error = loadResult;
            OLO_CORE_ERROR("[LuaScriptEngine] Failed to load '{}': {}", scriptFile, error.what());
            ScriptErrorBuffer::Get().Push(
                ScriptError{ ScriptError::Language::Lua, scriptFile, entityID, std::string("load: ") + error.what(), std::string{}, 0.0 });
            return;
        }

        sol::protected_function_result result = loadResult();
        if (!result.valid())
        {
            sol::error error = result;
            OLO_CORE_ERROR("[LuaScriptEngine] Error executing '{}': {}", scriptFile, error.what());
            ScriptErrorBuffer::Get().Push(
                ScriptError{ ScriptError::Language::Lua, scriptFile, entityID, std::string("exec: ") + error.what(), std::string{}, 0.0 });
            return;
        }

        // Expect the script to return a table
        if (result.get_type() != sol::type::table)
        {
            OLO_CORE_WARN("[LuaScriptEngine] Script '{}' did not return a table — lifecycle callbacks will not work", scriptFile);
            return;
        }

        sol::table scriptTable = result;

        // Call OnCreate if it exists — store instance only on success so
        // half-initialised scripts don't receive OnUpdate.
        if (sol::optional<sol::protected_function> onCreate = scriptTable["OnCreate"]; onCreate)
        {
            sol::protected_function_result createResult = onCreate.value()(entityID);
            if (!createResult.valid())
            {
                sol::error error = createResult;
                OLO_CORE_ERROR("[LuaScriptEngine] OnCreate error for entity {}: {}", entityID, error.what());
                ScriptErrorBuffer::Get().Push(
                    ScriptError{ ScriptError::Language::Lua, scriptFile, entityID, std::string("OnCreate: ") + error.what(), std::string{}, 0.0 });
                return;
            }
        }

        // OnCreate may replace this registry with a checkpoint. The nested
        // startup owns a changed binding, and a removed actor has no instance.
        const auto restored = scene->TryGetEntityWithUUID(UUID(entityID));
        if (restored && (!source || (restored->HasComponent<LuaScriptComponent>() &&
                                     FileSystem::SameSourcePath(restored->GetComponent<LuaScriptComponent>().ScriptFile, *source))))
            s_LuaData.EntityScriptInstances[entityID] = scriptTable;
    }

    void LuaScriptEngine::OnUpdateEntity(Entity entity, f32 ts)
    {
        OLO_PROFILE_FUNCTION();
        auto entityID = static_cast<u64>(entity.GetUUID());
        if (auto const it = s_LuaData.EntityScriptInstances.find(entityID); it != s_LuaData.EntityScriptInstances.end())
        {
            sol::optional<sol::protected_function> onUpdate = it->second["OnUpdate"];
            if (onUpdate)
            {
                sol::protected_function_result result = onUpdate.value()(entityID, ts);
                if (!result.valid())
                {
                    sol::error error = result;
                    OLO_CORE_ERROR("[LuaScriptEngine] OnUpdate error for entity {}: {}", entityID, error.what());
                    const std::string scriptName = entity.HasComponent<LuaScriptComponent>()
                                                       ? entity.GetComponent<LuaScriptComponent>().ScriptFile
                                                       : std::string{};
                    ScriptErrorBuffer::Get().Push(
                        ScriptError{ ScriptError::Language::Lua, scriptName, entityID, std::string("OnUpdate: ") + error.what(), std::string{}, 0.0 });
                }
            }
        }
    }

    void LuaScriptEngine::OnDestroyEntity(Entity entity)
    {
        auto entityID = static_cast<u64>(entity.GetUUID());
        if (auto const it = s_LuaData.EntityScriptInstances.find(entityID); it != s_LuaData.EntityScriptInstances.end())
        {
            // Extract and erase before calling OnDestroy so a re-entrant
            // DestroyEntity (from within the Lua callback) cannot invalidate
            // the iterator.
            sol::table scriptTable = std::move(it->second);
            s_LuaData.EntityScriptInstances.erase(it);

            sol::optional<sol::protected_function> onDestroy = scriptTable["OnDestroy"];
            if (onDestroy)
            {
                sol::protected_function_result result = onDestroy.value()(entityID);
                if (!result.valid())
                {
                    sol::error error = result;
                    OLO_CORE_ERROR("[LuaScriptEngine] OnDestroy error for entity {}: {}", entityID, error.what());
                    const std::string scriptName = entity.HasComponent<LuaScriptComponent>()
                                                       ? entity.GetComponent<LuaScriptComponent>().ScriptFile
                                                       : std::string{};
                    ScriptErrorBuffer::Get().Push(
                        ScriptError{ ScriptError::Language::Lua, scriptName, entityID, std::string("OnDestroy: ") + error.what(), std::string{}, 0.0 });
                }
            }
        }
    }
} // namespace OloEngine
