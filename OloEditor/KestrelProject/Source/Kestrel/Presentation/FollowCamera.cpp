#include "OloEnginePCH.h"

#include "Kestrel/Presentation/FollowCamera.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/PeopleAt.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Gameplay/Strategy/StrategyCameraDriver.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Physics3D/JoltScene.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <mono/metadata/appdomain.h>
#include <mono/metadata/object.h>
#endif

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace Kestrel::FollowCamera
{
    using namespace OloEngine;

    namespace
    {
        using Follow::Pose;
        using Follow::View;

        // Under the grip, metres: a chair's seat (LiftVisuals), and about where the skis of whoever holds on are.
        constexpr f32 kSeatDrop = 2.4f;
        constexpr f32 kBarToSkis = 4.0f;
        constexpr f32 kHandleToSkis = 1.0f;
        constexpr f32 kBesideTheRope = 0.4f; // radians
        // A coach, metres from its middle on the road (ValleyVisuals).
        constexpr glm::vec3 kCoachHalf{ 1.25f, 1.6f, 4.3f };
        constexpr f32 kLiftPostHalf = 0.6f;

        // The view goes over to them, and back to the player's camera.
        constexpr f32 kGoSeconds = 0.6f, kGoSecondsMost = 1.5f;
        constexpr f32 kGoMetresPerSecond = 300.0f;
        constexpr f32 kBackSeconds = 0.45f;
        // What the strategy camera looks at afterwards.
        constexpr f32 kBackNearest = 20.0f, kBackAnywhere = 60.0f;
        constexpr f32 kBackOverGround = 2.5f;
        constexpr f32 kGamePitchLeast = 0.262f;
        constexpr f32 kBackPitchLeast = 0.42f, kBackPitchMost = 1.48f;
        // Staff whom nobody draws for so long have gone: an instructor after the last lesson.
        constexpr f32 kStaffGoneSeconds = 10.0f;

        constexpr f32 kTreesAround = 12.0f;
        constexpr f32 kTreesMoved = 4.0f;
        constexpr f32 kHeadsAround = 4.0f;

        struct Session
        {
            explicit Session(Scene& scene) : On(&scene), Lives(&scene) {}

            const Scene* On;
            WeakRef<Scene> Lives;
            Target Whom;
            Follow::Rig Camera;
            Pose From;            // what was shown before
            f32 Going = 0.0f;     // seconds
            f32 GoesFor = 0.0f;   // of how many
            bool Leaving = false; // on the way back to the player's camera
            f32 Unseen = 0.0f;    // seconds the staff followed has not been drawn
            Pose ShownLast;
            // The trees near the camera, read again when it has moved.
            glm::vec2 TreesAt{ std::numeric_limits<f32>::max() };
            f32 TreesReach = 0.0f;
            u64 TreesRevision = ~0ull;
            TArray<Construction::StandingTree> Standing;
            TArray<Follow::Cone> Trees;
            TArray<Follow::Box> Boxes;
            TArray<glm::vec3> Heads;
        };
        // One for each scene where the camera follows somebody, and none outlives its scene.
        std::vector<std::unique_ptr<Session>> s_Sessions;

        [[nodiscard]] Session* SessionOf(const Scene& scene)
        {
            std::erase_if(s_Sessions, [](const auto& session)
                          { return !session->Lives.IsValid(); });
            const auto found = std::ranges::find(s_Sessions, &scene, [](const auto& session)
                                                 { return session->On; });
            return found != s_Sessions.end() ? found->get() : nullptr;
        }

        enum class Presence : u8
        {
            Seen,
            Inside, // comes out again
            Gone,
        };

        struct Found
        {
            Presence Is = Presence::Gone;
            Follow::Subject As;
        };

        [[nodiscard]] const InstanceData* MemberOf(const Scene& scene, const u64 id)
        {
            for (const auto& members : GuestCrowd::Members(scene))
            {
                const auto found = std::ranges::lower_bound(members, id, {}, &InstanceData::StableID);
                if (found != members.end() && found->StableID == id)
                    return &*found;
            }
            return nullptr;
        }

        // A patroller on a call is drawn by the call (GuestCrowd::kRescuerMember): the same person.
        [[nodiscard]] u64 DrawnAs(const Scene& scene, const u64 member)
        {
            if ((member & GuestCrowd::kRescuerMember) != GuestCrowd::kPatrolMember)
                return member;
            const auto* patrol = Patrol::Find(scene);
            if (!patrol)
                return member;
            const u64 place = (member & ~GuestCrowd::kPatrolMember) + 1;
            for (const auto& task : patrol->Tasks)
            {
                if (task.Patroller == place && task.State != Patrol::TaskState::Waiting && MemberOf(scene, GuestCrowd::kRescuerMember | task.Id))
                    return GuestCrowd::kRescuerMember | task.Id;
            }
            return member;
        }

        [[nodiscard]] bool IsPatroller(const u64 member)
        {
            return (member & GuestCrowd::kRescuerMember) == GuestCrowd::kPatrolMember;
        }

        // A patroller is drawn by the place in the crew, which means somebody else once one before them has gone.
        // 0: nobody has that place.
        [[nodiscard]] u32 CrewNumber(const Scene& scene, const u64 member)
        {
            const auto* patrol = Patrol::Find(scene);
            const auto place = static_cast<i32>(member & ~GuestCrowd::kPatrolMember);
            return patrol && patrol->CrewNumbers.IsValidIndex(place) ? patrol->CrewNumbers[place] : 0u;
        }

        // And the other way round: whoever came on a call is followed when it is over.
        [[nodiscard]] Target Lasting(const Scene& scene, Target target)
        {
            if (target.What != Kind::Person)
                return target;
            if (IsPatroller(target.Id) && target.Place == 0)
                target.Place = CrewNumber(scene, target.Id);
            if ((target.Id & GuestCrowd::kHelperMember) != GuestCrowd::kRescuerMember)
                return target;
            const auto* patrol = Patrol::Find(scene);
            const auto* task = patrol ? Patrol::FindTask(*patrol, target.Id & ~GuestCrowd::kRescuerMember) : nullptr;
            if (task && task->Patroller != 0)
            {
                const u64 member = GuestCrowd::kPatrolMember | (task->Patroller - 1ull);
                target = { Kind::Person, CrewNumber(scene, member), member };
            }
            return target;
        }

        [[nodiscard]] glm::vec3 Level(const glm::vec3& direction)
        {
            const glm::vec3 flat(direction.x, 0.0f, direction.z);
            const f32 length = glm::length(flat);
            return length > 1.0e-4f ? flat / length : glm::vec3(0.0f, 0.0f, 1.0f);
        }

        // Somebody at work whom nobody draws now: whether they are still there at all.
        [[nodiscard]] Presence StaffUnseen(const Scene& scene, const u64 member)
        {
            if ((member & GuestCrowd::kHelperMember) == GuestCrowd::kHelperMember)
                return Presence::Gone; // with the sled
            if ((member & GuestCrowd::kRescuerMember) == GuestCrowd::kAttendantIds)
            {
                const auto* lifts = Lifts::Find(scene);
                const bool attends = lifts && std::ranges::any_of(lifts->Operated, [&](const Lifts::Lift& lift)
                                                                  { return (lift.Id & GuestCrowd::kStaffSerial) == (member & GuestCrowd::kStaffSerial); });
                return attends ? Presence::Inside : Presence::Gone;
            }
            return PeopleAt::Describe(scene, member).empty() ? Presence::Gone : Presence::Inside;
        }

        [[nodiscard]] Found FindPerson(const Scene& scene, const Target& target)
        {
            const u64 followed = target.Id;
            if (IsPatroller(followed) && target.Place != 0 && target.Place != CrewNumber(scene, followed))
                return {};
            const u64 id = DrawnAs(scene, followed);
            const bool isGuest = id < GuestCrowd::kAttendantIds;
            const InstanceData* member = MemberOf(scene, id);
            if (!member)
            {
                if (!isGuest)
                    return { StaffUnseen(scene, followed), {} };
                const auto* guest = GuestCrowd::GuestShown(scene, Lifts::kGuestRiderBit | id);
                const bool gone = !guest || guest->Act == Guests::Activity::Departed ||
                                  (guest->Act == Guests::Activity::Travelling && guest->About != Guests::Errand::Skis);
                return { gone ? Presence::Gone : Presence::Inside, {} };
            }
            Found found{ Presence::Seen, {} };
            auto& as = found.As;
            as.At = scene.RebasedToAbsolute(glm::vec3(member->Transform[3]));
            as.Looks = Level(glm::vec3(member->Transform[2]));
            const auto* lifts = isGuest ? GuestCrowd::LiftFrame(scene) : nullptr;
            if (!lifts)
                return found;
            const auto rider = lifts->Riders.find(Lifts::kGuestRiderBit | id);
            if (rider == lifts->Riders.end() || rider->second.Grip < 0)
                return found;
            if (!rider->second.Seated)
            {
                as.Above = 0.12f; // under the rope, and not behind it: the side away from the towers
                as.Aside = kBesideTheRope;
                return found;
            }
            as.Middle = 1.0f;
            as.Eyes = { 0.35f, 1.2f };
            as.Above = 0.04f;
            // The chair swings in the wind and over the towers; the camera does not.
            const auto record = lifts->Records.find(rider->second.Lift);
            const auto line = record != lifts->Records.end() ? lifts->Lines.find(record->second) : lifts->Lines.end();
            if (line != lifts->Lines.end() && line->second.Grips.IsValidIndex(rider->second.Grip))
            {
                const glm::mat4& grip = line->second.Grips[rider->second.Grip];
                const glm::vec3 own(glm::inverse(grip) * glm::vec4(as.At, 1.0f));
                const glm::vec3 ahead = Level(glm::vec3(grip[2]));
                as.At = glm::vec3(grip[3]) + glm::vec3(ahead.z, 0.0f, -ahead.x) * own.x + ahead * own.z - glm::vec3(0.0f, kSeatDrop, 0.0f);
                as.Looks = ahead;
            }
            return found;
        }

        [[nodiscard]] const LiftVisuals::Line* LineOf(const Scene& scene, const Target& target)
        {
            const auto* lifts = GuestCrowd::LiftFrame(scene);
            if (!lifts)
                return nullptr;
            const auto line = lifts->Lines.find(target.Id);
            return line != lifts->Lines.end() && target.Place < static_cast<u32>(line->second.Grips.Num()) ? &line->second : nullptr;
        }

        [[nodiscard]] f32 CarrierDrop(const LiftVisuals::Line& line)
        {
            return line.Machine.Aerial ? kSeatDrop : line.Tow ? kHandleToSkis
                                                              : kBarToSkis;
        }

        [[nodiscard]] Found FindCarrier(const Scene& scene, const Target& target)
        {
            const auto* line = LineOf(scene, target);
            if (!line)
                return {};
            const glm::mat4& grip = line->Grips[static_cast<i32>(target.Place)];
            Found found{ Presence::Seen, {} };
            found.As.At = glm::vec3(grip[3]) - glm::vec3(0.0f, CarrierDrop(*line), 0.0f);
            found.As.Looks = Level(glm::vec3(grip[2]));
            found.As.Middle = 1.0f;
            found.As.Above = line->Machine.Aerial ? 0.04f : 0.12f;
            found.As.Aside = line->Machine.Aerial ? 0.0f : kBesideTheRope;
            found.As.Eyes = { 0.45f, line->Machine.Aerial ? 1.25f : 1.6f };
            found.As.Usual = 7.0f;
            return found;
        }

        [[nodiscard]] const ValleyVisuals::Coach* CoachOf(const Scene& scene, const Target& target)
        {
            const auto coaches = GuestCrowd::Coaches(scene);
            const auto found = std::ranges::find_if(coaches, [&](const auto& coach)
                                                    { return coach.Run == target.Id && coach.Index == target.Place; });
            return found != coaches.end() && !found->Hidden ? &*found : nullptr;
        }

        [[nodiscard]] Found FindCoach(const Scene& scene, const Target& target)
        {
            const auto* coach = CoachOf(scene, target);
            if (!coach)
                return {};
            Found found{ Presence::Seen, {} };
            found.As = { coach->At.Position, { std::sin(coach->At.Yaw), 0.0f, std::cos(coach->At.Yaw) }, 1.8f, { kCoachHalf.z + 0.3f, 1.9f }, 15.0f, 8.0f };
            return found;
        }

        [[nodiscard]] Found Find(const Scene& scene, const Target& target)
        {
            switch (target.What)
            {
                case Kind::Person:
                    return FindPerson(scene, target);
                case Kind::Carrier:
                    return FindCarrier(scene, target);
                case Kind::Coach:
                    return FindCoach(scene, target);
                case Kind::Nobody:
                    break;
            }
            return {};
        }

        // ── What the camera stays out of ────────────────────────────────────

        void CollectBoxes(const Scene& scene, const KestrelConstructionComponent& site, TArray<Follow::Box>& boxes)
        {
            boxes.Reset();
            for (const auto& record : site.Records)
            {
                if (!record.Present)
                    continue;
                if (record.Kind == Construction::Kind::Building)
                    boxes.Add({ record.Center, record.Size * 0.5f, record.TargetHeight });
                else if (record.Kind == Construction::Kind::Lift && record.Shape.Points.Num() >= 2)
                {
                    // The stations' posts and the towers. People and chairs pass beside them, and so does the camera.
                    const glm::vec2 from = record.Shape.Points[0], way = record.Shape.Points.Last() - from;
                    const f32 length = glm::length(way);
                    if (!(length > 0.0f))
                        continue;
                    for (const auto& support : record.Supports)
                    {
                        const glm::vec2 at = from + way * (support.Distance / length);
                        const f32 half = 0.5f * support.Height;
                        boxes.Add({ { at.x, support.Ground + half, at.y }, { kLiftPostHalf, half, kLiftPostHalf }, std::atan2(way.x, way.y) });
                    }
                }
            }
            if (const auto* valley = GuestCrowd::ValleyFrame(scene))
            {
                for (const auto& walls : ValleyVisuals::WallsOfHouses(*valley))
                    boxes.Add({ walls.Middle, walls.Half, walls.Heading });
            }
            for (const auto& coach : GuestCrowd::Coaches(scene))
            {
                if (!coach.Hidden)
                    boxes.Add({ coach.At.Position + glm::vec3(0.0f, kCoachHalf.y, 0.0f), kCoachHalf, coach.At.Yaw });
            }
        }

        void CollectTrees(const Scene& scene, const KestrelConstructionComponent& site, Session& session, const glm::vec3& around, const f32 reach)
        {
            const glm::vec2 at(around.x, around.z);
            if (glm::distance(at, session.TreesAt) < kTreesMoved && reach <= session.TreesReach && site.Revision == session.TreesRevision)
                return;
            session.Trees.Reset();
            session.Standing.Reset();
            const f32 read = reach + kTreesMoved;
            if (!Construction::ReadStandingTrees(scene, site, at, read, session.Standing))
                return;
            for (const auto& tree : session.Standing)
                session.Trees.Add({ tree.Foot, tree.Height, tree.Crown });
            session.TreesAt = at;
            session.TreesReach = read;
            session.TreesRevision = site.Revision;
        }

        void CollectHeads(const Scene& scene, const Target& target, const glm::vec3& camera, TArray<glm::vec3>& heads)
        {
            heads.Reset();
            const u64 own = target.What == Kind::Person ? DrawnAs(scene, target.Id) : 0;
            const glm::vec3 from = scene.AbsoluteToRebased(camera);
            for (const auto& members : GuestCrowd::Members(scene))
            {
                for (const auto& member : members)
                {
                    const glm::vec3 off = glm::vec3(member.Transform[3]) - from;
                    if (std::abs(off.x) < kHeadsAround && std::abs(off.z) < kHeadsAround && std::abs(off.y) < kHeadsAround && member.StableID != own)
                        heads.Add(scene.RebasedToAbsolute(glm::vec3(member.Transform[3])));
                }
            }
        }

        // Calls `use` once with all of it, the trees as far as `reach` from `middle`.
        void WithAround(const Scene& scene, Session& session, const glm::vec3& middle, const f32 reach, const std::function<void(const Follow::Around&)>& use)
        {
            bool used = false;
            if (const auto* site = Construction::Find(scene))
            {
                CollectBoxes(scene, *site, session.Boxes);
                CollectTrees(scene, *site, session, middle, reach);
                CollectHeads(scene, session.Whom, session.Camera.Get().Position, session.Heads);
                const auto* valley = GuestCrowd::ValleyFrame(scene);
                (void)Construction::WithDrawnHeights(scene, *site, [&](const Construction::GroundHeightQuery& ground)
                                                     {
                    Follow::Around around;
                    around.Ground = [&](const glm::vec2 at) -> std::optional<f32>
                    {
                        const auto raw = ground(at);
                        return raw && valley ? std::optional(*raw + std::max(ValleyVisuals::SurfaceRise(*valley, at, *raw), 0.0f)) : raw;
                    };
                    around.Boxes = { session.Boxes.GetData(), static_cast<sizet>(session.Boxes.Num()) };
                    around.Trees = { session.Trees.GetData(), static_cast<sizet>(session.Trees.Num()) };
                    around.Heads = { session.Heads.GetData(), static_cast<sizet>(session.Heads.Num()) };
                    use(around);
                    used = true; });
            }
            if (!used)
                use({});
        }

        // ── The view ────────────────────────────────────────────────────────

        [[nodiscard]] std::optional<Pose> GamePose(Scene& scene)
        {
            const Entity eye = scene.GetPrimaryCameraEntity();
            if (!eye)
                return std::nullopt;
            const glm::mat4 world = scene.ComputeWorldTransform(eye);
            const glm::vec3 forward = -glm::vec3(world[2]);
            if (!Math::IsFinite(glm::vec3(world[3])) || !Math::IsFinite(forward) || glm::length(forward) < 1.0e-4f)
                return std::nullopt;
            const glm::vec3 way = glm::normalize(forward);
            return Pose{ scene.RebasedToAbsolute(glm::vec3(world[3])), std::atan2(-way.x, -way.z), std::asin(std::clamp(-way.y, -1.0f, 1.0f)) };
        }

        // False when the scene cannot draw it.
        bool Draw(Scene& scene, const Pose& pose)
        {
            const Entity eye = scene.GetPrimaryCameraEntity();
            if (!eye || !eye.HasComponent<CameraComponent>())
                return false;
            const auto& lens = eye.GetComponent<CameraComponent>().Camera;
            // Hidden or not, the interface stays as it is (HiddenInterface).
            ScenePresentationOverride look;
            if (const auto* shown = scene.GetPresentationOverride())
                look = *shown;
            else
                look.HideUI = false;
            look.OwnView = true;
            look.Position = pose.Position;
            look.Orientation = pose.Orientation();
            look.VerticalFovRadians = lens.GetPerspectiveVerticalFOV();
            look.NearClip = lens.GetPerspectiveNearClip();
            look.FarClip = lens.GetPerspectiveFarClip();
            if (auto* session = SessionOf(scene))
                session->ShownLast = pose;
            return scene.SetPresentationOverride(std::move(look));
        }

        // The game's own view again, with the interface as it is.
        void DrawTheGames(Scene& scene)
        {
            const auto* shown = scene.GetPresentationOverride();
            if (!shown || !shown->OwnView)
                return;
            if (!shown->HideUI)
            {
                (void)scene.SetPresentationOverride(std::nullopt);
                return;
            }
            ScenePresentationOverride look = *shown;
            look.OwnView = false;
            (void)scene.SetPresentationOverride(std::move(look));
        }

        // While it follows somebody, not on the way back.
        [[nodiscard]] Session* Following(const Scene& scene)
        {
            auto* session = SessionOf(scene);
            return session && session->Whom.What != Kind::Nobody ? session : nullptr;
        }

        // Somebody else may have put the camera elsewhere (a message, a loaded game): then that view counts.
        [[nodiscard]] bool IsStillOurs(Scene& scene)
        {
            const auto* driver = StrategyCameraDriver::Find(scene);
            return driver && driver->IsLent();
        }

        void Forget(const Scene& scene)
        {
            std::erase_if(s_Sessions, [&](const auto& session)
                          { return !session->Lives.IsValid() || session->On == &scene; });
        }

        // Nothing of the ground is between the place and a camera so far behind it.
        [[nodiscard]] bool SeesOverGround(const Scene& scene, const glm::vec3& place, const Pose& pose, const f32 distance)
        {
            constexpr i32 kSamples = 8;
            for (i32 i = 1; i <= kSamples; ++i)
            {
                const glm::vec3 at = place - pose.Forward() * (distance * static_cast<f32>(i) / static_cast<f32>(kSamples));
                const auto ground = Construction::GroundHeight(scene, { at.x, at.z });
                if (ground && at.y < *ground + (i == kSamples ? kBackOverGround : 0.3f))
                    return false;
            }
            return true;
        }

        // The player's camera, from what is shown now. It does not come as near as this one, so it draws back from
        // whoever was followed and they stay in the picture.
        void HandBack(Scene& scene, Session& session)
        {
            auto* driver = StrategyCameraDriver::Find(scene);
            if (!driver)
                return;
            Pose pose = session.ShownLast;
            const auto& limits = driver->GetRig().GetSettings();
            const auto within = [&](const f32 metres)
            { return std::clamp(metres, std::max(kBackNearest, limits.MinDistance), limits.MaxDistance); };
            const auto clearOf = [&](const glm::vec3& at)
            {
                glm::vec3 clear = at;
                WithAround(scene, session, at, kTreesAround, [&](const Follow::Around& around)
                           { clear = Follow::ClearOf(at, around); });
                return clear;
            };
            const auto isFree = [&](const glm::vec3& at)
            { return !(clearOf(at).y > at.y); };
            glm::vec3 place = session.Camera.Place();
            f32 distance = within(glm::distance(pose.Position, place));
            if (session.Going < session.GoesFor && distance > 1.5f * kBackNearest)
            {
                // Still on the way to them it looks somewhere else, and stays there.
                pose.Pitch = std::clamp(pose.Pitch, kGamePitchLeast, kBackPitchMost);
                const glm::vec3 way = pose.Forward();
                auto* physics = scene.GetPhysicsScene();
                const auto hit = physics ? QueryStrategyRay(*physics, scene.AbsoluteToRebased(pose.Position), way) : std::nullopt;
                distance = within(hit && std::isfinite(*hit) ? *hit : kBackAnywhere);
                place = pose.Position + way * distance;
            }
            else
            {
                pose.Pitch = std::clamp(pose.Pitch, kBackPitchLeast, kBackPitchMost);
                while (pose.Pitch < kBackPitchMost && !(SeesOverGround(scene, place, pose, distance) && isFree(place - pose.Forward() * distance)))
                    pose.Pitch = std::min(pose.Pitch + 0.07f, kBackPitchMost);
            }
            // Whatever is still in the way there, it goes above.
            const glm::vec3 eye = place - pose.Forward() * distance;
            place.y += clearOf(eye).y - eye.y;
            (void)driver->TakeBack(scene.AbsoluteToRebased(place), pose.Yaw, pose.Pitch, distance);
        }

        [[nodiscard]] bool MovesTheCamera(const StrategyCameraIntent& intent)
        {
            return glm::length(intent.PanRate) > 0.0f || std::abs(intent.TurnRate) > 0.0f || std::abs(intent.ZoomRate) > 0.0f ||
                   intent.Gesture == StrategyCameraGesture::Grab;
        }

        [[nodiscard]] f32 GoesFor(const glm::vec3& from, const glm::vec3& to)
        {
            return std::clamp(glm::distance(from, to) / kGoMetresPerSecond, kGoSeconds, kGoSecondsMost);
        }

        void StepBack(Scene& scene, Session& session, const f32 seconds)
        {
            session.Going += seconds;
            const f32 share = glm::smoothstep(0.0f, 1.0f, session.Going / kBackSeconds);
            const auto game = GamePose(scene);
            const auto* driver = StrategyCameraDriver::Find(scene);
            if (share < 1.0f && game && driver && !driver->IsLent())
            {
                Pose shown = Between(session.From, *game, share);
                WithAround(scene, session, shown.Position, kTreesAround, [&](const Follow::Around& around)
                           { shown.Position = Follow::ClearOf(shown.Position, around); });
                if (Draw(scene, shown))
                    return;
            }
            DrawTheGames(scene);
            Forget(scene);
        }
    } // namespace

    std::optional<Target> Along(const Scene& scene, const glm::vec3& origin, const glm::vec3& direction, const f32 farthest)
    {
        f32 before = std::min(farthest, PeopleAt::kFarthestMetres);
        std::optional<Target> nearest;
        for (const auto& coach : GuestCrowd::Coaches(scene))
        {
            if (coach.Hidden)
                continue;
            // The ray in the coach's own frame, against its box.
            const glm::vec3 ahead(std::sin(coach.At.Yaw), 0.0f, std::cos(coach.At.Yaw)), left(ahead.z, 0.0f, -ahead.x);
            const glm::vec3 off = origin - coach.At.Position - glm::vec3(0.0f, kCoachHalf.y, 0.0f);
            const glm::vec3 from(glm::dot(off, left), off.y, glm::dot(off, ahead)), way(glm::dot(direction, left), direction.y, glm::dot(direction, ahead));
            f32 enters = 0.0f, leaves = before;
            for (i32 axis = 0; axis < 3; ++axis)
            {
                if (std::abs(way[axis]) < 1.0e-6f)
                {
                    if (std::abs(from[axis]) > kCoachHalf[axis])
                        leaves = -1.0f;
                    continue;
                }
                const f32 a = (-kCoachHalf[axis] - from[axis]) / way[axis], b = (kCoachHalf[axis] - from[axis]) / way[axis];
                enters = std::max(enters, std::min(a, b));
                leaves = std::min(leaves, std::max(a, b));
            }
            if (enters < leaves)
            {
                before = enters;
                nearest = Target{ Kind::Coach, coach.Index, coach.Run };
            }
        }
        // Whoever sits in a chair is meant rather than the chair.
        if (const auto person = PeopleAt::Along(scene, origin, direction, before))
            return Lasting(scene, { Kind::Person, 0, person->Member });
        if (const auto* lifts = GuestCrowd::LiftFrame(scene))
        {
            for (const auto& [record, line] : lifts->Lines)
            {
                const f32 half = line.Machine.Aerial ? 1.2f : 0.5f;
                for (i32 grip = 0; grip < line.Grips.Num(); ++grip)
                {
                    const glm::vec3 middle = glm::vec3(line.Grips[grip][3]) - glm::vec3(0.0f, line.Machine.Aerial ? 1.5f : line.Tow ? 0.3f
                                                                                                                                    : 1.5f,
                                                                                        0.0f);
                    const f32 along = glm::dot(middle - origin, direction);
                    if (!(along > 0.0f) || along >= before)
                        continue;
                    if (glm::length(origin + direction * along - middle) > std::max(half, along * 0.006f))
                        continue;
                    before = along;
                    nearest = Target{ Kind::Carrier, static_cast<u32>(grip), record };
                }
            }
        }
        return nearest;
    }

    std::string Describe(const Scene& scene, const Target& target)
    {
        switch (target.What)
        {
            case Kind::Person:
            {
                const auto is = Find(scene, target).Is;
                // Somebody at work is only there while one sees them: the last lesson is over.
                const bool left = is == Presence::Inside && target.Id >= GuestCrowd::kAttendantIds && !IsPatroller(target.Id);
                return is == Presence::Gone || left ? std::string() : PeopleAt::Describe(scene, DrawnAs(scene, target.Id));
            }
            case Kind::Carrier:
            {
                const auto* line = LineOf(scene, target);
                if (!line)
                    return {};
                const auto& riders = GuestCrowd::LiftFrame(scene)->Riders;
                const auto on = std::ranges::count_if(riders, [&](const auto& rider)
                                                      { return rider.second.Lift == line->Lift && rider.second.Grip == static_cast<i32>(target.Place); });
                const std::string_view name = line->Machine.Aerial ? "Chair" : line->Tow ? "Handle of the rope tow"
                                                                                         : "T-bar";
                return std::format("{}\n{}", name, on == 0 ? std::string("Empty") : on == 1 ? std::string("Carries 1 guest")
                                                                                            : std::format("Carries {} guests", on));
            }
            case Kind::Coach:
            {
                const auto* coach = CoachOf(scene, target);
                const auto* valley = GuestCrowd::ValleyFrame(scene);
                if (!coach || !valley)
                    return {};
                if (coach->Door > 0.0f)
                    return "Coach\nAt the stop";
                return coach->Along < valley->StandsAt ? "Coach\nOn the way to the stop" : "Coach\nLeaves the valley";
            }
            case Kind::Nobody:
                break;
        }
        return {};
    }

    bool Start(Scene& scene, const Target& whom, const View view)
    {
        auto* driver = StrategyCameraDriver::Find(scene);
        const auto* shown = scene.GetPresentationOverride();
        const auto* before = SessionOf(scene);
        // Picture mode has the camera.
        if (!driver || (shown && shown->OwnView && !before))
            return false;
        const Target target = Lasting(scene, whom);
        const Found found = Find(scene, target);
        const auto from = before && shown && shown->OwnView ? std::optional(before->ShownLast) : GamePose(scene);
        if (found.Is != Presence::Seen || !from)
            return false;
        Forget(scene);
        auto& session = *s_Sessions.emplace_back(std::make_unique<Session>(scene));
        session.Whom = target;
        session.From = session.ShownLast = *from;
        session.GoesFor = GoesFor(from->Position, found.As.At);
        session.Camera.Begin(found.As);
        session.Camera.Show(view);
        driver->Lend();
        return true;
    }

    void Stop(Scene& scene)
    {
        auto* session = Following(scene);
        if (!session)
            return;
        if (IsStillOurs(scene))
            HandBack(scene, *session);
        session->Whom = {};
        session->Leaving = true;
        session->From = session->ShownLast;
        session->Going = 0.0f;
    }

    void Cut(Scene& scene)
    {
        auto* session = SessionOf(scene);
        if (!session)
            return;
        // Also on the way back: what is shown then is not yet the game's own view.
        const bool follows = Following(scene) && IsStillOurs(scene);
        if (follows || session->Leaving)
        {
            const Pose pose = session->ShownLast;
            if (follows)
                HandBack(scene, *session);
            if (Entity eye = scene.GetPrimaryCameraEntity(); eye && !eye.GetParent())
            {
                auto& transform = eye.GetComponent<TransformComponent>();
                transform.Translation = scene.AbsoluteToRebased(pose.Position);
                transform.SetRotation(pose.Orientation());
            }
        }
        DrawTheGames(scene);
        Forget(scene);
    }

    void CutAllBut(const Scene* scene)
    {
        std::vector<Ref<Scene>> others;
        for (const auto& session : s_Sessions)
        {
            if (session->Lives.IsValid() && session->On != scene)
                others.push_back(session->Lives.Lock());
        }
        for (auto& other : others)
            Cut(*other);
    }

    void Show(Scene& scene, const View view)
    {
        if (auto* session = Following(scene))
            session->Camera.Show(view);
    }

    Target Followed(const Scene& scene)
    {
        const auto* session = Following(scene);
        return session ? session->Whom : Target{};
    }

    View Shown(const Scene& scene)
    {
        const auto* session = Following(scene);
        return session ? session->Camera.Shown() : View::Behind;
    }

    void PresentFrame(Scene& scene, const f32 frameSeconds)
    {
        auto* own = SessionOf(scene);
        if (!own || !std::isfinite(frameSeconds) || frameSeconds <= 0.0f)
            return;
        auto& session = *own;
        const f32 seconds = std::min(frameSeconds, 0.1f);
        if (session.Leaving)
        {
            StepBack(scene, session, seconds);
            return;
        }
        if (!IsStillOurs(scene))
        {
            DrawTheGames(scene);
            Forget(scene);
            return;
        }
        // The pause menu: nothing moves.
        if (scene.IsPaused() && scene.GetPresentationOverride())
            return;

        const auto& intent = StrategyCameraDriver::Find(scene)->GetIntent();
        const Found found = Find(scene, session.Whom);
        const auto* clock = Clock::Find(scene);
        const bool isStaff = session.Whom.What == Kind::Person && session.Whom.Id >= GuestCrowd::kAttendantIds &&
                             (session.Whom.Id & GuestCrowd::kRescuerMember) != GuestCrowd::kPatrolMember;
        session.Unseen = isStaff && found.Is == Presence::Inside ? session.Unseen + (clock && (clock->Pacing.Advancing || clock->Pacing.Speed > 0) ? seconds : 0.0f) : 0.0f;
        if (found.Is == Presence::Gone || session.Unseen > kStaffGoneSeconds || MovesTheCamera(intent))
        {
            Stop(scene);
            StepBack(scene, session, 0.0f);
            return;
        }

        const Follow::Subject* seen = found.Is == Presence::Seen ? &found.As : nullptr;
        const Follow::Hands hands{ intent.Turn, intent.WheelZoom };
        session.Going = std::min(session.Going + seconds, session.GoesFor);
        const f32 share = glm::smoothstep(0.0f, 1.0f, session.Going / session.GoesFor);
        Pose shown;
        // The trees near them, all that can stand between; from far away, what the camera itself would meet.
        const f32 distance = session.Camera.Distance();
        const bool isNear = seen && distance < 50.0f;
        WithAround(scene, session, isNear ? seen->At : session.Camera.Get().Position, kTreesAround + (distance < 50.0f ? distance : 0.0f), [&](const Follow::Around& around)
                   {
            shown = session.Camera.Step(seconds, seen, hands, around);
            if (share < 1.0f)
            {
                shown = Between(session.From, shown, share);
                shown.Position = Follow::ClearOf(shown.Position, around);
            } });
        if (!Draw(scene, shown))
        {
            OLO_ERROR("[Kestrel] The view that follows somebody cannot be drawn");
            Stop(scene);
            StepBack(scene, session, kBackSeconds);
        }
    }

    namespace
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        // Target as FollowCard.cs has it.
        static_assert(sizeof(Target) == 16);

        MonoString* Text(const std::string& text)
        {
            return text.empty() ? nullptr : ScriptEngine::CreateString(text.c_str());
        }

        bool ScriptAlong(const glm::vec3* origin, const glm::vec3* direction, const f32 farthest, Target* found)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            const auto hit = scene && origin && direction && found ? Along(*scene, *origin, *direction, farthest) : std::nullopt;
            if (hit)
                *found = *hit;
            return hit.has_value();
        }

        MonoString* ScriptDescribe(const Target* target)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            return Text(scene && target ? Describe(*scene, *target) : std::string());
        }

        bool ScriptStart(const Target* target)
        {
            Scene* scene = ScriptEngine::GetSceneContext();
            return scene && target && Start(*scene, *target);
        }

        void ScriptStop()
        {
            if (Scene* scene = ScriptEngine::GetSceneContext())
                Stop(*scene);
        }

        void ScriptShowEyes(const bool eyes)
        {
            if (Scene* scene = ScriptEngine::GetSceneContext())
                Show(*scene, eyes ? View::Eyes : View::Behind);
        }

        // Whether somebody is followed: whom, and whether through their eyes.
        bool ScriptGet(Target* target, bool* eyes)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene || !target || !eyes)
                return false;
            *target = Followed(*scene);
            *eyes = Shown(*scene) == View::Eyes;
            return target->What != Kind::Nobody;
        }
#endif
    } // namespace

    void Register([[maybe_unused]] GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Follow_GetAlong", reinterpret_cast<const void*>(&ScriptAlong));
        registry.AddScriptBinding("Kestrel.InternalCalls::Follow_GetText", reinterpret_cast<const void*>(&ScriptDescribe));
        registry.AddScriptBinding("Kestrel.InternalCalls::Follow_Start", reinterpret_cast<const void*>(&ScriptStart));
        registry.AddScriptBinding("Kestrel.InternalCalls::Follow_Stop", reinterpret_cast<const void*>(&ScriptStop));
        registry.AddScriptBinding("Kestrel.InternalCalls::Follow_ShowEyes", reinterpret_cast<const void*>(&ScriptShowEyes));
        registry.AddScriptBinding("Kestrel.InternalCalls::Follow_Get", reinterpret_cast<const void*>(&ScriptGet));
#endif
    }
} // namespace Kestrel::FollowCamera
