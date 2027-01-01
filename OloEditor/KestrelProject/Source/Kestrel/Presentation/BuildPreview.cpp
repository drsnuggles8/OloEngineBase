#include "OloEnginePCH.h"

#include "Kestrel/Presentation/BuildPreview.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/ScriptText.h"
#include "Kestrel/Presentation/SkiClass.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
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

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Kestrel::BuildPreview
{
    using namespace OloEngine;

    struct PreviewPartSlot
    {
        u64 EntityId = 0;
        u64 CoveredEntityId = 0;
        const MeshSource* MeshPtr = nullptr;
        bool Valid = true;
    };

    // Owned by a runtime-only entity inside the Scene (not named *Component so
    // OloHeaderTool does not sweep or serialize it). Released automatically when
    // the Scene closes, before the renderer shuts down, and never shared across
    // a new Scene allocated at the same address.
    struct PreviewState
    {
        const Scene* OwnerScene = nullptr;
        PreviewPartSlot Building;
        TArray<PreviewPartSlot> LiftParts;
        TArray<PreviewPartSlot> RopeParts;

        std::unordered_map<u64, Ref<MeshSource>> Models;
        std::map<std::pair<u64, i32>, Ref<MeshSource>> FittedTowers;
        std::unordered_set<u64> LoggedPending;

        ~PreviewState();
    };
} // namespace Kestrel::BuildPreview

namespace OloEngine
{
    template<>
    void Scene::OnComponentAdded<Kestrel::BuildPreview::PreviewState>(Entity, Kestrel::BuildPreview::PreviewState&)
    {
    }
} // namespace OloEngine

namespace Kestrel::BuildPreview
{
    using PartSlot = PreviewPartSlot;

    namespace
    {
        struct PendingBuildingRequest
        {
            bool Active = false;
            bool Show = false;
            ContentRef Definition;
            glm::vec3 AbsoluteBase{ 0.0f };
            f32 Heading = 0.0f;
            bool Valid = true;
        };

        struct PendingLiftRequest
        {
            bool Active = false;
            bool Show = false;
            ContentRef Type;
            bool Valid = true;
            std::vector<LiftSupport> Supports;
        };

        struct PendingSceneQueue
        {
            PendingBuildingRequest Building;
            PendingLiftRequest Lift;
            ContentRef StagedLiftType;
            bool StagedLiftValid = true;
            std::vector<LiftSupport> StagedSupports;
        };

        std::mutex s_PendingMutex;
        std::unordered_map<const Scene*, PendingSceneQueue> s_Pending;

        void DropPending(const Scene* scene)
        {
            if (!scene)
                return;
            std::scoped_lock lock(s_PendingMutex);
            s_Pending.erase(scene);
        }

        const PreviewState* FindState(const Scene& scene)
        {
            const auto roots = scene.GetAllEntitiesWith<PreviewState>();
            return roots.begin() == roots.end() ? nullptr : &roots.get<PreviewState>(*roots.begin());
        }

        PreviewState* FindState(Scene& scene)
        {
            const auto roots = scene.GetAllEntitiesWith<PreviewState>();
            return roots.begin() == roots.end() ? nullptr : &roots.get<PreviewState>(*roots.begin());
        }

        PreviewState& EnsureState(Scene& scene)
        {
            if (PreviewState* existing = FindState(scene))
                return *existing;
            Entity holder = scene.CreateEntity("Kestrel Build Preview State");
            scene.MarkRuntimeOwned(holder);
            auto& state = holder.AddComponent<PreviewState>();
            state.OwnerScene = &scene;
            return state;
        }

        void DestroyEntityIfAlive(Scene& scene, u64& id)
        {
            if (id == 0)
                return;
            if (auto entity = scene.TryGetEntityWithUUID(UUID(id)))
                scene.DestroyEntity(*entity);
            id = 0;
        }

        void ClearSlot(Scene& scene, PartSlot& slot)
        {
            DestroyEntityIfAlive(scene, slot.EntityId);
            DestroyEntityIfAlive(scene, slot.CoveredEntityId);
            slot.MeshPtr = nullptr;
        }

        void TrimSlots(Scene& scene, TArray<PartSlot>& slots, i32 keep)
        {
            while (slots.Num() > keep)
            {
                ClearSlot(scene, slots.Last());
                slots.Pop();
            }
        }

