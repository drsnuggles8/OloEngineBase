#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <span>

namespace Kestrel::StateDigest
{
    using namespace OloEngine;

    namespace
    {
        constexpr std::string_view kProbeSection = "Kestrel.Probe";
        constexpr std::string_view kSimulationSection = "Kestrel.Simulation";

        constexpr std::array<std::string_view, 2> kSectionOrder = { kProbeSection, kSimulationSection };
        static_assert(std::ranges::is_sorted(kSectionOrder), "sections are digested in name order");

        constexpr std::array<ComponentCoverage, 2> kCoverage = { {
            { "KestrelProbeComponent", kProbeSection, {} },
            { "KestrelSimulationComponent", kSimulationSection, {} },
        } };

        // Kestrel.Probe: every probe, by entity id ascending: id, Rate, Accumulated,
        // Ticks. The id is part of the state: equal values on different entities
        // are a different world.
        void DigestProbes(const Scene& scene, CanonicalHasher& hasher)
        {
            struct Row
            {
                u64 EntityId;
                const KestrelProbeComponent* Probe;
            };
            // Kept between calls so a steady-state digest allocates nothing; one per
            // thread, because a digest may be computed off the game thread (a
            // marshaled read) while the game thread publishes.
            thread_local TArray<Row> t_Rows;
            t_Rows.SetNumUninitialized(0, EAllowShrinking::No);
            auto view = scene.GetAllEntitiesWith<IDComponent, KestrelProbeComponent>();
            for (const auto entity : view)
                t_Rows.Add({ static_cast<u64>(view.get<IDComponent>(entity).ID), &view.get<KestrelProbeComponent>(entity) });
            const std::span<Row> rows(t_Rows.GetData(), static_cast<sizet>(t_Rows.Num()));
            std::ranges::sort(rows, {}, &Row::EntityId);

            hasher.WriteU64(static_cast<u64>(rows.size()));
            for (const Row& row : rows)
            {
                hasher.WriteU64(row.EntityId);
                hasher.WriteF32(row.Probe->Rate);
                hasher.WriteF32(row.Probe->Accumulated);
                hasher.WriteU32(row.Probe->Ticks);
            }
        }

        // Kestrel.Simulation: WorldSeed, then every domain in table order as name,
        // State, Increment. A scene without the component is digested as the
        // default component, because its first simulation step gives it exactly
        // that (Simulation::Ensure). The lineage is diagnostic and not covered;
        // the generators it changed are.
        void DigestSimulation(const Scene& scene, CanonicalHasher& hasher)
        {
            const KestrelSimulationComponent* found = Simulation::Find(scene);
            const KestrelSimulationComponent defaults;
            const KestrelSimulationComponent& simulation = found ? *found : defaults;

            hasher.WriteU64(simulation.WorldSeed);
            hasher.WriteU32(static_cast<u32>(kRngDomainCount));
            for (sizet i = 0; i < kRngDomainCount; ++i)
            {
                const auto domain = static_cast<RngDomain>(i);
                const KestrelRng rng = Simulation::EffectiveRng(simulation, domain);
                hasher.WriteString(RngDomainName(domain));
                hasher.WriteU64(rng.State);
                hasher.WriteU64(rng.Increment);
            }
        }
    } // namespace

    GameStateDigest Compute(const Scene& scene)
    {
        CanonicalHasher hasher(0);
        hasher.WriteString(kScheme);
        hasher.WriteU32(kVersion);

        hasher.BeginSection(kProbeSection);
        DigestProbes(scene, hasher);
        hasher.BeginSection(kSimulationSection);
        DigestSimulation(scene, hasher);

        GameStateDigest digest;
        digest.Scheme = std::string(kScheme);
        digest.Version = kVersion;
        digest.Value = hasher.Finish();
        digest.NaNCount = hasher.GetNaNCount();
        return digest;
    }

    std::span<const ComponentCoverage> GetComponentCoverage()
    {
        return kCoverage;
    }

    std::span<const std::string_view> GetSectionOrder()
    {
        return kSectionOrder;
    }

    void RegisterStateDigest(GameModuleRegistry& registry)
    {
        registry.SetStateDigest(&Compute);
    }
} // namespace Kestrel::StateDigest
