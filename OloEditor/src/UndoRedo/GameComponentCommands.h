#pragma once

// Undo/redo for the components of a native game module (issue #1731).
//
// The engine's own components are edited through AddComponentCommand<T> and
// ComponentEditTracker<T>, which are templates over the component type. A game
// module's types are not visible to the editor (it is linked with or without the
// module), so its components are edited through the type-erased record the module
// registered: one command, holding the component's state before and after.

#include "ComponentCommands.h"
#include "EditorCommand.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <memory>
#include <string>
#include <utility>

namespace OloEngine
{
    // Moves one game component of one entity between two states. A null state means
    // "the entity does not carry the component", so the same command is an add
    // (null -> value), a remove (value -> null) and an edit (value -> value).
    //
    // The component is looked up by name each time it runs: the registry it came
    // from is the ACTIVE module's, and a command must do nothing, rather than touch
    // a dead record, if the user has since opened a project without that module.
    class GameComponentStateCommand : public EditorCommand
    {
      public:
        GameComponentStateCommand(Ref<Scene> scene, UUID entityUUID, std::string componentName, std::string description,
                                  std::shared_ptr<void> before, std::shared_ptr<void> after)
            : m_Scene(std::move(scene)), m_EntityUUID(entityUUID), m_ComponentName(std::move(componentName)),
              m_Description(std::move(description)), m_Before(std::move(before)), m_After(std::move(after))
        {
        }

        void Execute() override
        {
            Apply(m_After);
        }

        void Undo() override
        {
            Apply(m_Before);
        }

        [[nodiscard]] std::string GetDescription() const override
        {
            return m_Description;
        }

      private:
        void Apply(const std::shared_ptr<void>& state) const
        {
            const GameComponentInfo* info = GameModuleHost::FindActiveComponent(m_ComponentName);
            const auto entity = m_Scene ? m_Scene->TryGetEntityWithUUID(m_EntityUUID) : std::nullopt;
            if (!info || !entity)
                return;
            if (state)
                info->Restore(*entity, state.get());
            else
                info->Remove(*entity);
        }

        Ref<Scene> m_Scene;
        UUID m_EntityUUID;
        std::string m_ComponentName;
        std::string m_Description;
        std::shared_ptr<void> m_Before;
        std::shared_ptr<void> m_After;
    };

    namespace Detail
    {
        // On a prefab instance, adding or removing a game component is recorded as
        // an override in the same undo step: Prefab::UpdateInstanceFromPrefab would
        // otherwise remove the added component, or copy the removed one back.
        // Removing a component the instance had marked added clears that mark.
        // Adding back one it had marked removed brings it back with default values,
        // not the prefab's, so it is marked overridden: otherwise those defaults
        // would show and save until the next prefab update silently replaced them.
        [[nodiscard]] inline std::unique_ptr<EditorCommand> WithPrefabPresenceOverride(const Ref<Scene>& scene, Entity entity,
                                                                                       const GameComponentInfo& info,
                                                                                       std::unique_ptr<EditorCommand> change,
                                                                                       bool adding)
        {
            if (!entity.HasComponent<PrefabComponent>() || !entity.GetComponent<PrefabComponent>().IsValid())
                return change;
            const PrefabComponent before = entity.GetComponent<PrefabComponent>();
            PrefabComponent after = before;
            const bool wasRemoved = after.IsComponentRemoved(info.Name);
            const bool wasAdded = after.IsComponentAdded(info.Name);
            after.ClearComponentOverride(info.Name);
            if (adding)
            {
                if (wasRemoved)
                    after.MarkComponentOverridden(info.Name);
                else
                    after.MarkComponentAdded(info.Name);
            }
            else if (!wasAdded)
            {
                after.MarkComponentRemoved(info.Name);
            }
            auto compound = std::make_unique<CompoundCommand>((adding ? "Add " : "Remove ") + info.DisplayName);
            compound->Add(std::move(change));
            compound->Add(std::make_unique<ComponentChangeCommand<PrefabComponent>>(scene, entity.GetUUID(), before, after,
                                                                                    "Mark Override"));
            return compound;
        }
    } // namespace Detail

    // Adds a default-constructed game component, undoably. Returns the command for
    // CommandHistory::Execute; null when the entity already carries it.
    [[nodiscard]] inline std::unique_ptr<EditorCommand> MakeAddGameComponentCommand(const Ref<Scene>& scene, Entity entity,
                                                                                    const GameComponentInfo& info)
    {
        if (info.Has(entity))
            return nullptr;
        return Detail::WithPrefabPresenceOverride(
            scene, entity, info,
            std::make_unique<GameComponentStateCommand>(scene, entity.GetUUID(), info.Name, "Add " + info.DisplayName, nullptr,
                                                        info.MakeDefault()),
            /*adding=*/true);
    }

    // Removes a game component, undoably. Null when the entity does not carry it.
    [[nodiscard]] inline std::unique_ptr<EditorCommand> MakeRemoveGameComponentCommand(const Ref<Scene>& scene, Entity entity,
                                                                                       const GameComponentInfo& info)
    {
        std::shared_ptr<void> current = info.Snapshot(entity);
        if (!current)
            return nullptr;
        return Detail::WithPrefabPresenceOverride(
            scene, entity, info,
            std::make_unique<GameComponentStateCommand>(scene, entity.GetUUID(), info.Name, "Remove " + info.DisplayName,
                                                        std::move(current), nullptr),
            /*adding=*/false);
    }

    // The undo step for a finished field edit (the inspector), for
    // CommandHistory::PushAlreadyExecuted: the component already holds the new
    // values, `before` is its state when the edit began. On a prefab instance the
    // component is also marked overridden, in the same step, as the engine
    // inspector does for its components: otherwise the next update from the prefab
    // overwrites the edit. That marking happens here, on the live PrefabComponent.
    [[nodiscard]] inline std::unique_ptr<EditorCommand> MakeEditGameComponentCommand(const Ref<Scene>& scene, Entity entity,
                                                                                     const GameComponentInfo& info,
                                                                                     std::shared_ptr<void> before)
    {
        auto change = std::make_unique<GameComponentStateCommand>(scene, entity.GetUUID(), info.Name, "Edit " + info.DisplayName,
                                                                  std::move(before), info.Snapshot(entity));
        if (!entity.HasComponent<PrefabComponent>())
            return change;
        auto& prefab = entity.GetComponent<PrefabComponent>();
        if (!prefab.IsValid() || prefab.IsComponentOverridden(info.Name) || prefab.IsComponentAdded(info.Name))
            return change;

        const PrefabComponent prefabBefore = prefab;
        prefab.MarkComponentOverridden(info.Name);
        auto compound = std::make_unique<CompoundCommand>("Edit " + info.DisplayName);
        compound->Add(std::move(change));
        compound->Add(std::make_unique<ComponentChangeCommand<PrefabComponent>>(scene, entity.GetUUID(), prefabBefore, prefab,
                                                                                "Mark Override"));
        return compound;
    }
} // namespace OloEngine
