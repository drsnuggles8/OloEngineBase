#pragma once

// KESTREL's simulation-wide state (issue #1841): the one KestrelSimulationComponent
// per scene, the random-number domains it holds, and the one command that reseeds
// them. The written contract (what a domain is, the generator, save and reseed
// rules) is OloEditor/KestrelProject/docs/validation/deterministic-core.md.
//
// How a system draws:
//
//     registry.AddSystem("Kestrel.Weather", &SimulateWeather)
//         .Reads(Simulation::kSimulationChannel)
//         .Writes(Simulation::RngChannel(RngDomain::Weather));
//
//     void SimulateWeather(Scene& scene, Timestep ts)
//     {
//         KestrelRng& rng = Simulation::Rng(scene, RngDomain::Weather);
//         const f32 roll = rng.UniformFloat01();
//         ...
//     }
//
// A system draws only from the domains it declares it writes. Two systems that
// draw from one domain are ordered by the scheduler through that channel, so the
// order of their draws is the same on every run.

#include "Kestrel/Simulation/KestrelRngDomains.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Core/UUID.h"

#include <string>
#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel
{
    struct KestrelSimulationComponent;

    namespace Simulation
    {
        // The system that gives a scene its KestrelSimulationComponent, and the
        // channel it writes (the component's existence). Every system that draws
        // reads this channel, so it runs after the component exists.
        inline constexpr std::string_view kEnsureSystem = "Kestrel.Simulation";
        inline constexpr std::string_view kSimulationChannel = "Kestrel.Simulation";

        // The command that reseeds future uncertainty.
        inline constexpr std::string_view kReseedCommand = "Kestrel.ReseedFutureUncertainty";

        // The entity the Kestrel.Simulation system creates when a scene has none.
        // A fixed id: an id drawn at random would differ between two runs of the
        // same scene, and the entity is part of the saved world.
        inline constexpr u64 kSimulationEntityId = 0x4B45535452454C53ull; // "KESTRELS"
        inline constexpr std::string_view kSimulationEntityName = "KESTREL Simulation";

        // Lineage records a save may hold; more is a malformed save.
        inline constexpr u32 kMaxLineageRecords = 1u << 16u;

        // "Kestrel.Rng.<Domain>": the scheduler channel of one domain's generator.
        [[nodiscard]] std::string RngChannel(RngDomain domain);

        // The generator `domain` starts from for `seed`: a pure function of the
        // seed and the domain's name. Seeding every domain with S gives exactly
        // the domains of a new world whose WorldSeed is S.
        [[nodiscard]] KestrelRng SeedDomain(u64 seed, RngDomain domain);

        // The scene's simulation component, or null when it has none. With more
        // than one (an authoring mistake: the Kestrel.Simulation system logs it),
        // the one with the lowest entity id, so every reader agrees which.
        [[nodiscard]] KestrelSimulationComponent* Find(OloEngine::Scene& scene);
        [[nodiscard]] const KestrelSimulationComponent* Find(const OloEngine::Scene& scene);

        // Find, creating the component on the kSimulationEntityId entity when the
        // scene has none, and seeding its domains when they are not yet seeded.
        // Changes the registry: game thread, outside any parallel system.
        KestrelSimulationComponent& Ensure(OloEngine::Scene& scene);

        // The entity that holds the world's singletons: the simulated simulation
        // component's entity (Ensure first), which is kSimulationEntityId unless the
        // scene authors another. The clock, the ledger and the piste network live
        // on it, so every run of the same scene gives them the same fixed id.
        [[nodiscard]] OloEngine::Entity WorldEntity(OloEngine::Scene& scene);

        // The generator of `domain`, for a system to draw from (Ensure first).
        [[nodiscard]] KestrelRng& Rng(OloEngine::Scene& scene, RngDomain domain);

        // The generator `domain` would draw from next, without changing anything:
        // the seeded state of a component whose domains are not seeded yet. What
        // the state digest covers.
        [[nodiscard]] KestrelRng EffectiveRng(const KestrelSimulationComponent& simulation, RngDomain domain);
    } // namespace Simulation

    // Payload of Kestrel.ReseedFutureUncertainty: replace the generators of the
    // masked domains with SeedDomain(NewSeed, domain), and record it in the
    // lineage. Everything already simulated is unchanged; only the numbers drawn
    // from now on differ. Mirrored by a C# struct when a UI submits it.
    struct ReseedFutureUncertaintyCommand
    {
        u64 NewSeed = 0;
        u32 DomainMask = 0; // bit i = RngDomain(i); kAllRngDomainsMask for every domain
        u32 Reserved = 0;   // explicit, so the struct has no padding to leave uninitialised
    };
    static_assert(sizeof(ReseedFutureUncertaintyCommand) == 16);

    // Adds the Kestrel.Simulation system, the reseed command and the component's
    // save-game behaviour. The component itself is registered by the generated code.
    void RegisterSimulation(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel
