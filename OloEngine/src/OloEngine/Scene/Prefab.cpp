#include "OloEnginePCH.h"
#include "Prefab.h"

#include "Scene.h"
#include "Components.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"

namespace OloEngine
{
    // A prefab and each of its instances are separate objects: a component
    // copied between them must not keep sharing a resource that copies share
    // inside one entity's undo history (TerrainComponent's authored voxels,
    // #1561).
    template<typename T>
    static void DetachCopiedComponent(T& /*component*/)
    {
    }

    static void DetachCopiedComponent(TerrainComponent& terrain)
    {
        terrain.DetachVoxelVolume();
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Helper: copy a single component type from src to dst via AddOrReplaceComponent
    // ─────────────────────────────────────────────────────────────────────────
#define COPY_COMPONENT(CompType, Name)                                      \
    if (sourceEntity.HasComponent<CompType>())                              \
    {                                                                       \
        DetachCopiedComponent(targetEntity.AddOrReplaceComponent<CompType>( \
            sourceEntity.GetComponent<CompType>()));                        \
    }

#define CHECK_COMPONENT_PRESENCE(CompType, Name)                                \
    {                                                                           \
        bool inPrefab = prefabRoot.HasComponent<CompType>();                    \
        bool inInstance = instanceEntity.HasComponent<CompType>();              \
        if (inPrefab && !inInstance)                                            \
            outRemoved.insert(Name);                                            \
        else if (!inPrefab && inInstance)                                       \
            outAdded.insert(Name);                                              \
        else if (inPrefab && inInstance)                                        \
        {                                                                       \
            /* Component exists in both; caller must compare for value diffs */ \
        }                                                                       \
    }

#define REVERT_COMPONENT(CompType, Name)                                          \
    if (componentName == Name)                                                    \
    {                                                                             \
        if (prefabRoot.HasComponent<CompType>())                                  \
        {                                                                         \
            DetachCopiedComponent(instanceEntity.AddOrReplaceComponent<CompType>( \
                prefabRoot.GetComponent<CompType>()));                            \
        }                                                                         \
        else                                                                      \
        {                                                                         \
            if (instanceEntity.HasComponent<CompType>())                          \
                instanceEntity.RemoveComponent<CompType>();                       \
        }                                                                         \
        return true;                                                              \
    }

#define APPLY_COMPONENT(CompType, Name)                                       \
    if (componentName == Name)                                                \
    {                                                                         \
        if (instanceEntity.HasComponent<PrefabComponent>() &&                 \
            instanceEntity.GetComponent<PrefabComponent>()                    \
                .IsComponentRemoved(Name))                                    \
        {                                                                     \
            if (prefabRoot.HasComponent<CompType>())                          \
                prefabRoot.RemoveComponent<CompType>();                       \
            return true;                                                      \
        }                                                                     \
        if (instanceEntity.HasComponent<CompType>())                          \
        {                                                                     \
            DetachCopiedComponent(prefabRoot.AddOrReplaceComponent<CompType>( \
                instanceEntity.GetComponent<CompType>()));                    \
        }                                                                     \
        return true;                                                          \
    }

#define UPDATE_COMPONENT(CompType, Name)                                                               \
    if (!pc.IsComponentOverridden(Name) && !pc.IsComponentAdded(Name) && !pc.IsComponentRemoved(Name)) \
    {                                                                                                  \
        if (prefabRoot.HasComponent<CompType>())                                                       \
        {                                                                                              \
            DetachCopiedComponent(instanceEntity.AddOrReplaceComponent<CompType>(                      \
                prefabRoot.GetComponent<CompType>()));                                                 \
        }                                                                                              \
        else if (instanceEntity.HasComponent<CompType>())                                              \
        {                                                                                              \
            instanceEntity.RemoveComponent<CompType>();                                                \
        }                                                                                              \
    }

    // ─────────────────────────────────────────────────────────────────────────
    // All copyable component names + macros applied in bulk
    // ─────────────────────────────────────────────────────────────────────────
    // NOTE: IDComponent, TagComponent, PrefabComponent, and RelationshipComponent
    // are handled specially and excluded from the generic copy list.
    //
    // LuaScriptComponent was missing here until issue #643: a prefab could carry
    // a C# script but silently dropped a Lua one, so a spawned prefab fired
    // OnCreate in one language and not the other — breaking the C#/Lua parity the
    // sandbox demos exist to show. Keep the two script components together.
    //
    // ORDER IS LOAD-BEARING for the physics components: colliders must be copied
    // BEFORE their rigidbody. Scene::OnComponentAdded<Rigidbody3DComponent>
    // creates the Jolt body on the spot when physics is already running, and it
    // resolves the body's shape from the colliders present at that moment — so
    // rigidbody-first would give every runtime-spawned prefab a default shape.
    // Latent until issue #643: before script-driven spawning, prefabs were only
    // instantiated in edit mode, where the hook never fires.
#define FOR_EACH_COPYABLE_COMPONENT(MACRO)                                    \
    MACRO(TransformComponent, "TransformComponent")                           \
    MACRO(CameraComponent, "CameraComponent")                                 \
    MACRO(ScriptComponent, "ScriptComponent")                                 \
    MACRO(LuaScriptComponent, "LuaScriptComponent")                           \
    MACRO(SpriteRendererComponent, "SpriteRendererComponent")                 \
    MACRO(CircleRendererComponent, "CircleRendererComponent")                 \
    MACRO(MeshComponent, "MeshComponent")                                     \
    MACRO(ModelComponent, "ModelComponent")                                   \
    MACRO(SkeletonComponent, "SkeletonComponent")                             \
    MACRO(AnimationStateComponent, "AnimationStateComponent")                 \
    MACRO(MaterialComponent, "MaterialComponent")                             \
    MACRO(BoxCollider2DComponent, "BoxCollider2DComponent")                   \
    MACRO(CircleCollider2DComponent, "CircleCollider2DComponent")             \
    MACRO(Rigidbody2DComponent, "Rigidbody2DComponent")                       \
    MACRO(BoxCollider3DComponent, "BoxCollider3DComponent")                   \
    MACRO(SphereCollider3DComponent, "SphereCollider3DComponent")             \
    MACRO(CapsuleCollider3DComponent, "CapsuleCollider3DComponent")           \
    MACRO(MeshCollider3DComponent, "MeshCollider3DComponent")                 \
    MACRO(ConvexMeshCollider3DComponent, "ConvexMeshCollider3DComponent")     \
    MACRO(TriangleMeshCollider3DComponent, "TriangleMeshCollider3DComponent") \
    MACRO(Rigidbody3DComponent, "Rigidbody3DComponent")                       \
    MACRO(CharacterController3DComponent, "CharacterController3DComponent")   \
    MACRO(TextComponent, "TextComponent")                                     \
    MACRO(AudioSourceComponent, "AudioSourceComponent")                       \
    MACRO(AudioListenerComponent, "AudioListenerComponent")                   \
    MACRO(DirectionalLightComponent, "DirectionalLightComponent")             \
    MACRO(PointLightComponent, "PointLightComponent")                         \
    MACRO(SpotLightComponent, "SpotLightComponent")                           \
    MACRO(SphereAreaLightComponent, "SphereAreaLightComponent")               \
    MACRO(EnvironmentMapComponent, "EnvironmentMapComponent")                 \
    MACRO(LightProbeComponent, "LightProbeComponent")                         \
    MACRO(LightProbeVolumeComponent, "LightProbeVolumeComponent")             \
    MACRO(ReflectionProbeComponent, "ReflectionProbeComponent")               \
    MACRO(UICanvasComponent, "UICanvasComponent")                             \
    MACRO(UIRectTransformComponent, "UIRectTransformComponent")               \
    MACRO(UIImageComponent, "UIImageComponent")                               \
    MACRO(UIPanelComponent, "UIPanelComponent")                               \
    MACRO(UITextComponent, "UITextComponent")                                 \
    MACRO(UIButtonComponent, "UIButtonComponent")                             \
    MACRO(UISliderComponent, "UISliderComponent")                             \
    MACRO(UICheckboxComponent, "UICheckboxComponent")                         \
    MACRO(UIProgressBarComponent, "UIProgressBarComponent")                   \
    MACRO(UIInputFieldComponent, "UIInputFieldComponent")                     \
    MACRO(UIDataComponent, "UIDataComponent")                                 \
    MACRO(UIScrollViewComponent, "UIScrollViewComponent")                     \
    MACRO(UIDropdownComponent, "UIDropdownComponent")                         \
    MACRO(UIGridLayoutComponent, "UIGridLayoutComponent")                     \
    MACRO(UIToggleComponent, "UIToggleComponent")                             \
    MACRO(ParticleSystemComponent, "ParticleSystemComponent")                 \
    MACRO(TerrainComponent, "TerrainComponent")                               \
    MACRO(FoliageComponent, "FoliageComponent")                               \
    MACRO(WaterComponent, "WaterComponent")                                   \
    MACRO(SnowDeformerComponent, "SnowDeformerComponent")                     \
    MACRO(FluidComponent, "FluidComponent")                                   \
    MACRO(FluidEmitterComponent, "FluidEmitterComponent")                     \
    MACRO(FluidKillVolumeComponent, "FluidKillVolumeComponent")               \
    MACRO(FogVolumeComponent, "FogVolumeComponent")                           \
    MACRO(DecalComponent, "DecalComponent")                                   \
    MACRO(LODGroupComponent, "LODGroupComponent")                             \
    MACRO(NetworkIdentityComponent, "NetworkIdentityComponent")               \
    MACRO(NetworkInterestComponent, "NetworkInterestComponent")               \
    MACRO(PhaseComponent, "PhaseComponent")                                   \
    MACRO(InstancePortalComponent, "InstancePortalComponent")                 \
    MACRO(NetworkLODComponent, "NetworkLODComponent")                         \
    MACRO(DialogueComponent, "DialogueComponent")

    // ─────────────────────────────────────────────────────────────────────────
    // Construction / Destruction
    // ─────────────────────────────────────────────────────────────────────────

    Prefab::Prefab()
        : m_Scene(nullptr), m_Entity{}
    {
        OLO_PROFILE_FUNCTION();

        m_Scene = Scene::Create();
    }

    Prefab::~Prefab() = default;

    // ─────────────────────────────────────────────────────────────────────────
    // Create - build a prefab from a scene entity (with full hierarchy)
    // ─────────────────────────────────────────────────────────────────────────

    void Prefab::Create(Entity entity, bool serialize)
    {
        OLO_PROFILE_FUNCTION();

        m_Scene = Scene::Create();
        m_Entity = CreatePrefabFromEntity(entity);

        // Recursively copy children
        CreatePrefabChildrenRecursive(entity, m_Entity);

        (void)serialize;
    }

    Entity Prefab::CreatePrefabFromEntity(Entity entity)
    {
        OLO_PROFILE_FUNCTION();

        OLO_CORE_ASSERT(GetHandle() != 0, "Prefab handle must be set before creating prefab from entity");

        Entity newEntity = m_Scene->CreateEntity();

        // Mark as belonging to this prefab
        newEntity.AddComponent<PrefabComponent>(GetHandle(), newEntity.GetComponent<IDComponent>().ID);

        // Copy tag
        if (entity.HasComponent<TagComponent>())
        {
            newEntity.AddOrReplaceComponent<TagComponent>(entity.GetComponent<TagComponent>());
        }

        // Copy all serializable components
        CopyEntityComponents(entity, newEntity);

        return newEntity;
    }

    void Prefab::CreatePrefabChildrenRecursive(Entity sourceEntity, Entity prefabParent)
    {
        OLO_PROFILE_FUNCTION();

        const auto& children = sourceEntity.Children();
        if (children.IsEmpty())
            return;

        const Scene* sourceScene = sourceEntity.GetScene();
        for (const UUID& childUUID : children)
        {
            auto childOpt = sourceScene->TryGetEntityWithUUID(childUUID);
            if (!childOpt)
                continue;

            Entity sourceChild = *childOpt;

            // Create child in prefab scene
            Entity prefabChild = m_Scene->CreateEntity();

            // Preserve nested prefab references; otherwise stamp with this prefab's handle
            if (sourceChild.HasComponent<PrefabComponent>())
            {
                prefabChild.AddOrReplaceComponent<PrefabComponent>(sourceChild.GetComponent<PrefabComponent>());
            }
            else
            {
                prefabChild.AddComponent<PrefabComponent>(GetHandle(), prefabChild.GetComponent<IDComponent>().ID);
            }

            if (sourceChild.HasComponent<TagComponent>())
            {
                prefabChild.AddOrReplaceComponent<TagComponent>(sourceChild.GetComponent<TagComponent>());
            }

            CopyEntityComponents(sourceChild, prefabChild);

            // Wire up parent-child relationship in the prefab scene
            prefabChild.SetParent(prefabParent);

            // Recurse into grandchildren
            CreatePrefabChildrenRecursive(sourceChild, prefabChild);
        }
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Copy all serializable components (excluding ID, Tag, Prefab, Relationship)
    // ─────────────────────────────────────────────────────────────────────────

    void Prefab::CopyEntityComponents(Entity sourceEntity, Entity targetEntity) const
    {
        OLO_PROFILE_FUNCTION();

        FOR_EACH_COPYABLE_COMPONENT(COPY_COMPONENT)

        // The active native game module's components are not in the list above
        // (they are registered at run time, issue #1731); without this a prefab
        // would silently lose them on every instantiate.
        for (const GameComponentInfo& info : GameModuleHost::GetActiveComponents())
            info.CopyIfExists(targetEntity, sourceEntity);
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Asset dependency scanning
    // ─────────────────────────────────────────────────────────────────────────

    std::pair<std::unordered_set<AssetHandle>, std::unordered_set<AssetHandle>> Prefab::GetAssetList(bool recursive)
    {
        OLO_PROFILE_FUNCTION();

        std::unordered_set<AssetHandle> assets;
        std::unordered_set<AssetHandle> missingAssets;

        if (!m_Scene)
            return { assets, missingAssets };

        // Scan for nested prefabs
        if (recursive)
        {
            auto prefabView = m_Scene->GetAllEntitiesWith<PrefabComponent>();
            for (auto e : prefabView)
            {
                Entity entity{ e, *m_Scene };
                auto& pc = entity.GetComponent<PrefabComponent>();
                if (pc.m_PrefabID != GetHandle() && static_cast<u64>(pc.m_PrefabID) != 0)
                {
                    if (AssetManager::IsAssetValid(pc.m_PrefabID))
                        assets.insert(pc.m_PrefabID);
                    else
                        missingAssets.insert(pc.m_PrefabID);
                }
            }
        }

        return { assets, missingAssets };
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Instantiate - create entity hierarchy in target scene
    // ─────────────────────────────────────────────────────────────────────────

    Entity Prefab::Instantiate(Scene& targetScene, UUID uuid) const
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Scene || !m_Entity)
        {
            OLO_CORE_ERROR("Prefab::Instantiate - Prefab has no valid scene or entity");
            return {};
        }

        if (!uuid)
            uuid = UUID();

        std::string entityName = "Prefab Instance";
        if (m_Entity.HasComponent<TagComponent>())
        {
            entityName = m_Entity.GetComponent<TagComponent>().Tag;
        }

        Entity targetEntity = targetScene.CreateEntityWithUUID(uuid, entityName);
        if (!targetEntity)
        {
            OLO_CORE_ERROR("Prefab::Instantiate - Failed to create entity in target scene");
            return {};
        }

        CopyEntityComponents(m_Entity, targetEntity);

        // Mark root as a prefab instance
        auto& rootPc = targetEntity.AddOrReplaceComponent<PrefabComponent>();
        rootPc.m_PrefabID = GetHandle();
        rootPc.m_PrefabEntityID = m_Entity.GetComponent<IDComponent>().ID;

        // Recursively instantiate children
        InstantiateChildrenRecursive(m_Entity, targetEntity, targetScene);

        return targetEntity;
    }

    void Prefab::InstantiateChildrenRecursive(Entity prefabParent, Entity targetParent, Scene& targetScene) const
    {
        OLO_PROFILE_FUNCTION();

        const auto& children = prefabParent.Children();
        if (children.IsEmpty())
            return;

        for (const UUID& childUUID : children)
        {
            auto childOpt = m_Scene->TryGetEntityWithUUID(childUUID);
            if (!childOpt)
                continue;

            Entity prefabChild = *childOpt;

            std::string childName = "Child";
            if (prefabChild.HasComponent<TagComponent>())
            {
                childName = prefabChild.GetComponent<TagComponent>().Tag;
            }

            Entity targetChild = targetScene.CreateEntity(childName);
            CopyEntityComponents(prefabChild, targetChild);

            // Preserve the prefab link: keep source entity ID for child-level resolution
            if (prefabChild.HasComponent<PrefabComponent>())
            {
                targetChild.AddOrReplaceComponent<PrefabComponent>(prefabChild.GetComponent<PrefabComponent>());
            }

            targetChild.SetParent(targetParent);

            // Recurse
            InstantiateChildrenRecursive(prefabChild, targetChild, targetScene);
        }
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Resolve the correct prefab-scene entity for a given instance entity.
    // Uses PrefabComponent::m_PrefabEntityID to map children correctly.
    // ─────────────────────────────────────────────────────────────────────────

    std::span<const std::string_view> Prefab::CopyableComponentNames()
    {
#define OLO_PREFAB_COMPONENT_NAME(CompType, Name) Name,
        static constexpr std::string_view s_Names[]{ FOR_EACH_COPYABLE_COMPONENT(OLO_PREFAB_COMPONENT_NAME) };
#undef OLO_PREFAB_COMPONENT_NAME
        return s_Names;
    }

    Entity Prefab::FindSourceEntity(Entity instanceEntity) const
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Scene || !instanceEntity || !instanceEntity.HasComponent<PrefabComponent>())
            return {};

        const UUID sourceID = instanceEntity.GetComponent<PrefabComponent>().m_PrefabEntityID;
        if (static_cast<u64>(sourceID) == 0)
            return {};
        auto resolved = m_Scene->TryGetEntityWithUUID(sourceID);
        return resolved ? *resolved : Entity{};
    }

    Entity Prefab::ResolvePrefabEntity(Entity instanceEntity) const
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Scene || !m_Entity)
            return m_Entity;

