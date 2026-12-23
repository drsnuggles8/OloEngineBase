#include "OloEnginePCH.h"
#include "ScriptGlue.h"
#include "OloEngine/Scripting/VisualScript/VisualScriptSystem.h"
#include "ScriptEngine.h"

#if OLO_ENABLE_CSHARP_SCRIPTING

#include "OloEngine/Core/UUID.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Core/KeyCodes.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/UTF8.h"
#include "OloEngine/Core/UserSettings.h"
#include "OloEngine/Core/InputActionManager.h"
#include "OloEngine/Core/Gamepad.h"
#include "OloEngine/Core/GamepadManager.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Terrain/GroundMark.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Streaming/SceneStreamer.h"
#include "OloEngine/Video/VideoSystem.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Renderer2D.h"
#include "OloEngine/Renderer/ShaderGraph/ShaderGraphAsset.h"
#include "OloEngine/Networking/Core/NetworkManager.h"
#include "OloEngine/Dialogue/DialogueSystem.h"
#include "OloEngine/Dialogue/DialogueVariables.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/Localization/LocalizationManager.h"
#include "OloEngine/Localization/TextFormatter.h"
#include "OloEngine/Animation/AnimationGraphComponent.h"
#include "OloEngine/Animation/IKTargetComponent.h"
#include "OloEngine/Animation/AnimatedMeshComponents.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>
#include "OloEngine/UI/UITextLayout.h"
#include "OloEngine/Animation/MorphTargets/FacialExpressionLibrary.h"
#include "OloEngine/AI/AIComponents.h"
#include "OloEngine/Gameplay/Inventory/InventoryComponents.h"
#include "OloEngine/Gameplay/Inventory/InventorySystem.h"
#include "OloEngine/Gameplay/Inventory/ItemDatabase.h"
#include "OloEngine/Gameplay/Quest/QuestComponents.h"
#include "OloEngine/Gameplay/Quest/QuestDatabase.h"
#include "OloEngine/Gameplay/Quest/QuestSystem.h"
#include "OloEngine/Gameplay/Abilities/AbilityComponents.h"
#include "OloEngine/Gameplay/Abilities/GameplayAbilitySystem.h"
#include "OloEngine/Gameplay/Abilities/Damage/DamageCalculation.h"
#include "OloEngine/Gameplay/Abilities/Damage/DamageEvent.h"
#include "OloEngine/Gameplay/Progression/ProgressionComponents.h"
#include "OloEngine/Gameplay/Progression/ProgressionSystem.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraRig.h"
#include "OloEngine/Physics3D/SceneQueries.h"
#include "OloEngine/Physics3D/JoltScene.h"
#include "OloEngine/Physics3D/Physics3DScriptApi.h"
#include "OloEngine/Audio/AudioEvents/AudioPlayback.h"
#include "OloEngine/Audio/AudioEvents/CommandID.h"
#include "OloEngine/Audio/SoundGraph/SoundGraphSound.h"

#include <mono/metadata/appdomain.h>
#include <mono/metadata/class.h>
#include <mono/metadata/object.h>
#include <mono/metadata/reflection.h>

#include <box2d/box2d.h>

namespace OloEngine
{

    namespace Utils
    {
        std::string MonoStringToString(MonoString* string)
        {
            char* cStr = ::mono_string_to_utf8(string);
            std::string str(cStr);
            ::mono_free(cStr);
            return str;
        }
    } // namespace Utils

    static std::unordered_map<MonoType*, std::function<bool(Entity)>> s_EntityHasComponentFuncs;

#define OLO_ADD_INTERNAL_CALL(Name) mono_add_internal_call("OloEngine.InternalCalls::" #Name, Name)

    static void NativeLog(MonoString* string, int parameter)
    {
        std::string str = Utils::MonoStringToString(string);
        std::cout << str << ", " << parameter << "\n";
    }

    static void Log_LogMessage(i32 level, MonoString* message)
    {
        std::string msg = Utils::MonoStringToString(message);
        switch (level)
        {
            case 0:
                OLO_TRACE("{}", msg);
                break;
            case 1:
                OLO_INFO("{}", msg);
                break;
            case 2:
                OLO_WARN("{}", msg);
                break;
            case 3:
                OLO_ERROR("{}", msg);
                break;
            default:
                OLO_INFO("{}", msg);
                break;
        }
    }

    static void NativeLog_Vector(glm::vec3 const* parameter, glm::vec3* outResult)
    {
        OLO_CORE_WARN("Value: {0}", *parameter);
        *outResult = glm::normalize(*parameter);
    }

    [[nodiscard("Store this!")]] static f32 NativeLog_VectorDot(glm::vec3 const* parameter)
    {
        OLO_CORE_WARN("Value: {0}", *parameter);
        return glm::dot(*parameter, *parameter);
    }

    static MonoObject* GetScriptInstance(UUID entityID)
    {
        return ScriptEngine::GetManagedInstance(entityID);
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Entity /////////////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    Entity GetEntity(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene, "ScriptGlue::GetEntity - no active scene context");
        return scene->GetEntityByUUID(entityID);
    }

    static bool Entity_HasComponent(UUID entityID, MonoReflectionType* componentType)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);

        // Resolve tolerantly rather than through GetEntityByUUID, which asserts
        // (and in Release reads through a FindChecked) on an unknown UUID. A
        // script legitimately holds handles that no longer resolve — one
        // another script destroyed, or one from a spawn this tick that has not
        // been drained yet (issue #643). "Does this entity have component T?"
        // has a correct answer for those: no.
        auto entityOpt = scene->TryGetEntityWithUUID(entityID);
        if (!entityOpt)
            return false;

        MonoType* managedType = ::mono_reflection_type_get_type(componentType);
        OLO_CORE_ASSERT(s_EntityHasComponentFuncs.contains(managedType));
        return s_EntityHasComponentFuncs.at(managedType)(*entityOpt);
    }

    static bool Entity_IsValid(UUID entityID)
    {
        const Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        // The script-facing (logical) answer, not the raw registry one: a
        // handle from a same-tick Instantiate is already valid even though the
        // entity materialises at the next drain, and a handle a script has
        // already asked to destroy is already invalid (issue #643).
        return scene->IsEntityLiveForScripts(entityID);
    }

    // ── Visual scripting bridge (issue #634) ────────────────────────────────
    // The script -> graph half of AC#6. Values cross the boundary as strings so
    // one pair of internal calls covers every PinType; VisualScript::PinValue
    // coerces on the way in, exactly as it does for a YAML-authored default.
    static void VisualScript_SendEvent(u64 targetEntityID, MonoString* name, MonoString* payload)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        auto* system = scene ? scene->GetVisualScripts() : nullptr;
        if (system == nullptr || name == nullptr)
        {
            return;
        }

        char* nameCStr = mono_string_to_utf8(name);
        char* payloadCStr = payload != nullptr ? mono_string_to_utf8(payload) : nullptr;
        // Queued, never dispatched inline: a C# OnUpdate runs inside
        // Scene::UpdateScripts' entity-view walk (issue #643's hazard).
        system->QueueCustomEvent(nameCStr,
                                 VisualScript::PinValue::MakeString(payloadCStr != nullptr ? payloadCStr : ""),
                                 UUID(targetEntityID), UUID(0));
        mono_free(nameCStr);
        if (payloadCStr != nullptr)
        {
            mono_free(payloadCStr);
        }
    }

    static MonoString* VisualScript_GetVariable(u64 entityID, MonoString* name)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        auto* system = scene ? scene->GetVisualScripts() : nullptr;
        if (system == nullptr || name == nullptr)
        {
            return nullptr;
        }

        char* nameCStr = mono_string_to_utf8(name);
        VisualScript::PinValue value;
        const bool found = system->TryGetVariable(UUID(entityID), nameCStr, value);
        mono_free(nameCStr);
        // null (not "") distinguishes "no such variable" from an empty string
        // variable — the C# wrapper turns it into a bool-returning TryGet.
        return found ? ScriptEngine::CreateString(value.ToStorageString().c_str()) : nullptr;
    }

    static bool VisualScript_SetVariable(u64 entityID, MonoString* name, MonoString* value)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        auto* system = scene ? scene->GetVisualScripts() : nullptr;
        if (system == nullptr || name == nullptr || value == nullptr)
        {
            return false;
        }

        char* nameCStr = mono_string_to_utf8(name);
        char* valueCStr = mono_string_to_utf8(value);
        // Written as a String; VisualScriptInstance::SetVariable converts to the
        // variable's declared type and rejects a non-finite result.
        const bool ok = system->SetVariable(UUID(entityID), nameCStr, VisualScript::PinValue::MakeString(valueCStr));
        mono_free(nameCStr);
        mono_free(valueCStr);
        return ok;
    }

    static u64 Entity_FindEntityByName(MonoString* name)
    {
        if (!name)
        {
            return 0;
        }
        char* nameCStr = mono_string_to_utf8(name);

        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->FindEntityByName(nameCStr);
        mono_free(nameCStr);

        if (!entity)
        {
            return 0;
        }

        return entity.GetUUID();
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Runtime spawning (issue #643) //////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////
    //
    // All three are DEFERRED — see the ScriptCreateEntity block in Scene.h. The
    // spawn calls return the new entity's UUID synchronously (pre-allocated),
    // but the entity itself materialises at the next drain inside the Scripts
    // scheduler node. That is why the spawn transform is an argument rather
    // than something the caller pokes in afterwards: there is no entity to poke
    // until the drain, so a `Instantiate(...)` followed by `e.Translation = x`
    // would silently write to nothing.

    static u64 Scene_CreateEntity(MonoString* name, glm::vec3 const* translation)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
        {
            OLO_CORE_WARN("[ScriptGlue] Scene_CreateEntity called with no active scene context.");
            return 0;
        }

        std::string nameStr = name ? Utils::MonoStringToString(name) : std::string{};
        const glm::vec3 pos = translation ? *translation : glm::vec3(0.0f);
        return scene->ScriptCreateEntity(nameStr, pos);
    }

    static u64 Scene_InstantiatePrefab(u64 prefabHandle, glm::vec3 const* translation,
                                       glm::vec3 const* rotation, glm::vec3 const* scale)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
        {
            OLO_CORE_WARN("[ScriptGlue] Scene_InstantiatePrefab called with no active scene context.");
            return 0;
        }

        return scene->ScriptInstantiatePrefab(AssetHandle(prefabHandle),
                                              translation ? *translation : glm::vec3(0.0f),
                                              rotation ? *rotation : glm::vec3(0.0f),
                                              scale ? *scale : glm::vec3(1.0f));
    }

    static u64 Scene_CreateBuildBox(u64 id, MonoString* name, const glm::vec3* position,
                                    const glm::vec3* size, const glm::vec4* color, bool runtimeOwned,
                                    const glm::vec3* rotation)
    {
        if (auto* scene = ScriptEngine::GetSceneContext())
        {
            const auto label = name ? Utils::MonoStringToString(name) : std::string{};
            return scene->ScriptCreateBuildBox(UUID(id), label, *position, *size, *color, runtimeOwned, *rotation);
        }
        return 0;
    }

    // A lookup miss is a script-authoring mistake, and the natural way to write
    // that mistake is a per-tick poll — which would emit the same warning every
    // frame forever and bury the log. Warn once per distinct path instead; the
    // first occurrence is the one that carries information.
    static void WarnPrefabPathMissOnce(const std::string& path, const char* reason)
    {
        static std::mutex s_WarnedMutex;
        static std::unordered_set<std::string> s_WarnedPaths;

        {
            std::scoped_lock lock(s_WarnedMutex);
            if (!s_WarnedPaths.insert(path).second)
                return;
        }
        OLO_CORE_WARN("[ScriptGlue] Prefab.FindByPath('{}') {} — returning 0. "
                      "(Further misses on this path are suppressed.)",
                      path, reason);
    }

    // Resolve a project-relative prefab path (e.g. "Prefabs/Projectile.oprefab")
    // to its asset handle. EDITOR-ONLY: the runtime asset manager serves an
    // asset pack keyed by handle and has no path index, so a shipped build
    // returns 0 here. Scripts that must work in both should carry the handle
    // (an authored `ulong` script field, or PrefabComponent.PrefabID) instead.
    static u64 Prefab_FindByPath(MonoString* path)
    {
        if (!path)
            return 0;

        std::string pathStr = Utils::MonoStringToString(path);
        // HasAssetManager first — GetAssetManager asserts when unset. Owning
        // Ref, not a raw pointer: Project::s_AssetManager owns the manager, and
        // As<>() is a dynamic_cast, so a runtime manager yields null here
        // rather than a bad cast.
        Ref<EditorAssetManager> editorManager =
            Project::HasAssetManager() ? Project::GetAssetManager().As<EditorAssetManager>() : nullptr;
        if (!editorManager)
        {
            // De-duplicated like the miss warnings below, and for a stronger
            // reason: in a packed runtime EVERY call lands here, so a script
            // that polls this per tick would repeat the warning every frame for
            // the life of the process.
            WarnPrefabPathMissOnce(pathStr,
                                   "requires the editor asset manager — a packed runtime has no path "
                                   "index, so pass the AssetHandle instead");
            return 0;
        }

        AssetHandle handle = editorManager->GetAssetHandleFromFilePath(pathStr);

        // A path that resolves to some OTHER asset type must not come back as a
        // prefab handle: Scene.Instantiate would accept it, fail deep inside the
        // drain a tick later, and report only "the asset is missing, is not a
        // Prefab, or has no root entity" — with no clue which path produced it.
        // Reject here, where the caller's own path string is still in hand.
        if (handle && editorManager->GetAssetType(handle) != AssetType::Prefab)
        {
            WarnPrefabPathMissOnce(pathStr, "resolves to a non-Prefab asset");
            return 0;
        }
        if (!handle)
            WarnPrefabPathMissOnce(pathStr, "found no asset at that path");
        return handle;
    }

    static void Entity_Destroy(u64 entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
        {
            OLO_CORE_WARN("[ScriptGlue] Entity_Destroy called with no active scene context.");
            return;
        }

        scene->ScriptDestroyEntity(UUID(entityID));
    }

    // Auto-generated property bindings from OLO_PROPERTY() annotations
