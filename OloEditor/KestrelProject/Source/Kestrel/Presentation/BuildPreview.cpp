#include "OloEnginePCH.h"

#include "Kestrel/Presentation/BuildPreview.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Snow/KestrelSnowpack.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <charconv>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace Kestrel::BuildPreview
{
    using namespace OloEngine;

    namespace
    {
        struct State
        {
            Scene* ActiveScene = nullptr;
            u64 BuildingEntity = 0;
            u64 BuildingModelHandle = 0;
            bool BuildingValid = true;

            std::unordered_map<u64, Ref<MeshSource>> Models;
            std::unordered_set<u64> LoggedPending;
        };

        State& PreviewState()
        {
            static State s_State;
            return s_State;
        }

        void BindScene(Scene& scene)
        {
            State& state = PreviewState();
            if (state.ActiveScene != &scene)
            {
                state.ActiveScene = &scene;
                state.BuildingEntity = 0;
                state.BuildingModelHandle = 0;
            }
        }

        void DestroyEntityIfAlive(Scene& scene, u64& id)
        {
            if (id == 0)
                return;
            if (auto entity = scene.TryGetEntityWithUUID(UUID(id)))
                scene.DestroyEntity(*entity);
            id = 0;
        }

        Ref<MeshSource> TryAcquireModel(u64 handle, bool loadModels)
        {
            if (handle == 0)
                return nullptr;
            State& state = PreviewState();
            if (const auto it = state.Models.find(handle); it != state.Models.end())
                return it->second;
            if (!loadModels || !Project::HasAssetManager())
                return nullptr;

            const auto result = AssetManager::GetAssetAsync<MeshSource>(AssetHandle(handle));
            if (result.IsReady && result.Ptr)
            {
                state.Models.emplace(handle, result.Ptr);
                state.LoggedPending.erase(handle);
                return result.Ptr;
            }

            if (state.LoggedPending.insert(handle).second)
            {
                if (!AssetManager::IsAssetHandleValid(AssetHandle(handle)))
                    OLO_WARN("[Kestrel] Build preview model {} is not a valid asset; showing outline only", handle);
                else
                    OLO_INFO("[Kestrel] Build preview model {} is loading; showing outline until ready", handle);
            }
            return nullptr;
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        bool ScriptShowBuilding(u64 definition, const glm::vec3* absoluteBase, f32 heading, bool valid)
        {
            Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene || !absoluteBase)
                return false;
            return ShowBuilding(*scene, ContentRef{ definition }, *absoluteBase, heading, valid, true);
        }

        void ScriptHideBuilding()
        {
            if (Scene* scene = ScriptEngine::GetSceneContext())
                HideBuilding(*scene);
        }

        void ScriptHide()
        {
            if (Scene* scene = ScriptEngine::GetSceneContext())
                Hide(*scene);
        }
#endif
    } // namespace

    void ConfigureMaterial(Material& material, bool valid)
    {
        material.SetBaseColorFactor(valid ? kValidColor : kInvalidColor);
        material.SetAlphaMode(AlphaMode::Blend);
        material.SetFlag(MaterialFlag::Blend, true);
        material.SetFlag(MaterialFlag::DepthTest, true);
        material.SetFlag(MaterialFlag::DisableShadowCasting, true);
        material.SetMetallicFactor(0.0f);
        material.SetRoughnessFactor(0.85f);
    }

    u64 ParseMeshHandle(const ContentDefinition& definition, std::string_view field)
    {
        const std::string_view mesh = definition.GetString(field).value_or("0");
        if (mesh == "0" || mesh.empty())
            return 0;
        u64 handle = 0;
        const auto [end, error] = std::from_chars(mesh.data(), mesh.data() + mesh.size(), handle);
        return (error == std::errc{} && end == mesh.data() + mesh.size()) ? handle : 0;
    }

    BuildingPlan PlanBuilding(const Scene& scene, ContentRef definitionRef, const glm::vec3& absoluteBase, f32 heading)
    {
        BuildingPlan plan;
        plan.Translation = scene.AbsoluteToRebased(absoluteBase);
        plan.Scale = glm::vec3(1.0f);
        plan.Heading = std::isfinite(heading) ? heading : 0.0f;

        const auto content = Content::ForScene(scene);
        const ContentDefinition* definition = content ? content->Find(definitionRef) : nullptr;
        if (!definition)
            return plan;

        plan.RoofSnow = Construction::KeepsRoofSnow(false, Snow::DepthAt(scene, { absoluteBase.x, absoluteBase.z }));
        if (plan.RoofSnow)
            plan.ModelHandle = ParseMeshHandle(*definition, "SnowMesh");
        if (plan.ModelHandle == 0)
            plan.ModelHandle = ParseMeshHandle(*definition, "Mesh");
        return plan;
    }

    bool ShowBuilding(Scene& scene, ContentRef definition, const glm::vec3& absoluteBase, f32 heading, bool valid, bool loadModels)
    {
        if (!std::isfinite(absoluteBase.x) || !std::isfinite(absoluteBase.y) || !std::isfinite(absoluteBase.z))
        {
            HideBuilding(scene);
            return false;
        }
        BindScene(scene);
        State& state = PreviewState();

        const BuildingPlan plan = PlanBuilding(scene, definition, absoluteBase, heading);
        const Ref<MeshSource> model = TryAcquireModel(plan.ModelHandle, loadModels);
        if (!model)
        {
            HideBuilding(scene);
            return false;
        }

        Entity entity;
        if (state.BuildingEntity != 0)
        {
            if (auto existing = scene.TryGetEntityWithUUID(UUID(state.BuildingEntity)))
                entity = *existing;
            else
                state.BuildingEntity = 0;
        }

        if (!entity)
        {
            entity = scene.CreateEntity("Building preview");
            scene.MarkRuntimeOwned(entity);
            entity.AddComponent<MeshComponent>(model);
            auto& mat = entity.AddComponent<MaterialComponent>().m_Material;
            ConfigureMaterial(mat, valid);
            state.BuildingEntity = static_cast<u64>(entity.GetUUID());
            state.BuildingModelHandle = plan.ModelHandle;
            state.BuildingValid = valid;
        }
        else
        {
            if (state.BuildingModelHandle != plan.ModelHandle)
            {
                entity.GetComponent<MeshComponent>().m_MeshSource = model;
                state.BuildingModelHandle = plan.ModelHandle;
            }
            if (state.BuildingValid != valid)
            {
                ConfigureMaterial(entity.GetComponent<MaterialComponent>().m_Material, valid);
                state.BuildingValid = valid;
            }
        }

        auto& transform = entity.GetComponent<TransformComponent>();
        transform.Translation = plan.Translation;
        transform.SetRotationEuler({ 0.0f, plan.Heading, 0.0f });
        transform.Scale = plan.Scale;
        return true;
    }

    void HideBuilding(Scene& scene)
    {
        BindScene(scene);
        State& state = PreviewState();
        DestroyEntityIfAlive(scene, state.BuildingEntity);
        state.BuildingModelHandle = 0;
    }

    void Hide(Scene& scene)
    {
        HideBuilding(scene);
    }

    void OnWorldRebase(Scene& scene, const glm::vec3& shift)
    {
        State& state = PreviewState();
        if (state.ActiveScene != &scene || state.BuildingEntity == 0)
            return;
        if (auto entity = scene.TryGetEntityWithUUID(UUID(state.BuildingEntity)))
            entity->GetComponent<TransformComponent>().Translation -= shift;
    }

    void CacheModelForTest(u64 handle, const Ref<MeshSource>& model)
    {
        if (handle == 0 || !model)
            return;
        State& state = PreviewState();
        state.Models[handle] = model;
        state.LoggedPending.erase(handle);
    }

    void ClearCache()
    {
        State& state = PreviewState();
        state.ActiveScene = nullptr;
        state.BuildingEntity = 0;
        state.BuildingModelHandle = 0;
        state.Models.clear();
        state.LoggedPending.clear();
    }

    void Register(GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_ShowBuilding", reinterpret_cast<const void*>(&ScriptShowBuilding));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_HideBuilding", reinterpret_cast<const void*>(&ScriptHideBuilding));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_Hide", reinterpret_cast<const void*>(&ScriptHide));
#else
        (void)registry;
#endif
    }
} // namespace Kestrel::BuildPreview
