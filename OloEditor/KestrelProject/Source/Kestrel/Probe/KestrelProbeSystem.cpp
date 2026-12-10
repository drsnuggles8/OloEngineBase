#include "OloEnginePCH.h"

#include "Kestrel/Probe/KestrelProbeSystem.h"

#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <span>
#include <string>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        // The probe at simulated second `now`, from where its rate took effect: one
        // expression of simulated time, so neither the engine's step nor the speed
        // that brought the clock to `now` can change it (D-4).
        constexpr u64 kUnanchored = ~0ull;

        void Evaluate(KestrelProbeComponent& probe, u64 now, u32 tickSeconds)
        {
            if (probe.RateSince == kUnanchored)
                return;
            const u64 elapsed = now > probe.RateSince ? now - probe.RateSince : 0;
            probe.Accumulated = static_cast<f32>(static_cast<f64>(probe.AccumulatedAtRateSince) + static_cast<f64>(probe.Rate) * static_cast<f64>(elapsed));
            probe.Ticks = probe.TicksAtRateSince + static_cast<u32>(elapsed / tickSeconds);
        }

        // Before the clock moves: a new probe starts at the instant this step starts
        // from, the step's command point.
        void AnchorProbes(Scene& scene, Timestep)
        {
            const u64 now = Clock::Now(scene);
            auto view = scene.GetAllEntitiesWith<KestrelProbeComponent>();
            for (const auto entity : view)
            {
                auto& probe = view.get<KestrelProbeComponent>(entity);
                if (probe.RateSince != kUnanchored)
                    continue;
                probe.RateSince = now;
                probe.AccumulatedAtRateSince = probe.Accumulated;
                probe.TicksAtRateSince = probe.Ticks;
            }
        }

        // Bring every probe to the clock's simulated second, after the clock moved.
        void SimulateProbes(Scene& scene, Timestep)
        {
            const auto* clock = Clock::Find(scene);
            if (!clock || clock->TickSeconds == 0)
                return;
            auto view = scene.GetAllEntitiesWith<KestrelProbeComponent>();
            for (const auto entity : view)
                Evaluate(view.get<KestrelProbeComponent>(entity), clock->State.Now, clock->TickSeconds);
        }

        // Publish the probes as the read-only view C# and UI read. Rows are ordered
        // by entity id, so the view is the same on every run regardless of the
        // order the registry happens to store the components in.
        void PublishProbeView(Scene& scene, Timestep)
        {
            struct Row
            {
                u64 EntityId;
                const KestrelProbeComponent* Probe;
            };
            // Scratch storage kept between calls, so a steady-state publish allocates
            // nothing however many probes there are. Safe as a static because this
            // system is not Parallelizable: it only ever runs on the game thread.
            static TArray<Row> s_Rows;
            s_Rows.SetNumUninitialized(0, EAllowShrinking::No);
            auto view = scene.GetAllEntitiesWith<IDComponent, KestrelProbeComponent>();
            for (const auto entity : view)
                s_Rows.Add({ static_cast<u64>(view.get<IDComponent>(entity).ID), &view.get<KestrelProbeComponent>(entity) });
            const std::span<Row> rows(s_Rows.GetData(), static_cast<sizet>(s_Rows.Num()));
            std::ranges::sort(rows, {}, &Row::EntityId);

            auto writer = scene.GetGameState().Views.BeginPublish(Probe::kView, static_cast<u32>(rows.size()));
            const auto ids = writer.Column<u64>(Probe::kViewEntityId);
            const auto rates = writer.Column<f32>(Probe::kViewRate);
            const auto accumulated = writer.Column<f32>(Probe::kViewAccumulated);
            const auto ticks = writer.Column<u32>(Probe::kViewTicks);
            if (ids.size() != rows.size() || rates.size() != rows.size() || accumulated.size() != rows.size() ||
                ticks.size() != rows.size())
                return; // the store refused the publish and said why
            for (sizet i = 0; i < rows.size(); ++i)
            {
                ids[i] = rows[i].EntityId;
                rates[i] = rows[i].Probe->Rate;
                accumulated[i] = rows[i].Probe->Accumulated;
                ticks[i] = rows[i].Probe->Ticks;
            }
        }

        // Reads state only. Runs at submit and again at the command point.
        GameCommandVerdict ValidateSetProbeRate(const Scene& scene, const SetProbeRateCommand& command)
        {
            if (!std::isfinite(command.Rate) || command.Rate < Probe::kMinRate || command.Rate > Probe::kMaxRate)
            {
                return GameCommandVerdict::Refuse(std::format("a probe rate must be a number between {} and {}, and {} is not",
                                                              Probe::kMinRate, Probe::kMaxRate, command.Rate));
            }
            const auto entity = scene.TryGetEntityWithUUID(UUID(command.Entity));
            if (!entity)
                return GameCommandVerdict::Refuse(std::format("no entity has the id {}", command.Entity));
            if (!entity->HasComponent<KestrelProbeComponent>())
            {
                return GameCommandVerdict::Refuse(std::format("entity {} has no KestrelProbeComponent to set a rate on", command.Entity));
            }
            return GameCommandVerdict::Accept();
        }

        void ApplySetProbeRate(Scene& scene, const SetProbeRateCommand& command)
        {
            auto& probe = scene.GetEntityByUUID(UUID(command.Entity)).GetComponent<KestrelProbeComponent>();
            // The old rate holds up to this instant, the new one from it.
            if (const auto* clock = Clock::Find(scene); clock && clock->TickSeconds != 0 && probe.RateSince != kUnanchored)
            {
                Evaluate(probe, clock->State.Now, clock->TickSeconds);
                probe.RateSince = clock->State.Now;
                probe.AccumulatedAtRateSince = probe.Accumulated;
                probe.TicksAtRateSince = probe.Ticks;
            }
            probe.Rate = command.Rate;
        }

        // A save-game carries the runtime state the scene file leaves out. On load
        // every float is checked: a save is a file from outside the process.
        void SerializeProbeSaveGame(FArchive& ar, KestrelProbeComponent& probe)
        {
            // Version 2 (issue #1849): the rate's starting point joined, when the
            // probe became a function of simulated time.
            constexpr u32 kSaveVersion = 2;
            u32 version = kSaveVersion;
            ar << version;
            if (version != kSaveVersion || ar.IsError())
            {
                OLO_CORE_ERROR("[Kestrel.Probe] Unsupported save format {} (expected {}).", version, kSaveVersion);
                ar.SetError();
                return;
            }
            ar << probe.Rate << probe.Accumulated << probe.Ticks << probe.RateSince << probe.AccumulatedAtRateSince << probe.TicksAtRateSince;
            if (!std::isfinite(probe.Rate) || probe.Rate < Probe::kMinRate || probe.Rate > Probe::kMaxRate ||
                !std::isfinite(probe.Accumulated) || !std::isfinite(probe.AccumulatedAtRateSince))
            {
                OLO_CORE_ERROR("[Kestrel.Probe] The save block has an invalid rate or accumulated value.");
                ar.SetError();
            }
        }
    } // namespace

    void RegisterProbe(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<KestrelProbeComponent>(&SerializeProbeSaveGame);

        // Game thread, unmarked: the two systems only touch the module's own state,
        // but neither has had the thread-safety audit Parallelizable() requires.
        // Before the clock: a new probe is anchored at the step's starting instant.
        registry.AddSystem(std::string(Probe::kAnchorSystem), &AnchorProbes).Writes(Probe::kStateChannel).Before(Clock::kClockSystem);
        // After the clock: a probe is evaluated at the instant the step reached.
        registry.AddSystem(std::string(Probe::kSimulateSystem), &SimulateProbes).Reads(Clock::kClockChannel).Writes(Probe::kStateChannel);
        registry.AddSystem(std::string(Probe::kPublishSystem), &PublishProbeView)
            .Reads(Probe::kStateChannel)
            .Writes(Probe::kViewChannel);

        registry.AddCommand<SetProbeRateCommand>(std::string(Probe::kSetRateCommand), &ValidateSetProbeRate, &ApplySetProbeRate);

        registry.AddStateView({ std::string(Probe::kView),
                                { { std::string(Probe::kViewEntityId), GameViewColumnType::U64 },
                                  { std::string(Probe::kViewRate), GameViewColumnType::F32 },
                                  { std::string(Probe::kViewAccumulated), GameViewColumnType::F32 },
                                  { std::string(Probe::kViewTicks), GameViewColumnType::U32 } } });
    }
} // namespace Kestrel