        if (instanceEntity.HasComponent<PrefabComponent>())
        {
            UUID prefabEntityID = instanceEntity.GetComponent<PrefabComponent>().m_PrefabEntityID;
            if (auto resolved = m_Scene->TryGetEntityWithUUID(prefabEntityID))
                return *resolved;
        }

        return m_Entity;
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Override detection
    // ─────────────────────────────────────────────────────────────────────────

    void Prefab::DetectOverrides(Entity instanceEntity,
                                 std::unordered_set<std::string>& outOverridden,
                                 std::unordered_set<std::string>& outAdded,
                                 std::unordered_set<std::string>& outRemoved) const
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Entity)
            return;

        Entity prefabRoot = ResolvePrefabEntity(instanceEntity);

        // Check each copyable component for presence differences
        FOR_EACH_COPYABLE_COMPONENT(CHECK_COMPONENT_PRESENCE)
        for (const GameComponentInfo& info : GameModuleHost::GetActiveComponents())
        {
            const bool inPrefab = info.Has(prefabRoot);
            const bool inInstance = info.Has(instanceEntity);
            if (inPrefab && !inInstance)
                outRemoved.insert(info.Name);
            else if (!inPrefab && inInstance)
                outAdded.insert(info.Name);
        }

        // For components present in both, populate outOverridden from the instance's
        // tracked overrides. The editor manages OverriddenComponents as the user edits.
        if (instanceEntity.HasComponent<PrefabComponent>())
        {
            const auto& pc = instanceEntity.GetComponent<PrefabComponent>();
            for (const auto& name : pc.GetOverriddenComponents())
                outOverridden.insert(name);
        }
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Revert a single component on an instance back to prefab defaults
    // ─────────────────────────────────────────────────────────────────────────

    bool Prefab::RevertComponent(Entity instanceEntity, const std::string& componentName) const
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Entity)
            return false;

        Entity prefabRoot = ResolvePrefabEntity(instanceEntity);

        FOR_EACH_COPYABLE_COMPONENT(REVERT_COMPONENT)

        if (const GameComponentInfo* info = GameModuleHost::FindActiveComponent(componentName))
        {
            if (info->Has(prefabRoot))
                info->CopyIfExists(instanceEntity, prefabRoot);
            else
                info->Remove(instanceEntity);
            return true;
        }

        OLO_CORE_WARN("Prefab::RevertComponent - Unknown component name: {}", componentName);
        return false;
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Apply instance override back to the source prefab
    // ─────────────────────────────────────────────────────────────────────────

    bool Prefab::ApplyComponentToPrefab(Entity instanceEntity, const std::string& componentName) const
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Entity)
            return false;

        Entity prefabRoot = ResolvePrefabEntity(instanceEntity);

        FOR_EACH_COPYABLE_COMPONENT(APPLY_COMPONENT)

        if (const GameComponentInfo* info = GameModuleHost::FindActiveComponent(componentName))
        {
            if (instanceEntity.HasComponent<PrefabComponent>() &&
                instanceEntity.GetComponent<PrefabComponent>().IsComponentRemoved(componentName))
            {
                info->Remove(prefabRoot);
                return true;
            }
            info->CopyIfExists(prefabRoot, instanceEntity);
            return true;
        }

        OLO_CORE_WARN("Prefab::ApplyComponentToPrefab - Unknown component name: {}", componentName);
        return false;
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Update all non-overridden components on an instance from the prefab
    // ─────────────────────────────────────────────────────────────────────────

    void Prefab::UpdateInstanceFromPrefab(Entity instanceEntity) const
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Entity)
            return;

        if (!instanceEntity.HasComponent<PrefabComponent>())
            return;

        const auto& pc = instanceEntity.GetComponent<PrefabComponent>();
        Entity prefabRoot = ResolvePrefabEntity(instanceEntity);

        FOR_EACH_COPYABLE_COMPONENT(UPDATE_COMPONENT)

        for (const GameComponentInfo& info : GameModuleHost::GetActiveComponents())
        {
            if (pc.IsComponentOverridden(info.Name) || pc.IsComponentAdded(info.Name) || pc.IsComponentRemoved(info.Name))
                continue;
            if (info.Has(prefabRoot))
                info.CopyIfExists(instanceEntity, prefabRoot);
            else
                info.Remove(instanceEntity);
        }
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Nested prefab utilities
    // ─────────────────────────────────────────────────────────────────────────

    bool Prefab::HasNestedPrefabs() const
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Scene)
            return false;

        auto view = m_Scene->GetAllEntitiesWith<PrefabComponent>();
        for (auto e : view)
        {
            Entity entity{ e, *m_Scene };
            auto& pc = entity.GetComponent<PrefabComponent>();
            // If the PrefabComponent references a different prefab, it's nested
            if (pc.m_PrefabID != GetHandle() && static_cast<u64>(pc.m_PrefabID) != 0)
                return true;
        }
        return false;
    }

    TArray<AssetHandle> Prefab::NestedPrefabHandles() const
    {
        OLO_PROFILE_FUNCTION();

        TArray<AssetHandle> handles;
        if (!m_Scene)
            return handles;

        auto view = m_Scene->GetAllEntitiesWith<PrefabComponent>();
        for (auto e : view)
        {
            Entity entity{ e, *m_Scene };
            const auto& pc = entity.GetComponent<PrefabComponent>();
            if (static_cast<u64>(pc.m_PrefabID) == 0 || pc.m_PrefabID == GetHandle())
                continue;
            if (std::ranges::find(handles, pc.m_PrefabID) == handles.end())
                handles.Add(pc.m_PrefabID);
        }
        std::ranges::sort(handles, [](AssetHandle a, AssetHandle b)
                          { return static_cast<u64>(a) < static_cast<u64>(b); });
        return handles;
    }

    bool Prefab::WouldCreateCycle(AssetHandle rootHandle, AssetHandle prefabHandle,
                                  std::unordered_set<AssetHandle>& visited)
    {
        OLO_PROFILE_FUNCTION();

        if (rootHandle == prefabHandle)
            return true;

        if (visited.contains(prefabHandle))
            return false; // Already checked this path, no cycle found

        visited.insert(prefabHandle);

        if (!AssetManager::IsAssetValid(prefabHandle))
            return false;

        Ref<Prefab> prefab = AssetManager::GetAsset<Prefab>(prefabHandle);
        if (!prefab || !prefab->GetScene())
            return false;

        // Check all PrefabComponents in the nested prefab's scene
        auto view = prefab->GetScene()->GetAllEntitiesWith<PrefabComponent>();
        for (auto e : view)
        {
            Entity entity{ e, *prefab->GetScene() };
            auto& pc = entity.GetComponent<PrefabComponent>();
            if (static_cast<u64>(pc.m_PrefabID) == 0 || pc.m_PrefabID == prefabHandle)
                continue;

            if (pc.m_PrefabID == rootHandle)
                return true;

            if (WouldCreateCycle(rootHandle, pc.m_PrefabID, visited))
                return true;
        }

        return false;
    }

    // Clean up macros
#undef COPY_COMPONENT
#undef CHECK_COMPONENT_PRESENCE
#undef REVERT_COMPONENT
#undef APPLY_COMPONENT
#undef UPDATE_COMPONENT
#undef FOR_EACH_COPYABLE_COMPONENT

} // namespace OloEngine
