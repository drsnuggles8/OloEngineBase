#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelSimulation.h"

#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Hash.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SystemScheduler.h"
#include "OloEngine/Serialization/Archive.h"

#include <array>
#include <format>
#include <string>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        // SplitMix64's output function (Steele, Lea and Flood, 2014): spreads a seed
        // and a domain's stream id into a well-mixed starting state, so two domains
        // never start from related states however close their seeds are.
        constexpr u64 MixSeed(u64 x) noexcept
        {
            x += 0x9E3779B97F4A7C15ull;
            x = (x ^ (x >> 30u)) * 0xBF58476D1CE4E5B9ull;
            x = (x ^ (x >> 27u)) * 0x94D049BB133111EBull;
            return x ^ (x >> 31u);
        }

        u64 DomainStreamId(RngDomain domain)
        {
            const std::string_view name = RngDomainName(domain);
            return Hash::FNV1a64(name.data(), name.size());
        }

        void SeedAllDomains(KestrelSimulationComponent& simulation)
        {
            for (sizet i = 0; i < kRngDomainCount; ++i)
                simulation.Rng.Domains[i] = Simulation::SeedDomain(simulation.WorldSeed, static_cast<RngDomain>(i));
            simulation.RngSeeded = true;
        }

        template<typename SceneT, typename ResultT>
        ResultT* FindIn(SceneT& scene)
        {
            ResultT* found = nullptr;
            u64 foundId = 0;
            auto view = scene.template GetAllEntitiesWith<IDComponent, KestrelSimulationComponent>();
            for (const auto entity : view)
            {
                const u64 id = static_cast<u64>(view.template get<IDComponent>(entity).ID);
                if (!found || id < foundId)
                {
                    found = &view.template get<KestrelSimulationComponent>(entity);
                    foundId = id;
                }
            }
            return found;
        }

        // Kestrel.Simulation: give the scene its simulation component before any
        // system of this step draws.
        void EnsureSimulationSystem(Scene& scene, Timestep)
        {
            KestrelSimulationComponent& simulation = Simulation::Ensure(scene);
            // More than one is an authoring mistake (a duplicated entity). Every
            // reader uses the lowest id; say so once per scene, remembered on the
            // component that is simulated, rather than every step.
            const auto count = scene.GetAllEntitiesWith<KestrelSimulationComponent>().size();
            if (count > 1 && !simulation.DuplicatesReported)
            {
                simulation.DuplicatesReported = true;
                OLO_CORE_ERROR("[Kestrel] The scene holds {} KestrelSimulationComponents; only the one on the entity with "
                               "the lowest id is simulated. Remove the others.",
                               count);
            }
        }

        GameCommandVerdict ValidateReseed(const Scene&, const ReseedFutureUncertaintyCommand& command)
        {
            if (command.DomainMask == 0)
                return GameCommandVerdict::Refuse("a reseed names no domain: its domain mask is 0");
            if ((command.DomainMask & ~kAllRngDomainsMask) != 0)
            {
                return GameCommandVerdict::Refuse(std::format("domain mask {:#x} names a domain that does not exist; the domains are {:#x}",
                                                              command.DomainMask, kAllRngDomainsMask));
            }
            return GameCommandVerdict::Accept();
        }

        void ApplyReseed(Scene& scene, const ReseedFutureUncertaintyCommand& command)
        {
            KestrelSimulationComponent& simulation = Simulation::Ensure(scene);
            std::string names;
            for (sizet i = 0; i < kRngDomainCount; ++i)
            {
                const auto domain = static_cast<RngDomain>(i);
                if ((command.DomainMask & RngDomainBit(domain)) == 0)
                    continue;
                simulation.Rng[domain] = Simulation::SeedDomain(command.NewSeed, domain);
                names += names.empty() ? "" : ", ";
                names += RngDomainName(domain);
            }
            // Keep the lineage within what a load accepts: the oldest record goes,
            // and is counted, rather than writing a save that cannot be loaded.
            auto& reseeds = simulation.Lineage.Reseeds;
            if (reseeds.size() >= Simulation::kMaxLineageRecords)
            {
                reseeds.erase(reseeds.begin());
                ++simulation.Lineage.DroppedReseeds;
            }
            const u64 now = Clock::Now(scene);
            reseeds.push_back({ now, command.NewSeed, command.DomainMask, 0 });
            OLO_CORE_INFO("[Kestrel] Reseeded future uncertainty at simulated second {}: {} from seed {:#018x}", now, names, command.NewSeed);
        }

        // The save-game block. Version 2 (version 1 recorded the engine's simulation
        // tick in each lineage record, which differs between speeds):
        //   u32 version, u64 WorldSeed,
        //   u32 domain count, then per domain u64 stream id, u64 State, u64 Increment,
        //   u64 dropped lineage records, u32 lineage count, then per record u64 simulated second,
        //   u64 seed, u32 mask, u32 reserved.
        // Domains are matched by stream id (the hash of the name), not by position.
        constexpr u32 kSaveGameVersion = 2;
        constexpr u32 kMaxSavedDomains = 64;

        void SerializeSimulationSaveGame(FArchive& ar, KestrelSimulationComponent& simulation)
        {
            u32 version = kSaveGameVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveGameVersion)
            {
                OLO_CORE_ERROR("[Kestrel] The save's simulation block is version {}; this build reads version {}. The save is from "
                               "another build: load it with that build, or start a new game in this one.",
                               version, kSaveGameVersion);
                ar.SetError();
                return;
            }
            ar << simulation.WorldSeed;

            if (!ar.IsLoading())
            {
                u32 count = static_cast<u32>(kRngDomainCount);
                ar << count;
                for (sizet i = 0; i < kRngDomainCount; ++i)
                {
                    const auto domain = static_cast<RngDomain>(i);
                    KestrelRng rng = Simulation::EffectiveRng(simulation, domain);
                    u64 stream = DomainStreamId(domain);
                    ar << stream << rng.State << rng.Increment;
                }
                u32 lineageCount = static_cast<u32>(simulation.Lineage.Reseeds.size());
                ar << simulation.Lineage.DroppedReseeds << lineageCount;
                for (KestrelRngReseedRecord& record : simulation.Lineage.Reseeds)
                    ar << record.SimulatedSecond << record.NewSeed << record.DomainMask << record.Reserved;
                return;
            }

            // Loading. A domain this build has but the save lacks (added since)
            // starts from the world seed; a domain the save has but this build lacks
            // is refused rather than dropped, like any state the build cannot hold.
            SeedAllDomains(simulation);
            u32 count = 0;
            ar << count;
            if (ar.IsError() || count > kMaxSavedDomains)
            {
                ar.SetError();
                return;
            }
            std::array<bool, kRngDomainCount> loaded{};
            for (u32 n = 0; n < count; ++n)
            {
                u64 stream = 0;
                KestrelRng rng;
                ar << stream << rng.State << rng.Increment;
                if (ar.IsError())
                    return;
                bool matched = false;
                for (sizet i = 0; i < kRngDomainCount; ++i)
                {
                    const auto domain = static_cast<RngDomain>(i);
                    if (DomainStreamId(domain) != stream)
                        continue;
                    if ((rng.Increment & 1u) == 0)
                    {
                        OLO_CORE_ERROR("[Kestrel] The save's generator for {} has an even increment; the block is malformed",
                                       RngDomainName(domain));
                        ar.SetError();
                        return;
                    }
                    if (loaded[i])
                    {
                        OLO_CORE_ERROR("[Kestrel] The save lists the generator for {} twice; the block is malformed", RngDomainName(domain));
                        ar.SetError();
                        return;
                    }
                    loaded[i] = true;
                    simulation.Rng[domain] = rng;
                    matched = true;
                    break;
                }
                if (!matched)
                {
                    OLO_CORE_ERROR("[Kestrel] The save holds a random-number domain (stream {:#018x}) this build does not have", stream);
                    ar.SetError();
                    return;
                }
            }

            u32 lineageCount = 0;
            ar << simulation.Lineage.DroppedReseeds << lineageCount;
            if (ar.IsError() || lineageCount > Simulation::kMaxLineageRecords)
            {
                ar.SetError();
                return;
            }
            simulation.Lineage.Reseeds.assign(lineageCount, {});
            for (KestrelRngReseedRecord& record : simulation.Lineage.Reseeds)
                ar << record.SimulatedSecond << record.NewSeed << record.DomainMask << record.Reserved;
        }
    } // namespace

    namespace Simulation
    {
        std::string RngChannel(RngDomain domain)
        {
            // "Kestrel.Weather" -> "Kestrel.Rng.Weather"
            const std::string_view name = RngDomainName(domain);
            const auto dot = name.find('.');
            return std::string("Kestrel.Rng.") + std::string(name.substr(dot == std::string_view::npos ? 0 : dot + 1));
        }

        KestrelRng SeedDomain(u64 seed, RngDomain domain)
        {
            const u64 stream = DomainStreamId(domain);
            return KestrelRng::FromSeed(MixSeed(seed ^ stream), stream);
        }

        KestrelSimulationComponent* Find(Scene& scene)
        {
            return FindIn<Scene, KestrelSimulationComponent>(scene);
        }

        const KestrelSimulationComponent* Find(const Scene& scene)
        {
            return FindIn<const Scene, const KestrelSimulationComponent>(scene);
        }

        Entity WorldEntity(Scene& scene)
        {
            (void)Ensure(scene);
            entt::entity owner = entt::null;
            u64 ownerId = 0;
            auto view = scene.GetAllEntitiesWith<IDComponent, KestrelSimulationComponent>();
            for (const auto entity : view)
            {
                const u64 id = static_cast<u64>(view.get<IDComponent>(entity).ID);
                if (owner == entt::null || id < ownerId)
                {
                    owner = entity;
                    ownerId = id;
                }
            }
            return { owner, &scene };
        }

        KestrelSimulationComponent& Ensure(Scene& scene)
        {
            KestrelSimulationComponent* simulation = Find(scene);
            if (!simulation)
            {
                auto existing = scene.TryGetEntityWithUUID(UUID(kSimulationEntityId));
                Entity entity = existing ? *existing : scene.CreateEntityWithUUID(UUID(kSimulationEntityId), std::string(kSimulationEntityName));
                simulation = &entity.AddComponent<KestrelSimulationComponent>();
            }
            if (!simulation->RngSeeded)
                SeedAllDomains(*simulation);
            return *simulation;
        }

        KestrelRng& Rng(Scene& scene, RngDomain domain)
        {
#if defined(OLO_DEBUG)
            const std::string channel = RngChannel(domain);
            OLO_CORE_ASSERT(SystemScheduler::CurrentSystemMayWrite(channel), "The current system did not declare a write to {}", channel);
#endif
            return Ensure(scene).Rng[domain];
        }

        KestrelRng EffectiveRng(const KestrelSimulationComponent& simulation, RngDomain domain)
        {
            return simulation.RngSeeded ? simulation.Rng[domain] : SeedDomain(simulation.WorldSeed, domain);
        }
    } // namespace Simulation

    void RegisterSimulation(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<KestrelSimulationComponent>(&SerializeSimulationSaveGame);

        // Game thread, unmarked: it may create an entity, which no parallel
        // system may do, and an unmarked system is a barrier for the parallel ones.
        registry.AddSystem(std::string(Simulation::kEnsureSystem), &EnsureSimulationSystem).Writes(Simulation::kSimulationChannel);

        registry.AddCommand<ReseedFutureUncertaintyCommand>(std::string(Simulation::kReseedCommand), &ValidateReseed, &ApplyReseed);
    }
} // namespace Kestrel
