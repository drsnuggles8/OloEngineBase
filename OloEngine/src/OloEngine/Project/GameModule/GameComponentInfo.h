#pragma once

// Runtime description of one ECS component that a native game module contributes
// (issue #1731, ADR 0027 §4).
//
// The engine's own components are a closed, compile-time set: OloHeaderTool scans
// OloEngine/src and emits the AllComponents tuple plus the .inl lists every engine
// touch-point #includes. A game module is linked into the apps but is NOT part of
// that scan, so each of those touch-points (scene copy, entity duplication, prefab
// instantiation, scene YAML, save-games, the C# glue, the editor inspector) also
// walks the ACTIVE module's GameComponentInfo list. One record carries everything
// those sites need, type-erased, so no engine translation unit ever names a game
// type.
//
// A module does not fill these in by hand: OloHeaderTool, run in module mode over
// the module's own headers, generates the registration that does
// (docs/guides/native-game-module.md).

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <entt/entt.hpp>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace YAML
{
    class Emitter;
    class Node;
} // namespace YAML

namespace OloEngine
{
    class FArchive;

    // The field shapes the generic editor inspector can draw and edit. A member of
    // any other serializer-trivial type still round-trips through scene YAML and
    // save-games; it is listed as Unsupported so the inspector says "not editable
    // here" instead of hiding it.
    enum class GameFieldType : u8
    {
        Bool,
        Int,   // i32
        UInt,  // u32
        U64,   // u64 / UUID / AssetHandle, shown read-only
        Float, // f32
        Vec2,
        Vec3,
        Vec4,
        String, // std::string
        Unsupported,
    };

    struct GameFieldInfo
    {
        std::string Name; // the scene-YAML key (member name minus any m_ prefix)
        GameFieldType Type = GameFieldType::Unsupported;
        // Address of the member inside the component instance passed in. Null for
        // an Unsupported field.
        void* (*Access)(void* component) = nullptr;
        // A runtime field (OLO_SERIALIZE(Skip)) exposed with OLO_PROPERTY: shown in
        // the inspector so Play is observable, never editable, never saved to the
        // scene.
        bool ReadOnly = false;
        // OLO_SERIALIZE(Clamp, Min=…, Max=…) bounds, applied by the inspector the
        // way the scene loader applies them.
        bool HasMin = false;
        bool HasMax = false;
        f64 Min = 0.0;
        f64 Max = 0.0;
    };

    struct GameComponentInfo
    {
        // The C++ type name without its namespace. It is the scene-YAML key, the
        // save-game block name and the managed class name in the project assembly.
        std::string Name;
        // Inspector title and Add Component menu entry.
        std::string DisplayName;
        // The C# namespace of the component's generated class in the project
        // assembly ("Kestrel" for Kestrel.KestrelProbeComponent). Empty when the
        // component has no managed class.
        std::string ManagedNamespace;
        entt::id_type TypeHash = 0;
        // FNV-1a-32 of Name: the same hash SAVE_COMPONENT writes for an engine type.
        u32 SaveGameHash = 0;

        bool (*Has)(Entity entity) = nullptr;
        // nullptr when the entity does not carry the component.
        void* (*TryGet)(Entity entity) = nullptr;
        // Adds a default-constructed component and returns it; returns the existing
        // one when the entity already carries it.
        void* (*AddDefault)(Entity entity) = nullptr;
        // No-op when the entity does not carry the component.
        void (*Remove)(Entity entity) = nullptr;
        // Scene::Copy: copy every instance in `src` to the matching entity in `dst`.
        void (*CopyAll)(entt::registry& dst, entt::registry& src,
                        const std::function<entt::entity(entt::entity)>& toDstEntity) = nullptr;
        // Scene::DuplicateEntity and prefab instantiation.
        void (*CopyIfExists)(Entity dst, Entity src) = nullptr;
        // A complete copy of the entity's component (authored and runtime fields),
        // or null when it carries none. For editor undo: Restore with the value
        // puts the component back exactly, Remove undoes an add.
        std::shared_ptr<void> (*Snapshot)(Entity entity) = nullptr;
        // Adds or overwrites the component from a Snapshot() of the same type.
        void (*Restore)(Entity entity, const void* snapshot) = nullptr;
        // A default-constructed component in Snapshot() form: the "after" state of
        // an undoable add.
        std::shared_ptr<void> (*MakeDefault)() = nullptr;