#include "Generated/ScriptGlueBindings.inl"

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Rigidbody 2D ///////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static void Rigidbody2DComponent_ApplyLinearImpulse(UUID entityID, glm::vec2 const* impulse, glm::vec2 const* point, bool wake)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);

        const auto& rb2d = entity.GetComponent<Rigidbody2DComponent>();
        b2Body_ApplyLinearImpulse(rb2d.RuntimeBody, b2Vec2(impulse->x, impulse->y), b2Vec2(point->x, point->y), wake);
    }

    static void Rigidbody2DComponent_ApplyLinearImpulseToCenter(UUID entityID, glm::vec2 const* impulse, bool wake)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);

        const auto& rb2d = entity.GetComponent<Rigidbody2DComponent>();
        b2Body_ApplyLinearImpulseToCenter(rb2d.RuntimeBody, b2Vec2(impulse->x, impulse->y), wake);
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Audio Source ///////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    void AudioSourceComponent_SetCone(u64 entityID, const f32* coneInnerAngle, const f32* coneOuterAngle, const f32* coneOuterGain)
    {
        auto& component = GetEntity(entityID).GetComponent<AudioSourceComponent>();
        auto& config = component.GetConfig();
        config.ConeInnerAngle = *coneInnerAngle;
        config.ConeOuterAngle = *coneOuterAngle;
        config.ConeOuterGain = *coneOuterGain;
        if (component.Source)
        {
            component.Source->SetCone(config.ConeInnerAngle, config.ConeOuterAngle, config.ConeOuterGain);
        }
    }

    void AudioSourceComponent_IsPlaying(u64 entityID, bool* outIsPlaying)
    {
        const auto& component = GetEntity(entityID).GetComponent<AudioSourceComponent>();
        if (component.GetUseEventSystem() && component.ActiveEventID != 0)
        {
            *outIsPlaying = Audio::AudioPlayback::IsEventActive(component.ActiveEventID);
        }
        else if (component.Source)
        {
            *outIsPlaying = component.Source->IsPlaying();
        }
        else
        {
            *outIsPlaying = false;
        }
    }

    void AudioSourceComponent_Play(u64 entityID)
    {
        auto& component = GetEntity(entityID).GetComponent<AudioSourceComponent>();
        if (component.GetUseEventSystem() && component.GetStartCommandID().IsValid())
        {
            if (component.ActiveEventID != 0)
            {
                Audio::AudioPlayback::StopEvent(component.ActiveEventID);
            }
            component.ActiveEventID = Audio::AudioPlayback::PostTrigger(component.GetStartCommandID(), entityID);
            return;
        }
        if (component.Source)
        {
            component.Source->Play();
        }
    }

    void AudioSourceComponent_Pause(u64 entityID)
    {
        auto& component = GetEntity(entityID).GetComponent<AudioSourceComponent>();
        if (component.GetUseEventSystem() && component.ActiveEventID != 0)
        {
            Audio::AudioPlayback::PauseEvent(component.ActiveEventID);
            return;
        }
        if (component.Source)
        {
            component.Source->Pause();
        }
    }

    void AudioSourceComponent_UnPause(u64 entityID)
    {
        auto& component = GetEntity(entityID).GetComponent<AudioSourceComponent>();
        if (component.GetUseEventSystem() && component.ActiveEventID != 0)
        {
            Audio::AudioPlayback::ResumeEvent(component.ActiveEventID);
            return;
        }
        if (component.Source)
        {
            component.Source->UnPause();
        }
    }

    void AudioSourceComponent_Stop(u64 entityID)
    {
        auto& component = GetEntity(entityID).GetComponent<AudioSourceComponent>();
        if (component.GetUseEventSystem() && component.ActiveEventID != 0)
        {
            Audio::AudioPlayback::StopEvent(component.ActiveEventID);
            component.ActiveEventID = 0;
            return;
        }
        if (component.Source)
        {
            component.Source->Stop();
        }
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Audio Sound Graph //////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    // Sound is allocated by Scene::InitAudioRuntime after the graph compiles. Before that
    // (graph not yet instantiated, or asset failed to compile) the actions silently no-op
    // and IsPlaying returns false — gameplay code can poll without crashing on early-frame
    // calls.
    void AudioSoundGraphComponent_IsPlaying(u64 entityID, bool* outIsPlaying)
    {
        const auto& component = GetEntity(entityID).GetComponent<AudioSoundGraphComponent>();
        *outIsPlaying = component.Sound && component.Sound->IsPlaying();
    }

    void AudioSoundGraphComponent_Play(u64 entityID)
    {
        auto& component = GetEntity(entityID).GetComponent<AudioSoundGraphComponent>();
        if (component.Sound)
            component.Sound->Play();
    }

    void AudioSoundGraphComponent_Stop(u64 entityID)
    {
        auto& component = GetEntity(entityID).GetComponent<AudioSoundGraphComponent>();
        if (component.Sound)
            component.Sound->Stop();
    }

    void AudioSoundGraphComponent_Pause(u64 entityID)
    {
        auto& component = GetEntity(entityID).GetComponent<AudioSoundGraphComponent>();
        if (component.Sound)
            component.Sound->Pause();
    }

    // Three typed SetParameter entry points because Mono cannot dispatch the C++
    // overload set across the P/Invoke boundary by argument type alone. The C# side
    // exposes a single `SetParameter` with overloads that pick the right call.
    static bool AudioSoundGraphComponent_SetParameterFloat(UUID entityID, MonoString* paramName, f32 value)
    {
        if (!paramName)
            return false;
        auto& component = GetEntity(entityID).GetComponent<AudioSoundGraphComponent>();
        char* name = mono_string_to_utf8(paramName);
        bool result = component.SetParameter(std::string(name), value);
        mono_free(name);
        return result;
    }

    static bool AudioSoundGraphComponent_SetParameterInt(UUID entityID, MonoString* paramName, i32 value)
    {
        if (!paramName)
            return false;
        auto& component = GetEntity(entityID).GetComponent<AudioSoundGraphComponent>();
        char* name = mono_string_to_utf8(paramName);
        bool result = component.SetParameter(std::string(name), value);
        mono_free(name);
        return result;
    }

    static bool AudioSoundGraphComponent_SetParameterBool(UUID entityID, MonoString* paramName, bool value)
    {
        if (!paramName)
            return false;
        auto& component = GetEntity(entityID).GetComponent<AudioSoundGraphComponent>();
        char* name = mono_string_to_utf8(paramName);
        bool result = component.SetParameter(std::string(name), value);
        mono_free(name);
        return result;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Video //////////////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static void Video_PlayFullscreen(MonoString* filePath, bool loop)
    {
        if (!filePath)
            return;
        char* path = mono_string_to_utf8(filePath);
        VideoSystem::PlayFullscreen(std::string(path), loop, {});
        mono_free(path);
    }

    static void Video_Stop()
    {
        VideoSystem::StopFullscreen();
    }

    static void Video_Skip()
    {
        VideoSystem::SkipFullscreen();
    }

    static bool Video_IsPlaying()
    {
        return VideoSystem::IsFullscreenPlaying();
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Audio Events ///////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static u64 AudioEvents_PostTrigger(MonoString* eventName, u64 objectID)
    {
        if (!eventName)
        {
            return 0;
        }
        char* name = mono_string_to_utf8(eventName);
        u64 eventID = Audio::AudioPlayback::PostTriggerByName(name, objectID);
        mono_free(name);
        return eventID;
    }

    static void AudioEvents_StopEvent(u64 eventID)
    {
        Audio::AudioPlayback::StopEvent(eventID);
    }

    static void AudioEvents_PauseEvent(u64 eventID)
    {
        Audio::AudioPlayback::PauseEvent(eventID);
    }

    static void AudioEvents_ResumeEvent(u64 eventID)
    {
        Audio::AudioPlayback::ResumeEvent(eventID);
    }

    static void AudioEvents_StopAll()
    {
        Audio::AudioPlayback::StopAll();
    }

    static bool AudioEvents_IsEventActive(u64 eventID)
    {
        return Audio::AudioPlayback::IsEventActive(eventID);
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // UI Components //////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    // --- LightProbeVolumeComponent (hand-written action/query methods) ---

    static void LightProbeVolumeComponent_Dirty(UUID entityID)
    {
        GetEntity(entityID).GetComponent<LightProbeVolumeComponent>().m_Dirty = true;
    }

    static void LightProbeVolumeComponent_GetTotalProbeCount(UUID entityID, i32* out)
    {
        *out = GetEntity(entityID).GetComponent<LightProbeVolumeComponent>().GetTotalProbeCount();
    }

    // --- Scene Wind Settings ---

    static void Scene_GetWindEnabled(bool* out)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        *out = scene->GetWindSettings().Enabled;
    }

    static void Scene_SetWindEnabled(bool const* v)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        scene->GetWindSettings().Enabled = *v;
    }

    static void Scene_GetWindDirection(glm::vec3* out)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        *out = scene->GetWindSettings().Direction;
    }

    static void Scene_SetWindDirection(glm::vec3 const* v)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        scene->GetWindSettings().Direction = *v;
    }

    static void Scene_GetWindSpeed(f32* out)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        *out = scene->GetWindSettings().Speed;
    }

    static void Scene_SetWindSpeed(f32 const* v)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        scene->GetWindSettings().Speed = *v;
    }

    static void Scene_GetWindGustStrength(f32* out)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        *out = scene->GetWindSettings().GustStrength;
    }

    static void Scene_SetWindGustStrength(f32 const* v)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        scene->GetWindSettings().GustStrength = *v;
    }

    static void Scene_GetWindTurbulenceIntensity(f32* out)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        *out = scene->GetWindSettings().TurbulenceIntensity;
    }

    static void Scene_SetWindTurbulenceIntensity(f32 const* v)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        scene->GetWindSettings().TurbulenceIntensity = *v;
    }

    // --- StreamingVolumeComponent (hand-written query methods) ---

    static void StreamingVolumeComponent_GetIsLoaded(UUID entityID, bool* out)
    {
        *out = GetEntity(entityID).GetComponent<StreamingVolumeComponent>().IsLoaded;
    }

    // --- Scene Streaming ---

    static void Scene_LoadRegion(u64 regionId)
    {
        const Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        if (auto* streamer = scene->GetSceneStreamer())
        {
            streamer->LoadRegion(UUID(regionId));
        }
    }

    static void Scene_UnloadRegion(u64 regionId)
    {
        const Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        if (auto* streamer = scene->GetSceneStreamer())
        {
            streamer->UnloadRegion(UUID(regionId));
        }
    }

    static void Scene_GetStreamingEnabled(bool* out)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        *out = scene->GetStreamingSettings().Enabled;
    }

    static void Scene_SetStreamingEnabled(bool const* v)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        scene->GetStreamingSettings().Enabled = *v;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Networking /////////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static bool Network_IsServer()
    {
        return NetworkManager::IsServer();
    }

    static bool Network_IsClient()
    {
        return NetworkManager::IsClient();
    }

    static bool Network_IsConnected()
    {
        return NetworkManager::IsConnected();
    }

    static bool Network_Connect(MonoString* address, u16 port)
    {
        std::string addr = Utils::MonoStringToString(address);
        return NetworkManager::Connect(addr, port);
    }

    static void Network_Disconnect()
    {
        NetworkManager::Disconnect();
    }

    static bool Network_StartServer(u16 port, bool allInterfaces)
    {
        return NetworkManager::StartServer(port, allInterfaces ? ENetworkBindScope::AllInterfaces
                                                               : ENetworkBindScope::Loopback);
    }

    static void Network_StopServer()
    {
        NetworkManager::StopServer();
    }

    static u32 Network_GetLocalClientID()
    {
        return NetworkManager::GetClientDriver().GetLocalClientID();
    }

    static u32 Network_GetCurrentTick()
    {
        return NetworkManager::GetCurrentTick();
    }

    static u64 Network_Spawn(MonoString* archetype, MonoString* name, u32 ownerClientID, i32 authority)
    {
        if (authority < 0 || authority > static_cast<i32>(ENetworkAuthority::Shared))
        {
            OLO_CORE_WARN_TAG("Networking", "Network.Spawn: invalid authority {}", authority);
            return 0;
        }
        // mono_string_to_utf8 returns null for a null MonoString*, and std::string's
        // constructor dereferences it — so `Network.Spawn(null, null, ...)` from C#
        // would crash the process rather than fail.
        if (archetype == nullptr || name == nullptr)
        {
            OLO_CORE_WARN_TAG("Networking", "Network.Spawn: archetype and name must not be null");
            return 0;
        }
        std::string archetypeStr = Utils::MonoStringToString(archetype);
        std::string nameStr = Utils::MonoStringToString(name);
        // Deferred: the id is valid now, the entity materialises at the next
        // network tick. See NetworkManager::SpawnReplicated.
        return NetworkManager::SpawnReplicated(archetypeStr, nameStr, ownerClientID,
                                               static_cast<ENetworkAuthority>(authority));
    }

    static void Network_Despawn(u64 entityID)
    {
        NetworkManager::DespawnReplicated(entityID);
    }

    static void Network_SendInput(u64 entityID, MonoArray* data)
    {
        std::vector<u8> bytes;
        if (data != nullptr)
        {
            const uintptr_t length = mono_array_length(data);
            bytes.reserve(length);
            for (uintptr_t i = 0; i < length; ++i)
            {
                bytes.push_back(mono_array_get(data, u8, i));
            }
        }
        NetworkManager::SendInput(entityID, std::move(bytes));
    }

    // ── RPC ──────────────────────────────────────────────────────────────────
    //
    // A C#-registered RPC's handler lives in managed code (a delegate in
    // OloEngine.Network's dictionary). Native cannot hold that delegate directly,
    // so the descriptor's handler calls back into a single managed dispatcher —
    // OloEngine.Network.DispatchRPC(name, sender, entity, object[]) — which looks
    // the delegate up by name and invokes it. One bridge method, not one per RPC.

    namespace
    {
        // Box one RPC argument into a managed object for the object[] we hand to
        // DispatchRPC. Returns null for an argument whose managed type we cannot
        // resolve, which the C# side sees as a null element rather than a crash.
        MonoObject* BoxRpcArg(MonoDomain* domain, const RpcArg& arg)
        {
            switch (arg.Type)
            {
                case ERpcArgType::Bool:
                {
                    // mono_value_box copies the value, so a local is fine.
                    MonoBoolean value = arg.AsBool ? 1 : 0;
                    return ::mono_value_box(domain, ::mono_get_boolean_class(), &value);
                }
                case ERpcArgType::Int:
                {
                    i64 value = arg.AsInt;
                    return ::mono_value_box(domain, ::mono_get_int64_class(), &value);
                }
                case ERpcArgType::Float:
                {
                    f64 value = arg.AsFloat;
                    return ::mono_value_box(domain, ::mono_get_double_class(), &value);
                }
                case ERpcArgType::String:
                    return reinterpret_cast<MonoObject*>(ScriptEngine::CreateString(arg.AsString.c_str()));
                case ERpcArgType::Vec3:
                {
                    MonoImage* image = ScriptEngine::GetCoreAssemblyImage();
                    if (image == nullptr)
                    {
                        return nullptr;
                    }
                    MonoClass* vectorClass = ::mono_class_from_name(image, "OloEngine", "Vector3");
                    if (vectorClass == nullptr)
                    {
                        return nullptr;
                    }
                    // OloEngine.Vector3 is a plain struct of three floats, matching
                    // glm::vec3's layout — the same assumption every other
                    // Vector3-passing internal call in this file already makes.
                    f32 value[3] = { arg.AsVec3.x, arg.AsVec3.y, arg.AsVec3.z };
                    return ::mono_value_box(domain, vectorClass, value);
                }
                case ERpcArgType::Entity:
                {
                    u64 value = arg.AsEntity;
                    return ::mono_value_box(domain, ::mono_get_uint64_class(), &value);
                }
            }
            return nullptr;
        }

        void DispatchRpcToManaged(const std::string& name, const RpcContext& context, const RpcArgList& args)
        {
            MonoImage* image = ScriptEngine::GetCoreAssemblyImage();
            if (image == nullptr)
            {
                return;
            }

            MonoClass* networkClass = ::mono_class_from_name(image, "OloEngine", "Network");
            if (networkClass == nullptr)
            {
                OLO_CORE_WARN_TAG("Networking", "C# RPC dispatch: OloEngine.Network not found in the core assembly");
                return;
            }

            MonoMethod* dispatch = ::mono_class_get_method_from_name(networkClass, "DispatchRPC", 4);
            if (dispatch == nullptr)
            {
                OLO_CORE_WARN_TAG("Networking", "C# RPC dispatch: OloEngine.Network.DispatchRPC(4) not found");
                return;
            }

            MonoDomain* domain = ::mono_domain_get();
            MonoArray* managedArgs = ::mono_array_new(domain, ::mono_get_object_class(), args.size());
            for (sizet i = 0; i < args.size(); ++i)
            {
                mono_array_setref(managedArgs, i, BoxRpcArg(domain, args[i]));
            }

            MonoString* managedName = ScriptEngine::CreateString(name.c_str());
            u32 sender = context.SenderClientID;
            u64 entity = context.EntityUUID;
            void* params[4] = { managedName, &sender, &entity, managedArgs };

            MonoObject* exception = nullptr;
            ::mono_runtime_invoke(dispatch, nullptr, params, &exception);
            if (exception != nullptr)
            {
                // Report WHAT went wrong, not merely that something did — a bare
                // "an exception occurred" is nearly useless when debugging a script.
                std::string detail = "<no message>";
                if (MonoString* message = ::mono_object_to_string(exception, nullptr); message != nullptr)
                {
                    detail = Utils::MonoStringToString(message);
                }
                OLO_CORE_ERROR("[ScriptEngine] Unhandled exception in C# RPC handler '{}': {}", name, detail);
            }
        }

        [[nodiscard]] std::optional<RpcArg> UnboxRpcArg(MonoObject* object)
        {
            if (object == nullptr)
            {
                return std::nullopt;
            }

            MonoClass* objectClass = ::mono_object_get_class(object);
            if (objectClass == ::mono_get_boolean_class())
            {
                return RpcArg::MakeBool(*static_cast<MonoBoolean*>(::mono_object_unbox(object)) != 0);
            }
            if (objectClass == ::mono_get_int32_class())
            {
                return RpcArg::MakeInt(*static_cast<i32*>(::mono_object_unbox(object)));
            }
            if (objectClass == ::mono_get_uint32_class())
            {
                // Client IDs are u32 on the managed side (Network.LocalClientID), so
                // refusing System.UInt32 would reject the most obvious RPC argument
                // a script has to hand.
                return RpcArg::MakeInt(static_cast<i64>(*static_cast<u32*>(::mono_object_unbox(object))));
            }
            if (objectClass == ::mono_get_int64_class())
            {
                return RpcArg::MakeInt(*static_cast<i64*>(::mono_object_unbox(object)));
            }
            if (objectClass == ::mono_get_uint64_class())
            {
                return RpcArg::MakeEntity(*static_cast<u64*>(::mono_object_unbox(object)));
            }
            // Sanitize non-finite floats exactly as RpcDispatcher::ReadArg does for
            // wire data — a locally-executed RPC never crosses the wire, so without
            // this the same call would deliver NaN locally and 0 remotely.
            // The substitution is silent on the wire, so it is logged here — matching
            // the Lua binding, where the same zero-fill warns. Without it a script
            // that ships a NaN sees the RPC arrive as a perfectly plausible 0 with
            // nothing anywhere to say the value was replaced.
            if (objectClass == ::mono_get_single_class())
            {
                const f64 value = static_cast<f64>(*static_cast<f32*>(::mono_object_unbox(object)));
                if (!std::isfinite(value))
                {
                    OLO_CORE_WARN_TAG("Networking", "RPC number argument is not finite; sending 0");
                    return RpcArg::MakeFloat(0.0);
                }
                return RpcArg::MakeFloat(value);
            }
            if (objectClass == ::mono_get_double_class())
            {
                const f64 value = *static_cast<f64*>(::mono_object_unbox(object));
                if (!std::isfinite(value))
                {
                    OLO_CORE_WARN_TAG("Networking", "RPC number argument is not finite; sending 0");
                    return RpcArg::MakeFloat(0.0);
                }
                return RpcArg::MakeFloat(value);
            }
            if (objectClass == ::mono_get_string_class())
            {
                return RpcArg::MakeString(Utils::MonoStringToString(reinterpret_cast<MonoString*>(object)));
            }

            if (MonoImage* image = ScriptEngine::GetCoreAssemblyImage(); image != nullptr)
            {
                if (MonoClass* vectorClass = ::mono_class_from_name(image, "OloEngine", "Vector3");
                    vectorClass != nullptr && objectClass == vectorClass)
                {
                    const auto* value = static_cast<const f32*>(::mono_object_unbox(object));
                    const bool finite =
                        std::isfinite(value[0]) && std::isfinite(value[1]) && std::isfinite(value[2]);
                    if (!finite)
                    {
                        OLO_CORE_WARN_TAG("Networking", "RPC vec3 argument is not finite; sending (0,0,0)");
                        return RpcArg::MakeVec3(glm::vec3(0.0f));
                    }
                    return RpcArg::MakeVec3({ value[0], value[1], value[2] });
                }
            }

            return std::nullopt;
        }
    } // namespace

    static void Network_RegisterRPC(MonoString* name, i32 target, i32 reliability, bool requiresOwnership)
    {
        if (name == nullptr)
        {
            OLO_CORE_WARN_TAG("Networking", "Network.RegisterRPC: name must not be null");
            return;
        }
        std::string nameStr = Utils::MonoStringToString(name);
        if (nameStr.empty())
        {
            OLO_CORE_WARN_TAG("Networking", "Network.RegisterRPC: empty name");
            return;
        }
        if (target < 0 || target > static_cast<i32>(ERpcTarget::Multicast) || reliability < 0 ||
            reliability > static_cast<i32>(ERpcReliability::Unreliable))
        {
            OLO_CORE_WARN_TAG("Networking", "Network.RegisterRPC('{}'): invalid target/reliability", nameStr);
            return;
        }

        RpcDescriptor descriptor;
        descriptor.Name = nameStr;
        descriptor.Target = static_cast<ERpcTarget>(target);
        descriptor.Reliability = static_cast<ERpcReliability>(reliability);
        descriptor.RequiresOwnership = requiresOwnership;
        // Dropped when the C# app domain is torn down or reloaded — the managed
        // delegate this ultimately calls does not survive it. Scoped to CSharp so a
        // Lua shutdown does not take these with it.
        descriptor.Owner = ERpcOwner::CSharp;
        descriptor.Handler = [nameStr](const RpcContext& context, const RpcArgList& args)
        { DispatchRpcToManaged(nameStr, context, args); };

        NetworkManager::RegisterRPC(std::move(descriptor));
    }

    static bool Network_InvokeRPC(MonoString* name, u64 entityID, MonoArray* args, u32 targetClientID)
    {
        if (name == nullptr)
        {
            OLO_CORE_WARN_TAG("Networking", "Network.InvokeRPC: name must not be null");
            return false;
        }
        std::string nameStr = Utils::MonoStringToString(name);

        RpcArgList marshalled;
        if (args != nullptr)
        {
            const uintptr_t length = mono_array_length(args);
            marshalled.reserve(length);
            for (uintptr_t i = 0; i < length; ++i)
            {
                auto arg = UnboxRpcArg(mono_array_get(args, MonoObject*, i));
                if (!arg.has_value())
                {
                    OLO_CORE_WARN_TAG("Networking",
                                      "Network.InvokeRPC('{}'): argument {} has an unsupported type", nameStr, i);
                    return false;
                }
                marshalled.push_back(std::move(*arg));
            }
        }

        return NetworkManager::InvokeRPC(nameStr, entityID, marshalled, targetClientID);
    }

    // ==========================================================================
    // AnimationGraphComponent
    // ==========================================================================

    static void AnimationGraphComponent_SetFloat(UUID entityID, MonoString* paramName, f32 value)
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (!paramName)
        {
            return;
        }
        if (entity.HasComponent<AnimationGraphComponent>())
        {
            char* name = mono_string_to_utf8(paramName);
            entity.GetComponent<AnimationGraphComponent>().Parameters.SetFloat(name, value);
            mono_free(name);
        }
    }

    static void AnimationGraphComponent_SetBool(UUID entityID, MonoString* paramName, bool value)
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (!paramName)
        {
            return;
        }
        if (entity.HasComponent<AnimationGraphComponent>())
        {
            char* name = mono_string_to_utf8(paramName);
            entity.GetComponent<AnimationGraphComponent>().Parameters.SetBool(name, value);
            mono_free(name);
        }
    }

    static void AnimationGraphComponent_SetInt(UUID entityID, MonoString* paramName, i32 value)
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (!paramName)
        {
            return;
        }
        if (entity.HasComponent<AnimationGraphComponent>())
        {
            char* name = mono_string_to_utf8(paramName);
            entity.GetComponent<AnimationGraphComponent>().Parameters.SetInt(name, value);
            mono_free(name);
        }
    }

    static void AnimationGraphComponent_SetTrigger(UUID entityID, MonoString* paramName)
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (!paramName)
        {
            return;
        }
        if (entity.HasComponent<AnimationGraphComponent>())
        {
            char* name = mono_string_to_utf8(paramName);
            entity.GetComponent<AnimationGraphComponent>().Parameters.SetTrigger(name);
            mono_free(name);
        }
    }

    static f32 AnimationGraphComponent_GetFloat(UUID entityID, MonoString* paramName)
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (!paramName)
        {
            return 0.0f;
        }
        if (entity.HasComponent<AnimationGraphComponent>())
        {
            char* name = mono_string_to_utf8(paramName);
            f32 result = entity.GetComponent<AnimationGraphComponent>().Parameters.GetFloat(name);
            mono_free(name);
            return result;
        }
        return 0.0f;
    }

    static bool AnimationGraphComponent_GetBool(UUID entityID, MonoString* paramName)
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (!paramName)
        {
            return false;
        }
        if (entity.HasComponent<AnimationGraphComponent>())
        {
            char* name = mono_string_to_utf8(paramName);
            bool result = entity.GetComponent<AnimationGraphComponent>().Parameters.GetBool(name);
            mono_free(name);
            return result;
        }
        return false;
    }

    static i32 AnimationGraphComponent_GetInt(UUID entityID, MonoString* paramName)
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (!paramName)
        {
            return 0;
        }
        if (entity.HasComponent<AnimationGraphComponent>())
        {
            char* name = mono_string_to_utf8(paramName);
            i32 result = entity.GetComponent<AnimationGraphComponent>().Parameters.GetInt(name);
            mono_free(name);
            return result;
        }
        return 0;
    }

    static MonoString* AnimationGraphComponent_GetCurrentState(UUID entityID, i32 layerIndex)
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (entity.HasComponent<AnimationGraphComponent>())
        {
            auto& graphComp = entity.GetComponent<AnimationGraphComponent>();
            if (graphComp.RuntimeGraph)
            {
                auto const& stateName = graphComp.RuntimeGraph->GetCurrentStateName(layerIndex);
                return ScriptEngine::CreateString(stateName.c_str());
            }
        }
        return ScriptEngine::CreateString("");
    }

    // ==========================================================================
    // MorphTargetComponent
    // ==========================================================================

    static void MorphTargetComponent_SetWeight(UUID entityID, MonoString* targetName, f32 weight)
    {
        OLO_PROFILE_FUNCTION();

        if (!targetName)
            return;
        auto& component = GetEntity(entityID).GetComponent<MorphTargetComponent>();
        std::string name = Utils::MonoStringToString(targetName);
        component.SetWeight(name, weight);
    }

    static f32 MorphTargetComponent_GetWeight(UUID entityID, MonoString* targetName)
    {
        OLO_PROFILE_FUNCTION();

        if (!targetName)
            return 0.0f;
        const auto& component = GetEntity(entityID).GetComponent<MorphTargetComponent>();
        std::string name = Utils::MonoStringToString(targetName);
        return component.GetWeight(name);
    }

    static void MorphTargetComponent_ResetAll(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();

        auto& component = GetEntity(entityID).GetComponent<MorphTargetComponent>();
        component.ResetAllWeights();
    }

    static i32 MorphTargetComponent_GetTargetCount(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();

        auto& component = GetEntity(entityID).GetComponent<MorphTargetComponent>();
        return component.MorphTargets ? static_cast<i32>(component.MorphTargets->GetTargetCount()) : 0;
    }

    static void MorphTargetComponent_ApplyExpression(UUID entityID, MonoString* expressionName, f32 blend)
    {
        OLO_PROFILE_FUNCTION();

        if (!expressionName)
            return;
        auto& component = GetEntity(entityID).GetComponent<MorphTargetComponent>();
        std::string name = Utils::MonoStringToString(expressionName);
        FacialExpressionLibrary::ApplyExpression(component, name, blend);
    }

    // ==========================================================================
    // SaveGame
    // ==========================================================================

    static i32 SaveGame_Save(MonoString* slotName, MonoString* displayName)
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
        {
            return static_cast<i32>(std::to_underlying(SaveLoadResult::NoActiveScene));
        }
        if (!slotName)
        {
            return static_cast<i32>(std::to_underlying(SaveLoadResult::InvalidInput));
        }
        std::string slot = Utils::MonoStringToString(slotName);
        std::string name = displayName ? Utils::MonoStringToString(displayName) : slot;
        return static_cast<i32>(std::to_underlying(SaveGameManager::Save(*scene, slot, name)));
    }

    static i32 SaveGame_Load(MonoString* slotName)
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
        {
            return static_cast<i32>(std::to_underlying(SaveLoadResult::NoActiveScene));
        }
        if (!slotName)
        {
            return static_cast<i32>(std::to_underlying(SaveLoadResult::InvalidInput));
        }
        std::string slot = Utils::MonoStringToString(slotName);
        return static_cast<i32>(std::to_underlying(SaveGameManager::Load(*scene, slot)));
    }

    static i32 SaveGame_QuickSave()
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
        {
            return static_cast<i32>(std::to_underlying(SaveLoadResult::NoActiveScene));
        }
        return static_cast<i32>(std::to_underlying(SaveGameManager::QuickSave(*scene)));
    }

    static i32 SaveGame_QuickLoad()
    {
        OLO_PROFILE_FUNCTION();

        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
        {
            return static_cast<i32>(std::to_underlying(SaveLoadResult::NoActiveScene));
        }
        return static_cast<i32>(std::to_underlying(SaveGameManager::QuickLoad(*scene)));
    }

    static bool SaveGame_DeleteSave(MonoString* slotName)
    {
        OLO_PROFILE_FUNCTION();

        if (!slotName)
        {
            return false;
        }
        std::string slot = Utils::MonoStringToString(slotName);
        return SaveGameManager::DeleteSave(slot);
    }

    static bool SaveGame_ValidateSave(MonoString* slotName)
    {
        OLO_PROFILE_FUNCTION();

        if (!slotName)
        {
            return false;
        }
        std::string slot = Utils::MonoStringToString(slotName);
        return SaveGameManager::ValidateSave(slot);
    }

    // The last load's failure (#1755, #2001): Success after a load that
    // succeeded or was queued, and a message for the player otherwise.
    static i32 SaveGame_GetLastLoadFailureResult()
    {
        return static_cast<i32>(std::to_underlying(SaveGameManager::GetLastLoadFailure().Result));
    }

    static MonoString* SaveGame_GetLastLoadFailureMessage()
    {
        return ScriptEngine::CreateString(SaveGameManager::GetLastLoadFailure().Message.c_str());
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // MaterialComponent //////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static i32 InstancedMeshComponent_GetInstanceCount(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (!entity.HasComponent<InstancedMeshComponent>())
            return 0;
        return static_cast<i32>(entity.GetComponent<InstancedMeshComponent>().Instances.Num());
    }

    static void InstancedMeshComponent_AddInstance(UUID entityID, glm::vec3* position, glm::vec3* eulerRotation, glm::vec3* scale, glm::vec4* color, f32 custom, i32 instanceEntityID)
    {
        OLO_PROFILE_FUNCTION();
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (!entity.HasComponent<InstancedMeshComponent>())
            return;

        // The same guard the Lua binding has. A non-finite input, or a zero
        // scale component, makes the transform singular; inst.Normal is
        // transpose(inverse(Transform)), so the NaN would go into the instance
        // buffer. And the colour is no longer inert: its rgb multiplies the
        // base colour on every shading path (issue #1691).
        if (!Math::IsFinite(*position) || !Math::IsFinite(*eulerRotation) || !Math::IsFinite(*scale) ||
            !Math::IsFinite(*color) || !std::isfinite(custom))
        {
            OLO_CORE_WARN("[C# InstancedMesh] AddInstance got a non-finite value — ignored");
            return;
        }
        if (std::fpclassify(scale->x) == FP_ZERO || std::fpclassify(scale->y) == FP_ZERO ||
            std::fpclassify(scale->z) == FP_ZERO)
        {
            OLO_CORE_WARN("[C# InstancedMesh] AddInstance got a zero scale component — ignored (the transform would be singular)");
            return;
        }

        InstanceData inst;
        glm::mat4 t = glm::translate(glm::mat4(1.0f), *position);
        glm::mat4 r = glm::toMat4(glm::quat(*eulerRotation));
        glm::mat4 s = glm::scale(glm::mat4(1.0f), *scale);
        inst.Transform = t * r * s;
        inst.InitializePlacement();
        inst.Color = *color;
        inst.Custom = custom;
        inst.EntityID = instanceEntityID;
        entity.GetComponent<InstancedMeshComponent>().Instances.Add(inst);
    }

    static bool InstancedMeshComponent_SetInstanceAnimation(UUID entityID, i32 index, i32 clipIndex, f32 phase)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        auto entity = scene->TryGetEntityWithUUID(entityID);
        return entity && entity->HasComponent<InstancedMeshComponent>() &&
               entity->GetComponent<InstancedMeshComponent>().SetInstanceAnimation(index, clipIndex, phase);
    }

    static void InstancedMeshComponent_ClearInstances(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (entity.HasComponent<InstancedMeshComponent>())
            entity.GetComponent<InstancedMeshComponent>().Instances.Reset();
    }

    static bool InstancedMeshComponent_GetCastShadows(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        return entity.HasComponent<InstancedMeshComponent>() && entity.GetComponent<InstancedMeshComponent>().CastShadows;
    }

    static void InstancedMeshComponent_SetCastShadows(UUID entityID, bool value)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (entity.HasComponent<InstancedMeshComponent>())
            entity.GetComponent<InstancedMeshComponent>().CastShadows = value;
    }

    static u64 MaterialComponent_GetShaderGraphHandle(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        return static_cast<u64>(entity.GetComponent<MaterialComponent>().m_ShaderGraphHandle);
    }

    static void MaterialComponent_SetShaderGraphHandle(UUID entityID, u64 handle)
    {
        OLO_PROFILE_FUNCTION();
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        auto& matComp = entity.GetComponent<MaterialComponent>();

        // Compile and apply the shader graph
        if (handle != 0)
        {
            if (auto graphAsset = AssetManager::GetAsset<ShaderGraphAsset>(handle))
            {
                if (auto shader = graphAsset->CompileToShader("ShaderGraph_" + std::to_string(handle)))
                {
                    matComp.m_ShaderGraphHandle = handle;
                    matComp.m_Material.SetShader(shader);
                }
                else
                {
                    OLO_CORE_WARN("ScriptGlue: ShaderGraph {} failed to compile", handle);
                }
            }
            else
            {
                OLO_CORE_WARN("ScriptGlue: ShaderGraph asset {} not found", handle);
            }
        }
        else
        {
            matComp.m_ShaderGraphHandle = 0;
            matComp.m_Material.SetShader(nullptr);
        }
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // TerrainComponent (hand-written regeneration trigger) //////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    // The scalar gen params (Seed / Octaves / Frequency / RidgeBlend / …) are auto-generated
    // from OLO_PROPERTY annotations into ScriptGlueBindings.inl. Regeneration itself can't be:
    // OLO_PROPERTY only emits field get/set, and re-running generation means dropping the cached
    // runtime data so the next Scene::ProcessScene3DSharedLogic tick rebuilds the height field
    // from the new params. This forwards to TerrainComponent::Regenerate(), reusing the existing
    // rebuild path — no new generation code.
    static void TerrainComponent_Regenerate(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        if (entity.HasComponent<TerrainComponent>())
            entity.GetComponent<TerrainComponent>().Regenerate();
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // ShaderLibrary3D /////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static bool ShaderLibrary3D_LoadShader(MonoString* monoFilepath)
    {
        if (!monoFilepath)
            return false;
        auto const filepath = Utils::MonoStringToString(monoFilepath);
        auto& library = Renderer3D::GetShaderLibrary();
        auto shader = library.Load(filepath);
        return shader != nullptr;
    }

    static bool ShaderLibrary3D_Exists(MonoString* monoName)
    {
        if (!monoName)
            return false;
        auto const name = Utils::MonoStringToString(monoName);
        return Renderer3D::GetShaderLibrary().Exists(name);
    }

    static MonoString* ShaderLibrary3D_GetShaderName(MonoString* monoName)
    {
        if (!monoName)
            return ScriptEngine::CreateString("");
        auto const name = Utils::MonoStringToString(monoName);
        auto& library = Renderer3D::GetShaderLibrary();
        if (!library.Exists(name))
        {
            return ScriptEngine::CreateString("");
        }
        auto shader = library.Get(name);
        return ScriptEngine::CreateString(shader->GetName().c_str());
    }

    static void ShaderLibrary3D_ReloadAll()
    {
        Renderer3D::GetShaderLibrary().ReloadShaders();
    }

    static void ShaderLibrary3D_ReloadShader(MonoString* monoName)
    {
        if (!monoName)
            return;
        auto const name = Utils::MonoStringToString(monoName);
        auto& library = Renderer3D::GetShaderLibrary();
        if (library.Exists(name))
        {
            library.Get(name)->Reload();
        }
    }

    static u32 ShaderLibrary3D_GetShaderCount()
    {
        return Renderer3D::GetShaderLibrary().GetTotalCount();
    }

    // ShaderLibrary2D /////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static bool ShaderLibrary2D_LoadShader(MonoString* monoFilepath)
    {
        if (!monoFilepath)
            return false;
        auto const filepath = Utils::MonoStringToString(monoFilepath);
        auto& library = Renderer2D::GetShaderLibrary();
        auto shader = library.Load(filepath);
        return shader != nullptr;
    }

    static bool ShaderLibrary2D_Exists(MonoString* monoName)
    {
        if (!monoName)
            return false;
        auto const name = Utils::MonoStringToString(monoName);
        return Renderer2D::GetShaderLibrary().Exists(name);
    }

    static MonoString* ShaderLibrary2D_GetShaderName(MonoString* monoName)
    {
        if (!monoName)
            return ScriptEngine::CreateString("");
        auto const name = Utils::MonoStringToString(monoName);
        auto& library = Renderer2D::GetShaderLibrary();
        if (!library.Exists(name))
        {
            return ScriptEngine::CreateString("");
        }
        auto shader = library.Get(name);
        return ScriptEngine::CreateString(shader->GetName().c_str());
    }

    static void ShaderLibrary2D_ReloadAll()
    {
        Renderer2D::GetShaderLibrary().ReloadShaders();
    }

    static void ShaderLibrary2D_ReloadShader(MonoString* monoName)
    {
        if (!monoName)
            return;
        auto const name = Utils::MonoStringToString(monoName);
        auto& library = Renderer2D::GetShaderLibrary();
        if (library.Exists(name))
        {
            library.Get(name)->Reload();
        }
    }

    static u32 ShaderLibrary2D_GetShaderCount()
    {
        return Renderer2D::GetShaderLibrary().GetTotalCount();
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // NavAgentComponent (hand-written action/query methods) //////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static bool NavAgentComponent_HasPath(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<NavAgentComponent>());
        return entity.GetComponent<NavAgentComponent>().m_HasPath;
    }

    // True when the agent has a target it cannot actually reach (no path, or only a
    // partial path to the nearest reachable point). Scripts must poll this in addition
    // to HasPath — a partial path reports HasPath == true while never arriving, so
    // relying on HasPath alone spins forever.
    static bool NavAgentComponent_IsTargetUnreachable(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<NavAgentComponent>());
        return entity.GetComponent<NavAgentComponent>().m_TargetUnreachable;
    }

    static void NavAgentComponent_ClearTarget(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<NavAgentComponent>());
        auto& agent = entity.GetComponent<NavAgentComponent>();
        agent.m_HasTarget = false;
        agent.m_HasPath = false;
        agent.m_PathCorners.Reset();
        agent.m_CurrentCornerIndex = 0;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // UIWorldAnchorComponent /////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static u64 UIWorldAnchorComponent_GetTargetEntity(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<UIWorldAnchorComponent>());
        return static_cast<u64>(entity.GetComponent<UIWorldAnchorComponent>().m_TargetEntity);
    }

    static void UIWorldAnchorComponent_SetTargetEntity(UUID entityID, u64 targetEntityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<UIWorldAnchorComponent>());
        entity.GetComponent<UIWorldAnchorComponent>().m_TargetEntity = UUID(targetEntityID);
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // IKTargetComponent //////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static bool IsFiniteVec3(const glm::vec3& v)
    {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    // Get skeleton bone count for validating indices/chain lengths.
    // Returns 0 if no skeleton is present so callers can guard correctly.
    static u32 GetSkeletonBoneCount(Entity entity)
    {
        if (entity.HasComponent<SkeletonComponent>())
        {
            auto const& skel = entity.GetComponent<SkeletonComponent>();
            if (skel.m_Skeleton)
            {
                return static_cast<u32>(skel.m_Skeleton->m_BoneNames.size());
            }
        }
        return 0u;
    }

    static bool IKTargetComponent_GetAimIKEnabled(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().AimIKEnabled;
    }

    static void IKTargetComponent_SetAimIKEnabled(UUID entityID, bool enabled)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        entity.GetComponent<IKTargetComponent>().AimIKEnabled = enabled;
    }

    static u32 IKTargetComponent_GetAimBoneIndex(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().AimBoneIndex;
    }

    static void IKTargetComponent_SetAimBoneIndex(UUID entityID, u32 index)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        auto boneCount = GetSkeletonBoneCount(entity);
        entity.GetComponent<IKTargetComponent>().AimBoneIndex = (boneCount > 0) ? std::min(index, boneCount - 1) : 0u;
    }

    static void IKTargetComponent_GetAimTarget(UUID entityID, glm::vec3* out)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        *out = entity.GetComponent<IKTargetComponent>().AimTarget;
    }

    static void IKTargetComponent_SetAimTarget(UUID entityID, glm::vec3 const* v)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (IsFiniteVec3(*v))
        {
            entity.GetComponent<IKTargetComponent>().AimTarget = *v;
        }
    }

    static void IKTargetComponent_GetAimAxis(UUID entityID, glm::vec3* out)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        *out = entity.GetComponent<IKTargetComponent>().AimAxis;
    }

    static void IKTargetComponent_SetAimAxis(UUID entityID, glm::vec3 const* v)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (IsFiniteVec3(*v) && glm::length2(*v) > 1e-8f)
        {
            entity.GetComponent<IKTargetComponent>().AimAxis = *v;
        }
    }

    static void IKTargetComponent_GetAimOffset(UUID entityID, glm::vec3* out)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        *out = entity.GetComponent<IKTargetComponent>().AimOffset;
    }

    static void IKTargetComponent_SetAimOffset(UUID entityID, glm::vec3 const* v)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (IsFiniteVec3(*v))
        {
            entity.GetComponent<IKTargetComponent>().AimOffset = *v;
        }
    }

    static void IKTargetComponent_GetAimPoleVector(UUID entityID, glm::vec3* out)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        *out = entity.GetComponent<IKTargetComponent>().AimPoleVector;
    }

    static void IKTargetComponent_SetAimPoleVector(UUID entityID, glm::vec3 const* v)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (IsFiniteVec3(*v) && glm::length2(*v) > 1e-8f)
        {
            entity.GetComponent<IKTargetComponent>().AimPoleVector = *v;
        }
    }

    static u32 IKTargetComponent_GetAimChainLength(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().AimChainLength;
    }

    static void IKTargetComponent_SetAimChainLength(UUID entityID, u32 length)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        entity.GetComponent<IKTargetComponent>().AimChainLength = std::clamp(length, 1u, GetSkeletonBoneCount(entity));
    }

    static f32 IKTargetComponent_GetAimChainFactor(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().AimChainFactor;
    }

    static void IKTargetComponent_SetAimChainFactor(UUID entityID, f32 factor)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (std::isfinite(factor))
        {
            entity.GetComponent<IKTargetComponent>().AimChainFactor = glm::clamp(factor, 0.0f, 1.0f);
        }
    }

    static u64 IKTargetComponent_GetAimTargetEntity(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return static_cast<u64>(entity.GetComponent<IKTargetComponent>().AimTargetEntity);
    }

    static void IKTargetComponent_SetAimTargetEntity(UUID entityID, u64 targetID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        entity.GetComponent<IKTargetComponent>().AimTargetEntity = targetID;
    }

    static f32 IKTargetComponent_GetAimWeight(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().AimWeight;
    }

    static void IKTargetComponent_SetAimWeight(UUID entityID, f32 weight)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (std::isfinite(weight))
        {
            entity.GetComponent<IKTargetComponent>().AimWeight = glm::clamp(weight, 0.0f, 1.0f);
        }
    }

    static bool IKTargetComponent_GetLimbIKEnabled(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().LimbIKEnabled;
    }

    static void IKTargetComponent_SetLimbIKEnabled(UUID entityID, bool enabled)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        entity.GetComponent<IKTargetComponent>().LimbIKEnabled = enabled;
    }

    static u32 IKTargetComponent_GetLimbBoneIndex(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().LimbBoneIndex;
    }

    static void IKTargetComponent_SetLimbBoneIndex(UUID entityID, u32 index)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        auto boneCount = GetSkeletonBoneCount(entity);
        entity.GetComponent<IKTargetComponent>().LimbBoneIndex = (boneCount > 0) ? std::min(index, boneCount - 1) : 0u;
    }

    static void IKTargetComponent_GetLimbTarget(UUID entityID, glm::vec3* out)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        *out = entity.GetComponent<IKTargetComponent>().LimbTarget;
    }

    static void IKTargetComponent_SetLimbTarget(UUID entityID, glm::vec3 const* v)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (IsFiniteVec3(*v))
        {
            entity.GetComponent<IKTargetComponent>().LimbTarget = *v;
        }
    }

    static u32 IKTargetComponent_GetLimbChainLength(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().LimbChainLength;
    }

    static void IKTargetComponent_SetLimbChainLength(UUID entityID, u32 length)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        entity.GetComponent<IKTargetComponent>().LimbChainLength = std::clamp(length, 1u, GetSkeletonBoneCount(entity));
    }

    static u64 IKTargetComponent_GetLimbTargetEntity(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return static_cast<u64>(entity.GetComponent<IKTargetComponent>().LimbTargetEntity);
    }

    static void IKTargetComponent_SetLimbTargetEntity(UUID entityID, u64 targetID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        entity.GetComponent<IKTargetComponent>().LimbTargetEntity = targetID;
    }

    static f32 IKTargetComponent_GetLimbWeight(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().LimbWeight;
    }

    static void IKTargetComponent_SetLimbWeight(UUID entityID, f32 weight)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (std::isfinite(weight))
        {
            entity.GetComponent<IKTargetComponent>().LimbWeight = glm::clamp(weight, 0.0f, 1.0f);
        }
    }

    static bool IKTargetComponent_GetChainIKEnabled(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().ChainIKEnabled;
    }

    static void IKTargetComponent_SetChainIKEnabled(UUID entityID, bool enabled)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        entity.GetComponent<IKTargetComponent>().ChainIKEnabled = enabled;
    }

    static u32 IKTargetComponent_GetChainBoneIndex(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().ChainBoneIndex;
    }

    static void IKTargetComponent_SetChainBoneIndex(UUID entityID, u32 index)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        auto boneCount = GetSkeletonBoneCount(entity);
        entity.GetComponent<IKTargetComponent>().ChainBoneIndex = (boneCount > 0) ? std::min(index, boneCount - 1) : 0u;
    }

    static void IKTargetComponent_GetChainTarget(UUID entityID, glm::vec3* out)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        *out = entity.GetComponent<IKTargetComponent>().ChainTarget;
    }

    static void IKTargetComponent_SetChainTarget(UUID entityID, glm::vec3 const* v)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (IsFiniteVec3(*v))
        {
            entity.GetComponent<IKTargetComponent>().ChainTarget = *v;
        }
    }

    static void IKTargetComponent_GetChainPoleVector(UUID entityID, glm::vec3* out)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        *out = entity.GetComponent<IKTargetComponent>().ChainPoleVector;
    }

    static void IKTargetComponent_SetChainPoleVector(UUID entityID, glm::vec3 const* v)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (IsFiniteVec3(*v))
        {
            entity.GetComponent<IKTargetComponent>().ChainPoleVector = *v;
        }
    }

    static u32 IKTargetComponent_GetChainLength(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().ChainLength;
    }

    static void IKTargetComponent_SetChainLength(UUID entityID, u32 length)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        entity.GetComponent<IKTargetComponent>().ChainLength = std::clamp(length, 2u, std::max(2u, GetSkeletonBoneCount(entity)));
    }

    static u32 IKTargetComponent_GetChainIterations(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().ChainIterations;
    }

    static void IKTargetComponent_SetChainIterations(UUID entityID, u32 iterations)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        entity.GetComponent<IKTargetComponent>().ChainIterations = std::clamp(iterations, 1u, 128u);
    }

    static f32 IKTargetComponent_GetChainTolerance(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().ChainTolerance;
    }

    static void IKTargetComponent_SetChainTolerance(UUID entityID, f32 tolerance)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (std::isfinite(tolerance))
        {
            entity.GetComponent<IKTargetComponent>().ChainTolerance = glm::clamp(tolerance, 0.0f, 10.0f);
        }
    }

    static f32 IKTargetComponent_GetChainWeight(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return entity.GetComponent<IKTargetComponent>().ChainWeight;
    }

    static void IKTargetComponent_SetChainWeight(UUID entityID, f32 weight)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        if (std::isfinite(weight))
        {
            entity.GetComponent<IKTargetComponent>().ChainWeight = glm::clamp(weight, 0.0f, 1.0f);
        }
    }

    static u64 IKTargetComponent_GetChainTargetEntity(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        return static_cast<u64>(entity.GetComponent<IKTargetComponent>().ChainTargetEntity);
    }

    static void IKTargetComponent_SetChainTargetEntity(UUID entityID, u64 targetID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<IKTargetComponent>());
        entity.GetComponent<IKTargetComponent>().ChainTargetEntity = targetID;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Dialogue ///////////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static void DialogueComponent_StartDialogue(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        auto* dialogueSystem = scene->GetDialogueSystem();
        if (dialogueSystem)
            dialogueSystem->StartDialogue(entity);
    }

    static void DialogueComponent_AdvanceDialogue(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        auto* dialogueSystem = scene->GetDialogueSystem();
        if (dialogueSystem)
            dialogueSystem->AdvanceDialogue(entity);
    }

    static void DialogueComponent_SelectChoice(UUID entityID, i32 choiceIndex)
    {
        OLO_PROFILE_FUNCTION();
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        auto* dialogueSystem = scene->GetDialogueSystem();
        if (dialogueSystem)
            dialogueSystem->SelectChoice(entity, choiceIndex);
    }

    static bool DialogueComponent_IsDialogueActive(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        // Another NPC's StartDialogue leaves this one's component Inactive.
        return entity.HasComponent<DialogueStateComponent>() &&
               entity.GetComponent<DialogueStateComponent>().m_State != DialogueState::Inactive;
    }

    static void DialogueComponent_EndDialogue(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        auto* dialogueSystem = scene->GetDialogueSystem();
        if (dialogueSystem)
            dialogueSystem->EndDialogue(entity);
    }

    static u64 DialogueComponent_GetDialogueTree(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        return static_cast<u64>(entity.GetComponent<DialogueComponent>().m_DialogueTree);
    }

    static void DialogueComponent_SetDialogueTree(UUID entityID, u64 handle)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        entity.GetComponent<DialogueComponent>().m_DialogueTree = handle;
    }

    static bool DialogueComponent_GetAutoTrigger(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        return entity.GetComponent<DialogueComponent>().m_AutoTrigger;
    }

    static void DialogueComponent_SetAutoTrigger(UUID entityID, bool value)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        entity.GetComponent<DialogueComponent>().m_AutoTrigger = value;
    }

    static f32 DialogueComponent_GetTriggerRadius(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        return entity.GetComponent<DialogueComponent>().m_TriggerRadius;
    }

    static void DialogueComponent_SetTriggerRadius(UUID entityID, f32 value)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        entity.GetComponent<DialogueComponent>().m_TriggerRadius = value;
    }

    static bool DialogueComponent_GetTriggerOnce(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        return entity.GetComponent<DialogueComponent>().m_TriggerOnce;
    }

    static void DialogueComponent_SetTriggerOnce(UUID entityID, bool value)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        entity.GetComponent<DialogueComponent>().m_TriggerOnce = value;
    }

    static bool DialogueComponent_GetHasTriggered(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        return entity.GetComponent<DialogueComponent>().m_HasTriggered;
    }

    static void DialogueComponent_SetHasTriggered(UUID entityID, bool value)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        Entity entity = scene->GetEntityByUUID(entityID);
        OLO_CORE_ASSERT(entity);
        entity.GetComponent<DialogueComponent>().m_HasTriggered = value;
    }

    static bool DialogueVariables_GetBool(MonoString* key, bool defaultValue)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return defaultValue;
        }
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        return scene->GetDialogueVariables().GetBool(Utils::MonoStringToString(key), defaultValue);
    }

    static void DialogueVariables_SetBool(MonoString* key, bool value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        scene->GetDialogueVariables().SetBool(Utils::MonoStringToString(key), value);
    }

    static i32 DialogueVariables_GetInt(MonoString* key, i32 defaultValue)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return defaultValue;
        }
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        return scene->GetDialogueVariables().GetInt(Utils::MonoStringToString(key), defaultValue);
    }

    static void DialogueVariables_SetInt(MonoString* key, i32 value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        scene->GetDialogueVariables().SetInt(Utils::MonoStringToString(key), value);
    }

    static f32 DialogueVariables_GetFloat(MonoString* key, f32 defaultValue)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return defaultValue;
        }
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        return scene->GetDialogueVariables().GetFloat(Utils::MonoStringToString(key), defaultValue);
    }

    static void DialogueVariables_SetFloat(MonoString* key, f32 value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        scene->GetDialogueVariables().SetFloat(Utils::MonoStringToString(key), value);
    }

    static MonoString* DialogueVariables_GetString(MonoString* key, MonoString* defaultValue)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return defaultValue;
        }
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        std::string result = scene->GetDialogueVariables().GetString(
            Utils::MonoStringToString(key),
            defaultValue ? Utils::MonoStringToString(defaultValue) : "");
        return ScriptEngine::CreateString(result.c_str());
    }

    static void DialogueVariables_SetString(MonoString* key, MonoString* value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        scene->GetDialogueVariables().SetString(
            Utils::MonoStringToString(key),
            value ? Utils::MonoStringToString(value) : "");
    }

    static bool DialogueVariables_Has(MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return false;
        }
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        return scene->GetDialogueVariables().Has(Utils::MonoStringToString(key));
    }

    static void DialogueVariables_Clear()
    {
        OLO_PROFILE_FUNCTION();
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        scene->GetDialogueVariables().Clear();
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static bool Input_IsKeyDown(KeyCode keycode)
    {
        return Input::IsKeyPressed(keycode);
    }

    static bool Input_IsKeyJustPressed(KeyCode keycode)
    {
        return Input::WasKeyPressedSinceScriptTick(keycode);
    }

    static void Input_ConsumeKeyPress(KeyCode keycode)
    {
        Input::ConsumeKeyPress(keycode);
    }

    static bool Input_IsKeyJustReleased(KeyCode keycode)
    {
        return Input::WasKeyReleasedSinceScriptTick(keycode);
    }

    static MonoString* Input_GetTypedText()
    {
        const auto typed = Input::TypedSinceScriptTick();
        if (typed.empty())
            return nullptr;
        std::string text;
        for (u32 codepoint : typed)
            UTF8::EncodeCodepoint(codepoint, text);
        return ScriptEngine::CreateString(text.c_str());
    }

    static void Input_GetMousePosition(glm::vec2* outPosition)
    {
        glm::vec2 raw = Input::GetMousePosition();
        // In the editor the game viewport is an ImGui sub-window; subtract its
        // origin so scripts see coordinates relative to the viewport — matching
        // the size returned by Input_GetWindowSize.
        if (const Scene* scene = ScriptEngine::GetSceneContext(); scene)
        {
            raw -= scene->GetViewportOffset();
        }
        *outPosition = raw;
    }

    static void Input_GetWindowSize(glm::vec2* outSize)
    {
        // Return the game viewport size (not the host window), so scripts
        // normalising mouse coordinates work in both editor PIE and standalone.
        if (const Scene* scene = ScriptEngine::GetSceneContext(); scene && scene->GetViewportWidth() > 0)
        {
            *outSize = { static_cast<f32>(scene->GetViewportWidth()), static_cast<f32>(scene->GetViewportHeight()) };
            return;
        }
        *outSize = glm::vec2(0.0f);
        if (auto* app = Application::TryGet(); app && !app->IsHeadless())
        {
            const auto& window = app->GetWindow();
            *outSize = { static_cast<f32>(window.GetWidth()), static_cast<f32>(window.GetHeight()) };
        }
    }

    static bool Input_IsMouseButtonDown(i32 button)
    {
        return Input::IsMouseButtonPressed(static_cast<MouseCode>(button));
    }

    static void Input_GetMouseScrollDelta(glm::vec2* outDelta)
    {
        *outDelta = Input::GetMouseScrollDelta();
    }

    static double Input_GetMouseScrollYTotal()
    {
        return Input::GetMouseScrollYTotal();
    }

    static bool StrategyCamera_Step(UUID cameraID, StrategyCameraState* state,
                                    StrategyCameraSettings* settings, f32 dt, const StrategyCameraIntent* intent)
    {
        static_assert(sizeof(StrategyCameraState) == 14 * sizeof(f32) + sizeof(u32));
        static_assert(sizeof(StrategyCameraSettings) == 8 * sizeof(f32));
        static_assert(sizeof(StrategyCameraIntent) == 7 * sizeof(f32));

        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene || !scene->GetPhysicsScene() || !std::isfinite(dt) || dt <= 0.0f ||
            !Math::IsFinite(intent->Pan) || !Math::IsFinite(intent->Drag) ||
            !Math::IsFinite(intent->Orbit) || !std::isfinite(intent->LogZoom) ||
            !Math::IsFinite(settings->MinFocus) || !Math::IsFinite(settings->MaxFocus) ||
            glm::any(glm::greaterThan(settings->MinFocus, settings->MaxFocus)) ||
            !std::isfinite(settings->MinDistance) || !std::isfinite(settings->MaxDistance) ||
            settings->MinDistance <= 0.0f || settings->MaxDistance < settings->MinDistance ||
            !std::isfinite(settings->GroundTop) || !std::isfinite(settings->GroundBottom) ||
            settings->GroundTop <= settings->GroundBottom)
        {
            return false;
        }

        auto entity = scene->TryGetEntityWithUUID(cameraID);
        if (!entity || !entity->HasComponent<CameraComponent>() || entity->GetParent())
            return false;

        const SceneCamera& camera = entity->GetComponent<CameraComponent>().Camera;
        if (camera.GetProjectionType() != SceneCamera::ProjectionType::Perspective)
            return false;

        const f32 tangent = std::tan(camera.GetPerspectiveVerticalFOV() * 0.5f);
        const f32 aspect = camera.GetAspectRatio();
        const f32 nearRadius = camera.GetPerspectiveNearClip() *
                               glm::length(glm::vec3(tangent * aspect, tangent, 1.0f));
        if (!std::isfinite(nearRadius) || nearRadius <= 0.0f)
            return false;
        SyncStrategyCameraOrigin(*state, *settings, scene->GetWorldOrigin());
        const auto ground = [&](glm::vec2 xz, f32 radius)
        {
            return QueryStrategyGround(*scene->GetPhysicsScene(), xz, radius, settings->GroundBottom, settings->GroundTop);
        };
        const auto pose = StepStrategyCamera(*state, *settings, dt, *intent, nearRadius, ground);
        auto& transform = entity->GetComponent<TransformComponent>();
        transform.Translation = pose.Position;
        transform.SetRotationEuler(pose.Rotation);
        return true;
    }

    static void Input_SetCursorMode(i32 mode)
    {
        if (mode < static_cast<i32>(CursorMode::Normal) || mode > static_cast<i32>(CursorMode::Locked))
        {
            OLO_CORE_WARN("[ScriptGlue] Input.SetCursorMode: {} is not a CursorMode — ignored", mode);
            return;
        }
        Input::SetCursorMode(static_cast<CursorMode>(mode));
    }

    static i32 Input_GetCursorMode()
    {
        return static_cast<i32>(Input::GetCursorMode());
    }

    static bool Input_IsGamepadButtonPressed(u8 button, i32 gamepadIndex)
    {
        if (button >= Gamepad::ButtonCount)
        {
            return false;
        }
        const auto* gp = GamepadManager::GetGamepad(gamepadIndex);
        return gp && gp->IsButtonPressed(static_cast<GamepadButton>(button));
    }

    static bool Input_IsGamepadButtonJustPressed(u8 button, i32 gamepadIndex)
    {
        if (button >= Gamepad::ButtonCount)
        {
            return false;
        }
        const auto* gp = GamepadManager::GetGamepad(gamepadIndex);
        return gp && gp->WasButtonPressedSinceScriptTick(static_cast<GamepadButton>(button));
    }

    static bool Input_IsGamepadButtonJustReleased(u8 button, i32 gamepadIndex)
    {
        if (button >= Gamepad::ButtonCount)
        {
            return false;
        }
        const auto* gp = GamepadManager::GetGamepad(gamepadIndex);
        return gp && gp->WasButtonReleasedSinceScriptTick(static_cast<GamepadButton>(button));
    }

    static f32 Input_GetGamepadAxis(u8 axis, i32 gamepadIndex)
    {
        if (axis >= Gamepad::AxisCount)
        {
            return 0.0f;
        }
        const auto* gp = GamepadManager::GetGamepad(gamepadIndex);
        return gp ? gp->GetAxis(static_cast<GamepadAxis>(axis)) : 0.0f;
    }

    static void Input_GetGamepadLeftStick(i32 gamepadIndex, glm::vec2* outStick)
    {
        const auto* gp = GamepadManager::GetGamepad(gamepadIndex);
        *outStick = gp ? gp->GetLeftStickDeadzone() : glm::vec2(0.0f);
    }

    static void Input_GetGamepadRightStick(i32 gamepadIndex, glm::vec2* outStick)
    {
        const auto* gp = GamepadManager::GetGamepad(gamepadIndex);
        *outStick = gp ? gp->GetRightStickDeadzone() : glm::vec2(0.0f);
    }

    static bool Input_IsGamepadConnected(i32 gamepadIndex)
    {
        const auto* gp = GamepadManager::GetGamepad(gamepadIndex);
        return gp && gp->IsConnected();
    }

    static i32 Input_GetGamepadConnectedCount()
    {
        return GamepadManager::GetConnectedCount();
    }

    static f32 Input_GetActionAxisValue(MonoString* actionName)
    {
        OLO_PROFILE_FUNCTION();

        if (!actionName)
        {
            return 0.0f;
        }
        char* name = mono_string_to_utf8(actionName);
        f32 result = InputActionManager::GetActionAxisValue(name);
        mono_free(name);
        return result;
    }

    static bool Input_IsActionPressed(MonoString* actionName)
    {
        OLO_PROFILE_FUNCTION();

        if (!actionName)
        {
            return false;
        }
        char* name = mono_string_to_utf8(actionName);
        bool result = InputActionManager::IsActionPressed(name);
        mono_free(name);
        return result;
    }

    static bool Input_IsActionJustPressed(MonoString* actionName)
    {
        OLO_PROFILE_FUNCTION();

        if (!actionName)
        {
            return false;
        }
        char* name = mono_string_to_utf8(actionName);
        bool result = InputActionManager::WasActionPressedSinceScriptTick(name);
        mono_free(name);
        return result;
    }

    static bool Input_IsActionJustReleased(MonoString* actionName)
    {
        OLO_PROFILE_FUNCTION();

        if (!actionName)
        {
            return false;
        }
        char* name = mono_string_to_utf8(actionName);
        bool result = InputActionManager::WasActionReleasedSinceScriptTick(name);
        mono_free(name);
        return result;
    }

    static void Input_SetInputContext(i32 context)
    {
        OLO_PROFILE_FUNCTION();

        InputActionManager::SetInputContext(static_cast<InputContextType>(context));
    }

    static i32 Input_GetInputContext()
    {
        OLO_PROFILE_FUNCTION();

        return static_cast<i32>(InputActionManager::GetInputContext());
    }

    static void Input_PushInputContext(i32 context)
    {
        OLO_PROFILE_FUNCTION();

        InputActionManager::PushContext(static_cast<InputContextType>(context));
    }

    static bool Input_PopInputContext()
    {
        OLO_PROFILE_FUNCTION();

        return InputActionManager::PopContext();
    }

    static i32 Input_GetInputContextDepth()
    {
        OLO_PROFILE_FUNCTION();

        return static_cast<i32>(InputActionManager::GetContextDepth());
    }

    template<typename... Component>
    static void RegisterComponent()
    {
        ([]()
         {
			std::string_view typeName = typeid(Component).name();
			sizet pos = typeName.find_last_of(':');
			std::string_view structName = typeName.substr(pos + 1);
			std::string structNameStr(structName);

			MonoClass* managedClass = ::mono_class_from_name(ScriptEngine::GetCoreAssemblyImage(), "OloEngine", structNameStr.c_str());
			if (!managedClass)
			{
				OLO_CORE_TRACE("No C# binding for component type OloEngine.{} (skipped)", structNameStr);
				return;
			}
			MonoType* managedType = ::mono_class_get_type(managedClass);
			s_EntityHasComponentFuncs[managedType] = [](Entity entity) { return entity.HasComponent<Component>(); }; }(), ...);
    }

    template<typename... Component>
    static void RegisterComponent(ComponentGroup<Component...>)
    {
        s_EntityHasComponentFuncs.clear();
        RegisterComponent<Component...>();
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // BehaviorTreeComponent //////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static void BehaviorTreeComponent_SetBlackboardBool(UUID entityID, MonoString* key, bool value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        entity.GetComponent<BehaviorTreeComponent>().Blackboard.Set(Utils::MonoStringToString(key), value);
    }

    static bool BehaviorTreeComponent_GetBlackboardBool(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        return entity.GetComponent<BehaviorTreeComponent>().Blackboard.Get<bool>(Utils::MonoStringToString(key));
    }

    static void BehaviorTreeComponent_SetBlackboardInt(UUID entityID, MonoString* key, i32 value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        entity.GetComponent<BehaviorTreeComponent>().Blackboard.Set(Utils::MonoStringToString(key), value);
    }

    static i32 BehaviorTreeComponent_GetBlackboardInt(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return 0;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        return entity.GetComponent<BehaviorTreeComponent>().Blackboard.Get<i32>(Utils::MonoStringToString(key));
    }

    static void BehaviorTreeComponent_SetBlackboardFloat(UUID entityID, MonoString* key, f32 value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        entity.GetComponent<BehaviorTreeComponent>().Blackboard.Set(Utils::MonoStringToString(key), value);
    }

    static f32 BehaviorTreeComponent_GetBlackboardFloat(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return 0.0f;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        return entity.GetComponent<BehaviorTreeComponent>().Blackboard.Get<f32>(Utils::MonoStringToString(key));
    }

    static void BehaviorTreeComponent_SetBlackboardString(UUID entityID, MonoString* key, MonoString* value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key || !value)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        entity.GetComponent<BehaviorTreeComponent>().Blackboard.Set(
            Utils::MonoStringToString(key), Utils::MonoStringToString(value));
    }

    static MonoString* BehaviorTreeComponent_GetBlackboardString(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return ScriptEngine::CreateString("");
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        auto val = entity.GetComponent<BehaviorTreeComponent>().Blackboard.Get<std::string>(Utils::MonoStringToString(key));
        return ScriptEngine::CreateString(val.c_str());
    }

    static void BehaviorTreeComponent_SetBlackboardVec3(UUID entityID, MonoString* key, glm::vec3 const* value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        entity.GetComponent<BehaviorTreeComponent>().Blackboard.Set(Utils::MonoStringToString(key), *value);
    }

    static void BehaviorTreeComponent_GetBlackboardVec3(UUID entityID, MonoString* key, glm::vec3* outResult)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            *outResult = {};
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        *outResult = entity.GetComponent<BehaviorTreeComponent>().Blackboard.Get<glm::vec3>(Utils::MonoStringToString(key));
    }

    static void BehaviorTreeComponent_RemoveBlackboardKey(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        entity.GetComponent<BehaviorTreeComponent>().Blackboard.Remove(Utils::MonoStringToString(key));
    }

    static bool BehaviorTreeComponent_HasBlackboardKey(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        return entity.GetComponent<BehaviorTreeComponent>().Blackboard.Has(Utils::MonoStringToString(key));
    }

    static bool BehaviorTreeComponent_IsRunning(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<BehaviorTreeComponent>());
        return entity.GetComponent<BehaviorTreeComponent>().IsRunning;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // StateMachineComponent //////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static void StateMachineComponent_SetBlackboardBool(UUID entityID, MonoString* key, bool value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        entity.GetComponent<StateMachineComponent>().Blackboard.Set(Utils::MonoStringToString(key), value);
    }

    static bool StateMachineComponent_GetBlackboardBool(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        return entity.GetComponent<StateMachineComponent>().Blackboard.Get<bool>(Utils::MonoStringToString(key));
    }

    static void StateMachineComponent_SetBlackboardInt(UUID entityID, MonoString* key, i32 value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        entity.GetComponent<StateMachineComponent>().Blackboard.Set(Utils::MonoStringToString(key), value);
    }

    static i32 StateMachineComponent_GetBlackboardInt(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return 0;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        return entity.GetComponent<StateMachineComponent>().Blackboard.Get<i32>(Utils::MonoStringToString(key));
    }

    static void StateMachineComponent_SetBlackboardFloat(UUID entityID, MonoString* key, f32 value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        entity.GetComponent<StateMachineComponent>().Blackboard.Set(Utils::MonoStringToString(key), value);
    }

    static f32 StateMachineComponent_GetBlackboardFloat(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return 0.0f;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        return entity.GetComponent<StateMachineComponent>().Blackboard.Get<f32>(Utils::MonoStringToString(key));
    }

    static void StateMachineComponent_SetBlackboardString(UUID entityID, MonoString* key, MonoString* value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key || !value)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        entity.GetComponent<StateMachineComponent>().Blackboard.Set(
            Utils::MonoStringToString(key), Utils::MonoStringToString(value));
    }

    static MonoString* StateMachineComponent_GetBlackboardString(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return ScriptEngine::CreateString("");
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        auto val = entity.GetComponent<StateMachineComponent>().Blackboard.Get<std::string>(Utils::MonoStringToString(key));
        return ScriptEngine::CreateString(val.c_str());
    }

    static void StateMachineComponent_SetBlackboardVec3(UUID entityID, MonoString* key, glm::vec3 const* value)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        entity.GetComponent<StateMachineComponent>().Blackboard.Set(Utils::MonoStringToString(key), *value);
    }

    static void StateMachineComponent_GetBlackboardVec3(UUID entityID, MonoString* key, glm::vec3* outResult)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            *outResult = {};
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        *outResult = entity.GetComponent<StateMachineComponent>().Blackboard.Get<glm::vec3>(Utils::MonoStringToString(key));
    }

    static void StateMachineComponent_RemoveBlackboardKey(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        entity.GetComponent<StateMachineComponent>().Blackboard.Remove(Utils::MonoStringToString(key));
    }

    static bool StateMachineComponent_HasBlackboardKey(UUID entityID, MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        return entity.GetComponent<StateMachineComponent>().Blackboard.Has(Utils::MonoStringToString(key));
    }

    static MonoString* StateMachineComponent_GetCurrentState(UUID entityID)
    {
        OLO_PROFILE_FUNCTION();
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        if (auto& smc = entity.GetComponent<StateMachineComponent>(); smc.RuntimeFSM && smc.RuntimeFSM->IsStarted())
        {
            return ScriptEngine::CreateString(smc.RuntimeFSM->GetCurrentStateID().c_str());
        }
        return ScriptEngine::CreateString("");
    }

    static void StateMachineComponent_ForceTransition(UUID entityID, MonoString* stateId)
    {
        OLO_PROFILE_FUNCTION();
        if (!stateId)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<StateMachineComponent>());
        auto& smc = entity.GetComponent<StateMachineComponent>();
        if (smc.RuntimeFSM)
        {
            smc.RuntimeFSM->ForceTransition(Utils::MonoStringToString(stateId), entity, smc.Blackboard);
        }
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Inventory //////////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static bool InventoryComponent_AddItem(UUID entityID, MonoString* itemId, i32 count)
    {
        if (!itemId || count <= 0)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<InventoryComponent>());
        Scene* scene = ScriptEngine::GetSceneContext();
        std::string id = Utils::MonoStringToString(itemId);

        const auto* def = ItemDatabase::Get(id);
        if (!def)
        {
            return false;
        }
        i32 maxStack = std::max(def->MaxStackSize, 1);

        // Split count into multiple instances respecting MaxStackSize.
        // Route through InventorySystem so each successful add publishes ItemAdded.
        i32 remaining = count;
        while (remaining > 0)
        {
            ItemInstance instance;
            instance.InstanceID = UUID();
            instance.ItemDefinitionID = id;
            instance.StackCount = std::min(remaining, maxStack);
            if (!InventorySystem::AddItem(scene, entity, instance))
            {
                return false;
            }
            remaining -= instance.StackCount;
        }
        return true;
    }

    static bool InventoryComponent_RemoveItem(UUID entityID, MonoString* itemId, i32 count)
    {
        if (!itemId || count <= 0)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<InventoryComponent>());
        return InventorySystem::RemoveItemByDefinition(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(itemId), count);
    }

    static bool InventoryComponent_HasItem(UUID entityID, MonoString* itemId, i32 count)
    {
        if (!itemId || count <= 0)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<InventoryComponent>());
        const auto& ic = entity.GetComponent<InventoryComponent>();
        return ic.PlayerInventory.HasItem(Utils::MonoStringToString(itemId), count);
    }

    static i32 InventoryComponent_CountItem(UUID entityID, MonoString* itemId)
    {
        if (!itemId)
        {
            return 0;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<InventoryComponent>());
        const auto& ic = entity.GetComponent<InventoryComponent>();
        return ic.PlayerInventory.CountItem(Utils::MonoStringToString(itemId));
    }

    static i32 InventoryComponent_GetCurrency(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<InventoryComponent>());
        return entity.GetComponent<InventoryComponent>().Currency;
    }

    static void InventoryComponent_SetCurrency(UUID entityID, i32 value)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<InventoryComponent>());
        entity.GetComponent<InventoryComponent>().Currency = value;
    }

    ///////////////////////////////////////////////////////////////////////////
    // Quest //////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////

    static bool QuestJournalComponent_AcceptQuest(UUID entityID, MonoString* questIdStr)
    {
        if (!questIdStr)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        return QuestSystem::AcceptQuest(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(questIdStr));
    }

    static bool QuestJournalComponent_AbandonQuest(UUID entityID, MonoString* questIdStr)
    {
        if (!questIdStr)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        return QuestSystem::AbandonQuest(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(questIdStr));
    }

    static bool QuestJournalComponent_CompleteQuest(UUID entityID, MonoString* questIdStr, MonoString* branchStr)
    {
        if (!questIdStr)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        std::string branch = branchStr ? Utils::MonoStringToString(branchStr) : "";
        return QuestSystem::CompleteQuest(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(questIdStr), branch);
    }

    static bool QuestJournalComponent_IsQuestActive(UUID entityID, MonoString* questIdStr)
    {
        if (!questIdStr)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        return entity.GetComponent<QuestJournalComponent>().Journal.IsQuestActive(Utils::MonoStringToString(questIdStr));
    }

    static bool QuestJournalComponent_HasCompletedQuest(UUID entityID, MonoString* questIdStr)
    {
        if (!questIdStr)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        return entity.GetComponent<QuestJournalComponent>().Journal.HasCompletedQuest(Utils::MonoStringToString(questIdStr));
    }

    static void QuestJournalComponent_IncrementObjective(UUID entityID, MonoString* questIdStr, MonoString* objectiveIdStr, i32 amount)
    {
        if (!questIdStr || !objectiveIdStr)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        QuestSystem::IncrementObjective(ScriptEngine::GetSceneContext(), entity,
                                        Utils::MonoStringToString(questIdStr), Utils::MonoStringToString(objectiveIdStr), amount);
    }

    static void QuestJournalComponent_NotifyKill(UUID entityID, MonoString* targetTagStr)
    {
        if (!targetTagStr)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        QuestSystem::NotifyKill(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(targetTagStr));
    }

    static void QuestJournalComponent_NotifyCollect(UUID entityID, MonoString* itemIdStr, i32 count)
    {
        if (!itemIdStr)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        QuestSystem::NotifyCollect(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(itemIdStr), count);
    }

    static void QuestJournalComponent_NotifyInteract(UUID entityID, MonoString* interactableIdStr)
    {
        if (!interactableIdStr)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        QuestSystem::NotifyInteract(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(interactableIdStr));
    }

    static void QuestJournalComponent_NotifyReachLocation(UUID entityID, MonoString* locationIdStr)
    {
        if (!locationIdStr)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        QuestSystem::NotifyReachLocation(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(locationIdStr));
    }

    static void QuestJournalComponent_SetPlayerLevel(UUID entityID, i32 level)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        entity.GetComponent<QuestJournalComponent>().Journal.SetPlayerLevel(level);
    }

    static i32 QuestJournalComponent_GetPlayerLevel(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        return entity.GetComponent<QuestJournalComponent>().Journal.GetPlayerLevel();
    }

    static void QuestJournalComponent_SetReputation(UUID entityID, MonoString* factionStr, i32 value)
    {
        if (!factionStr)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        entity.GetComponent<QuestJournalComponent>().Journal.SetReputation(Utils::MonoStringToString(factionStr), value);
    }

    static i32 QuestJournalComponent_GetReputation(UUID entityID, MonoString* factionStr)
    {
        if (!factionStr)
        {
            return 0;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        return entity.GetComponent<QuestJournalComponent>().Journal.GetReputation(Utils::MonoStringToString(factionStr));
    }

    static void QuestJournalComponent_SetItemCount(UUID entityID, MonoString* itemStr, i32 count)
    {
        if (!itemStr)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        entity.GetComponent<QuestJournalComponent>().Journal.SetItemCount(Utils::MonoStringToString(itemStr), count);
    }

    static void QuestJournalComponent_SetStat(UUID entityID, MonoString* statStr, i32 value)
    {
        if (!statStr)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        entity.GetComponent<QuestJournalComponent>().Journal.SetStat(Utils::MonoStringToString(statStr), value);
    }

    static void QuestJournalComponent_SetPlayerClass(UUID entityID, MonoString* classStr)
    {
        if (!classStr)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        entity.GetComponent<QuestJournalComponent>().Journal.SetPlayerClass(Utils::MonoStringToString(classStr));
    }

    static void QuestJournalComponent_SetPlayerFaction(UUID entityID, MonoString* factionStr)
    {
        if (!factionStr)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        entity.GetComponent<QuestJournalComponent>().Journal.SetPlayerFaction(Utils::MonoStringToString(factionStr));
    }

    static i32 QuestJournalComponent_GetItemCount(UUID entityID, MonoString* itemStr)
    {
        if (!itemStr)
        {
            return 0;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        return entity.GetComponent<QuestJournalComponent>().Journal.GetItemCount(Utils::MonoStringToString(itemStr));
    }

    static i32 QuestJournalComponent_GetStat(UUID entityID, MonoString* statStr)
    {
        if (!statStr)
        {
            return 0;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        return entity.GetComponent<QuestJournalComponent>().Journal.GetStat(Utils::MonoStringToString(statStr));
    }

    static MonoString* QuestJournalComponent_GetPlayerClass(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        return ScriptEngine::CreateString(entity.GetComponent<QuestJournalComponent>().Journal.GetPlayerClass().c_str());
    }

    static MonoString* QuestJournalComponent_GetPlayerFaction(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<QuestJournalComponent>());
        return ScriptEngine::CreateString(entity.GetComponent<QuestJournalComponent>().Journal.GetPlayerFaction().c_str());
    }

    // AbilityComponent bindings
    static f32 AbilityComponent_GetAttribute(UUID entityID, MonoString* name)
    {
        if (!name)
        {
            return 0.0f;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<AbilityComponent>());
        char* nameStr = mono_string_to_utf8(name);
        f32 result = entity.GetComponent<AbilityComponent>().Attributes.GetBaseValue(nameStr);
        mono_free(nameStr);
        return result;
    }

    static void AbilityComponent_SetAttribute(UUID entityID, MonoString* name, f32 value)
    {
        if (!name)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<AbilityComponent>());
        char* nameStr = mono_string_to_utf8(name);
        entity.GetComponent<AbilityComponent>().Attributes.SetBaseValue(nameStr, value);
        mono_free(nameStr);
    }

    static f32 AbilityComponent_GetCurrentAttribute(UUID entityID, MonoString* name)
    {
        if (!name)
        {
            return 0.0f;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<AbilityComponent>());
        char* nameStr = mono_string_to_utf8(name);
        f32 result = entity.GetComponent<AbilityComponent>().Attributes.GetCurrentValue(nameStr);
        mono_free(nameStr);
        return result;
    }

    static bool AbilityComponent_TryActivateAbility(UUID entityID, MonoString* abilityTag)
    {
        if (!abilityTag)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<AbilityComponent>());
        char* tagStr = mono_string_to_utf8(abilityTag);
        GameplayTag tag(tagStr);
        mono_free(tagStr);

        Scene* scene = ScriptEngine::GetSceneContext();
        return GameplayAbilitySystem::TryActivateAbility(scene, entity, tag);
    }

    static bool AbilityComponent_HasTag(UUID entityID, MonoString* tag)
    {
        if (!tag)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<AbilityComponent>());
        char* tagStr = mono_string_to_utf8(tag);
        bool result = entity.GetComponent<AbilityComponent>().OwnedTags.HasTagExact(GameplayTag(tagStr));
        mono_free(tagStr);
        return result;
    }

    static void AbilityComponent_AddTag(UUID entityID, MonoString* tag)
    {
        if (!tag)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<AbilityComponent>());
        char* tagStr = mono_string_to_utf8(tag);
        entity.GetComponent<AbilityComponent>().OwnedTags.AddTag(GameplayTag(tagStr));
        mono_free(tagStr);
    }

    static void AbilityComponent_RemoveTag(UUID entityID, MonoString* tag)
    {
        if (!tag)
        {
            return;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<AbilityComponent>());
        char* tagStr = mono_string_to_utf8(tag);
        entity.GetComponent<AbilityComponent>().OwnedTags.RemoveTag(GameplayTag(tagStr));
        mono_free(tagStr);
    }

    ///////////////////////////////////////////////////////////////////////////
    // Progression ////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////

    static void ProgressionComponent_GrantExperience(UUID entityID, i32 amount)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        ProgressionSystem::GrantExperience(ScriptEngine::GetSceneContext(), entity, amount);
    }

    static i32 ProgressionComponent_GetLevel(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return entity.GetComponent<ProgressionComponent>().Level;
    }

    static i32 ProgressionComponent_GetXP(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return entity.GetComponent<ProgressionComponent>().CurrentXP;
    }

    static i32 ProgressionComponent_GetXPToNextLevel(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return ProgressionSystem::GetXPToNextLevel(ScriptEngine::GetSceneContext(), entity);
    }

    static i32 ProgressionComponent_GetMaxLevel(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return ProgressionSystem::GetMaxLevel(ScriptEngine::GetSceneContext(), entity);
    }

    static i32 ProgressionComponent_GetAttributePoints(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return entity.GetComponent<ProgressionComponent>().AttributePoints;
    }

    static i32 ProgressionComponent_GetSkillPoints(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return entity.GetComponent<ProgressionComponent>().SkillPoints;
    }

    static bool ProgressionComponent_SpendAttributePoint(UUID entityID, MonoString* attribute, i32 count)
    {
        if (!attribute)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return ProgressionSystem::SpendAttributePoint(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(attribute), count);
    }

    static bool ProgressionComponent_RefundAttributePoint(UUID entityID, MonoString* attribute, i32 count)
    {
        if (!attribute)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return ProgressionSystem::RefundAttributePoint(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(attribute), count);
    }

    static i32 ProgressionComponent_Respec(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return ProgressionSystem::RespecAttributes(ScriptEngine::GetSceneContext(), entity);
    }

    static bool ProgressionComponent_UnlockSkillNode(UUID entityID, MonoString* nodeId)
    {
        if (!nodeId)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return ProgressionSystem::UnlockSkillNode(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(nodeId));
    }

    static bool ProgressionComponent_RefundSkillNode(UUID entityID, MonoString* nodeId)
    {
        if (!nodeId)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return ProgressionSystem::RefundSkillNode(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(nodeId));
    }

    static i32 ProgressionComponent_RespecSkills(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return ProgressionSystem::RespecSkills(ScriptEngine::GetSceneContext(), entity);
    }

    static bool ProgressionComponent_CanUnlockSkillNode(UUID entityID, MonoString* nodeId)
    {
        if (!nodeId)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return ProgressionSystem::CanUnlockSkillNode(ScriptEngine::GetSceneContext(), entity, Utils::MonoStringToString(nodeId));
    }

    static bool ProgressionComponent_IsNodeUnlocked(UUID entityID, MonoString* nodeId)
    {
        if (!nodeId)
        {
            return false;
        }
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return entity.GetComponent<ProgressionComponent>().UnlockedNodes.contains(Utils::MonoStringToString(nodeId));
    }

    static bool ProgressionComponent_InitializeFromClass(UUID entityID, MonoString* classId)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        // An empty class id is valid — it re-initializes from the stored ClassID.
        std::string id = classId ? Utils::MonoStringToString(classId) : "";
        return ProgressionSystem::InitializeFromClass(ScriptEngine::GetSceneContext(), entity, id);
    }

    static MonoString* ProgressionComponent_GetClassID(UUID entityID)
    {
        auto entity = GetEntity(entityID);
        OLO_CORE_ASSERT(entity.HasComponent<ProgressionComponent>());
        return ScriptEngine::CreateString(entity.GetComponent<ProgressionComponent>().ClassID.c_str());
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Physics raycast ////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static bool Physics_Raycast(glm::vec3* origin, glm::vec3* direction, f32 maxDistance,
                                glm::vec3* outHitPosition, glm::vec3* outHitNormal, f32* outDistance, u64* outEntityID)
    {
        // Zero-init out params so managed code never sees garbage on early return
        *outHitPosition = {};
        *outHitNormal = {};
        *outDistance = 0.0f;
        *outEntityID = 0;

        const Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);

        JoltScene* joltScene = scene->GetPhysicsScene();
        if (!joltScene)
        {
            return false;
        }

        RayCastInfo rayInfo(*origin, *direction, maxDistance);
        SceneQueryHit hit;
        if (!joltScene->CastRay(rayInfo, hit))
        {
            return false;
        }

        *outHitPosition = hit.m_Position;
        *outHitNormal = hit.m_Normal;
        *outDistance = hit.m_Distance;
        *outEntityID = static_cast<u64>(hit.m_HitEntity);
        return true;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Camera.ScreenToWorldRay ////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static bool Camera_ScreenToWorldRay(UUID cameraEntityID, glm::vec2* screenPos, glm::vec3* outOrigin, glm::vec3* outDirection)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);

        // One implementation for both languages, from the camera's COMPOSED world
        // transform: the play scenes' cameras ride the dog (#1559), and the local
        // transform cast every ray from beside the origin.
        const auto cameraOpt = scene->TryGetEntityWithUUID(cameraEntityID);
        if (!cameraOpt)
        {
            *outOrigin = glm::vec3(0.0f);
            *outDirection = glm::vec3(0.0f, 0.0f, -1.0f);
            return false;
        }
        return scene->ScreenToWorldRay(*cameraOpt, *screenPos, *outOrigin, *outDirection);
    }

    static bool Camera_RenderedScreenToWorldRay(const glm::vec2* screenPos, glm::vec3* outOrigin, glm::vec3* outDirection)
    {
        const auto* scene = ScriptEngine::GetSceneContext();
        *outOrigin = glm::vec3(0.0f);
        *outDirection = glm::vec3(0.0f, 0.0f, -1.0f);
        return scene && scene->RenderedCameraScreenToWorldRay(*screenPos, *outOrigin, *outDirection);
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Rigidbody 3D, contacts, carry (issue #1559) ////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////
    // Thin: every call is the Physics3DScriptApi one the Lua glue makes, and the
    // result code goes back to managed code as an int (0 = ok).

    static i32 Rigidbody3DComponent_ApplyLinearImpulse(UUID entityID, glm::vec3 const* impulse)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        return static_cast<i32>(Physics3DScriptApi::ApplyLinearImpulse(*scene, entityID, *impulse));
    }

    static i32 Rigidbody3DComponent_GetLinearVelocity(UUID entityID, glm::vec3* outVelocity)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        *outVelocity = glm::vec3(0.0f);
        return static_cast<i32>(Physics3DScriptApi::GetLinearVelocity(*scene, entityID, *outVelocity));
    }

    static i32 Rigidbody3DComponent_SetLinearVelocity(UUID entityID, glm::vec3 const* velocity)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        return static_cast<i32>(Physics3DScriptApi::SetLinearVelocity(*scene, entityID, *velocity));
    }

    static i32 Rigidbody3DComponent_GetAngularVelocity(UUID entityID, glm::vec3* outVelocity)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        *outVelocity = glm::vec3(0.0f);
        return static_cast<i32>(Physics3DScriptApi::GetAngularVelocity(*scene, entityID, *outVelocity));
    }

    static i32 Rigidbody3DComponent_SetAngularVelocity(UUID entityID, glm::vec3 const* velocity)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        return static_cast<i32>(Physics3DScriptApi::SetAngularVelocity(*scene, entityID, *velocity));
    }

    static MonoArray* Physics_GetContacts(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        TArray<UUID> contacts;
        (void)Physics3DScriptApi::GetContacts(*scene, entityID, contacts);
        MonoArray* result = ::mono_array_new(::mono_domain_get(), ::mono_get_uint64_class(), static_cast<uintptr_t>(contacts.Num()));
        for (i32 i = 0; i < contacts.Num(); ++i)
        {
            mono_array_set(result, u64, static_cast<uintptr_t>(i), static_cast<u64>(contacts[i]));
        }
        return result;
    }

    static bool Physics_RaycastPickVolumes(glm::vec3* origin, glm::vec3* direction, f32 maxDistance, glm::vec3* outPosition,
                                           glm::vec3* outNormal, f32* outDistance, u64* outEntityID, MonoString** outRegion,
                                           MonoString** outBone)
    {
        *outPosition = {};
        *outNormal = {};
        *outDistance = 0.0f;
        *outEntityID = 0;
        *outRegion = nullptr;
        *outBone = nullptr;
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        PickVolumeHit hit;
        if (!scene->RaycastPickVolumes(*origin, *direction, maxDistance, hit))
        {
            return false;
        }
        *outPosition = hit.Position;
        *outNormal = hit.Normal;
        *outDistance = hit.Distance;
        *outEntityID = static_cast<u64>(hit.Entity);
        *outRegion = ScriptEngine::CreateString(hit.Region.c_str());
        *outBone = ScriptEngine::CreateString(hit.Bone.c_str());
        return true;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // AnimationStateComponent (issue #1559) — the clip request and the clock, as Lua has them
    ///////////////////////////////////////////////////////////////////////////////////////////

    static AnimationStateComponent* FindAnimationState(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        const auto found = scene->TryGetEntityWithUUID(entityID);
        if (!found)
        {
            return nullptr;
        }
        Entity entity = *found;
        return entity.HasComponent<AnimationStateComponent>() ? &entity.GetComponent<AnimationStateComponent>() : nullptr;
    }

    static void AnimationStateComponent_PlayClip(UUID entityID, MonoString* name, bool loop)
    {
        if (AnimationStateComponent* state = FindAnimationState(entityID); state && name)
        {
            // The same request Lua's PlayClip files; AnimationSystem::ApplyClipRequest consumes it.
            state->m_RequestedClip = Utils::MonoStringToString(name);
            state->m_RequestedLoop = loop;
        }
    }

    static MonoString* AnimationStateComponent_GetCurrentClip(UUID entityID)
    {
        const AnimationStateComponent* state = FindAnimationState(entityID);
        return ScriptEngine::CreateString((state && state->m_CurrentClip) ? state->m_CurrentClip->Name.c_str() : "");
    }

    static f32 AnimationStateComponent_GetCurrentTime(UUID entityID)
    {
        const AnimationStateComponent* state = FindAnimationState(entityID);
        return state ? state->m_CurrentTime : 0.0f;
    }

    static f32 AnimationStateComponent_GetClipDuration(UUID entityID)
    {
        const AnimationStateComponent* state = FindAnimationState(entityID);
        return (state && state->m_CurrentClip) ? state->m_CurrentClip->Duration : 0.0f;
    }

    // The bone of that name in the entity's skeleton, or -1 (issue #1559).
    static i32 SkeletonComponent_GetBoneIndex(UUID entityID, MonoString* name)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        const auto found = scene->TryGetEntityWithUUID(entityID);
        if (!found || name == nullptr)
        {
            return -1;
        }
        Entity entity = *found;
        if (!entity.HasComponent<SkeletonComponent>() || !entity.GetComponent<SkeletonComponent>().m_Skeleton)
        {
            return -1;
        }
        const auto& names = entity.GetComponent<SkeletonComponent>().m_Skeleton->m_BoneNames;
        const auto it = std::ranges::find(names, Utils::MonoStringToString(name));
        return it != names.end() ? static_cast<i32>(std::distance(names.begin(), it)) : -1;
    }

    static i32 Entity_AttachTo(UUID entityID, UUID parentID, MonoString* boneName, glm::vec3 const* localTranslation, glm::vec3 const* localRotation)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        const std::string bone = boneName != nullptr ? Utils::MonoStringToString(boneName) : std::string{};
        return static_cast<i32>(Physics3DScriptApi::AttachTo(*scene, entityID, parentID, bone, *localTranslation, glm::quat(*localRotation)));
    }

    static i32 Entity_AttachInPlace(UUID entityID, UUID parentID, MonoString* boneName)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        const std::string bone = boneName != nullptr ? Utils::MonoStringToString(boneName) : std::string{};
        return static_cast<i32>(Physics3DScriptApi::AttachInPlace(*scene, entityID, parentID, bone));
    }

    static i32 Entity_Detach(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        return static_cast<i32>(Physics3DScriptApi::Detach(*scene, entityID));
    }

    static void Entity_GetWorldTranslation(UUID entityID, glm::vec3* outTranslation)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);
        *outTranslation = glm::vec3(0.0f);
        if (auto entity = scene->TryGetEntityWithUUID(entityID))
        {
            *outTranslation = scene->ComputeWorldPosition(*entity);
        }
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Damage routing (cross-entity) //////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static f32 AbilityComponent_ApplyDamageToTarget(UUID sourceEntityID, UUID targetEntityID,
                                                    f32 rawDamage, MonoString* damageTypeTag, bool isCritical)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);

        Entity source = scene->GetEntityByUUID(sourceEntityID);
        Entity target = scene->GetEntityByUUID(targetEntityID);
        if (!source || !target)
        {
            return 0.0f;
        }

        if (!source.HasComponent<AbilityComponent>() || !target.HasComponent<AbilityComponent>())
        {
            return 0.0f;
        }

        auto const& sourceAC = source.GetComponent<AbilityComponent>();

        DamageEvent event;
        event.Source = source;
        event.Target = target;
        event.RawDamage = rawDamage;
        event.IsCritical = isCritical;
        event.CritMultiplier = sourceAC.Attributes.GetCurrentValue("CritMultiplier");
        if (isCritical && event.CritMultiplier <= 0.0f)
        {
            event.CritMultiplier = 2.0f;
        }

        if (damageTypeTag)
        {
            char* tagStr = mono_string_to_utf8(damageTypeTag);
            event.DamageType = GameplayTag(tagStr);
            mono_free(tagStr);
        }

        // Single damage choke point: calculation, Health base-value write,
        // death-tag flip, EntityKilledEvent, and the kill-XP bounty (issue
        // #635) all live in GameplayAbilitySystem::ApplyDamage.
        return GameplayAbilitySystem::ApplyDamage(scene, event);
    }

    static bool AbilityComponent_TryActivateAbilityOnTarget(UUID casterEntityID, MonoString* abilityTag, UUID targetEntityID)
    {
        if (!abilityTag)
        {
            return false;
        }

        Scene* scene = ScriptEngine::GetSceneContext();
        OLO_CORE_ASSERT(scene);

        Entity caster = scene->GetEntityByUUID(casterEntityID);
        Entity target = scene->GetEntityByUUID(targetEntityID);
        if (!caster || !target)
        {
            return false;
        }

        if (!caster.HasComponent<AbilityComponent>() || !target.HasComponent<AbilityComponent>())
        {
            return false;
        }

        char* tagStr = mono_string_to_utf8(abilityTag);
        GameplayTag tag(tagStr);
        mono_free(tagStr);

        // Activate on the caster (checks cooldowns, costs, tags).
        // TryActivateAbility also applies ActivationEffects to the caster; only
        // the explicit TargetActivationEffects list goes to the target below,
        // and an empty one gives the target nothing (see the Lua mirror).
        if (!GameplayAbilitySystem::TryActivateAbility(scene, caster, tag))
        {
            return false;
        }

        // Apply TargetActivationEffects to the TARGET entity.
        // ActivationEffects were already applied to the caster by TryActivateAbility;
        // only the explicit target-specific effects list goes to the target.
        const auto& casterAC = caster.GetComponent<AbilityComponent>();
        for (const auto& ability : casterAC.Abilities)
        {
            if (ability.Definition.AbilityTag == tag)
            {
                if (!ability.Definition.TargetActivationEffects.empty())
                {
                    auto& targetAC = target.GetComponent<AbilityComponent>();
                    for (auto const& effect : ability.Definition.TargetActivationEffects)
                    {
                        targetAC.ActiveEffects.ApplyEffect(effect, targetAC.OwnedTags, tag);
                    }
                }
                break;
            }
        }

        return true;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Application / Time /////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static f32 Application_GetTimeScale()
    {
        return Application::Get().GetTimeScale();
    }

    static void Application_SetTimeScale(f32 scale)
    {
        Application::Get().SetTimeScale(scale);
    }

    static void Application_QuitGame()
    {
        auto& app = Application::Get();
        if (app.GetSpecification().IsEditor)
        {
            // In the editor, QuitGame() is a no-op — use the Stop button instead.
            OLO_CORE_WARN("[ScriptGlue] Application_QuitGame ignored in editor. "
                          "Use the editor Stop button or call SceneManager.ReloadCurrentScene() to restart.");
            return;
        }

        OLO_CORE_INFO("[ScriptGlue] Application_QuitGame — shutting down (standalone)");
        app.Close();
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // PlayerSettings (UserSettings' interface settings, #1759) ////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static u32 UserSettings_GetInterfaceRevision()
    {
        return UserSettings::InterfaceRevision();
    }

    static MonoString* UserSettings_GetInterfaceTheme()
    {
        return ScriptEngine::CreateString(UserSettings::Get().Interface.Theme.c_str());
    }

    static bool UserSettings_SaveInterfaceTheme(MonoString* theme)
    {
        if (theme)
        {
            // A NUL would end the converted key early and save another theme than asked for.
            const mono_unichar2* chars = mono_string_chars(theme);
            const i32 length = mono_string_length(theme);
            for (i32 i = 0; i < length; ++i)
            {
                if (chars[i] == 0)
                {
                    OLO_CORE_ERROR("[ScriptGlue] PlayerSettings.SaveUiTheme: a theme key cannot contain a NUL character");
                    return false;
                }
            }
        }
        const std::string key = theme ? Utils::MonoStringToString(theme) : std::string{};
        if (key.size() > 64)
        {
            OLO_CORE_ERROR("[ScriptGlue] PlayerSettings.SaveUiTheme: a theme key is at most 64 characters");
            return false;
        }
        if (!UserSettings::IsInstalled())
        {
            // Only OloRuntime keeps player settings. Elsewhere (the editor's Play mode) a script's
            // choice lasts as long as the script keeps it; there is nothing to store, so nothing failed.
            OLO_CORE_INFO("[ScriptGlue] PlayerSettings.SaveUiTheme('{}'): this host keeps no player settings", key);
            return true;
        }
        auto ui = UserSettings::Get().Interface;
        ui.Theme = key;
        return UserSettings::SaveInterface(ui);
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Scene //////////////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static void Scene_ReloadCurrentScene()
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (scene)
        {
            scene->SetPendingReload(true);
        }
    }

    // Runtime scene switching (issue #642). Deferred: the request is recorded
    // here and serviced by the host (OloRuntime's RuntimeLayer, or the editor's
    // Play mode) once the tick has returned — swapping the scene from inside a
    // script callback would destroy the registry the caller is running on.
    // `path` is resolved against the game's scene directory by the host, so a
    // bare name ("Level2") is enough.
    static void Scene_LoadScene(MonoString* path)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
        {
            OLO_CORE_WARN("[ScriptGlue] SceneManager.LoadScene called with no active scene context.");
            return;
        }

        const std::string pathStr = path ? Utils::MonoStringToString(path) : std::string{};
        if (pathStr.empty())
        {
            OLO_CORE_WARN("[ScriptGlue] SceneManager.LoadScene called with an empty path — ignoring.");
            return;
        }

        scene->SetPendingSceneLoad(pathStr);
    }

    static void Scene_LoadSceneFromSave(MonoString* path, MonoString* saveSlot)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
        {
            OLO_CORE_WARN("[ScriptGlue] SceneManager.LoadSceneFromSave called with no active scene context.");
            return;
        }

        const std::string pathStr = path ? Utils::MonoStringToString(path) : std::string{};
        const std::string slotStr = saveSlot ? Utils::MonoStringToString(saveSlot) : std::string{};
        if (pathStr.empty() || slotStr.empty())
        {
            OLO_CORE_WARN("[ScriptGlue] SceneManager.LoadSceneFromSave needs a scene path and save slot — ignoring.");
            return;
        }

        scene->SetPendingSceneLoadFromSave(pathStr, slotStr);
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Localization ///////////////////////////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////

    static MonoString* Localization_Get(MonoString* key)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
            return ScriptEngine::CreateString("");
        const std::string keyStr = Utils::MonoStringToString(key);
        return ScriptEngine::CreateString(LocalizationManager::Get(keyStr).c_str());
    }

    // Format() / FormatPlural() take parameter dictionaries which Mono can't
    // marshal cheaply across the boundary. The managed-side wrapper flattens
    // its Dictionary<string,string> into two MonoArrays (keys + values) of
    // equal length; we zip them back into a ParamMap here.
    static MonoString* Localization_Format(MonoString* key, MonoArray* keys, MonoArray* values)
    {
        OLO_PROFILE_FUNCTION();
        if (!key)
            return ScriptEngine::CreateString("");
        const std::string keyStr = Utils::MonoStringToString(key);

        TextFormatter::ParamMap params;
        if (keys && values)
        {
            const uintptr_t keyCount = mono_array_length(keys);
            const uintptr_t valCount = mono_array_length(values);
            const uintptr_t paired = std::min(keyCount, valCount);
            params.reserve(paired);
            for (uintptr_t i = 0; i < paired; ++i)
            {
                MonoString* k = mono_array_get(keys, MonoString*, i);
                MonoString* v = mono_array_get(values, MonoString*, i);
                if (!k)
                    continue;
                std::string ks = Utils::MonoStringToString(k);
                std::string vs = v ? Utils::MonoStringToString(v) : std::string{};
                params.emplace(std::move(ks), std::move(vs));
            }
        }

        return ScriptEngine::CreateString(LocalizationManager::Format(keyStr, params).c_str());
    }

    static MonoString* Localization_FormatPlural(MonoString* key, MonoString* countParam, i32 count, MonoArray* keys, MonoArray* values)
    {
        OLO_PROFILE_FUNCTION();
        if (!key || !countParam)
            return ScriptEngine::CreateString("");
        const std::string keyStr = Utils::MonoStringToString(key);
        const std::string countParamStr = Utils::MonoStringToString(countParam);

        TextFormatter::ParamMap params;
        if (keys && values)
        {
            const uintptr_t keyCount = mono_array_length(keys);
            const uintptr_t valCount = mono_array_length(values);
            const uintptr_t paired = std::min(keyCount, valCount);
            params.reserve(paired);
            for (uintptr_t i = 0; i < paired; ++i)
            {
                MonoString* k = mono_array_get(keys, MonoString*, i);
                MonoString* v = mono_array_get(values, MonoString*, i);
                if (!k)
                    continue;
                std::string ks = Utils::MonoStringToString(k);
                std::string vs = v ? Utils::MonoStringToString(v) : std::string{};
                params.emplace(std::move(ks), std::move(vs));
            }
        }

        return ScriptEngine::CreateString(LocalizationManager::FormatPlural(keyStr, countParamStr, count, std::move(params)).c_str());
    }

    static bool Localization_SetLocale(MonoString* localeCode)
    {
        OLO_PROFILE_FUNCTION();
        if (!localeCode)
            return false;
        return LocalizationManager::SetCurrentLocale(Utils::MonoStringToString(localeCode));
    }

    static MonoString* Localization_GetCurrentLocale()
    {
        return ScriptEngine::CreateString(LocalizationManager::GetCurrentLocale().c_str());
    }

    static bool Localization_HasKey(MonoString* key)
    {
        if (!key)
            return false;
        return LocalizationManager::HasKey(Utils::MonoStringToString(key));
    }

    static MonoString* Localization_ResolveLocalizedText(MonoString* value)
    {
        if (!value)
            return ScriptEngine::CreateString("");
        const std::string s = Utils::MonoStringToString(value);
        return ScriptEngine::CreateString(LocalizationManager::ResolveLocalizedText(s).c_str());
    }

    static MonoString* Localization_FormatInt(i64 value, MonoString* localeCode)
    {
        const std::string loc = localeCode ? Utils::MonoStringToString(localeCode) : std::string{};
        return ScriptEngine::CreateString(LocalizationManager::FormatNumber(value, loc).c_str());
    }

    static MonoString* Localization_FormatFloat(f64 value, i32 decimals, MonoString* localeCode)
    {
        const std::string loc = localeCode ? Utils::MonoStringToString(localeCode) : std::string{};
        return ScriptEngine::CreateString(LocalizationManager::FormatNumber(value, decimals, loc).c_str());
    }

    static void Localization_ClearMissingKeys()
    {
        LocalizationManager::ClearMissingKeys();
    }

    static bool Localization_GeneratePseudoLocale(MonoString* source, MonoString* pseudoCode)
    {
        const std::string srcStr = source ? Utils::MonoStringToString(source) : std::string{ "en" };
        const std::string pseudoStr = pseudoCode ? Utils::MonoStringToString(pseudoCode) : std::string{ "pseudo" };
        return LocalizationManager::GeneratePseudoLocale(srcStr, pseudoStr);
    }

    static MonoString* Localization_FormatCurrency(f64 amount, MonoString* localeCode, MonoString* symbolOverride)
    {
        const std::string loc = localeCode ? Utils::MonoStringToString(localeCode) : std::string{};
        const std::string sym = symbolOverride ? Utils::MonoStringToString(symbolOverride) : std::string{};
        return ScriptEngine::CreateString(LocalizationManager::FormatCurrency(amount, loc, sym).c_str());
    }

    static MonoString* Localization_FormatList(MonoArray* items, MonoString* localeCode)
    {
        std::vector<std::string> v;
        if (items)
        {
            const uintptr_t n = mono_array_length(items);
            v.reserve(n);
            for (uintptr_t i = 0; i < n; ++i)
            {
                MonoString* s = mono_array_get(items, MonoString*, i);
                if (s)
                    v.push_back(Utils::MonoStringToString(s));
            }
        }
        const std::string loc = localeCode ? Utils::MonoStringToString(localeCode) : std::string{};
        return ScriptEngine::CreateString(LocalizationManager::FormatList(v, loc).c_str());
    }

    // Date / time: take Unix epoch seconds (i64) since System.DateTime
    // marshalling through Mono is awkward. The managed wrapper converts
    // via DateTimeOffset.ToUnixTimeSeconds before calling.
    static MonoString* Localization_FormatDate(i64 epochSeconds, i32 style, MonoString* localeCode)
    {
        const auto tp = std::chrono::system_clock::from_time_t(static_cast<std::time_t>(epochSeconds));
        const std::string loc = localeCode ? Utils::MonoStringToString(localeCode) : std::string{};
        return ScriptEngine::CreateString(
            LocalizationManager::FormatDate(tp, static_cast<LocalizationManager::DateStyle>(style), loc).c_str());
    }

    static MonoString* Localization_FormatTime(i64 epochSeconds, i32 style, MonoString* localeCode)
    {
        const auto tp = std::chrono::system_clock::from_time_t(static_cast<std::time_t>(epochSeconds));
        const std::string loc = localeCode ? Utils::MonoStringToString(localeCode) : std::string{};
        return ScriptEngine::CreateString(
            LocalizationManager::FormatTime(tp, static_cast<LocalizationManager::TimeStyle>(style), loc).c_str());
    }

    static MonoString* Localization_FormatRelativeTime(i64 epochSeconds, MonoString* localeCode)
    {
        const auto tp = std::chrono::system_clock::from_time_t(static_cast<std::time_t>(epochSeconds));
        const std::string loc = localeCode ? Utils::MonoStringToString(localeCode) : std::string{};
        return ScriptEngine::CreateString(LocalizationManager::FormatRelativeTime(tp, loc).c_str());
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Native game module (issue #1731) ///////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////
    //
    // The generic half of the contract between C# and a native game module. C# never
    // writes a module's authoritative state: it SUBMITS A COMMAND, which the module
    // validates and applies or refuses with a reason, and it READS published state
    // views, one bulk copy per column. Nothing here names a game type; the typed
    // wrappers live in the project's own assembly.

    // Returns null when the command was accepted (outId is then its receipt id) and
    // the refusal reason otherwise.
    static MonoString* GameCommands_Submit(MonoString* command, MonoArray* payload, u64* outId)
    {
        *outId = 0;
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return ScriptEngine::CreateString("no scene is running, so there is no simulation to command");
        if (!command)
            return ScriptEngine::CreateString("the command name is null");

        std::span<const std::byte> bytes;
        if (payload)
        {
            bytes = { reinterpret_cast<const std::byte*>(mono_array_addr_with_size(payload, 1, 0)),
                      static_cast<sizet>(mono_array_length(payload)) };
        }
        const GameCommandReceipt receipt =
            scene->GetGameState().Commands.SubmitBytes(*scene, Utils::MonoStringToString(command), bytes);
        if (!receipt.Accepted)
            return ScriptEngine::CreateString(receipt.Reason.c_str());
        *outId = receipt.Id;
        return nullptr;
    }

    // GameCommandStatus as an int; Unknown when no scene is running.
    static i32 GameCommands_GetOutcomeStatus(u64 id)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return static_cast<i32>(GameCommandStatus::Unknown);
        return static_cast<i32>(scene->GetGameState().Commands.GetOutcome(id).Status);
    }

    static MonoString* GameCommands_GetOutcomeReason(u64 id)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return ScriptEngine::CreateString("");
        return ScriptEngine::CreateString(scene->GetGameState().Commands.GetOutcome(id).Reason.c_str());
    }

    ///////////////////////////////////////////////////////////////////////////////////////////
    // Terrain data overlay (issue #1754) /////////////////////////////////////////////////////
    ///////////////////////////////////////////////////////////////////////////////////////////
    //
    // Presentation only: a game hands over a class field it computed from its own
    // state and the legend's colours and patterns; the engine bakes it and uploads
    // the texture here, and the scene places the decal at its next structural drain
    // (a script never makes a registry change inline, script-structural-command-
    // safe-point.md). The overlay is a runtime-owned decal under the terrain, never
    // saved and never read by a simulation.

    // Null when queued, the reason otherwise.
    static MonoString* TerrainOverlay_Show(u64 terrainID, MonoArray* classes, u32 width, u32 height, MonoArray* colors, MonoArray* patterns)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return ScriptEngine::CreateString("no scene is running");
        const auto terrain = scene->TryGetEntityWithUUID(UUID(terrainID));
        if (!terrain || !terrain->HasComponent<TerrainComponent>())
            return ScriptEngine::CreateString("the entity is not a terrain");
        if (!classes || !colors || !patterns)
            return ScriptEngine::CreateString("the field or the legend is null");
        const auto cells = static_cast<sizet>(mono_array_length(classes));
        if (width == 0 || height == 0 || cells != static_cast<sizet>(width) * height)
            return ScriptEngine::CreateString("the field does not hold width x height classes");
        const auto classCount = static_cast<sizet>(mono_array_length(patterns));
        if (classCount > kTerrainOverlayMaxClasses || static_cast<sizet>(mono_array_length(colors)) != classCount * 3)
            return ScriptEngine::CreateString("the legend needs one pattern and three colour channels per class, at most 64 classes");

        TerrainOverlayField field;
        field.Width = width;
        field.Height = height;
        field.Classes.SetNumUninitialized(static_cast<i32>(cells));
        std::memcpy(field.Classes.GetData(), mono_array_addr_with_size(classes, 1, 0), cells);

        TerrainOverlayLegend legend;
        const auto* rgb = reinterpret_cast<const f32*>(mono_array_addr_with_size(colors, sizeof(f32), 0));
        const auto* kinds = reinterpret_cast<const u8*>(mono_array_addr_with_size(patterns, 1, 0));
        for (sizet i = 0; i < classCount; ++i)
        {
            const glm::vec3 color(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]);
            if (!std::isfinite(color.r) || !std::isfinite(color.g) || !std::isfinite(color.b))
                return ScriptEngine::CreateString("a legend colour is not finite");
            if (kinds[i] >= static_cast<u8>(TerrainOverlayPattern::Count))
                return ScriptEngine::CreateString("a legend pattern is unknown");
            legend.Classes.Add({ FString(), color, static_cast<TerrainOverlayPattern>(kinds[i]) });
        }
        // Everything the drain would refuse is refused here, with its reason; what is
        // left (the terrain removed before the drain) is what IsShown reports.
        const TerrainOverlayCrop crop = CropTerrainOverlay(field);
        TerrainOverlayPresentation presentation;
        presentation.Region = crop.Region;
        std::string reason;
        if (!CanPlaceTerrainOverlay(*terrain, presentation, reason))
            return ScriptEngine::CreateString(reason.c_str());
        const TerrainOverlayImage image = BakeTerrainOverlay(field, legend, crop.Settings);
        if (image.Width == 0)
            return ScriptEngine::CreateString("the overlay could not be baked");
        Ref<Texture2D> texture = CreateTerrainOverlayTexture(image, reason);
        if (!texture)
            return ScriptEngine::CreateString(reason.c_str());
        scene->ScriptSetTerrainOverlay(UUID(terrainID), std::move(texture), presentation);
        return nullptr;
    }

    // Queued like Show, so a hide after a show applies after it.
    static void TerrainOverlay_Hide(u64 terrainID)
    {
        if (Scene* scene = ScriptEngine::GetSceneContext())
            scene->ScriptSetTerrainOverlay(UUID(terrainID), nullptr, {});
    }

    static bool TerrainOverlay_IsShown(u64 terrainID)
    {
        const Scene* scene = ScriptEngine::GetSceneContext();
        const auto terrain = scene ? scene->TryGetEntityWithUUID(UUID(terrainID)) : std::nullopt;
        return terrain && IsTerrainOverlayShown(*scene, *terrain);
    }

    // Ground marks (GroundMark.h): a tool's drawing on the ground. Presentation only. The image is
    // baked and uploaded here; the entity changes at the scene's next structural drain. Positions are
    // in the scene's coordinates. Every call returns null when queued, else why not.
    static_assert(sizeof(GroundBandStyle) == 28 * 4 && sizeof(GroundDiscStyle) == 9 * 4, "GroundMark.cs mirrors these field for field");

    static u64 GroundMark_NewId()
    {
        return static_cast<u64>(UUID());
    }

    // `line` is X, Z and half width per point. The band is its piece from point `first` to point
    // `last`; the rest of the line only shapes the outline, so the pieces of one line, each a mark
    // of its own, join without a seam and an edit redraws only what it changed.
    static MonoString* GroundMark_SetBand(u64 id, MonoArray* line, u32 first, u32 last, GroundBandStyle* style, f32 start, u8 blend, u8 order,
                                          f32 low, f32 high)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return ScriptEngine::CreateString("no scene is running");
        if (id == 0 || !line || !style || blend > static_cast<u8>(GroundMarkBlend::Dye) || !std::isfinite(low) || !std::isfinite(high) || high < low)
            return ScriptEngine::CreateString("the band's settings are invalid");
        const auto values = static_cast<sizet>(mono_array_length(line));
        const sizet count = values / 3;
        if (values % 3 != 0 || first >= last || last >= count)
            return ScriptEngine::CreateString("the band needs X, Z and a half width per point, and a piece inside the line");
        const auto* xzw = reinterpret_cast<const f32*>(mono_array_addr_with_size(line, sizeof(f32), 0));
        TArray<GroundBandPoint> points;
        points.Reserve(static_cast<i32>(count));
        for (sizet i = 0; i < count; ++i)
            points.Add({ { xzw[i * 3], xzw[i * 3 + 1] }, xzw[i * 3 + 2] });
        // Only what lies near the piece can touch it.
        constexpr sizet kNear = 24;
        const std::span<const GroundBandPoint> all(points.GetData(), count);
        const sizet before = first > kNear ? first - kNear : 0, after = std::min(count - 1, static_cast<sizet>(last) + kNear);
        TArray<GroundBandNeighbour> neighbours;
        if (before < first)
            neighbours.Add({ all.subspan(before, first - before + 1), true });
        if (after > last)
            neighbours.Add({ all.subspan(last, after - last + 1), false });
        const auto mode = static_cast<GroundMarkBlend>(blend);
        const GroundMarkImage image = BakeGroundBand(all.subspan(first, last - first + 1),
                                                     std::span<const GroundBandNeighbour>(neighbours.GetData(), static_cast<sizet>(neighbours.Num())), *style, mode, start);
        if (image.IsEmpty())
            return ScriptEngine::CreateString("the band has a point, width or colour that is not finite, or a width of 0");
        std::string reason;
        Ref<Texture2D> texture = CreateGroundMarkTexture(image, reason);
        if (!texture)
            return ScriptEngine::CreateString(reason.c_str());
        scene->ScriptSetGroundMark(UUID(id), std::move(texture), PlacementOf(image, low, high, mode, order));
        return nullptr;
    }

    // `repaint` false moves or scales the spot and keeps its image.
    static MonoString* GroundMark_SetDisc(u64 id, glm::vec3* centre, f32 radius, GroundDiscStyle* style, bool repaint, u8 blend, u8 order)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return ScriptEngine::CreateString("no scene is running");
        if (id == 0 || !centre || !style || blend > static_cast<u8>(GroundMarkBlend::Dye) || !std::isfinite(radius) || radius <= 0.0f)
            return ScriptEngine::CreateString("the spot's settings are invalid");
        GroundMarkPlacement placement;
        placement.Centre = *centre;
        // The spot's square and the image's border, and room for steep ground inside it.
        const f32 side = 2.0f * radius * 128.0f / 124.0f;
        placement.Size = { side, 24.0f + 4.0f * radius, side };
        placement.Blend = static_cast<GroundMarkBlend>(blend);
        placement.Order = order;
        if (!placement.IsValid())
            return ScriptEngine::CreateString("the spot's position is not finite");
        Ref<Texture2D> texture;
        if (repaint)
        {
            const GroundMarkImage image = BakeGroundDisc(*style, placement.Blend);
            std::string reason = "the spot's colours are not finite";
            if (!image.IsEmpty())
                texture = CreateGroundMarkTexture(image, reason);
            if (!texture)
                return ScriptEngine::CreateString(reason.c_str());
        }
        scene->ScriptSetGroundMark(UUID(id), std::move(texture), placement);
        return nullptr;
    }

    // Queued behind every earlier change to the mark.
    static void GroundMark_Remove(u64 id)
    {
        if (Scene* scene = ScriptEngine::GetSceneContext(); scene && id != 0)
            scene->ScriptDestroyEntity(UUID(id));
    }

    // Content definitions (issue #1843): read-only, project-wide, no scene needed.
    // Results of the GameContent_* getters, mirrored by GameContent.cs, which turns
    // each failure into an exception naming the definition and field.
    enum class GameContentReadResult : i32
    {
        Ok = 0,
        Unavailable = 1,
        UnknownDefinition = 2,
        UnknownField = 3,
        KindMismatch = 4,
    };

    // The active content's database, or null. The calls that start a read (IDs,
    // the fingerprint, availability) check the definition files again; the field
    // getters that follow read that same content without another file check, so a
    // script reading many fields does not rescan the asset registry for each one.
    static Ref<GameContentState> ScriptContent(bool refresh = true)
    {
        if (const Scene* scene = ScriptEngine::GetSceneContext())
            return GameModuleHost::GetSceneContent(*scene);
        return refresh ? GameModuleHost::GetActiveContent() : GameModuleHost::GetLastActiveContent();
    }

    // Finds `field` of definition `id`; `result` says what failed when it returns null.
    static const ContentValue* FindContentValue(const ContentDatabase* database, MonoString* id, MonoString* field,
                                                GameContentReadResult& result)
    {
        if (!database)
        {
            result = GameContentReadResult::Unavailable;
            return nullptr;
        }
        const ContentDefinition* definition = id ? database->Find(Utils::MonoStringToString(id)) : nullptr;
        if (!definition)
        {
            result = GameContentReadResult::UnknownDefinition;
            return nullptr;
        }
        const ContentValue* value = field ? definition->FindValue(Utils::MonoStringToString(field)) : nullptr;
        result = value ? GameContentReadResult::Ok : GameContentReadResult::UnknownField;
        return value;
    }

    static MonoArray* CreateStringArray(std::span<const FString> values)
    {
        MonoArray* array = ::mono_array_new(::mono_domain_get(), ::mono_get_string_class(), static_cast<uintptr_t>(values.size()));
        for (sizet i = 0; i < values.size(); ++i)
            mono_array_setref(array, static_cast<uintptr_t>(i), ScriptEngine::CreateString(values[i].ToStdString().c_str()));
        return array;
    }

    // Null when content is available; otherwise why not, as a full sentence.
    static MonoString* GameContent_GetUnavailableReason()
    {
        const auto content = ScriptContent();
        if (!content)
            return ScriptEngine::CreateString("This world has no pinned game content.");
        return content->Database ? nullptr : ScriptEngine::CreateString(content->Reason.ToStdString().c_str());
    }

    // Changes whenever the content is built again (checks the files); 0 when no
    // module with content is active.
    static u64 GameContent_GetRevision()
    {
        const auto content = ScriptContent();
        return content ? content->Revision : 0;
    }

    // The fingerprint's scheme (null when content is unavailable); the rest by out-parameter.
    static MonoString* GameContent_GetFingerprint(u64* outValue, u32* outVersion, u32* outDefinitionCount)
    {
        *outValue = 0;
        *outVersion = 0;
        *outDefinitionCount = 0;
        const auto content = ScriptContent();
        if (!content || !content->Database)
            return nullptr;
        const ContentFingerprint& fingerprint = content->Database->GetFingerprint();
        *outValue = fingerprint.Value;
        *outVersion = fingerprint.Version;
        *outDefinitionCount = fingerprint.DefinitionCount;
        return ScriptEngine::CreateString(fingerprint.Scheme.ToStdString().c_str());
    }

    // The IDs of every definition of `type`, ascending; empty when content is unavailable.
    static MonoArray* GameContent_GetIds(MonoString* type)
    {
        TArray<FString> ids;
        if (const auto content = ScriptContent(); content && content->Database && type)
        {
            for (const ContentDefinition* definition : content->Database->GetDefinitions(Utils::MonoStringToString(type)))
                ids.Add(definition->Id);
        }
        return CreateStringArray({ ids.GetData(), static_cast<sizet>(ids.Num()) });
    }

    static u64 GameContent_GetReference(MonoString* id)
    {
        return id ? ContentRef::FromId(Utils::MonoStringToString(id)).Value : 0;
    }

    static Ref<ContentDatabase> LastContentDatabase()
    {
        const auto content = ScriptContent(false);
        return content ? content->Database : nullptr;
    }

    static i32 GameContent_GetString(MonoString* id, MonoString* field, MonoString** outValue)
    {
        *outValue = nullptr;
        const Ref<ContentDatabase> database = LastContentDatabase();
        GameContentReadResult result{};
        const ContentValue* value = FindContentValue(database.Raw(), id, field, result);
        if (!value)
            return static_cast<i32>(result);
        if (value->Kind != ContentFieldKind::String && value->Kind != ContentFieldKind::Enum && value->Kind != ContentFieldKind::Reference)
            return static_cast<i32>(GameContentReadResult::KindMismatch);
        *outValue = ScriptEngine::CreateString(value->Text.ToStdString().c_str());
        return static_cast<i32>(GameContentReadResult::Ok);
    }

    static i32 GameContent_GetInteger(MonoString* id, MonoString* field, i64* outValue)
    {
        *outValue = 0;
        const Ref<ContentDatabase> database = LastContentDatabase();
        GameContentReadResult result{};
        const ContentValue* value = FindContentValue(database.Raw(), id, field, result);
        if (!value)
            return static_cast<i32>(result);
        if (value->Kind != ContentFieldKind::Integer)
            return static_cast<i32>(GameContentReadResult::KindMismatch);
        *outValue = value->Integer;
        return static_cast<i32>(GameContentReadResult::Ok);
    }

    static i32 GameContent_GetNumber(MonoString* id, MonoString* field, f64* outValue)
    {
        *outValue = 0.0;
        const Ref<ContentDatabase> database = LastContentDatabase();
        GameContentReadResult result{};
        const ContentValue* value = FindContentValue(database.Raw(), id, field, result);
        if (!value)
            return static_cast<i32>(result);
        if (value->Kind != ContentFieldKind::Number)
            return static_cast<i32>(GameContentReadResult::KindMismatch);
        *outValue = value->Components[0];
        return static_cast<i32>(GameContentReadResult::Ok);
    }

    // `outValue` is 1 for true, 0 for false.
    static i32 GameContent_GetBool(MonoString* id, MonoString* field, i32* outValue)
    {
        *outValue = 0;
        const Ref<ContentDatabase> database = LastContentDatabase();
        GameContentReadResult result{};
        const ContentValue* value = FindContentValue(database.Raw(), id, field, result);
        if (!value)
            return static_cast<i32>(result);
        if (value->Kind != ContentFieldKind::Bool)
            return static_cast<i32>(GameContentReadResult::KindMismatch);
        *outValue = value->Bool ? 1 : 0;
        return static_cast<i32>(GameContentReadResult::Ok);
    }

    static i32 GameContent_GetVector3(MonoString* id, MonoString* field, glm::vec3* outValue)
    {
        *outValue = {};
        const Ref<ContentDatabase> database = LastContentDatabase();
        GameContentReadResult result{};
        const ContentValue* value = FindContentValue(database.Raw(), id, field, result);
        if (!value)
            return static_cast<i32>(result);
        if (value->Kind != ContentFieldKind::Vec3)
            return static_cast<i32>(GameContentReadResult::KindMismatch);
        *outValue = glm::vec3(static_cast<f32>(value->Components[0]), static_cast<f32>(value->Components[1]),
                              static_cast<f32>(value->Components[2]));
        return static_cast<i32>(GameContentReadResult::Ok);
    }

    static i32 GameContent_GetVector4(MonoString* id, MonoString* field, glm::vec4* outValue)
    {
        *outValue = {};
        const Ref<ContentDatabase> database = LastContentDatabase();
        GameContentReadResult result{};
        const ContentValue* value = FindContentValue(database.Raw(), id, field, result);
        if (!value)
            return static_cast<i32>(result);
        if (value->Kind != ContentFieldKind::Vec4)
            return static_cast<i32>(GameContentReadResult::KindMismatch);
        *outValue = glm::vec4(static_cast<f32>(value->Components[0]), static_cast<f32>(value->Components[1]),
                              static_cast<f32>(value->Components[2]), static_cast<f32>(value->Components[3]));
        return static_cast<i32>(GameContentReadResult::Ok);
    }

    static i32 GameContent_GetReferences(MonoString* id, MonoString* field, MonoArray** outValue)
    {
        *outValue = nullptr;
        const Ref<ContentDatabase> database = LastContentDatabase();
        GameContentReadResult result{};
        const ContentValue* value = FindContentValue(database.Raw(), id, field, result);
        if (!value)
            return static_cast<i32>(result);
        if (value->Kind != ContentFieldKind::ReferenceList)
            return static_cast<i32>(GameContentReadResult::KindMismatch);
        *outValue = CreateStringArray({ value->References.GetData(), static_cast<sizet>(value->References.Num()) });
        return static_cast<i32>(GameContentReadResult::Ok);
    }

    // Negative results of the GameState_* calls. Mirrored by GameState.cs, which
    // turns each into an exception naming the view and column.
    enum class GameStateReadError : i32
    {
        NoScene = -1,
        UnknownView = -2,
        UnknownColumn = -3,
        TypeMismatch = -4,
        BufferTooSmall = -5,
    };

    // The declaration of `view` in the active module, or null.
    static const GameStateViewDecl* FindDeclaredGameStateView(MonoString* view)
    {
        const GameModuleRegistry* module = GameModuleHost::GetActive();
        if (!module || !view)
            return nullptr;
        return module->FindStateView(Utils::MonoStringToString(view));
    }

    // 0 until the view is first published.
    static u64 GameState_GetVersion(MonoString* view)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        const GameStateViewDecl* decl = FindDeclaredGameStateView(view);
        return scene && decl ? scene->GetGameState().Views.GetVersion(decl->Name) : 0;
    }

    // Rows in the latest publish (0 before the first), or a GameStateReadError.
    static i32 GameState_GetRowCount(MonoString* view)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return static_cast<i32>(GameStateReadError::NoScene);
        const GameStateViewDecl* decl = FindDeclaredGameStateView(view);
        if (!decl)
            return static_cast<i32>(GameStateReadError::UnknownView);
        return static_cast<i32>(scene->GetGameState().Views.GetRowCount(decl->Name));
    }

    // Copies a whole column into `destination` in one call: the bulk read that keeps
    // 20 000 rows from costing 20 000 managed/native transitions. Returns the rows
    // copied, or a GameStateReadError.
    static i32 GameState_ReadColumn(MonoString* view, MonoString* column, MonoArray* destination, i32 expectedType)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return static_cast<i32>(GameStateReadError::NoScene);
        const GameStateViewDecl* decl = FindDeclaredGameStateView(view);
        if (!decl)
            return static_cast<i32>(GameStateReadError::UnknownView);
        if (!column || !destination)
            return static_cast<i32>(GameStateReadError::UnknownColumn);

        const std::string columnName = Utils::MonoStringToString(column);
        const auto declared = std::ranges::find_if(decl->Columns, [&columnName](const GameStateViewColumnDecl& candidate)
                                                   { return candidate.Name == columnName; });
        if (declared == decl->Columns.end())
            return static_cast<i32>(GameStateReadError::UnknownColumn);

        // Both the caller's stated type and the array's real element size must
        // match: a float[] handed to a u64 column would otherwise be overrun.
        const u32 stride = GameViewColumnStride(declared->Type);
        const i32 elementSize = ::mono_array_element_size(::mono_object_get_class(reinterpret_cast<MonoObject*>(destination)));
        if (expectedType != static_cast<i32>(declared->Type) || elementSize != static_cast<i32>(stride))
            return static_cast<i32>(GameStateReadError::TypeMismatch);

        GameStateViewColumn published;
        if (!scene->GetGameState().Views.TryGetColumn(decl->Name, columnName, published))
            return 0; // declared, not published yet
        if (mono_array_length(destination) < published.RowCount)
            return static_cast<i32>(GameStateReadError::BufferTooSmall);
        if (published.RowCount > 0)
        {
            std::memcpy(mono_array_addr_with_size(destination, elementSize, 0), published.Data,
                        static_cast<sizet>(published.RowCount) * stride);
        }
        return static_cast<i32>(published.RowCount);
    }

    static MonoString* UITextComponent_GetFont(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return ScriptEngine::CreateString("");
        auto entityOpt = scene->TryGetEntityWithUUID(entityID);
        if (!entityOpt || !entityOpt->HasComponent<UITextComponent>())
            return ScriptEngine::CreateString("");
        const auto& font = entityOpt->GetComponent<UITextComponent>().m_FontAsset;
        return ScriptEngine::CreateString(font ? font->GetPath().c_str() : "");
    }

    // The canvas units a label takes at the size it is drawn, wrapped at `maxWidth` (0: only at
    // its newlines).
    static void UITextComponent_Measure(UUID entityID, f32 maxWidth, glm::vec2* outSize)
    {
        *outSize = { 0.0f, 0.0f };
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return;
        if (auto entityOpt = scene->TryGetEntityWithUUID(entityID); entityOpt && entityOpt->HasComponent<UITextComponent>())
            *outSize = UITextLayout::Measure(entityOpt->GetComponent<UITextComponent>(), maxWidth);
    }

    static u64 UIPanelComponent_GetBackgroundTexture(UUID entityID)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return 0;
        auto entityOpt = scene->TryGetEntityWithUUID(entityID);
        if (!entityOpt || !entityOpt->HasComponent<UIPanelComponent>())
            return 0;
        const auto& texture = entityOpt->GetComponent<UIPanelComponent>().m_BackgroundTexture;
        return texture ? static_cast<u64>(texture->GetHandle()) : 0;
    }

    static bool UIPanelComponent_SetBackgroundTexture(UUID entityID, u64 handle)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return false;
        auto entityOpt = scene->TryGetEntityWithUUID(entityID);
        if (!entityOpt || !entityOpt->HasComponent<UIPanelComponent>())
            return false;
        auto& panel = entityOpt->GetComponent<UIPanelComponent>();
        if (handle == 0)
        {
            panel.m_BackgroundTexture = nullptr;
            return true;
        }
        if (panel.m_BackgroundTexture && static_cast<u64>(panel.m_BackgroundTexture->GetHandle()) == handle)
            return true;
        const AssetHandle asset{ handle };
        if (!AssetManager::IsAssetHandleValid(asset) || AssetManager::GetAssetType(asset) != AssetType::Texture2D)
        {
            OLO_CORE_WARN("[ScriptGlue] UIPanelComponent_SetBackgroundTexture: {} is not a texture asset", handle);
            return false;
        }
        auto texture = AssetManager::GetAsset<Texture2D>(asset);
        if (!texture)
            return false;
        panel.m_BackgroundTexture = std::move(texture);
        return true;
    }

    static bool UITextComponent_SetFont(UUID entityID, MonoString* fontPath)
    {
        Scene* scene = ScriptEngine::GetSceneContext();
        if (!scene)
            return false;
        auto entityOpt = scene->TryGetEntityWithUUID(entityID);
        if (!entityOpt || !entityOpt->HasComponent<UITextComponent>())
            return false;

        auto& text = entityOpt->GetComponent<UITextComponent>();
        const std::string requested = fontPath ? Utils::MonoStringToString(fontPath) : std::string{};
        if (requested.empty())
        {
            Ref<Font> defaultFont = Font::GetDefault();
            if (!defaultFont || !defaultFont->IsLoaded())
                return false;
            text.m_FontAsset = std::move(defaultFont);
            return true;
        }

        const std::filesystem::path rawPath(requested);
        std::filesystem::path resolved;
        std::error_code ec;
        if (std::filesystem::is_regular_file(rawPath, ec) && !ec)
        {
            resolved = rawPath;
        }
        else if (rawPath.is_relative())
        {
            if (Project::GetActive())
            {
                const auto projectPath = Project::GetAssetFileSystemPath(rawPath);
                ec.clear();
                if (std::filesystem::is_regular_file(projectPath, ec) && !ec)
                    resolved = projectPath;
            }
            if (resolved.empty())
            {
                const std::filesystem::path fallbacks[] = {
                    std::filesystem::path("OloEditor") / rawPath,
                    std::filesystem::path("..") / "OloEditor" / rawPath,
                };
                for (const auto& candidate : fallbacks)
                {
                    ec.clear();
                    if (std::filesystem::is_regular_file(candidate, ec) && !ec)
                    {
                        resolved = candidate;
                        break;
                    }
                }
            }
        }

        if (resolved.empty())
        {
            OLO_CORE_WARN("[ScriptGlue] UITextComponent_SetFont: font file '{}' not found", requested);
            return false;
        }

        ec.clear();
        const std::filesystem::path canonicalResolved = std::filesystem::weakly_canonical(resolved, ec);
        const std::filesystem::path& effectivePath = ec ? resolved : canonicalResolved;

        if (text.m_FontAsset && text.m_FontAsset->IsLoaded())
        {
            const std::string loadedPath = text.m_FontAsset->GetPath();
            if (!loadedPath.empty())
            {
                if (loadedPath == effectivePath.string())
                    return true;

                std::error_code eqEc;
                if (std::filesystem::equivalent(std::filesystem::path(loadedPath), effectivePath, eqEc) && !eqEc)
                    return true;
            }
        }

        Ref<Font> font = Font::Create(effectivePath);
        if (!font || !font->IsLoaded())
        {
            OLO_CORE_WARN("[ScriptGlue] UITextComponent_SetFont: failed to load font '{}'", effectivePath.string());
            return false;
        }

        text.m_FontAsset = std::move(font);
        return true;
    }

    void ScriptGlue::RegisterGameModule()
    {
        const GameModuleRegistry* module = GameModuleHost::GetActive();
        if (!module)
            return;

        // The module's generated read-only accessors. Registered here rather than in
        // RegisterFunctions because the module becomes ACTIVE when a project that
        // names it opens, which is after the script runtime started. Re-registering
        // on a reload is harmless: Mono keys internal calls by name.
        for (const GameScriptBinding& binding : module->GetScriptBindings())
            ::mono_add_internal_call(binding.QualifiedName.c_str(), binding.Function);

        // The module's managed component classes live in the PROJECT assembly, not
        // in OloEngine-ScriptCore, so they are looked up there. Without an entry,
        // Entity.HasComponent<T>() has no answer for the type.
        MonoImage* projectImage = ScriptEngine::GetAppAssemblyImage();
        for (const GameComponentInfo& info : module->GetComponents())
        {
            if (info.ManagedNamespace.empty())
                continue;
            MonoClass* managedClass = projectImage ? ::mono_class_from_name(projectImage, info.ManagedNamespace.c_str(), info.Name.c_str())
                                                   : nullptr;
            if (!managedClass)
            {
                OLO_CORE_ERROR("[ScriptGlue] The project assembly has no class {}.{} for the game module component of "
                               "that name, so C# cannot see it. Rebuild the project's scripts (they are generated from "
                               "the module's headers)",
                               info.ManagedNamespace, info.Name);
                continue;
            }
            s_EntityHasComponentFuncs[::mono_class_get_type(managedClass)] = [has = info.Has](Entity entity)
            { return has(entity); };
        }
    }

    void ScriptGlue::RegisterComponents()
    {
        RegisterComponent(AllComponents{});
    }

    void ScriptGlue::RegisterFunctions()
    {
        OLO_ADD_INTERNAL_CALL(NativeLog);
        OLO_ADD_INTERNAL_CALL(NativeLog_Vector);
        OLO_ADD_INTERNAL_CALL(NativeLog_VectorDot);
        OLO_ADD_INTERNAL_CALL(Log_LogMessage);

        OLO_ADD_INTERNAL_CALL(GetScriptInstance);

        OLO_ADD_INTERNAL_CALL(Entity_HasComponent);
        OLO_ADD_INTERNAL_CALL(Entity_IsValid);
        OLO_ADD_INTERNAL_CALL(Entity_FindEntityByName);

        // Runtime spawning (issue #643)
        OLO_ADD_INTERNAL_CALL(Scene_CreateEntity);
        OLO_ADD_INTERNAL_CALL(Scene_CreateBuildBox);
        OLO_ADD_INTERNAL_CALL(Scene_InstantiatePrefab);
        OLO_ADD_INTERNAL_CALL(Prefab_FindByPath);
        OLO_ADD_INTERNAL_CALL(Entity_Destroy);

        // Visual scripting bridge (issue #634)
        OLO_ADD_INTERNAL_CALL(VisualScript_SendEvent);
        OLO_ADD_INTERNAL_CALL(VisualScript_GetVariable);
        OLO_ADD_INTERNAL_CALL(VisualScript_SetVariable);

        // Auto-generated property binding registrations from OLO_PROPERTY() annotations
#include "Generated/ScriptGlueRegistrations.inl"

        OLO_ADD_INTERNAL_CALL(Rigidbody2DComponent_ApplyLinearImpulse);
        OLO_ADD_INTERNAL_CALL(Rigidbody2DComponent_ApplyLinearImpulseToCenter);

        OLO_ADD_INTERNAL_CALL(Input_IsKeyDown);
        OLO_ADD_INTERNAL_CALL(Input_IsKeyJustPressed);
        OLO_ADD_INTERNAL_CALL(Input_ConsumeKeyPress);
        OLO_ADD_INTERNAL_CALL(Input_GetTypedText);
        OLO_ADD_INTERNAL_CALL(Input_IsKeyJustReleased);

        ///////////////////////////////////////////////////////////////
        // Gamepad ////////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(Input_IsGamepadButtonPressed);
        OLO_ADD_INTERNAL_CALL(Input_IsGamepadButtonJustPressed);
        OLO_ADD_INTERNAL_CALL(Input_IsGamepadButtonJustReleased);
        OLO_ADD_INTERNAL_CALL(Input_GetGamepadAxis);
        OLO_ADD_INTERNAL_CALL(Input_GetGamepadLeftStick);
        OLO_ADD_INTERNAL_CALL(Input_GetGamepadRightStick);
        OLO_ADD_INTERNAL_CALL(Input_IsGamepadConnected);
        OLO_ADD_INTERNAL_CALL(Input_GetGamepadConnectedCount);

        ///////////////////////////////////////////////////////////////
        // Input Action Mapping ///////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(Input_IsActionPressed);
        OLO_ADD_INTERNAL_CALL(Input_IsActionJustPressed);
        OLO_ADD_INTERNAL_CALL(Input_IsActionJustReleased);
        OLO_ADD_INTERNAL_CALL(Input_GetActionAxisValue);
        OLO_ADD_INTERNAL_CALL(Input_SetInputContext);
        OLO_ADD_INTERNAL_CALL(Input_GetInputContext);
        OLO_ADD_INTERNAL_CALL(Input_PushInputContext);
        OLO_ADD_INTERNAL_CALL(Input_PopInputContext);
        OLO_ADD_INTERNAL_CALL(Input_GetInputContextDepth);

        ///////////////////////////////////////////////////////////////
        // Audio Source ///////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(AudioSourceComponent_SetCone);
        OLO_ADD_INTERNAL_CALL(AudioSourceComponent_IsPlaying);
        OLO_ADD_INTERNAL_CALL(AudioSourceComponent_Play);
        OLO_ADD_INTERNAL_CALL(AudioSourceComponent_Pause);
        OLO_ADD_INTERNAL_CALL(AudioSourceComponent_UnPause);
        OLO_ADD_INTERNAL_CALL(AudioSourceComponent_Stop);

        OLO_ADD_INTERNAL_CALL(AudioSoundGraphComponent_IsPlaying);
        OLO_ADD_INTERNAL_CALL(AudioSoundGraphComponent_Play);
        OLO_ADD_INTERNAL_CALL(AudioSoundGraphComponent_Stop);
        OLO_ADD_INTERNAL_CALL(AudioSoundGraphComponent_Pause);
        OLO_ADD_INTERNAL_CALL(AudioSoundGraphComponent_SetParameterFloat);
        OLO_ADD_INTERNAL_CALL(AudioSoundGraphComponent_SetParameterInt);
        OLO_ADD_INTERNAL_CALL(AudioSoundGraphComponent_SetParameterBool);

        ///////////////////////////////////////////////////////////////
        // Video //////////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(Video_PlayFullscreen);
        OLO_ADD_INTERNAL_CALL(Video_Stop);
        OLO_ADD_INTERNAL_CALL(Video_Skip);
        OLO_ADD_INTERNAL_CALL(Video_IsPlaying);

        ///////////////////////////////////////////////////////////////
        // Audio Events ///////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(AudioEvents_PostTrigger);
        OLO_ADD_INTERNAL_CALL(AudioEvents_StopEvent);
        OLO_ADD_INTERNAL_CALL(AudioEvents_PauseEvent);
        OLO_ADD_INTERNAL_CALL(AudioEvents_ResumeEvent);
        OLO_ADD_INTERNAL_CALL(AudioEvents_StopAll);
        OLO_ADD_INTERNAL_CALL(AudioEvents_IsEventActive);

        ///////////////////////////////////////////////////////////////
        // UI/Particle/LightProbe (hand-written action/query only) ////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(UITextComponent_GetFont);
        OLO_ADD_INTERNAL_CALL(UITextComponent_SetFont);
        OLO_ADD_INTERNAL_CALL(UITextComponent_Measure);
        OLO_ADD_INTERNAL_CALL(UIPanelComponent_GetBackgroundTexture);
        OLO_ADD_INTERNAL_CALL(UIPanelComponent_SetBackgroundTexture);
        OLO_ADD_INTERNAL_CALL(LightProbeVolumeComponent_Dirty);
        OLO_ADD_INTERNAL_CALL(LightProbeVolumeComponent_GetTotalProbeCount);

        OLO_ADD_INTERNAL_CALL(Scene_GetWindEnabled);
        OLO_ADD_INTERNAL_CALL(Scene_SetWindEnabled);
        OLO_ADD_INTERNAL_CALL(Scene_GetWindDirection);
        OLO_ADD_INTERNAL_CALL(Scene_SetWindDirection);
        OLO_ADD_INTERNAL_CALL(Scene_GetWindSpeed);
        OLO_ADD_INTERNAL_CALL(Scene_SetWindSpeed);
        OLO_ADD_INTERNAL_CALL(Scene_GetWindGustStrength);
        OLO_ADD_INTERNAL_CALL(Scene_SetWindGustStrength);
        OLO_ADD_INTERNAL_CALL(Scene_GetWindTurbulenceIntensity);
        OLO_ADD_INTERNAL_CALL(Scene_SetWindTurbulenceIntensity);

        ///////////////////////////////////////////////////////////////
        // Streaming //////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(StreamingVolumeComponent_GetIsLoaded);
        OLO_ADD_INTERNAL_CALL(Scene_LoadRegion);
        OLO_ADD_INTERNAL_CALL(Scene_UnloadRegion);
        OLO_ADD_INTERNAL_CALL(Scene_GetStreamingEnabled);
        OLO_ADD_INTERNAL_CALL(Scene_SetStreamingEnabled);

        ///////////////////////////////////////////////////////////////
        // Networking ////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(Network_IsServer);
        OLO_ADD_INTERNAL_CALL(Network_IsClient);
        OLO_ADD_INTERNAL_CALL(Network_IsConnected);
        OLO_ADD_INTERNAL_CALL(Network_Connect);
        OLO_ADD_INTERNAL_CALL(Network_Disconnect);
        OLO_ADD_INTERNAL_CALL(Network_StartServer);
        OLO_ADD_INTERNAL_CALL(Network_StopServer);
        OLO_ADD_INTERNAL_CALL(Network_GetLocalClientID);
        OLO_ADD_INTERNAL_CALL(Network_GetCurrentTick);
        OLO_ADD_INTERNAL_CALL(Network_Spawn);
        OLO_ADD_INTERNAL_CALL(Network_Despawn);
        OLO_ADD_INTERNAL_CALL(Network_SendInput);
        OLO_ADD_INTERNAL_CALL(Network_RegisterRPC);
        OLO_ADD_INTERNAL_CALL(Network_InvokeRPC);

        ///////////////////////////////////////////////////////////////
        // Dialogue //////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(DialogueComponent_StartDialogue);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_AdvanceDialogue);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_SelectChoice);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_IsDialogueActive);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_EndDialogue);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_GetDialogueTree);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_SetDialogueTree);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_GetAutoTrigger);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_SetAutoTrigger);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_GetTriggerRadius);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_SetTriggerRadius);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_GetTriggerOnce);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_SetTriggerOnce);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_GetHasTriggered);
        OLO_ADD_INTERNAL_CALL(DialogueComponent_SetHasTriggered);

        OLO_ADD_INTERNAL_CALL(DialogueVariables_GetBool);
        OLO_ADD_INTERNAL_CALL(DialogueVariables_SetBool);
        OLO_ADD_INTERNAL_CALL(DialogueVariables_GetInt);
        OLO_ADD_INTERNAL_CALL(DialogueVariables_SetInt);
        OLO_ADD_INTERNAL_CALL(DialogueVariables_GetFloat);
        OLO_ADD_INTERNAL_CALL(DialogueVariables_SetFloat);
        OLO_ADD_INTERNAL_CALL(DialogueVariables_GetString);
        OLO_ADD_INTERNAL_CALL(DialogueVariables_SetString);
        OLO_ADD_INTERNAL_CALL(DialogueVariables_Has);
        OLO_ADD_INTERNAL_CALL(DialogueVariables_Clear);

        ///////////////////////////////////////////////////////////////
        // InstancedMeshComponent ////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(InstancedMeshComponent_GetInstanceCount);
        OLO_ADD_INTERNAL_CALL(InstancedMeshComponent_AddInstance);
        OLO_ADD_INTERNAL_CALL(InstancedMeshComponent_SetInstanceAnimation);
        OLO_ADD_INTERNAL_CALL(InstancedMeshComponent_ClearInstances);
        OLO_ADD_INTERNAL_CALL(InstancedMeshComponent_GetCastShadows);
        OLO_ADD_INTERNAL_CALL(InstancedMeshComponent_SetCastShadows);

        ///////////////////////////////////////////////////////////////
        // MaterialComponent /////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(MaterialComponent_GetShaderGraphHandle);
        OLO_ADD_INTERNAL_CALL(MaterialComponent_SetShaderGraphHandle);

        ///////////////////////////////////////////////////////////////
        // TerrainComponent (hand-written regeneration trigger) //////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(TerrainComponent_Regenerate);

        ///////////////////////////////////////////////////////////////
        // NavAgentComponent (hand-written action/query only) ////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(NavAgentComponent_HasPath);
        OLO_ADD_INTERNAL_CALL(NavAgentComponent_IsTargetUnreachable);
        OLO_ADD_INTERNAL_CALL(NavAgentComponent_ClearTarget);

        ///////////////////////////////////////////////////////////////
        // UIWorldAnchorComponent (hand-written UUID methods) ////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(UIWorldAnchorComponent_GetTargetEntity);
        OLO_ADD_INTERNAL_CALL(UIWorldAnchorComponent_SetTargetEntity);

        ///////////////////////////////////////////////////////////////
        // IKTargetComponent /////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetAimIKEnabled);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetAimIKEnabled);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetAimBoneIndex);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetAimBoneIndex);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetAimTarget);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetAimTarget);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetAimAxis);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetAimAxis);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetAimOffset);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetAimOffset);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetAimPoleVector);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetAimPoleVector);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetAimChainLength);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetAimChainLength);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetAimChainFactor);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetAimChainFactor);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetAimTargetEntity);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetAimTargetEntity);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetAimWeight);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetAimWeight);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetLimbIKEnabled);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetLimbIKEnabled);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetLimbBoneIndex);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetLimbBoneIndex);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetLimbTarget);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetLimbTarget);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetLimbChainLength);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetLimbChainLength);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetLimbTargetEntity);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetLimbTargetEntity);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetLimbWeight);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetLimbWeight);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetChainIKEnabled);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetChainIKEnabled);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetChainBoneIndex);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetChainBoneIndex);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetChainTarget);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetChainTarget);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetChainPoleVector);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetChainPoleVector);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetChainLength);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetChainLength);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetChainIterations);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetChainIterations);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetChainTolerance);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetChainTolerance);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetChainWeight);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetChainWeight);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_GetChainTargetEntity);
        OLO_ADD_INTERNAL_CALL(IKTargetComponent_SetChainTargetEntity);

        ///////////////////////////////////////////////////////////////
        // AnimationGraphComponent ////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(AnimationGraphComponent_SetFloat);
        OLO_ADD_INTERNAL_CALL(AnimationGraphComponent_SetBool);
        OLO_ADD_INTERNAL_CALL(AnimationGraphComponent_SetInt);
        OLO_ADD_INTERNAL_CALL(AnimationGraphComponent_SetTrigger);
        OLO_ADD_INTERNAL_CALL(AnimationGraphComponent_GetFloat);
        OLO_ADD_INTERNAL_CALL(AnimationGraphComponent_GetBool);
        OLO_ADD_INTERNAL_CALL(AnimationGraphComponent_GetInt);
        OLO_ADD_INTERNAL_CALL(AnimationGraphComponent_GetCurrentState);

        ///////////////////////////////////////////////////////////////
        // MorphTargetComponent //////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(MorphTargetComponent_SetWeight);
        OLO_ADD_INTERNAL_CALL(MorphTargetComponent_GetWeight);
        OLO_ADD_INTERNAL_CALL(MorphTargetComponent_ResetAll);
        OLO_ADD_INTERNAL_CALL(MorphTargetComponent_GetTargetCount);
        OLO_ADD_INTERNAL_CALL(MorphTargetComponent_ApplyExpression);

        ///////////////////////////////////////////////////////////////
        // SaveGame //////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(SaveGame_Save);
        OLO_ADD_INTERNAL_CALL(SaveGame_Load);
        OLO_ADD_INTERNAL_CALL(SaveGame_QuickSave);
        OLO_ADD_INTERNAL_CALL(SaveGame_QuickLoad);
        OLO_ADD_INTERNAL_CALL(SaveGame_DeleteSave);
        OLO_ADD_INTERNAL_CALL(SaveGame_ValidateSave);
        OLO_ADD_INTERNAL_CALL(SaveGame_GetLastLoadFailureResult);
        OLO_ADD_INTERNAL_CALL(SaveGame_GetLastLoadFailureMessage);

        // BehaviorTreeComponent
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_SetBlackboardBool);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_GetBlackboardBool);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_SetBlackboardInt);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_GetBlackboardInt);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_SetBlackboardFloat);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_GetBlackboardFloat);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_SetBlackboardString);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_GetBlackboardString);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_SetBlackboardVec3);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_GetBlackboardVec3);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_RemoveBlackboardKey);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_HasBlackboardKey);
        OLO_ADD_INTERNAL_CALL(BehaviorTreeComponent_IsRunning);

        // StateMachineComponent
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_SetBlackboardBool);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_GetBlackboardBool);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_SetBlackboardInt);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_GetBlackboardInt);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_SetBlackboardFloat);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_GetBlackboardFloat);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_SetBlackboardString);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_GetBlackboardString);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_SetBlackboardVec3);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_GetBlackboardVec3);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_RemoveBlackboardKey);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_HasBlackboardKey);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_GetCurrentState);
        OLO_ADD_INTERNAL_CALL(StateMachineComponent_ForceTransition);

        ///////////////////////////////////////////////////////////////
        // Inventory //////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(InventoryComponent_AddItem);
        OLO_ADD_INTERNAL_CALL(InventoryComponent_RemoveItem);
        OLO_ADD_INTERNAL_CALL(InventoryComponent_HasItem);
        OLO_ADD_INTERNAL_CALL(InventoryComponent_CountItem);
        OLO_ADD_INTERNAL_CALL(InventoryComponent_GetCurrency);
        OLO_ADD_INTERNAL_CALL(InventoryComponent_SetCurrency);

        ///////////////////////////////////////////////////////////////
        // Quest //////////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_AcceptQuest);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_AbandonQuest);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_CompleteQuest);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_IsQuestActive);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_HasCompletedQuest);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_IncrementObjective);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_NotifyKill);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_NotifyCollect);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_NotifyInteract);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_NotifyReachLocation);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_SetPlayerLevel);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_GetPlayerLevel);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_SetReputation);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_GetReputation);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_SetItemCount);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_GetItemCount);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_SetStat);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_GetStat);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_SetPlayerClass);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_GetPlayerClass);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_SetPlayerFaction);
        OLO_ADD_INTERNAL_CALL(QuestJournalComponent_GetPlayerFaction);

        ///////////////////////////////////////////////////////////////
        // AbilityComponent ///////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(AbilityComponent_GetAttribute);
        OLO_ADD_INTERNAL_CALL(AbilityComponent_SetAttribute);
        OLO_ADD_INTERNAL_CALL(AbilityComponent_GetCurrentAttribute);
        OLO_ADD_INTERNAL_CALL(AbilityComponent_TryActivateAbility);
        OLO_ADD_INTERNAL_CALL(AbilityComponent_HasTag);
        OLO_ADD_INTERNAL_CALL(AbilityComponent_AddTag);
        OLO_ADD_INTERNAL_CALL(AbilityComponent_RemoveTag);
        OLO_ADD_INTERNAL_CALL(AbilityComponent_ApplyDamageToTarget);
        OLO_ADD_INTERNAL_CALL(AbilityComponent_TryActivateAbilityOnTarget);

        ///////////////////////////////////////////////////////////////
        // Progression ////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_GrantExperience);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_GetLevel);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_GetXP);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_GetXPToNextLevel);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_GetMaxLevel);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_GetAttributePoints);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_GetSkillPoints);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_SpendAttributePoint);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_RefundAttributePoint);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_Respec);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_UnlockSkillNode);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_RefundSkillNode);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_RespecSkills);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_CanUnlockSkillNode);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_IsNodeUnlocked);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_InitializeFromClass);
        OLO_ADD_INTERNAL_CALL(ProgressionComponent_GetClassID);

        ///////////////////////////////////////////////////////////////
        // Physics ////////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(Physics_Raycast);
        OLO_ADD_INTERNAL_CALL(Physics_GetContacts);
        OLO_ADD_INTERNAL_CALL(Physics_RaycastPickVolumes);
        OLO_ADD_INTERNAL_CALL(Rigidbody3DComponent_ApplyLinearImpulse);
        OLO_ADD_INTERNAL_CALL(Rigidbody3DComponent_GetLinearVelocity);
        OLO_ADD_INTERNAL_CALL(Rigidbody3DComponent_SetLinearVelocity);
        OLO_ADD_INTERNAL_CALL(Rigidbody3DComponent_GetAngularVelocity);
        OLO_ADD_INTERNAL_CALL(Rigidbody3DComponent_SetAngularVelocity);
        OLO_ADD_INTERNAL_CALL(Entity_AttachTo);
        OLO_ADD_INTERNAL_CALL(AnimationStateComponent_PlayClip);
        OLO_ADD_INTERNAL_CALL(SkeletonComponent_GetBoneIndex);
        OLO_ADD_INTERNAL_CALL(AnimationStateComponent_GetCurrentClip);
        OLO_ADD_INTERNAL_CALL(AnimationStateComponent_GetCurrentTime);
        OLO_ADD_INTERNAL_CALL(AnimationStateComponent_GetClipDuration);
        OLO_ADD_INTERNAL_CALL(Entity_Detach);
        OLO_ADD_INTERNAL_CALL(Entity_GetWorldTranslation);
        OLO_ADD_INTERNAL_CALL(Entity_AttachInPlace);

        ///////////////////////////////////////////////////////////////
        // Camera /////////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(Camera_ScreenToWorldRay);
        OLO_ADD_INTERNAL_CALL(Camera_RenderedScreenToWorldRay);

        ///////////////////////////////////////////////////////////////
        // Mouse Input ////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(Input_GetMousePosition);
        OLO_ADD_INTERNAL_CALL(Input_GetWindowSize);
        OLO_ADD_INTERNAL_CALL(Input_IsMouseButtonDown);
        OLO_ADD_INTERNAL_CALL(Input_GetMouseScrollDelta);
        OLO_ADD_INTERNAL_CALL(Input_GetMouseScrollYTotal);
        OLO_ADD_INTERNAL_CALL(StrategyCamera_Step);
        OLO_ADD_INTERNAL_CALL(Input_SetCursorMode);
        OLO_ADD_INTERNAL_CALL(Input_GetCursorMode);

        ///////////////////////////////////////////////////////////////
        // ShaderLibrary3D ///////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(ShaderLibrary3D_LoadShader);
        OLO_ADD_INTERNAL_CALL(ShaderLibrary3D_Exists);
        OLO_ADD_INTERNAL_CALL(ShaderLibrary3D_GetShaderName);
        OLO_ADD_INTERNAL_CALL(ShaderLibrary3D_ReloadAll);
        OLO_ADD_INTERNAL_CALL(ShaderLibrary3D_ReloadShader);
        OLO_ADD_INTERNAL_CALL(ShaderLibrary3D_GetShaderCount);

        ///////////////////////////////////////////////////////////////
        // ShaderLibrary2D ///////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(ShaderLibrary2D_LoadShader);
        OLO_ADD_INTERNAL_CALL(ShaderLibrary2D_Exists);
        OLO_ADD_INTERNAL_CALL(ShaderLibrary2D_GetShaderName);
        OLO_ADD_INTERNAL_CALL(ShaderLibrary2D_ReloadAll);
        OLO_ADD_INTERNAL_CALL(ShaderLibrary2D_ReloadShader);
        OLO_ADD_INTERNAL_CALL(ShaderLibrary2D_GetShaderCount);

        ///////////////////////////////////////////////////////////////
        // Application / Time /////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(Application_GetTimeScale);
        OLO_ADD_INTERNAL_CALL(Application_SetTimeScale);
        OLO_ADD_INTERNAL_CALL(Application_QuitGame);
        OLO_ADD_INTERNAL_CALL(UserSettings_GetInterfaceRevision);
        OLO_ADD_INTERNAL_CALL(UserSettings_GetInterfaceTheme);
        OLO_ADD_INTERNAL_CALL(UserSettings_SaveInterfaceTheme);

        ///////////////////////////////////////////////////////////////
        // Scene //////////////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(Scene_ReloadCurrentScene);
        OLO_ADD_INTERNAL_CALL(Scene_LoadScene);
        OLO_ADD_INTERNAL_CALL(Scene_LoadSceneFromSave);

        ///////////////////////////////////////////////////////////////
        // Localization ///////////////////////////////////////////////
        ///////////////////////////////////////////////////////////////
        OLO_ADD_INTERNAL_CALL(Localization_Get);
        OLO_ADD_INTERNAL_CALL(Localization_Format);
        OLO_ADD_INTERNAL_CALL(Localization_FormatPlural);
        OLO_ADD_INTERNAL_CALL(Localization_SetLocale);
        OLO_ADD_INTERNAL_CALL(Localization_GetCurrentLocale);
        OLO_ADD_INTERNAL_CALL(Localization_HasKey);
        OLO_ADD_INTERNAL_CALL(Localization_ResolveLocalizedText);
        OLO_ADD_INTERNAL_CALL(Localization_FormatInt);
        OLO_ADD_INTERNAL_CALL(Localization_FormatFloat);
        OLO_ADD_INTERNAL_CALL(Localization_ClearMissingKeys);
        OLO_ADD_INTERNAL_CALL(Localization_GeneratePseudoLocale);
        OLO_ADD_INTERNAL_CALL(Localization_FormatCurrency);
        OLO_ADD_INTERNAL_CALL(Localization_FormatList);
        OLO_ADD_INTERNAL_CALL(Localization_FormatDate);
        OLO_ADD_INTERNAL_CALL(Localization_FormatTime);
        OLO_ADD_INTERNAL_CALL(Localization_FormatRelativeTime);

        // Native game module contract (issue #1731)
        OLO_ADD_INTERNAL_CALL(GameCommands_Submit);
        OLO_ADD_INTERNAL_CALL(GameCommands_GetOutcomeStatus);
        OLO_ADD_INTERNAL_CALL(GameCommands_GetOutcomeReason);
        OLO_ADD_INTERNAL_CALL(TerrainOverlay_Show);
        OLO_ADD_INTERNAL_CALL(TerrainOverlay_Hide);
        OLO_ADD_INTERNAL_CALL(TerrainOverlay_IsShown);
        OLO_ADD_INTERNAL_CALL(GroundMark_NewId);
        OLO_ADD_INTERNAL_CALL(GroundMark_SetBand);
        OLO_ADD_INTERNAL_CALL(GroundMark_SetDisc);
        OLO_ADD_INTERNAL_CALL(GroundMark_Remove);
        OLO_ADD_INTERNAL_CALL(GameState_GetVersion);
        OLO_ADD_INTERNAL_CALL(GameState_GetRowCount);
        OLO_ADD_INTERNAL_CALL(GameState_ReadColumn);

        // Content definitions (issue #1843)
        OLO_ADD_INTERNAL_CALL(GameContent_GetUnavailableReason);
        OLO_ADD_INTERNAL_CALL(GameContent_GetRevision);
        OLO_ADD_INTERNAL_CALL(GameContent_GetFingerprint);
        OLO_ADD_INTERNAL_CALL(GameContent_GetIds);
        OLO_ADD_INTERNAL_CALL(GameContent_GetReference);
        OLO_ADD_INTERNAL_CALL(GameContent_GetString);
        OLO_ADD_INTERNAL_CALL(GameContent_GetInteger);
        OLO_ADD_INTERNAL_CALL(GameContent_GetNumber);
        OLO_ADD_INTERNAL_CALL(GameContent_GetBool);
        OLO_ADD_INTERNAL_CALL(GameContent_GetVector3);
        OLO_ADD_INTERNAL_CALL(GameContent_GetVector4);
        OLO_ADD_INTERNAL_CALL(GameContent_GetReferences);
    }

} // namespace OloEngine

#else // !OLO_ENABLE_CSHARP_SCRIPTING

namespace OloEngine
{
    void ScriptGlue::RegisterComponents() {}
    void ScriptGlue::RegisterFunctions() {}
    void ScriptGlue::RegisterGameModule() {}
} // namespace OloEngine

#endif // OLO_ENABLE_CSHARP_SCRIPTING
