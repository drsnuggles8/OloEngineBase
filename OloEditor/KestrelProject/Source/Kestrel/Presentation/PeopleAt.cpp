#include "OloEnginePCH.h"

#include "Kestrel/Presentation/PeopleAt.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelEnergy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/GuestCrowd.h"

#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Scene.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <mono/metadata/appdomain.h>
#include <mono/metadata/object.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace Kestrel::PeopleAt
{
    using namespace OloEngine;

    namespace
    {
        // Half as tall as somebody on skis, and how far beside them the pointer still means them:
        // more from afar, as for a lift's parts (LiftLine::HitBy).
        constexpr f32 kHalfTall = 0.9f;
        constexpr f32 kReach = 0.45f;
        constexpr f32 kPointerReach = 0.006f;

        [[nodiscard]] bool Rides(const Scene& scene, const Guests::Guest& guest)
        {
            // As GuestCrowd draws them: a ride that ended before they queued here again is over, and one the
            // simulation has not boarded yet counts until its end, letting go included.
            if (const auto* drawn = GuestCrowd::LiftFrame(scene))
            {
                const auto rider = drawn->Riders.find(guest.Id);
                if (rider != drawn->Riders.end())
                    return rider->second.Lift == guest.Where && rider->second.Delivery > static_cast<f64>(guest.Since);
            }
            const auto* lifts = Lifts::Find(scene);
            const auto* lift = lifts ? Lifts::FindLift(*lifts, guest.Where) : nullptr;
            if (!lift)
                return false;
            for (i32 i = static_cast<i32>(lift->LineHead); i < lift->Line.Num(); ++i)
            {
                if (lift->Line[i].Id == guest.Id && lift->Line[i].Since > guest.Since)
                    return true;
            }
            return false;
        }

        // Why somebody is on the way home.
        [[nodiscard]] std::string_view GoesHome(Guests::Departure why)
        {
            switch (why)
            {
                case Guests::Departure::Tired:
                    return "On the way home: tired";
                case Guests::Departure::Unhappy:
                    return "On the way home: unhappy";
                case Guests::Departure::Closing:
                    return "On the way home: the lifts are closing";
                case Guests::Departure::NoTerrain:
                    return "On the way home: no open piste to ski";
                case Guests::Departure::Queue:
                    return "On the way home: the queue was too long";
                case Guests::Departure::PistesEarly:
                    return "On the way home: the pistes closed too early";
                default:
                    return "On the way home";
            }
        }

        [[nodiscard]] std::string_view Hurt(const Scene& scene, const Guests::Guest& guest)
        {
            if (const auto* patrol = Patrol::Find(scene))
            {
                for (const auto& task : patrol->Tasks)
                {
                    if (task.Kind == Patrol::TaskKind::AvalancheControl || task.Subject != guest.Id)
                        continue;
                    if (task.State == Patrol::TaskState::Working)
                        return "Hurt, help is here";
                    if (task.State == Patrol::TaskState::OnTheWay)
                        return "Hurt, help is on the way";
                }
            }
            return "Hurt, waits for help";
        }

        // On the way into the valley or out of it (#2209).
        [[nodiscard]] std::string_view OnTheWay(const Guests::Guest& guest)
        {
            using Guests::Errand;
            switch (guest.About)
            {
                case Errand::Skis:
                    return guest.Act == Guests::Activity::Travelling ? "Comes by coach" : "Just arrived, takes the skis from the coach";
                case Errand::Office:
                    return "Walks to the ticket office";
                case Errand::Paying:
                    return "Buys a ticket";
                case Errand::Station:
                    return "Walks to the lift";
                case Errand::Opening:
                    return "Waits for the lift to open";
                case Errand::Home:
                    return guest.Leaving != Guests::Departure::None ? GoesHome(guest.Leaving) : "On the way home";
                case Errand::Coach:
                    return guest.Act == Guests::Activity::Travelling ? "Goes home by coach" : "Waits for the coach";
                case Errand::None:
                case Errand::Count:
                    break;
            }
            return "On the way";
        }

        // From so much used up on, its legs are tired, and it shows (Guests::Energy).
        constexpr u32 kTired = 3 * Guests::Energy::kFull / 10;

        // Why it stops at the top of a lift: tired from the ride, if that alone wears a fresh guest out, or from the day, or not at all.
        [[nodiscard]] std::string_view Stops(const Scene& scene, const Guests::Guest& guest)
        {
            constexpr u32 kWears = 15 * Guests::Energy::kFull / 100;
            constexpr u32 kLong = 4 * 60; // seconds
            constexpr u32 kSteep = 300;   // per mille
            const auto* lifts = Lifts::Find(scene);
            const auto* lift = lifts ? Lifts::FindLift(*lifts, guest.Recent[0]) : nullptr;
            const auto* effort = lift ? Guests::Energy::EffortOf(lift->Type.ToView()) : nullptr;
            const auto content = Content::ForScene(scene);
            const auto* type = effort && content ? content->Find(lift->Type.ToView()) : nullptr;
            const auto machine = type ? Lifts::MachineOf(*type) : std::nullopt;
            if (machine && effort->RestHalfSeconds == 0)
            {
                const u32 ride = Lifts::RideSeconds(*machine, lift->LengthMetres);
                if (Guests::Energy::Ride(*effort, 0, 0, guest.Skill, lift->LengthMetres, lift->RiseMetres, ride) >= kWears)
                {
                    const bool rope = lift->Type.ToView() == "kestrel.lift.rope_tow";
                    if (ride >= kLong)
                        return rope ? "Rests, tired from the long rope tow" : "Rests, tired from the long T-bar";
                    if (static_cast<u64>(lift->RiseMetres) * 1'000 >= static_cast<u64>(kSteep) * lift->LengthMetres)
                        return rope ? "Rests, tired from the steep rope tow" : "Rests, tired from the steep T-bar";
                    return rope ? "Rests, tired from the rope tow" : "Rests, tired from the T-bar";
                }
            }
            return guest.Day.Spent >= kTired ? "Rests tired legs" : "Looks at the view";
        }

        // Sat in a chair, somebody tired gets their strength back.
        [[nodiscard]] bool RestsOnTheWayUp(const Scene& scene, const Guests::Guest& guest)
        {
            const auto* lifts = Lifts::Find(scene);
            const auto* lift = lifts ? Lifts::FindLift(*lifts, guest.Where) : nullptr;
            const auto* effort = lift ? Guests::Energy::EffortOf(lift->Type.ToView()) : nullptr;
            return effort && effort->RestHalfSeconds != 0 && guest.Day.Spent >= kTired;
        }

        [[nodiscard]] std::string_view Doing(const Scene& scene, const Guests::Guest& guest)
        {
            if (guest.Act == Guests::Activity::Brought)
                return guest.Leaving == Guests::Departure::Recovered ? "Is brought down to the coach" : "Hurt, is brought to the coach";
            if (guest.Day.Injured == Guests::kDown)
                return Hurt(scene, guest);
            switch (guest.Act)
            {
                case Guests::Activity::WithLift:
                    if (!Rides(scene, guest))
                        return "Waits for the lift";
                    return RestsOnTheWayUp(scene, guest) ? "Rides the lift and rests" : "Rides the lift";
                case Guests::Activity::Learning:
                    return "In a ski lesson";
                case Guests::Activity::Resting:
                    return guest.Day.Standing == Guests::Halt::Queue ? "Takes a break until the queue is shorter" : "Takes a break";
                case Guests::Activity::Departed:
                    return "Goes home";
                case Guests::Activity::Travelling:
                case Guests::Activity::Walking:
                case Guests::Activity::Waiting:
                case Guests::Activity::Brought:
                    return OnTheWay(guest);
                case Guests::Activity::Skiing:
                case Guests::Activity::Deciding:
                    break;
            }
            // Also on the way home.
            if (guest.Act == Guests::Activity::Skiing && guest.Day.Standing == Guests::Halt::Breather)
                return "Takes a breather beside the run";
            if (guest.Leaving != Guests::Departure::None)
                return GoesHome(guest.Leaving);
            if (guest.Act == Guests::Activity::Skiing)
                return "Skis down";
            // Why it stands there (#2293).
            switch (guest.Day.Standing)
            {
                case Guests::Halt::Looking:
                    return Stops(scene, guest);
                case Guests::Halt::Queue:
                    return "Waits for the queue to get shorter";
                case Guests::Halt::Opening:
                    return "Waits for a piste to open";
                default:
                    return "Decides where to go next";
            }
        }

        [[nodiscard]] std::string_view SkillOf(u32 skill)
        {
            constexpr std::array<std::string_view, 3> names{ "Guest, beginner", "Guest, intermediate", "Guest, expert" };
            return names[std::clamp(Guests::TierOf(skill), 1u, 3u) - 1u];
        }

        [[nodiscard]] std::string_view Doing(const Patrol::Patroller& patroller)
        {
            switch (patroller.Does)
            {
                case Patrol::Duty::Idle:
                    return "Stands by here until somebody is hurt";
                case Patrol::Duty::Sweeping:
                    return "Checks the piste before it opens";
                default:
                    return "On a call";
            }
        }
    } // namespace

    std::optional<Hit> Along(const Scene& scene, const glm::vec3& origin, const glm::vec3& direction, f32 farthest)
    {
        std::optional<Hit> nearest;
        f32 before = std::min(farthest, kFarthestMetres);
        for (const auto& body : GuestCrowd::Members(scene))
        {
            for (const auto& member : body)
            {
                const glm::vec3 middle = scene.RebasedToAbsolute(glm::vec3(member.Transform[3])) + glm::vec3(0.0f, kHalfTall, 0.0f);
                const f32 along = glm::dot(middle - origin, direction);
                if (!(along > 0.0f) || along >= before)
                    continue;
                glm::vec3 off = origin + direction * along - middle;
                off.y = std::max(std::abs(off.y) - kHalfTall, 0.0f);
                if (glm::length(off) > std::max(kReach, along * kPointerReach))
                    continue;
                nearest = Hit{ member.StableID, along };
                before = along;
            }
        }
        return nearest;
    }

    std::string Describe(const Scene& scene, u64 member)
    {
        const auto words = [](std::string_view who, std::string_view what)
        { return std::string(who) + '\n' + std::string(what); };
        if (member < GuestCrowd::kAttendantIds)
        {
            const auto* guest = GuestCrowd::GuestShown(scene, Lifts::kGuestRiderBit | member);
            return guest ? words(SkillOf(guest->Skill), Doing(scene, *guest)) : std::string();
        }
        const auto* patrol = Patrol::Find(scene);
        if ((member & GuestCrowd::kHelperMember) == GuestCrowd::kHelperMember)
            return words("Rescuer", "Leads the sled to the coach");
        if ((member & GuestCrowd::kRescuerMember) == GuestCrowd::kRescuerMember)
        {
            const auto* task = patrol ? Patrol::FindTask(*patrol, member & ~GuestCrowd::kRescuerMember) : nullptr;
            if (!task)
                return {};
            return words(task->Patroller != 0 ? "Ski patroller" : "Mountain rescue",
                         task->State == Patrol::TaskState::Working ? "Helps somebody who is hurt" : "On the way to somebody who is hurt");
        }
        if ((member & GuestCrowd::kPatrolMember) == GuestCrowd::kPatrolMember)
        {
            const u64 index = member & ~GuestCrowd::kPatrolMember;
            if (!patrol || index >= static_cast<u64>(patrol->Crew.Num()))
                return {};
            return words("Ski patroller", Doing(patrol->Crew[static_cast<i32>(index)]));
        }
        if ((member & GuestCrowd::kInstructorIds) == GuestCrowd::kInstructorIds)
            return words("Ski instructor", "Teaches a class");
        const auto* lifts = Lifts::Find(scene);
        const u64 post = member & ~GuestCrowd::kAttendantIds;
        const bool attends = lifts && std::ranges::any_of(lifts->Operated, [&](const Lifts::Lift& lift)
                                                          { return (lift.Id & GuestCrowd::kStaffSerial) == post; });
        return attends ? words("Lift attendant", "Helps people onto the lift") : words("Staff", "At work here");
    }

    namespace
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        // Who the ray meets before `farthest`, in two lines, or null. Absolute metres, `direction` of length 1.
        MonoString* ScriptDescribe(const glm::vec3* origin, const glm::vec3* direction, f32 farthest)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            const auto hit = scene && origin && direction ? Along(*scene, *origin, *direction, farthest) : std::nullopt;
            const std::string text = hit ? Describe(*scene, hit->Member) : std::string();
            return text.empty() ? nullptr : ScriptEngine::CreateString(text.c_str());
        }
#endif
    } // namespace

    void Register([[maybe_unused]] GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::People_GetTextAlong", reinterpret_cast<const void*>(&ScriptDescribe));
#endif
    }
} // namespace Kestrel::PeopleAt