        void SyncOneEntity(Scene& scene, u64& entityId, bool meshChanged, bool validChanged, const char* name,
                           const Ref<MeshSource>& mesh, const glm::vec3& translation, const glm::vec3& rotationEuler,
                           const glm::vec3& scale, bool valid, bool coveredPass)
        {
            Entity entity;
            if (entityId != 0)
            {
                if (auto existing = scene.TryGetEntityWithUUID(UUID(entityId)))
                    entity = *existing;
                else
                    entityId = 0;
            }
            if (!entity)
            {
                entity = scene.CreateEntity(name);
                scene.MarkRuntimeOwned(entity);
                entity.AddComponent<MeshComponent>(mesh);
                auto& mat = entity.AddComponent<MaterialComponent>().m_Material;
                ConfigureMaterial(mat, valid, coveredPass);
                entityId = static_cast<u64>(entity.GetUUID());
            }
            else
            {
                if (meshChanged)
                    entity.GetComponent<MeshComponent>().m_MeshSource = mesh;
                if (validChanged)
                    ConfigureMaterial(entity.GetComponent<MaterialComponent>().m_Material, valid, coveredPass);
            }
            auto& transform = entity.GetComponent<TransformComponent>();
            transform.Translation = translation;
            transform.SetRotationEuler(rotationEuler);
            transform.Scale = scale;
        }

        void SyncPartSlot(Scene& scene, PartSlot& slot, const char* name, const Ref<MeshSource>& mesh,
                          const glm::vec3& translation, const glm::vec3& rotationEuler, const glm::vec3& scale,
                          bool valid, bool withCoveredPass)
        {
            const bool meshChanged = slot.MeshPtr != mesh.Raw();
            const bool validChanged = slot.Valid != valid;
            SyncOneEntity(scene, slot.EntityId, meshChanged, validChanged, name, mesh,
                          translation, rotationEuler, scale, valid, false);
            if (withCoveredPass)
                SyncOneEntity(scene, slot.CoveredEntityId, meshChanged, validChanged, name, mesh,
                              translation, rotationEuler, scale, valid, true);
            else
                DestroyEntityIfAlive(scene, slot.CoveredEntityId);
            slot.MeshPtr = mesh.Raw();
            slot.Valid = valid;
        }

        Ref<MeshSource> TryAcquireModel(PreviewState& state, u64 handle, bool loadModels)
        {
            if (handle == 0)
                return nullptr;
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

        std::pair<u64, i32> TowerCacheKey(u64 handle, f32 height)
        {
            const i32 step = static_cast<i32>(std::lround(height / kTowerHeightStepMetres));
            return { handle, step };
        }

        Ref<MeshSource> TryAcquireFittedTower(PreviewState& state, u64 handle, f32 nominal, f32 height, bool loadModels,
                                              std::set<std::pair<u64, i32>>& usedKeys)
        {
            const Ref<MeshSource> base = TryAcquireModel(state, handle, loadModels);
            if (!base)
                return nullptr;
            const auto key = TowerCacheKey(handle, height);
            const f32 quantizedHeight = static_cast<f32>(key.second) * kTowerHeightStepMetres;
            if (base->GetVertices().IsEmpty() || base->GetIndices().IsEmpty() || std::abs(nominal - quantizedHeight) < 1e-4f)
                return base;
            usedKeys.insert(key);
            if (const auto it = state.FittedTowers.find(key); it != state.FittedTowers.end())
                return it->second;
            Ref<MeshSource> fitted = LiftVisuals::BuildFittedTowerMesh(*base, nominal, quantizedHeight);
            state.FittedTowers.emplace(key, fitted);
            return fitted;
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        bool ScriptShowBuilding(u64 definition, const glm::vec3* absoluteBase, f32 heading, bool valid)
        {
            Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene || !absoluteBase)
                return false;
            return QueueBuilding(*scene, ContentRef{ definition }, *absoluteBase, heading, valid);
        }

        // What the last question about a meadow was answered with, until the next one.
        Practice s_Practice;

        // The meadow of the school `school`, or with 0 of `definition` built at `absoluteBase`: in words, or null where
        // there is nothing to say. Its groups' grounds come from ScriptGetMeadowCorner.
        MonoString* ScriptFindMeadow(u64 school, u64 definition, const glm::vec3* absoluteBase, f32 heading)
        {
            s_Practice = {};
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene || !absoluteBase)
                return nullptr;
            s_Practice = school != 0 ? PracticeOf(*scene, school) : PracticeAt(*scene, ContentRef{ definition }, *absoluteBase, heading);
            return s_Practice.Known ? ScriptEngine::CreateString(s_Practice.Describe().c_str()) : nullptr;
        }

