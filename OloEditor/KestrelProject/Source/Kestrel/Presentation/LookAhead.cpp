#include "OloEnginePCH.h"

#include "Kestrel/Presentation/LookAhead.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Debug/DiagnosticsEventLog.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>

namespace Kestrel::LookAhead
{
    using namespace OloEngine;

    namespace
    {
        using Guests::Activity;
        using Guests::Guest;

        // The module's components on entities of their own, with the world's content.
        // Every component, so a rule added to the simulation is in here by itself.
        Ref<Scene> CopyOf(Scene& world)
        {
            const DiagnosticsEventLog::SuppressScope quiet;
            Ref<Scene> copy = Scene::Create();
            copy->SetRenderingEnabled(false);
            copy->GetGameState().Content = world.GetGameState().Content;
            const auto components = GameModuleHost::GetActiveComponents();
            for (const auto handle : world.GetAllEntitiesWith<IDComponent>())
            {
                Entity source{ handle, &world };
                Entity target;
                for (const GameComponentInfo& component : components)
                {
                    if (!component.Has(source))
                        continue;
                    if (!target)
                    {
                        target = copy->CreateEntityWithUUID(source.GetUUID(), "Ahead");
                        // Absolute: the copy has never moved its origin.
                        if (source.HasComponent<TransformComponent>())
                            target.GetComponent<TransformComponent>().Translation = world.RebasedToAbsolute(source.GetComponent<TransformComponent>().Translation);
                    }
                    component.CopyIfExists(target, source);
                }
            }
            return copy;
        }

        // On a run that is over as soon as it began.
        bool IsBrief(const Guest& guest)
        {
            return guest.Act == Activity::Skiing && guest.Day.Injured == 0 && guest.WakeAt >= guest.Since && guest.WakeAt - guest.Since <= kBriefSeconds;
        }

        Came CameFrom(const Guest* before, const Guest& after)
        {
            if (!before)
                return Came::Other;
            // It stood about first (#2293), so it sets off from its own place.
            if (before->Act == Activity::Deciding && (before->Day.Standing == Guests::Halt::Looking || before->Day.Standing == Guests::Halt::Queue || before->Day.Standing == Guests::Halt::Opening))
                return Came::Stood;
            switch (before->Act)
            {
                case Activity::Skiing:
                    return Came::Run;
                case Activity::WithLift:
                case Activity::Deciding: // handed back at a tick's own second
                    return after.Rides > before->Rides || before->Act == Activity::Deciding ? Came::Lift : Came::Other;
                case Activity::Walking:
                case Activity::Waiting:
                case Activity::Resting: // back from the hut before the break is over
                    return Came::Walked;
                case Activity::Learning:
                case Activity::Travelling:
                case Activity::Brought:
                case Activity::Departed:
                    break;
            }
            return Came::Other;
        }
    } // namespace

    void State::Clear()
    {
        From = Until = 0;
        Acts.Reset();
        Coaches.Reset();
        Joining.clear();
        Arrivals.clear();
        Seen = {};
    }

