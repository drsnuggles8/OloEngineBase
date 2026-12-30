#include "OloEnginePCH.h"

#include "Kestrel/Presentation/BuildPreview.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Snow/KestrelSnowpack.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <charconv>
#include <cmath>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Kestrel::BuildPreview
{
    using namespace OloEngine;

    namespace
    {
        struct PartSlot
        {
            u64 EntityId = 0;
            const MeshSource* MeshPtr = nullptr;
            bool Valid = true;
        };

        struct State
        {
            Scene* ActiveScene = nullptr;
            u64 BuildingEntity = 0;
            u64 BuildingModelHandle = 0;
            bool BuildingValid = true;

            TArray<PartSlot> LiftParts;
            TArray<PartSlot> RopeParts;
            ContentRef StagedLiftType;
            bool StagedLiftValid = true;
            TArray<LiftSupport> StagedSupports;

            std::unordered_map<u64, Ref<MeshSource>> Models;
            std::map<std::pair<u64, i32>, Ref<MeshSource>> FittedTowers;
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
                state.LiftParts.Reset();
                state.RopeParts.Reset();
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

        void TrimSlots(Scene& scene, TArray<PartSlot>& slots, i32 keep)
        {
            while (slots.Num() > keep)
            {
                DestroyEntityIfAlive(scene, slots.Last().EntityId);
                slots.Pop();
            }
        }

        void SyncPartSlot(Scene& scene, PartSlot& slot, const char* name, const Ref<MeshSource>& mesh,
                          const glm::vec3& translation, const glm::vec3& rotationEuler, const glm::vec3& scale, bool valid)
        {
            Entity entity;
            if (slot.EntityId != 0)
            {
                if (auto existing = scene.TryGetEntityWithUUID(UUID(slot.EntityId)))
                    entity = *existing;
                else
                    slot.EntityId = 0;
            }
            if (!entity)
            {
                entity = scene.CreateEntity(name);
                scene.MarkRuntimeOwned(entity);
                entity.AddComponent<MeshComponent>(mesh);
                auto& mat = entity.AddComponent<MaterialComponent>().m_Material;
                ConfigureMaterial(mat, valid);
                slot.EntityId = static_cast<u64>(entity.GetUUID());
                slot.MeshPtr = mesh.Raw();
                slot.Valid = valid;
            }
            else
            {
                if (slot.MeshPtr != mesh.Raw())
                {
                    entity.GetComponent<MeshComponent>().m_MeshSource = mesh;
                    slot.MeshPtr = mesh.Raw();
                }
                if (slot.Valid != valid)
                {
                    ConfigureMaterial(entity.GetComponent<MaterialComponent>().m_Material, valid);
                    slot.Valid = valid;
                }
            }
            auto& transform = entity.GetComponent<TransformComponent>();
            transform.Translation = translation;
            transform.SetRotationEuler(rotationEuler);
            transform.Scale = scale;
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

        Ref<MeshSource> TryAcquireFittedTower(u64 handle, f32 nominal, f32 height, bool loadModels)
        {
            const Ref<MeshSource> base = TryAcquireModel(handle, loadModels);
            if (!base)
                return nullptr;
            if (base->GetVertices().IsEmpty() || base->GetIndices().IsEmpty() || std::abs(nominal - height) < 1e-4f)
                return base;
            const i32 heightCm = static_cast<i32>(std::lround(height * 100.0f));
            State& state = PreviewState();
            const std::pair key{ handle, heightCm };
            if (const auto it = state.FittedTowers.find(key); it != state.FittedTowers.end())
                return it->second;
            Ref<MeshSource> fitted = LiftVisuals::BuildFittedTowerMesh(*base, nominal, height);
            state.FittedTowers.emplace(key, fitted);
            return fitted;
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

        void ScriptBeginLift(u64 type, bool valid)
        {
            State& state = PreviewState();
            state.StagedLiftType = ContentRef{ type };
            state.StagedLiftValid = valid;
            state.StagedSupports.Reset();
        }

        void ScriptAddLiftSupport(const glm::vec3* pivot, f32 height, f32 heading)
        {
            if (!pivot)
                return;
            PreviewState().StagedSupports.Add(LiftSupport{ *pivot, height, heading });
        }

        i32 ScriptCommitLift()
        {
            Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene)
                return 0;
            const State& state = PreviewState();
            return ShowLift(*scene, state.StagedLiftType,
                            { state.StagedSupports.GetData(), static_cast<sizet>(state.StagedSupports.Num()) },
                            state.StagedLiftValid, true);
        }

        void ScriptHideLift()
        {
            if (Scene* scene = ScriptEngine::GetSceneContext())
                HideLift(*scene);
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
            entity = scene.CreateEntity("Placement preview");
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

    i32 ShowLift(Scene& scene, ContentRef type, std::span<const LiftSupport> supports, bool valid, bool loadModels)
    {
        BindScene(scene);
        if (supports.size() < 2)
        {
            HideLift(scene);
            return 0;
        }
        const auto content = Content::ForScene(scene);
        const ContentDefinition* definition = content ? content->Find(type) : nullptr;
        const auto machine = definition ? Lifts::MachineOf(*definition) : std::nullopt;
        if (!machine)
        {
            HideLift(scene);
            return 0;
        }

        const LiftVisuals::SupportParts parts = LiftVisuals::SupportPartsFor(*machine);
        State& state = PreviewState();

        i32 activeParts = 0;
        const sizet last = supports.size() - 1;
        for (sizet i = 0; i < supports.size(); ++i)
        {
            const LiftSupport& support = supports[i];
            if (!std::isfinite(support.Pivot.x) || !std::isfinite(support.Pivot.y) || !std::isfinite(support.Pivot.z) ||
                !std::isfinite(support.Height) || !std::isfinite(support.Heading))
                continue;

            Ref<MeshSource> mesh;
            if (i == 0)
                mesh = TryAcquireModel(parts.StationAsset[0], loadModels);
            else if (i == last)
                mesh = TryAcquireModel(parts.StationAsset[1], loadModels);
            else
                mesh = TryAcquireFittedTower(parts.TowerAsset, parts.TowerNominalHeight, support.Height, loadModels);

            if (!mesh)
                continue;

            if (activeParts >= state.LiftParts.Num())
                state.LiftParts.Add(PartSlot{});
            SyncPartSlot(scene, state.LiftParts[activeParts], "Lift preview", mesh,
                         scene.AbsoluteToRebased(support.Pivot), { 0.0f, support.Heading, 0.0f }, glm::vec3(1.0f), valid);
            ++activeParts;
        }
        TrimSlots(scene, state.LiftParts, activeParts);

        // Rope as straight line pieces between consecutive support tops.
        const Ref<MeshSource> ropeCube = MeshPrimitives::CreateSharedDefault(MeshPrimitives::SharedDefault::Cube)->GetMeshSource();
        i32 activeRopes = 0;
        for (sizet i = 1; i < supports.size(); ++i)
        {
            const glm::vec3 from = scene.AbsoluteToRebased(supports[i - 1].Pivot) + glm::vec3(0.0f, supports[i - 1].Height, 0.0f);
            const glm::vec3 to = scene.AbsoluteToRebased(supports[i].Pivot) + glm::vec3(0.0f, supports[i].Height, 0.0f);
            const glm::vec3 along = to - from;
            const f32 run = std::hypot(along.x, along.z);
            const f32 length = std::hypot(run, along.y);
            if (!std::isfinite(length) || length <= 1e-4f)
                continue;
            const glm::vec3 rotation{ -std::atan2(along.y, run), std::atan2(along.x, along.z), 0.0f };
            if (activeRopes >= state.RopeParts.Num())
                state.RopeParts.Add(PartSlot{});
            SyncPartSlot(scene, state.RopeParts[activeRopes], "Lift preview", ropeCube,
                         0.5f * (from + to), rotation, { 0.15f, 0.15f, length }, valid);
            ++activeRopes;
        }
        TrimSlots(scene, state.RopeParts, activeRopes);

        return static_cast<i32>(supports.size());
    }

    void HideLift(Scene& scene)
    {
        BindScene(scene);
        State& state = PreviewState();
        TrimSlots(scene, state.LiftParts, 0);
        TrimSlots(scene, state.RopeParts, 0);
        state.StagedSupports.Reset();
    }

    void Hide(Scene& scene)
    {
        HideBuilding(scene);
        HideLift(scene);
    }

    void OnWorldRebase(Scene& scene, const glm::vec3& shift)
    {
        State& state = PreviewState();
        if (state.ActiveScene != &scene)
            return;
        const auto move = [&](u64 id)
        {
            if (id == 0)
                return;
            if (auto entity = scene.TryGetEntityWithUUID(UUID(id)))
                entity->GetComponent<TransformComponent>().Translation -= shift;
        };
        move(state.BuildingEntity);
        for (const auto& slot : state.LiftParts)
            move(slot.EntityId);
        for (const auto& slot : state.RopeParts)
            move(slot.EntityId);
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
        state.LiftParts.Reset();
        state.RopeParts.Reset();
        state.StagedSupports.Reset();
        state.Models.clear();
        state.FittedTowers.clear();
        state.LoggedPending.clear();
    }

    void Register(GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_GetBuilding", reinterpret_cast<const void*>(&ScriptShowBuilding));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_GetHideBuilding", reinterpret_cast<const void*>(&ScriptHideBuilding));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_GetBeginLift", reinterpret_cast<const void*>(&ScriptBeginLift));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_GetAddLiftSupport", reinterpret_cast<const void*>(&ScriptAddLiftSupport));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_GetCommitLift", reinterpret_cast<const void*>(&ScriptCommitLift));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_GetHideLift", reinterpret_cast<const void*>(&ScriptHideLift));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_GetHide", reinterpret_cast<const void*>(&ScriptHide));
#else
        (void)registry;
#endif
    }
} // namespace Kestrel::BuildPreview
