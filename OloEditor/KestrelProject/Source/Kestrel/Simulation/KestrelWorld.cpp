#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelWorld.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <nlohmann/json.hpp>

#include <optional>
#include <stdexcept>
#include <string>

namespace Kestrel::World
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;

        std::optional<u64> ReadOptional(const Json& data, const char* key, u64 minimum, u64 maximum)
        {
            const auto found = data.find(key);
            if (found == data.end())
                return std::nullopt;
            if (!found->is_number_unsigned() || found->get<u64>() < minimum || found->get<u64>() > maximum)
                throw std::invalid_argument(std::string("new-world parameter ") + key + " is outside its supported integer range");
            return found->get<u64>();
        }

        // The simulation component with the given seed, before anything draws from
        // it. A given seed (a fixture's sample seed: the experiment's variable)
        // replaces the scene's authored WorldSeed; without one the authored seed
        // stands. A component whose domains are already seeded (a restored save)
        // is never reseeded here.
        void PrepareSimulation(Scene& scene, std::optional<u64> seed)
        {
            if (seed)
            {
                KestrelSimulationComponent* simulation = Simulation::Find(scene);
                if (!simulation)
                {
                    auto existing = scene.TryGetEntityWithUUID(UUID(Simulation::kSimulationEntityId));
                    Entity entity = existing ? *existing : scene.CreateEntityWithUUID(UUID(Simulation::kSimulationEntityId), std::string(Simulation::kSimulationEntityName));
                    simulation = &entity.AddComponent<KestrelSimulationComponent>();
                }
                if (!simulation->RngSeeded)
                    simulation->WorldSeed = *seed;
            }
            (void)Simulation::Ensure(scene);
        }

        void OpenBook(Scene& scene, const KestrelClockComponent& clock, const Json& data)
        {
            if (const auto* ledger = Ledger::Find(scene); ledger && Ledger::FindBook(*ledger, Construction::kBook))
                return;
            std::optional<Ledger::Money> capital;
            if (const auto minor = ReadOptional(data, "opening_capital_minor", 0, 1'000'000'000))
                capital = static_cast<Ledger::Money>(*minor);
            else if (const auto* site = Construction::Find(scene); site && site->Parcel)
                capital = Ledger::ToMinorUnits(site->OpeningCapital);
            if (!capital)
                return;
            const Ledger::LedgerMonth month{ clock.StartYear, clock.StartMonth };
            if (const auto error = Ledger::OpenBook(Ledger::Ensure(scene), Construction::kBook, month, *capital); error != Ledger::PostingError::None)
                OLO_CORE_ERROR("[Kestrel] The new world's opening book could not be opened: {}", Ledger::Describe(error));
        }

        void SetDrive(Scene& scene, const GameReplayDrive& drive)
        {
            KestrelClockComponent* clock = Clock::Find(scene);
            if (!clock)
            {
                if (drive.IsDefault())
                    return;
                clock = &Clock::Ensure(scene);
            }
            clock->Rate.DriveLimit = drive.Limit.value_or(AdvanceRequest::kUnlimited);
            switch (drive.Pace)
            {
                case GameReplayPace::Own:
                    clock->Rate.DrivePace = kDriveOwnPace;
                    break;
                case GameReplayPace::AsFastAsPossible:
                    clock->Rate.DrivePace = kDriveFastPace;
                    break;
                case GameReplayPace::Level:
                    clock->Rate.DrivePace = kDriveLevelPace;
                    break;
            }
            if (drive.Pace == GameReplayPace::Level && (drive.Level == 0 || drive.Level > Clock::kMaxSpeed))
                OLO_CORE_ERROR("[Kestrel] A drive at speed {} is outside speeds 1 to {}; the clock runs at speed {}.", drive.Level, Clock::kMaxSpeed,
                               std::clamp(drive.Level, 1u, Clock::kMaxSpeed));
            clock->Rate.DriveLevel = std::clamp(drive.Level, 1u, Clock::kMaxSpeed);
        }

        Json DescribePacing(const Scene& scene)
        {
            const KestrelClockComponent* found = Clock::Find(scene);
            const KestrelClockComponent defaults;
            const KestrelClockComponent& clock = found ? *found : defaults;
            static constexpr const char* kPaces[] = { "own", "as_fast_as_possible", "level" };
            return {
                { "tick_seconds", clock.TickSeconds },
                { "speed_rates", { clock.Speed1Rate, clock.Speed2Rate, clock.Speed3Rate, clock.Speed4Rate, clock.Speed5Rate } },
                { "start_speed", clock.StartSpeed },
                { "max_instants_per_step", clock.MaxInstantsPerStep },
                { "step_budget_microseconds", clock.StepBudgetMicroseconds },
                { "elementary_ticks", clock.ElementaryTicks },
                { "speed", clock.Pacing.Speed },
                { "advancing", clock.Pacing.Advancing },
                { "drive",
                  { { "limit", clock.Rate.DriveLimit == AdvanceRequest::kUnlimited ? Json(nullptr) : Json(std::to_string(clock.Rate.DriveLimit)) },
                    { "pace", kPaces[std::min<u32>(clock.Rate.DrivePace, 2)] },
                    { "level", clock.Rate.DriveLevel } } },
            };
        }

        Json DescribeSeeds(const Scene& scene)
        {
            const KestrelSimulationComponent* found = Simulation::Find(scene);
            const KestrelSimulationComponent defaults;
            const KestrelSimulationComponent& simulation = found ? *found : defaults;
            Json domains = Json::object();
            for (sizet i = 0; i < kRngDomainCount; ++i)
            {
                const auto domain = static_cast<RngDomain>(i);
                const KestrelRng rng = Simulation::EffectiveRng(simulation, domain);
                domains[std::string(RngDomainName(domain))] = { { "state", std::to_string(rng.State) }, { "increment", std::to_string(rng.Increment) } };
            }
            return { { "world_seed", std::to_string(simulation.WorldSeed) }, { "rng_seeded", simulation.RngSeeded }, { "domains", domains } };
        }
    } // namespace

    void NewWorld(Scene& scene, const GameNewWorldParams& params)
    {
        const Json& data = params.Data.is_object() ? params.Data : Json::object();
        PrepareSimulation(scene, params.Seed);

        KestrelClockComponent& clock = Clock::Ensure(scene);
        if (const auto rate = ReadOptional(data, "clock_rate", 1, 10'000'000))
            clock.Speed1Rate = static_cast<u32>(*rate);
        if (const auto month = ReadOptional(data, "clock_start_month", 1, 12))
        {
            if (clock.State.Now != 0 || clock.State.StartDelivered)
                throw std::invalid_argument("clock_start_month applies to a clock that has not started");
            clock.StartMonth = static_cast<u32>(*month);
        }

        OpenBook(scene, clock, data);
        // The site's ground is read at world start (the module's StartWorld, right
        // after this in Scene::OnRuntimeStart), once the scene's terrain is ready.
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetNewWorld(&NewWorld);
        GameReplayHooks hooks;
        hooks.Instant = [](const Scene& scene)
        { return Clock::Now(scene); };
        hooks.SetDrive = &SetDrive;
        hooks.CheckpointInterval = kCheckpointInterval;
        hooks.MaxPaceLevel = Clock::kMaxSpeed;
        hooks.DescribePacing = &DescribePacing;
        hooks.DescribeSeeds = &DescribeSeeds;
        hooks.DigestParts = &StateDigest::ComputeParts;
        registry.SetReplayHooks(std::move(hooks));
    }
} // namespace Kestrel::World