    void Refresh(Scene& scene, State& state)
    {
        const auto* clock = Clock::Find(scene);
        const auto* guests = Guests::Find(scene);
        if (!clock || !guests)
        {
            state.Clear();
            return;
        }
        const auto* lifts = Lifts::Find(scene);
        const auto& commands = scene.GetGameState().Commands;
        const State::Key key{ clock->State.Now, clock->State.DeliveredAtNow, commands.GetAppliedCount(), commands.GetWorldEpoch(), guests->Revision,
                              lifts ? lifts->Revision : 0, Arrival::Of(std::as_const(scene)) != nullptr };
        if (key == state.Seen)
            return;
        OLO_PERF_SCOPE_AUTO("Kestrel.LookAhead");
        const u64 now = clock->State.Now;

        // What was ahead and has happened is how those guests came to where they are.
        if (now < state.From)
            state.Arrivals.clear();
        for (const Act& act : state.Acts)
        {
            if (act.At < now)
                state.Arrivals.insert_or_assign(act.After.Id, State::Arrival{ act.At, act.From, act.By });
        }
        constexpr u64 kForgotten = 15 * 60; // no run starts, and no queue is joined, for longer
        std::erase_if(state.Arrivals, [&](const auto& arrival)
                      { return arrival.second.Since + kForgotten < now; });

        state.Seen = key;
        state.From = state.Until = now;
        state.Acts.Reset();
        state.Coaches.Reset();
        state.Joining.clear();
        const CalendarConfig config = Clock::ConfigOf(*clock);
        if (!IsCalendarConfigUsable(config) || now % config.TickSeconds != 0)
            return;
        // Not into the next day: what midnight does (the books, the weather, guests
        // brought home) is said in the log, and nobody skis then.
        const u64 midnight = now - now % kSecondsPerDay + kSecondsPerDay;
        const u64 ticks = std::min(kTicks, (midnight - now) / config.TickSeconds - 1);
        if (ticks == 0)
            return;

        Ref<Scene> ahead = CopyOf(scene);
        auto* its = Clock::Find(*ahead);
        if (!its)
            return;
        auto& theirs = Guests::Ensure(*ahead);
        theirs.RecordActs = true;
        Clock::SceneListeners listeners(*ahead, config, Clock::ListenerRegistry());
        listeners.Prepare(its->State);
        AdvanceRequest request;
        request.MaxTicks = ticks;
        request.ElementaryTicks = true;
        (void)Clock::Advance(its->State, config, request, &listeners);
        state.Until = its->State.Now;
        state.Coaches = theirs.Coaches;
        ++state.Runs;

        // In the order they happened: who joins a queue first stands in front.
        for (const auto& record : theirs.Acts)
        {
            state.Acts.Add({ record.At, Came::Unknown, record.After });
            if (record.After.Act != Activity::WithLift)
                continue;
            state.Joining[record.After.Where].Add({ record.After.Id, record.At, Guests::LiftSkillOf(record.After.Skill) });
        }
        std::stable_sort(state.Acts.begin(), state.Acts.end(), [](const Act& a, const Act& b)
                         { return a.After.Id < b.After.Id; });
        for (i32 i = 0; i < state.Acts.Num(); ++i)
        {
            Act& act = state.Acts[i];
            const bool first = i == 0 || state.Acts[i - 1].After.Id != act.After.Id;
            const Guest* before = first ? Guests::FindGuest(*guests, act.After.Id) : &state.Acts[i - 1].After;
            act.From = CameFrom(before, act.After);
            Trail came;
            if (!first)
                came = state.Acts[i - 1].By;
            else if (const auto arrival = state.Arrivals.find(act.After.Id); before && arrival != state.Arrivals.end() && arrival->second.Since == before->Since)
                came = arrival->second.By;
            act.By.Run = before && before->Act == Activity::Skiing ? before->Where : 0;
            const bool brief = before && IsBrief(*before);
            act.By.OffLift = act.From == Came::Lift ? act.At : brief ? came.OffLift
                                                                     : 0;
            act.By.Rest = brief ? came.Rest : 0;
        }
        // Back from every queue somebody joins, and every door they go in at, over the brief runs
        // before it to the real one.
        for (i32 i = 0; i < state.Acts.Num(); ++i)
        {
            const Activity then = state.Acts[i].After.Act;
            if ((then != Activity::WithLift && then != Activity::Resting && then != Activity::Departed) || state.Acts[i].By.Rest != 0)
                continue;
            const u64 id = state.Acts[i].After.Id;
            i32 first = i; // the first of the brief runs
            while (first > 0 && state.Acts[first - 1].After.Id == id && IsBrief(state.Acts[first - 1].After))
                --first;
            const Guest* last = first > 0 && state.Acts[first - 1].After.Id == id ? &state.Acts[first - 1].After : Guests::FindGuest(*guests, id);
            if (first == i || !last || last->Act != Activity::Skiing || IsBrief(*last))
                continue;
            for (i32 k = first; k <= i; ++k)
                state.Acts[k].By.Rest = last->Where;
        }
    }
} // namespace Kestrel::LookAhead
