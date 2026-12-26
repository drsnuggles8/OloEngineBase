#include "OloEnginePCH.h"

#include "Kestrel/Goals/KestrelGoals.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameCommands.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <string>

namespace Kestrel::Goals
{
    using namespace OloEngine;

    namespace
    {
        using Component = KestrelGoalsComponent;
        using Verdict = GameCommandVerdict;

        constexpr u32 kSaveBlockVersion = 1;
        constexpr std::string_view kTicketOffice = "kestrel.building.ticket_office";

        // The lowest entity ID wins, as for every other world component.
        template<typename Found, typename AnyScene>
        Found* FindIn(AnyScene& scene)
        {
            Found* found = nullptr;
            u64 lowest = 0;
            auto view = scene.template GetAllEntitiesWith<IDComponent, Component>();
            for (const auto entity : view)
            {
                const auto id = static_cast<u64>(view.template get<IDComponent>(entity).ID);
                if (!found || id < lowest)
                {
                    found = &view.template get<Component>(entity);
                    lowest = id;
                }
            }
            return found;
        }

        void SerializeSave(FArchive& ar, Component& goals)
        {
            u32 version = kSaveBlockVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveBlockVersion)
            {
                OLO_ERROR("[Kestrel.Goals] The save's goals are format {}; this build reads format {}. Load a save made by this build.",
                          version, kSaveBlockVersion);
                ar.SetError();
                return;
            }
            u32 step = static_cast<u32>(goals.Step);
            u8 folded = goals.Folded ? 1 : 0;
            ar << step << folded;
            if (!ar.IsLoading())
                return;
            if (ar.IsError() || step >= static_cast<u32>(Step::Count) || folded > 1)
            {
                OLO_ERROR("[Kestrel.Goals] The save's goals are damaged (step {}, folded {}).", step, folded);
                ar.SetError();
                return;
            }
            goals.Step = static_cast<Step>(step);
            goals.Folded = folded != 0;
        }

        // Every step of the engine, paused or not: building goes on while the clock stands.
        void Follow(Scene& scene)
        {
            if (!Construction::Find(scene) || !Clock::Find(scene))
                return;
            Reached reached = Read(scene);
            auto* goals = FindIn<Component>(scene);
            if (!goals)
            {
                goals = &Simulation::WorldEntity(scene).AddComponent<Component>();
                // The goals lead up to the first season. A world that starts in it has none.
                if (reached.SeasonBegan)
                    goals->Step = Step::Done;
            }
            goals->Step = Next(goals->Step, reached);
            if (goals->Step != Step::FeedGuests)
                return;
            const u64 now = Clock::Now(scene), revision = Construction::Find(scene)->Revision;
            if (goals->FoodLookedAt == now && goals->FoodLookedRevision == revision)
                return;
            goals->FoodLookedAt = now;
            goals->FoodLookedRevision = revision;
            reached.FoodInReach = HasFoodInReach(scene);
            goals->Step = Next(goals->Step, reached);
        }

        Verdict Validate(const Scene& scene, const FoldCommand& command)
        {
            if (command.Reserved != 0 || command.Folded > 1)
                return Verdict::Refuse("Fold the goals up or show them.");
            const auto* goals = Find(scene);
            return goals && goals->Step != Step::Done ? Verdict::Accept() : Verdict::Refuse("There are no goals to show.");
        }

        void Apply(Scene& scene, const FoldCommand& command)
        {
            if (auto* goals = FindIn<Component>(scene))
                goals->Folded = command.Folded != 0;
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        // False without goals. `liftOpen` and `pisteOpen` count in the second step.
        bool ScriptGet(u32* step, bool* liftOpen, bool* pisteOpen, bool* folded)
        {
            *step = static_cast<u32>(Step::Done);
            *liftOpen = *pisteOpen = *folded = false;
            const Scene* scene = ScriptEngine::GetSceneContext();
            const auto* goals = scene ? Find(*scene) : nullptr;
            if (!goals || goals->Step == Step::Done)
                return false;
            const Reached reached = Read(*scene);
            *step = static_cast<u32>(goals->Step);
            *liftOpen = reached.LiftOpen;
            *pisteOpen = reached.PisteOpen;
            *folded = goals->Folded;
            return true;
        }
#endif
    } // namespace

    Reached Read(const Scene& scene)
    {
        Reached reached;
        if (const auto* clock = Clock::Find(scene))
            reached.SeasonBegan = clock->State.Delivered[static_cast<sizet>(ClockEventClass::SkiSeasonOpen)] > 0;
        const auto* site = Construction::Find(scene);
        if (!site)
            return reached;
        for (const auto& record : site->Records)
        {
            if (!record.Present)
                continue;
            const bool open = record.Status == Construction::Lifecycle::Green;
            if (record.Kind == Construction::Kind::Lift)
            {
                reached.LiftStands = true;
                reached.LiftOpen |= open;
            }
            reached.PisteOpen |= record.Kind == Construction::Kind::Trail && open;
            reached.OfficeStands |= record.Kind == Construction::Kind::Building && record.Definition.ToView() == kTicketOffice;
        }
        return reached;
    }

    bool HasFoodInReach(const Scene& scene)
    {
        const auto* site = Construction::Find(scene);
        if (!site)
            return false;
        for (const auto& record : site->Records)
        {
            if (!record.Present || record.Kind != Construction::Kind::Building || !Guests::ServesFood(record.Definition.ToView()))
                continue;
            // Open and not closed for now, as the guests' routing asks before it sends one there.
            if (const auto gate = Construction::QueryAvailability(scene, record.Id);
                gate && gate->AcceptsOrdinaryGuests() &&
                Guests::FindFoodStop(scene, record.Center.x, record.Center.z, record.Id).State == Guests::FoodStopState::Open)
                return true;
        }
        return false;
    }

    Step Next(Step step, const Reached& reached)
    {
        if (step == Step::OpenLiftAndPiste && !reached.LiftStands)
            return Step::BuildLift;
        if (step == Step::BuildLift && reached.LiftStands)
            step = Step::OpenLiftAndPiste;
        if (step == Step::OpenLiftAndPiste && reached.LiftOpen && reached.PisteOpen)
            step = Step::TicketOffice;
        if (step == Step::TicketOffice && reached.OfficeStands)
            step = Step::SeasonStart;
        if (step == Step::SeasonStart && reached.SeasonBegan)
            step = Step::FeedGuests;
        if (step == Step::FeedGuests && reached.FoodInReach)
            step = Step::Done;
        return step;
    }

    const KestrelGoalsComponent* Find(const Scene& scene)
    {
        return FindIn<const Component>(scene);
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Component>(&SerializeSave);
        registry.AddCommand<FoldCommand>(std::string(kFoldCommand), &Validate, &Apply);
        // Game thread, unmarked: it may add the component. After the clock's step, before
        // the HUD reads it.
        registry.AddSystem(std::string(kSystem), [](Scene& scene, Timestep)
                           { Follow(scene); })
            .Before("Scripts")
            .Reads(Clock::kClockChannel)
            .Reads("Kestrel.ConstructionState")
            .Writes("Kestrel.GoalsState");
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Goals_Get", reinterpret_cast<const void*>(&ScriptGet));
#endif
    }
} // namespace Kestrel::Goals