        // Emits `<Name>: { … }` into the open entity map when the entity carries the
        // component; emits nothing otherwise.
        void (*SerializeYaml)(YAML::Emitter& out, Entity entity) = nullptr;
        // Adds and fills the component when `entityNode[<Name>]` is present.
        void (*DeserializeYaml)(const YAML::Node& entityNode, Entity& entity) = nullptr;
        // Bidirectional save-game body (the archive says which way), set through
        // GameModuleRegistry::SetSaveGameSerializer. A save-game captures runtime
        // state the scene file deliberately omits, so it is written by hand, like
        // the engine's own SaveGameComponentSerializer overloads.
        std::function<void(FArchive& ar, void* component)> SerializeSaveGame;
        // Why the component is not in save-games, set through
        // GameModuleRegistry::ExcludeFromSaveGames. Every component has exactly one
        // of the two: a component with neither fails the module's registration,
        // because "silently absent from every save" is the default nobody chose.
        std::string SaveGameExclusionReason;

        std::vector<GameFieldInfo> Fields;
    };

    // Fills the structural half of a GameComponentInfo from the component type. The
    // serializers and the field table are type-specific and come from the generated
    // registration.
    //
    // T must be default-constructible and copyable, like every authored engine
    // component, and Scene::OnComponentAdded<T> / OnComponentRemoved<T> must be
    // specialised (the generated registration defines both).
    template<typename T>
    [[nodiscard]] GameComponentInfo MakeGameComponentInfo(std::string name, std::string displayName)
    {
        GameComponentInfo info;
        info.SaveGameHash = Hash::GenerateFNVHash(name);
        info.Name = std::move(name);
        info.DisplayName = std::move(displayName);
        info.TypeHash = entt::type_hash<T>::value();
        info.Has = [](Entity entity)
        { return entity.HasComponent<T>(); };
        info.TryGet = [](Entity entity) -> void*
        { return entity.HasComponent<T>() ? static_cast<void*>(&entity.GetComponent<T>()) : nullptr; };
        info.AddDefault = [](Entity entity) -> void*
        {
            if (entity.HasComponent<T>())
                return &entity.GetComponent<T>();
            return &entity.AddComponent<T>();
        };
        info.Remove = [](Entity entity)
        {
            if (entity.HasComponent<T>())
                entity.RemoveComponent<T>();
        };
        info.CopyAll = [](entt::registry& dst, entt::registry& src,
                          const std::function<entt::entity(entt::entity)>& toDstEntity)
        {
            for (auto view = src.view<T>(); const entt::entity srcEntity : view)
                dst.emplace_or_replace<T>(toDstEntity(srcEntity), src.get<T>(srcEntity));
        };
        info.CopyIfExists = [](Entity dst, Entity src)
        {
            if (src.HasComponent<T>())
                dst.AddOrReplaceComponent<T>(src.GetComponent<T>());
        };
        info.Snapshot = [](Entity entity) -> std::shared_ptr<void>
        {
            if (!entity.HasComponent<T>())
                return nullptr;
            return std::make_shared<T>(entity.GetComponent<T>());
        };
        info.Restore = [](Entity entity, const void* snapshot)
        { entity.AddOrReplaceComponent<T>(*static_cast<const T*>(snapshot)); };
        info.MakeDefault = []() -> std::shared_ptr<void>
        { return std::make_shared<T>(); };
        return info;
    }
} // namespace OloEngine
