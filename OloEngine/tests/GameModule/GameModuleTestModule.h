#pragma once

// A native game module defined by the engine's own tests (issue #1731).
//
// OloEngine-Tests is never linked with a real game module, so the engine half of
// the feature is tested with this one: a component, a system, a command and a
// state view, registered the way OloHeaderTool's module mode and a module's
// RegisterGameModule would register them. A test installs it for its own lifetime
// with GameModuleHost::ScopedModuleForTesting(kTestGameModule, &RegisterTestGameModule).

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/YAMLConverters.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"

#include <yaml-cpp/yaml.h>

#include <cmath>
#include <string>
#include <string_view>
#include <utility>

namespace OloEngine::Tests
{
    // The test module's one component. Deliberately not named *Component: nothing
    // scans this directory today, and the name stays harmless if something does.
    struct GameModuleTestCounter
    {
        f32 Step = 1.0f;  // authored
        f32 Total = 0.0f; // runtime: advanced by the test system, saved by save-games only
    };

    // Payload of the test module's command.
    struct GameModuleTestSetStep
    {
        u64 Entity = 0;
        f32 Step = 0.0f;
        u32 Reserved = 0;
    };

    inline constexpr std::string_view kTestGameModule = "TestGame";
    inline constexpr std::string_view kTestGameSystem = "TestGame.Count";
    inline constexpr std::string_view kTestGameCommand = "TestGame.SetStep";
    inline constexpr std::string_view kTestGameView = "TestGame.Counters";
} // namespace OloEngine::Tests

namespace OloEngine
{
    // What the generated registration defines for a real module's components.
    template<>
    inline void Scene::OnComponentAdded<Tests::GameModuleTestCounter>(Entity, Tests::GameModuleTestCounter&)
    {
    }
    template<>
    inline void Scene::OnComponentRemoved<Tests::GameModuleTestCounter>(Entity, Tests::GameModuleTestCounter&)
    {
    }
} // namespace OloEngine

namespace OloEngine::Tests
{
    // The component record with its scene serializer, but WITHOUT a save-game
    // declaration: a test of the "must declare it" rule adds nothing more.
    inline void AddTestCounterComponent(GameModuleRegistry& registry)
    {
        GameComponentInfo info = MakeGameComponentInfo<GameModuleTestCounter>("GameModuleTestCounter", "Test Counter");
        info.SerializeYaml = [](YAML::Emitter& out, Entity entity)
        {
            if (!entity.HasComponent<GameModuleTestCounter>())
                return;
            out << YAML::Key << "GameModuleTestCounter";
            out << YAML::BeginMap;
            out << YAML::Key << "Step" << YAML::Value << entity.GetComponent<GameModuleTestCounter>().Step;
            out << YAML::EndMap;
        };
        info.DeserializeYaml = [](const YAML::Node& entityNode, Entity& entity)
        {
            if (auto node = entityNode["GameModuleTestCounter"]; node)
            {
                auto& counter = entity.AddComponent<GameModuleTestCounter>();
                if (f32 value; YAMLUtils::TryReadFiniteF32(node["Step"], value))
                    counter.Step = value;
            }
        };
        registry.AddComponent(std::move(info));
    }

    inline void RegisterTestGameModule(GameModuleRegistry& registry)
    {
        AddTestCounterComponent(registry);
        registry.SetSaveGameSerializer<GameModuleTestCounter>([](FArchive& ar, GameModuleTestCounter& counter)
                                                              { ar << counter.Step << counter.Total; });

        registry.AddSystem(std::string(kTestGameSystem), [](Scene& scene, Timestep)
                           {
                               auto view = scene.GetAllEntitiesWith<GameModuleTestCounter>();
                               for (const auto entity : view)
                               {
                                   auto& counter = view.get<GameModuleTestCounter>(entity);
                                   counter.Total += counter.Step;
                               } })
            .Writes("TestGame.CounterState");

        registry.AddCommand<GameModuleTestSetStep>(
            std::string(kTestGameCommand),
            [](const Scene& scene, const GameModuleTestSetStep& command)
            {
                if (!std::isfinite(command.Step) || command.Step < 0.0f)
                    return GameCommandVerdict::Refuse("a step must be a non-negative number");
                const auto entity = scene.TryGetEntityWithUUID(UUID(command.Entity));
                if (!entity || !entity->HasComponent<GameModuleTestCounter>())
                    return GameCommandVerdict::Refuse("that entity has no counter");
                return GameCommandVerdict::Accept();
            },
            [](Scene& scene, const GameModuleTestSetStep& command)
            { scene.GetEntityByUUID(UUID(command.Entity)).GetComponent<GameModuleTestCounter>().Step = command.Step; });

        registry.AddStateView({ std::string(kTestGameView),
                                { { "EntityId", GameViewColumnType::U64 }, { "Total", GameViewColumnType::F32 } } });
    }
} // namespace OloEngine::Tests