        bool ScriptGetMeadowCorner(u32 meadow, u32 corner, glm::vec3* out)
        {
            if (!out || meadow >= s_Practice.Meadows.size() || corner >= 4)
                return false;
            *out = s_Practice.Meadows[meadow][corner];
            return true;
        }

        void ScriptHideBuilding()
        {
            if (Scene* scene = ScriptEngine::GetSceneContext())
                QueueHideBuilding(*scene);
        }

        void ScriptBeginLift(u64 type, bool valid)
        {
            Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene)
                return;
            std::scoped_lock lock(s_PendingMutex);
            auto& q = s_Pending[scene];
            q.StagedLiftType = ContentRef{ type };
            q.StagedLiftValid = valid;
            q.StagedSupports.clear();
        }

        void ScriptAddLiftSupport(const glm::vec3* pivot, f32 height, f32 heading)
        {
            Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene || !pivot)
                return;
            std::scoped_lock lock(s_PendingMutex);
            s_Pending[scene].StagedSupports.push_back(LiftSupport{ *pivot, height, heading });
        }

        i32 ScriptCommitLift()
        {
            Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene)
                return 0;
            std::scoped_lock lock(s_PendingMutex);
            auto it = s_Pending.find(scene);
            if (it == s_Pending.end())
                return 0;
            auto& q = it->second;
            const i32 count = q.StagedSupports.size() >= 2 ? static_cast<i32>(q.StagedSupports.size()) : 0;
            q.Lift.Active = true;
            q.Lift.Show = count >= 2;
            q.Lift.Type = q.StagedLiftType;
            q.Lift.Valid = q.StagedLiftValid;
            q.Lift.Supports = q.StagedSupports;
            return count;
        }

        void ScriptHideLift()
        {
            Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene)
                return;
            std::scoped_lock lock(s_PendingMutex);
            auto& q = s_Pending[scene];
            q.StagedSupports.clear();
            q.Lift.Active = true;
            q.Lift.Show = false;
            q.Lift.Supports.clear();
        }
#endif
    } // namespace

    PreviewState::~PreviewState()
    {
        DropPending(OwnerScene);
    }

    void ConfigureMaterial(Material& material, bool valid, bool coveredPass)
    {
        const glm::vec4 color = coveredPass
                                    ? (valid ? kValidCoveredColor : kInvalidCoveredColor)
                                    : (valid ? kValidColor : kInvalidColor);
        material.SetBaseColorFactor(color);
        material.SetAlphaMode(AlphaMode::Blend);
        material.SetFlag(MaterialFlag::Blend, true);
        material.SetFlag(MaterialFlag::DrawAfterFoliage, true);
        material.SetFlag(MaterialFlag::DepthTest, !coveredPass);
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
        PreviewState& state = EnsureState(scene);

        const BuildingPlan plan = PlanBuilding(scene, definition, absoluteBase, heading);
        const Ref<MeshSource> model = TryAcquireModel(state, plan.ModelHandle, loadModels);
        if (!model)
        {
            HideBuilding(scene);
            return false;
        }

        SyncPartSlot(scene, state.Building, "Placement preview", model,
                     plan.Translation, { 0.0f, plan.Heading, 0.0f }, plan.Scale, valid, true);
        return true;
    }

    void HideBuilding(Scene& scene)
    {
        if (PreviewState* state = FindState(scene))
            ClearSlot(scene, state->Building);
    }

    i32 ShowLift(Scene& scene, ContentRef type, std::span<const LiftSupport> supports, bool valid, bool loadModels)
    {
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
        PreviewState& state = EnsureState(scene);

        std::set<std::pair<u64, i32>> usedTowerKeys;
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
                mesh = TryAcquireModel(state, parts.StationAsset[0], loadModels);
            else if (i == last)
                mesh = TryAcquireModel(state, parts.StationAsset[1], loadModels);
            else
                mesh = TryAcquireFittedTower(state, parts.TowerAsset, parts.TowerNominalHeight, support.Height, loadModels, usedTowerKeys);

            if (!mesh)
                continue;

            if (activeParts >= state.LiftParts.Num())
                state.LiftParts.Add(PartSlot{});
            SyncPartSlot(scene, state.LiftParts[activeParts], "Lift preview", mesh,
                         scene.AbsoluteToRebased(support.Pivot), { 0.0f, support.Heading, 0.0f }, glm::vec3(1.0f), valid, true);
            ++activeParts;
        }
        TrimSlots(scene, state.LiftParts, activeParts);

        if (state.FittedTowers.size() > kMaxCachedTowers)
        {
            std::erase_if(state.FittedTowers, [&](const auto& entry)
                          { return !usedTowerKeys.contains(entry.first); });
        }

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
                         0.5f * (from + to), rotation, { 0.15f, 0.15f, length }, valid, false);
            ++activeRopes;
        }
        TrimSlots(scene, state.RopeParts, activeRopes);

        return static_cast<i32>(supports.size());
    }

    void HideLift(Scene& scene)
    {
        if (PreviewState* state = FindState(scene))
        {
            TrimSlots(scene, state->LiftParts, 0);
            TrimSlots(scene, state->RopeParts, 0);
            state->FittedTowers.clear();
        }
    }

    void Hide(Scene& scene)
    {
        HideBuilding(scene);
        HideLift(scene);
    }

    u32 PreloadModels(Scene& scene)
    {
        if (!Project::HasAssetManager())
            return 0;
        const auto content = Content::ForScene(scene);
        if (!content)
            return 0;

        std::unordered_set<u64> handles;
        for (const ContentDefinition* def : content->GetDefinitions(Content::kBuilding))
        {
            if (!def)
                continue;
            if (const u64 h = ParseMeshHandle(*def, "Mesh"); h != 0)
                handles.insert(h);
            if (const u64 h = ParseMeshHandle(*def, "SnowMesh"); h != 0)
                handles.insert(h);
        }
        for (const ContentDefinition* def : content->GetDefinitions(Content::kLiftType))
        {
            if (!def)
                continue;
            if (const auto machine = Lifts::MachineOf(*def))
            {
                const LiftVisuals::SupportParts parts = LiftVisuals::SupportPartsFor(*machine);
                if (parts.StationAsset[0] != 0)
                    handles.insert(parts.StationAsset[0]);
                if (parts.StationAsset[1] != 0)
                    handles.insert(parts.StationAsset[1]);
                if (parts.TowerAsset != 0)
                    handles.insert(parts.TowerAsset);
            }
        }
        if (handles.empty())
            return 0;

        PreviewState& state = EnsureState(scene);
        u32 loaded = 0;
        for (const u64 handle : handles)
        {
            if (TryAcquireModel(state, handle, true))
                ++loaded;
        }
        return loaded;
    }

    bool QueueBuilding(Scene& scene, ContentRef definition, const glm::vec3& absoluteBase, f32 heading, bool valid)
    {
        const BuildingPlan plan = PlanBuilding(scene, definition, absoluteBase, heading);
        const PreviewState* state = FindState(scene);
        const bool ready = plan.ModelHandle != 0 && state && state->Models.contains(plan.ModelHandle);
        {
            std::scoped_lock lock(s_PendingMutex);
            auto& b = s_Pending[&scene].Building;
            b.Active = true;
            b.Show = true;
            b.Definition = definition;
            b.AbsoluteBase = absoluteBase;
            b.Heading = heading;
            b.Valid = valid;
        }
        return ready;
    }

    void QueueHideBuilding(Scene& scene)
    {
        std::scoped_lock lock(s_PendingMutex);
        auto& b = s_Pending[&scene].Building;
        b.Active = true;
        b.Show = false;
    }

    void PresentFrame(Scene& scene)
    {
        PendingBuildingRequest building;
        PendingLiftRequest lift;
        {
            std::scoped_lock lock(s_PendingMutex);
            auto it = s_Pending.find(&scene);
            if (it == s_Pending.end())
                return;
            building = it->second.Building;
            lift = std::move(it->second.Lift);
            it->second.Building.Active = false;
            it->second.Lift.Active = false;
            it->second.Lift.Supports.clear();
        }
        if (building.Active)
        {
            if (building.Show)
                (void)ShowBuilding(scene, building.Definition, building.AbsoluteBase, building.Heading, building.Valid, true);
            else
                HideBuilding(scene);
        }
        if (lift.Active)
        {
            if (lift.Show && lift.Supports.size() >= 2)
                (void)ShowLift(scene, lift.Type, { lift.Supports.data(), lift.Supports.size() }, lift.Valid, true);
            else
                HideLift(scene);
        }
    }

    void CacheModelForTest(Scene& scene, u64 handle, const Ref<MeshSource>& model)
    {
        if (handle == 0 || !model)
            return;
        PreviewState& state = EnsureState(scene);
        state.Models[handle] = model;
        state.LoggedPending.erase(handle);
    }

    sizet FittedTowerCacheSize(const Scene& scene)
    {
        const PreviewState* state = FindState(scene);
        return state ? state->FittedTowers.size() : 0u;
    }

    void ClearCache(Scene& scene)
    {
        DropPending(&scene);
        if (PreviewState* state = FindState(scene))
        {
            Hide(scene);
            state->Models.clear();
            state->FittedTowers.clear();
            state->LoggedPending.clear();
        }
    }

    namespace
    {
        void AddMeadows(const Scene& scene, const SkiClass::Meadow& meadow, Practice& out)
        {
            const auto* site = Construction::Find(scene);
            for (u32 group = 0; group < out.Groups; ++group)
            {
                if (const auto corners = SkiClass::GroundOf(meadow, group, [&](glm::vec2 at) -> std::optional<f32>
                                                            { return site ? Construction::ReadDrawnHeight(scene, *site, at) : std::nullopt; }))
                    out.Meadows.push_back(*corners);
            }
        }

        [[nodiscard]] u32 GroupsOf(u32 instructors, const SkiSchool::Terms& rules)
        {
            return (std::max(instructors, 1u) * rules.Group + SkiClass::kLanes - 1) / SkiClass::kLanes;
        }
    } // namespace

    std::string Practice::Describe() const
    {
        if (!Known)
            return {};
        if (Found())
            return "Practice meadow found";
        const auto metres = static_cast<u32>(SkiClass::kFarthestMetres);
        if (Meadows.empty())
            return std::format("No free meadow within {} m: lessons cannot be held outside", metres);
        return std::format("Free meadow within {} m for only {} of {} classes: the others stay inside", metres, Meadows.size(), Groups);
    }

    Practice PracticeAt(const Scene& scene, ContentRef definition, const glm::vec3& absoluteBase, f32 heading)
    {
        Practice out;
        const auto content = Content::ForScene(scene);
        const auto* building = content ? content->Find(definition) : nullptr;
        const auto rules = SkiSchool::RulesOf(scene);
        if (!building || building->Id != SkiSchool::kBuilding || !rules)
            return out;
        SkiSchool::School school;
        school.Size = glm::vec3(building->GetVec3("Size").value_or(glm::dvec3(0.0)));
        school.Center = absoluteBase + glm::vec3(0.0f, 0.5f * school.Size.y, 0.0f);
        if (const auto meadow = GuestCrowd::MeadowFor(scene, school, heading))
        {
            out.Known = true;
            out.Groups = GroupsOf(rules->DefaultInstructors, *rules);
            AddMeadows(scene, *meadow, out);
        }
        return out;
    }

    Practice PracticeOf(const Scene& scene, u64 school)
    {
        Practice out;
        const auto* office = SkiSchool::Find(scene);
        const auto* meadow = GuestCrowd::MeadowOf(scene, school);
        if (!office || !meadow)
            return out;
        const auto& desk = SkiSchool::DeskOf(scene, *office);
        const auto at = std::ranges::find(desk.Schools, school, &SkiSchool::School::Id);
        if (at == desk.Schools.end() || !desk.Rules)
            return out;
        out.Known = true;
        out.Groups = GroupsOf(at->Instructors, *desk.Rules);
        AddMeadows(scene, *meadow, out);
        return out;
    }

    void Register(GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_FindMeadow", reinterpret_cast<const void*>(&ScriptFindMeadow));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_GetMeadowCorner", reinterpret_cast<const void*>(&ScriptGetMeadowCorner));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_ShowBuilding", reinterpret_cast<const void*>(&ScriptShowBuilding));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_HideBuilding", reinterpret_cast<const void*>(&ScriptHideBuilding));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_BeginLift", reinterpret_cast<const void*>(&ScriptBeginLift));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_AddLiftSupport", reinterpret_cast<const void*>(&ScriptAddLiftSupport));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_CommitLift", reinterpret_cast<const void*>(&ScriptCommitLift));
        registry.AddScriptBinding("Kestrel.InternalCalls::BuildPreview_HideLift", reinterpret_cast<const void*>(&ScriptHideLift));
#else
        (void)registry;
#endif
    }
} // namespace Kestrel::BuildPreview
