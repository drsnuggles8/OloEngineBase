#include "OloEnginePCH.h"

#include "Kestrel/Presentation/GuestCrowd.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/SkierAnimation.h"
#include "Kestrel/Playtest/KestrelStress.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/AnimatedModel.h"
#include "OloEngine/Renderer/Crowd/CrowdAnimationComponent.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>

namespace Kestrel::GuestCrowd
{
    // The presentation's own state, on its runtime-owned root entity. Not a
    // component of the module (never saved, digested or registered).
    struct CrowdState
    {
        ProxyWorld World;
        std::array<BodyClips, kBodyCount> Clips{};
        std::array<OloEngine::UUID, kBodyCount> Owners{};
        Frame Scratch;
        f64 Animation = 0.0;
        // The displayed instant: the clock's instant at the last simulation step
        // (its second and owed microseconds), plus simulated seconds carried on
        // at the player's speed on frames that run no step.
        u64 BaseNow = ~0ull;
        u64 BaseOwed = ~0ull;
        f64 Base = -1.0;
        f64 Carried = 0.0;
        // The instant last shown, so a new base behind it (a step that credits
        // less than the frames already carried, e.g. after a slowdown) does not
        // move the crowd back.
        f64 Displayed = -1.0;
        std::chrono::steady_clock::time_point LastWall{};
        bool Created = false;
    };
} // namespace Kestrel::GuestCrowd

namespace OloEngine
{
    template<>
    void Scene::OnComponentAdded<Kestrel::GuestCrowd::CrowdState>(Entity, Kestrel::GuestCrowd::CrowdState&)
    {
    }
} // namespace OloEngine

namespace Kestrel::GuestCrowd
{
    using namespace OloEngine;

    namespace
    {
        constexpr std::array<std::string_view, kClipCount> kClipNames{
            "Straight",
            "Snowplough",
            "SnowploughLeft",
            "SnowploughRight",
            "ParallelLeft",
            "ParallelRight",
            "Queue",
            "Chair",
            "TBar",
            "Fall",
            "Shuffle",
            "Wait",
            "BoardBar",
            "BoardChair",
            "Attendant",
        };
        constexpr std::array<std::string_view, kBodyCount> kBodyModels{
            "Models/Skier/LodenLOD0.gltf",
            "Models/Skier/GarnetLOD0.gltf",
            "Models/Skier/SlateLOD0.gltf",
        };
        constexpr std::array<std::string_view, kBodyCount> kBodyNames{ "Loden", "Garnet", "Slate" };

        // ── Presentation tunables (look only; nothing here reaches the simulation) ──
        // Where across its lane a skier may be, as a share of the run's half width.
        constexpr f32 kLaneShare = 0.6f;
        constexpr f32 kEdgeShare = 0.9f;
        // The turn rhythm: a weave across the line of the run whose wavelength
        // grows with ability (wide, slow snowplough turns to longer parallel arcs).
        constexpr f32 kWeaveShare = 0.35f;
        constexpr f32 kWeaveMinMetres = 1.0f;
        constexpr f32 kWeaveMaxMetres = 6.0f;
        constexpr f32 kWavelengthBeginner = 12.0f;
        constexpr f32 kWavelengthExpert = 26.0f;
        // How far either side of a run's centre the terrain's cross slope is read.
        constexpr f32 kCrossProbeMetres = 2.0f;
        // Steering beyond this share of a full turn plays the turning clip.
        constexpr f32 kTurnClipThreshold = 0.33f;
        // An injured skier falls between these shares of its run.
        constexpr f32 kCrashFrom = 0.3f;
        constexpr f32 kCrashSpan = 0.4f;
        // The phase a held fall pose is drawn at (short of the clip's end, so a
        // looping sampler never wraps it back to standing).
        constexpr f32 kFallHold = 0.95f;
        // A held phase stays short of 1: the sampler would wrap it to the start.
        constexpr f32 kLastPhase = 0.9995f;
        // A run begins and ends at the skier's own place by the node, joined to the
        // run's line over this stretch, and gets up to speed and stops over kRunStartSeconds.
        constexpr f32 kJoinRunMetres = 18.0f;
        constexpr f32 kTurnToRunMetres = 2.5f;
        constexpr f32 kRunStartSeconds = 5.0f;
        // Guests who set off in one tick leave over a few seconds, not at once.
        constexpr f32 kSetOffSpread = 5.0f;
        // Going over to the queue, metres a second and the seconds it may take.
        constexpr f32 kJoinSpeed = 3.0f;
        constexpr f32 kJoinLeast = 2.0f;
        constexpr f32 kJoinMost = 6.0f;
        // The body that works on the lifts.
        constexpr u8 kAttendantBody = 2;
        // Only network fixtures without a built line need a nominal ride.
        constexpr f32 kSeatMetres = 5.0f;
        constexpr f32 kSeatRampMetres = 20.0f;
        // Riders sharing a carrier sit this far apart across the line.
        constexpr f32 kSeatSpacing = 0.9f;
        // Metres the terrain may differ from a station's height and still be
        // taken as the ground under its line.
        constexpr f32 kStationAgreement = 2.0f;
        // LOD tier thresholds of the guest owners, projected diameter in pixels.
        constexpr f32 kNearPixels = 28.0f;
        constexpr f32 kFarPixels = 6.0f;
        // Ground profile points under a lift line, and behind its bottom station.
        constexpr u32 kGroundPoints = 32;
        constexpr u32 kQueueGroundPoints = 32;

        [[nodiscard]] u64 Mix(u64 value)
        {
            // SplitMix64's finaliser: a guest's look is a pure function of its ID.
            value += 0x9E3779B97F4A7C15ull;
            value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
            value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
            return value ^ (value >> 31);
        }

        using LiftBoarding::Ease;
        using LiftBoarding::MixAngle;
        using LiftBoarding::Unit;

        [[nodiscard]] glm::vec3 Metres(PisteNetwork::Point point, f32 heightMetres)
        {
            return { static_cast<f32>(point.X) * 0.01f, heightMetres, static_cast<f32>(point.Z) * 0.01f };
        }

        [[nodiscard]] f32 YawOf(const glm::vec3& direction)
        {
            return std::atan2(direction.x, direction.z);
        }

        // The point at arc length `s` of a path, its unit tangent and its half width.
        struct PathSample
        {
            glm::vec3 Position{ 0.0f };
            glm::vec3 Tangent{ 0.0f, 0.0f, 1.0f };
            f32 HalfWidth = 0.0f;
            f32 CrossGrade = 0.0f;
            f32 Bend = 0.0f;
        };

        [[nodiscard]] PathSample SampleAt(const Path& path, f32 s)
        {
            PathSample out;
            const i32 count = path.Points.Num();
            if (count == 0)
                return out;
            if (count == 1)
            {
                out.Position = path.Points[0];
                out.HalfWidth = path.HalfWidth[0];
                return out;
            }
            s = std::clamp(s, 0.0f, path.Length);
            const f32* along = path.Along.GetData();
            const f32* upper = std::upper_bound(along, along + count, s);
            const i32 next = std::clamp(static_cast<i32>(upper - along), 1, count - 1);
            const i32 previous = next - 1;
            const f32 span = path.Along[next] - path.Along[previous];
            const f32 f = span > 0.0f ? (s - path.Along[previous]) / span : 0.0f;
            out.Position = glm::mix(path.Points[previous], path.Points[next], f);
            out.HalfWidth = glm::mix(path.HalfWidth[previous], path.HalfWidth[next], f);
            if (path.CrossGrade.Num() == count)
                out.CrossGrade = glm::mix(path.CrossGrade[previous], path.CrossGrade[next], f);
            if (path.Bend.Num() == count)
                out.Bend = glm::mix(path.Bend[previous], path.Bend[next], f);
            const glm::vec3 delta = path.Points[next] - path.Points[previous];
            if (glm::dot(delta, delta) > 1e-8f)
                out.Tangent = glm::normalize(delta);
            return out;
        }

        [[nodiscard]] const RiderPlace* FindRider(const ProxyWorld& world, u64 rider)
        {
            const RiderPlace* first = world.Riders.GetData();
            const RiderPlace* last = first + world.Riders.Num();
            const RiderPlace* it = std::lower_bound(first, last, rider, [](const RiderPlace& place, u64 id)
                                                    { return place.Rider < id; });
            return it != last && it->Rider == rider ? it : nullptr;
        }

        [[nodiscard]] f32 GroundAlong(const Line& line, f32 f)
        {
            if (line.Ground.IsEmpty())
                return glm::mix(line.Bottom.y, line.Top.y, f);
            const f32 position = std::clamp(f, 0.0f, 1.0f) * static_cast<f32>(line.Ground.Num() - 1);
            const i32 index = std::min(static_cast<i32>(position), line.Ground.Num() - 1);
            const i32 next = std::min(index + 1, line.Ground.Num() - 1);
            return glm::mix(line.Ground[index], line.Ground[next], position - static_cast<f32>(index));
        }

        [[nodiscard]] f32 QueueGroundAt(const Line& line, f32 distance)
        {
            if (line.QueueGround.IsEmpty())
                return line.Bottom.y;
            const f32 position = std::max(distance, 0.0f) / kQueueGroundStep;
            const i32 last = line.QueueGround.Num() - 1;
            if (last == 0)
                return line.QueueGround[0];
            if (position >= static_cast<f32>(last))
            {
                // A queue longer than the sampled ground carries on along its last stretch.
                const f32 grade = (line.QueueGround[last] - line.QueueGround[last - 1]) / kQueueGroundStep;
                return line.QueueGround[last] + grade * (position - static_cast<f32>(last)) * kQueueGroundStep;
            }
            const i32 index = static_cast<i32>(position);
            const f32 f = position - static_cast<f32>(index);
            return glm::mix(line.QueueGround[index], line.QueueGround[index + 1], f);
        }

        void Standing(const glm::vec3& at, f32 yaw, f32 animation, u64 id, Proxy& out)
        {
            out.Position = at;
            out.Yaw = yaw;
            out.Pose = Clip::Queue;
            out.Seconds = animation + 10.0f * Unit(id, 3);
        }

        // A guest's own place by a node, on the snow of the station there.
        struct Stand
        {
            glm::vec3 Position{ 0.0f };
            f32 Yaw = 0.0f;
        };

        [[nodiscard]] std::optional<Stand> StandBeside(const ProxyWorld& world, u64 node, u64 guest)
        {
            const auto at = world.Nodes.find(node);
            if (at == world.Nodes.end())
                return std::nullopt;
            const glm::vec3& centre = at->second;
            const auto found = world.Places.find(node);
            const std::span<const LiftBoarding::Area> areas = found == world.Places.end() ? std::span<const LiftBoarding::Area>{}
                                                                                          : std::span(found->second.Areas.GetData(), static_cast<sizet>(found->second.Areas.Num()));
            const auto place = LiftBoarding::PlaceBeside(guest, { centre.x, centre.z }, areas);
            Stand stand{ centre + glm::vec3(place.Offset.x, 0.0f, place.Offset.y), place.Yaw };
            if (found != world.Places.end())
            {
                const auto line = world.Cableways.Lines.find(found->second.Record);
                if (line != world.Cableways.Lines.end())
                {
                    const auto& station = line->second.Stations[found->second.End];
                    const glm::vec2 offset(stand.Position.x - station.Origin.x, stand.Position.z - station.Origin.z);
                    const f32 c = std::cos(line->second.Yaw), sn = std::sin(line->second.Yaw);
                    stand.Position.y = station.Ground.At({ offset.x * c - offset.y * sn, offset.x * sn + offset.y * c });
                }
            }
            return stand;
        }

        // The end of the tick in which second `at` fell: from then on it is known.
        [[nodiscard]] f64 KnownFrom(const ProxyWorld& world, u64 at)
        {
            return world.TickSeconds > 0.0 ? std::ceil(static_cast<f64>(at) / world.TickSeconds) * world.TickSeconds : static_cast<f64>(at);
        }

        // Upright on its skis from one place to another, `share` of the way there.
        void Glide(const Stand& from, const Stand& to, f32 share, f32 animation, u64 id, Proxy& out)
        {
            const f32 w = Ease(share);
            const glm::vec3 way = to.Position - from.Position;
            Standing(glm::mix(from.Position, to.Position, w), to.Yaw, animation, id, out);
            if (glm::length(glm::vec2(way.x, way.z)) < 0.1f)
            {
                out.Yaw = MixAngle(from.Yaw, to.Yaw, w);
                return;
            }
            // Turned into the way soon after it starts, and out of it at the end.
            out.Yaw = MixAngle(MixAngle(from.Yaw, YawOf(way), Ease(w / 0.2f)), to.Yaw, Ease((w - 0.8f) / 0.2f));
        }

        void Pose(const LiftBoarding::Moment& moment, f32 animation, u64 id, Proxy& out)
        {
            out.Seconds = animation + 10.0f * Unit(id, 3);
            out.Hold = std::clamp(moment.Share, 0.0f, kLastPhase);
            switch (moment.Look)
            {
                case LiftBoarding::Pose::Stand:
                    out.Pose = Clip::Queue;
                    out.Hold = -1.0f;
                    break;
                case LiftBoarding::Pose::Shuffle:
                    out.Pose = Clip::Shuffle;
                    break;
                case LiftBoarding::Pose::Wait:
                    out.Pose = Clip::Wait;
                    break;
                case LiftBoarding::Pose::BoardBar:
                    out.Pose = Clip::BoardBar;
                    break;
                case LiftBoarding::Pose::BoardChair:
                    out.Pose = Clip::BoardChair;
                    break;
            }
        }

        bool MapSkiing(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, Proxy& out)
        {
            const auto run = world.Runs.find(guest.Where);
            if (run == world.Runs.end() || run->second.Points.IsEmpty())
            {
                // The corridor went away under the skier (an edit mid-run): it
                // still reaches the node it set off for, so draw it there.
                const auto stand = StandBeside(world, guest.Destination, guest.Id);
                if (!stand)
                    return false;
                Standing(stand->Position, stand->Yaw, animation, guest.Id, out);
                return true;
            }
            const Path& path = run->second;
            const f64 since = static_cast<f64>(guest.Since);
            const f64 duration = guest.WakeAt > guest.Since ? static_cast<f64>(guest.WakeAt - guest.Since) : 1.0;
            // It set off inside a tick, and that is known only since the tick's end.
            // It leaves then, not part-way down the run, and still arrives in its
            // own second: a little faster than it is simulated, never twice as fast.
            f64 begin = since;
            if (path.From && world.TickSeconds > 0.0)
                begin = std::min(std::max(KnownFrom(world, guest.Since), since + LiftBoarding::kSettleSeconds) + kSetOffSpread * Unit(guest.Id ^ guest.Since, 9),
                                 since + 0.5 * duration);
            if (now < begin)
            {
                const auto from = StandBeside(world, path.From, guest.Id);
                if (!from)
                    return false;
                // On its way out of the lift it came up with, or already in its place.
                const auto place = world.Places.find(path.From);
                const auto line = place != world.Places.end() && place->second.ByLift ? world.Cableways.Lines.find(place->second.Record) : world.Cableways.Lines.end();
                if (line != world.Cableways.Lines.end() && now - since < LiftBoarding::kSettleSeconds)
                {
                    const auto& top = line->second;
                    const LiftBoarding::Stance clear{ top.Top.Clear, 0.0f, 0.0f };
                    const auto last = top.Top.Path.At(top.Top.Path.Length()).Yaw;
                    Glide({ top.Stations[1].PointAt(clear, top.Yaw), top.Yaw + last }, *from,
                          static_cast<f32>((now - since) / LiftBoarding::kSettleSeconds), animation, guest.Id, out);
                }
                else
                    Standing(from->Position, from->Yaw, animation, guest.Id, out);
                return true;
            }
            const f64 moving = std::max(duration - (begin - since), 1.0);
            // The share of the run behind it: up to speed, along, and to a stop.
            const f32 x = static_cast<f32>(std::clamp((now - begin) / moving, 0.0, 1.0));
            const f32 start = std::min(kRunStartSeconds / static_cast<f32>(moving), 0.25f);
            const f32 t = x < start          ? 0.5f * x * x / start / (1.0f - start)
                          : x > 1.0f - start ? 1.0f - 0.5f * (1.0f - x) * (1.0f - x) / start / (1.0f - start)
                                             : (x - 0.5f * start) / (1.0f - start);
            const f32 rate = std::clamp(std::min(x, 1.0f - x) / start, 0.0f, 1.0f) / (1.0f - start);
            const f32 speed = rate * path.Length / static_cast<f32>(moving); // simulated metres a second
            const f32 ability = std::clamp(static_cast<f32>(guest.Skill) / 1000.0f, 0.0f, 1.0f);

            // An injured skier falls part-way down and lies there until the
            // patrol's abstract recovery at the run's end (guests.md).
            const f32 crashAt = path.Length * (kCrashFrom + kCrashSpan * Unit(guest.Id ^ guest.Since, 5));
            const bool fallen = guest.Day.Injured != 0 && t * path.Length >= crashAt;
            const f32 s = fallen ? crashAt : t * path.Length;

            const PathSample sample = SampleAt(path, s);
            const f32 edge = kEdgeShare * sample.HalfWidth;
            f32 amplitude = std::clamp(kWeaveShare * sample.HalfWidth, kWeaveMinMetres, kWeaveMaxMetres);
            amplitude = std::min(amplitude, edge);
            const f32 wavelength = glm::mix(kWavelengthBeginner, kWavelengthExpert, ability);
            const f32 k = 6.2831853f / wavelength;
            const f32 angle = k * s + 6.2831853f * Unit(guest.Id, 6);
            const f32 slopeOfWeave = amplitude * k * std::cos(angle);
            const f32 bendOfWeave = -amplitude * k * k * std::sin(angle);
            const auto along = [](const PathSample& at)
            {
                return glm::length(glm::vec2(at.Tangent.x, at.Tangent.z)) > 1e-6f ? glm::normalize(glm::vec3(at.Tangent.x, 0.0f, at.Tangent.z))
                                                                                  : glm::vec3(0.0f, 0.0f, 1.0f);
            };
            // Its line down the run: its lane and the weave, off the centre.
            const auto onRun = [&](const PathSample& at, f32 distance)
            {
                const glm::vec3 flat = along(at);
                const glm::vec3 across{ flat.z, 0.0f, -flat.x }; // the skier's local +X
                const f32 room = kEdgeShare * at.HalfWidth;
                const f32 wide = std::min(std::clamp(kWeaveShare * at.HalfWidth, kWeaveMinMetres, kWeaveMaxMetres), room);
                const f32 laneRoom = std::max(room - wide, 0.0f);
                const f32 lane = std::clamp(static_cast<f32>(guest.Lateral) / 127.0f * kLaneShare * at.HalfWidth, -laneRoom, laneRoom);
                const f32 aside = lane + wide * std::sin(k * distance + 6.2831853f * Unit(guest.Id, 6));
                glm::vec3 point = at.Position + across * aside;
                point.y += at.CrossGrade * aside; // a run across a slope is tilted with it
                return point;
            };
            const f32 join = std::min(kJoinRunMetres, 0.45f * path.Length);
            // Its places at the two ends, worked out only for the few who are near one.
            constexpr f32 look = 0.25f;
            const auto from = path.From && s < join + look ? StandBeside(world, path.From, guest.Id) : std::nullopt;
            const auto to = path.To && path.Length - s < join + look ? StandBeside(world, path.To, guest.Id) : std::nullopt;
            const auto joined = [&](f32 distance)
            {
                distance = std::clamp(distance, 0.0f, path.Length);
                glm::vec3 point = onRun(SampleAt(path, distance), distance);
                if (from)
                    point = glm::mix(from->Position, point, Ease(distance / join));
                if (to)
                    point = glm::mix(to->Position, point, Ease((path.Length - distance) / join));
                return point;
            };
            out.Position = joined(s);
            out.Yaw = YawOf(along(sample)) + std::atan(slopeOfWeave);
            const bool joining = (from && s < join) || (to && path.Length - s < join);
            if (joining)
            {
                const glm::vec3 heading = joined(s + look) - joined(s - look);
                if (glm::length(glm::vec2(heading.x, heading.z)) > 1e-4f)
                    out.Yaw = YawOf(heading);
                if (from)
                    out.Yaw = MixAngle(from->Yaw, out.Yaw, Ease(s / kTurnToRunMetres));
                if (to)
                    out.Yaw = MixAngle(to->Yaw, out.Yaw, Ease((path.Length - s) / kTurnToRunMetres));
            }
            out.Seconds = animation + 10.0f * Unit(guest.Id, 3);
            if (fallen)
            {
                out.Pose = Clip::Fall;
                out.Hold = kFallHold;
                return true;
            }

            // Upright where it stands about, before the run proper and after it.
            if ((from && s < 0.4f * join) || (to && path.Length - s < 0.4f * join))
            {
                out.Pose = Clip::Queue;
                return true;
            }

            SkierPresentationSample skier;
            skier.Activity = SkierActivity::Descend;
            skier.Speed = speed;
            skier.Slope = std::asin(std::clamp(-sample.Tangent.y, -1.0f, 1.0f));
            // Heading change per second: the run's own bend plus the weave's
            // curvature, times the speed.
            skier.TurnRate = (sample.Bend + bendOfWeave / (1.0f + slopeOfWeave * slopeOfWeave)) * speed;
            skier.Ability = ability;
            skier.CarvingAvailable = false; // no carving skis before the late-era tech (#1748)
            const SkierAnimationInput input = SelectSkierAnimation(skier);
            const bool plough = input.Motion == SkierMotion::Snowplough;
            if (input.Steering <= -kTurnClipThreshold)
                out.Pose = plough ? Clip::SnowploughLeft : Clip::ParallelLeft;
            else if (input.Steering >= kTurnClipThreshold)
                out.Pose = plough ? Clip::SnowploughRight : Clip::ParallelRight;
            else
                out.Pose = plough ? Clip::Snowplough : Clip::Straight;
            return true;
        }

        // On its carrier, on the way onto it, or on the way out at the top.
        void MapRider(const Guests::Guest& guest, const ProxyWorld& world, const LiftVisuals::RiderPose& pose, const LiftVisuals::Line* line, u64 top,
                      f32 animation, Proxy& out)
        {
            out.Position = glm::vec3(pose.Transform[3]);
            out.Yaw = YawOf(glm::vec3(pose.Transform[2]));
            out.Roll = std::atan2(pose.Transform[0].y, pose.Transform[1].y);
            out.Pose = pose.Grip < 0 ? Clip::Queue : pose.Seated ? Clip::Chair
                                                                 : Clip::TBar;
            out.Seconds = animation + 10.0f * Unit(guest.Id, 3);
            if (!line)
                return;
            const f32 speed = line->Bottom.RopeSpeed * static_cast<f32>(line->ArcScale);
            const bool ownWay = line->Top.Path.Count > 0;
            const f32 letGo = ownWay ? line->Top.Release : line->Bottom.CarrierForward;
            if (line->Near && pose.Grip >= 0 && pose.Since <= line->Bottom.TakenAfter() + 0.1f)
            {
                // Where the carrier has it, along the line and beside where it stands.
                const auto& station = line->Stations[0];
                const f32 c = std::cos(line->Yaw), s = std::sin(line->Yaw);
                const glm::vec3 offset = out.Position - station.Origin;
                const f32 carried = offset.x * s + offset.z * c;
                const auto moment = LiftBoarding::Taking(line->Bottom, pose.Seat, pose.Since, carried);
                if (moment.Carried < 1.0f)
                {
                    const f32 w = moment.Carried;
                    const glm::vec3 own = station.PointAt(moment.Place, line->Yaw);
                    // What the swing of the carrier adds to the side.
                    const f32 aside = (offset.x * c - offset.z * s - moment.Place.At.x) * w;
                    out.Position = { own.x + aside * c, glm::mix(own.y, out.Position.y, w), own.z - aside * s };
                    out.Yaw = MixAngle(line->Yaw, out.Yaw, w);
                    out.Roll *= w;
                    Pose(moment, animation, guest.Id, out);
                    return;
                }
            }
            else if (line->Near && pose.FromTop >= letGo && (ownWay || pose.Grip < 0))
            {
                const f64 since = (pose.FromTop - letGo) / speed;
                if (ownWay)
                {
                    const auto moment = LiftBoarding::Leaving(line->Top, line->Machine.CarrierCapacity, pose.Seat, since);
                    const glm::vec3 own = line->Stations[1].PointAt(moment.Place, line->Yaw);
                    // Off the carrier over the first moments: it is higher than the
                    // ground, and on a steep line not quite where the way begins.
                    const f32 w = pose.Grip < 0 ? 1.0f : Ease(static_cast<f32>(since) / 0.4f);
                    out.Position = glm::mix(out.Position, own, w);
                    out.Yaw = MixAngle(out.Yaw, line->Yaw + moment.Place.Yaw, w);
                    out.Roll *= 1.0f - w;
                    Pose(moment, animation, guest.Id, out);
                }
                else if (since < LiftBoarding::kLeaveSeconds)
                    Pose({ {}, LiftBoarding::Pose::BoardChair, 1.0f - static_cast<f32>(since) / LiftBoarding::kLeaveSeconds, 0.0f }, animation, guest.Id, out);
            }
            // Handed back, though the guest's next move is only known at the end of
            // the tick: over to its own place, out of the way of the next riders.
            const f64 settled = line->RiderTime - pose.Delivery;
            if (settled > 0.0 && (pose.Grip < 0 || (ownWay && pose.FromTop >= letGo)))
            {
                if (const auto stand = StandBeside(world, top, guest.Id))
                {
                    const Proxy before = out;
                    Glide({ out.Position, out.Yaw }, *stand, static_cast<f32>(settled / LiftBoarding::kSettleSeconds), animation, guest.Id, out);
                    out.Roll = before.Roll * (1.0f - Ease(static_cast<f32>(settled / LiftBoarding::kSettleSeconds)));
                    // Handed back moments after its chair came in: it is still getting up.
                    if (before.Hold >= 0.0f)
                    {
                        out.Pose = before.Pose;
                        out.Hold = before.Hold;
                    }
                }
            }
        }

        bool MapWithLift(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, Proxy& out)
        {
            const auto& sample = world.Cableways;
            const auto found = world.Lifts.find(guest.Where);
            const auto record = sample.Records.find(guest.Where);
            const auto drawn = record == sample.Records.end() ? sample.Lines.end() : sample.Lines.find(record->second);
            const LiftVisuals::Line* built = drawn == sample.Lines.end() ? nullptr : &drawn->second;
            if (const auto it = sample.Riders.find(guest.Id); it != sample.Riders.end() && it->second.Lift == guest.Where)
            {
                MapRider(guest, world, it->second, built, found == world.Lifts.end() ? 0 : found->second.To, animation, out);
                return true;
            }
            if (found == world.Lifts.end())
                return false;
            const Line& line = found->second;
            glm::vec3 up = line.Top - line.Bottom;
            up.y = 0.0f;
            const glm::vec3 forward = glm::dot(up, up) > 1e-6f ? glm::normalize(up) : glm::vec3(0.0f, 0.0f, 1.0f);
            const glm::vec3 across{ forward.z, 0.0f, -forward.x };
            const RiderPlace* place = FindRider(world, guest.Id);
            if (place && place->OnLine)
            {
                const f64 ride = std::max<f64>(line.RideSeconds, 1.0);
                const f32 f = static_cast<f32>(std::clamp(1.0 - (static_cast<f64>(place->Arrival) - now) / ride, 0.0, 1.0));
                if (f >= 1.0f)
                {
                    // Off the line, waiting for the lift to hand it back at the next
                    // tick: standing around the top station, not piled on its end.
                    const auto stand = StandBeside(world, line.To, guest.Id);
                    Standing(stand ? stand->Position : line.Top, stand ? stand->Yaw : YawOf(forward), animation, guest.Id, out);
                    return true;
                }
                glm::vec3 at = glm::mix(line.Bottom, line.Top, f) + across * place->Across;
                const f32 ground = GroundAlong(line, f);
                if (line.Aerial)
                {
                    // Seated above the straight line between the stations or the
                    // ground, whichever is higher, lifted off the snow over the
                    // first and last stretch from each station.
                    const f32 length = glm::distance(line.Bottom, line.Top);
                    const f32 fromStation = std::min(f, 1.0f - f) * length;
                    const f32 seat = kSeatMetres * std::clamp(fromStation / kSeatRampMetres, 0.0f, 1.0f);
                    at.y = std::max(at.y, ground) + seat;
                }
                else
                    at.y = ground;
                out.Position = at;
                out.Yaw = YawOf(forward);
                out.Pose = line.Aerial ? Clip::Chair : Clip::TBar;
                out.Seconds = animation + 10.0f * Unit(guest.Id, 3);
                return true;
            }
            // In the queue, or on the way from it to the carrier. A guest the lift has
            // just handed back within this tick stands at the head until the guests take it.
            const LiftBoarding::Valley& plan = built ? built->Bottom : line.Queue;
            const std::span<const LiftBoarding::Departure> leaving = built ? std::span(built->Leaving.GetData(), static_cast<sizet>(built->Leaving.Num()))
                                                                           : std::span<const LiftBoarding::Departure>{};
            u32 index = place ? place->Index : 0;
            if (leaving.empty())
            {
                // Nobody is near enough to see them move: whoever boarded since the tick is just gone.
                const auto boarded = sample.Boarded.find(guest.Where);
                index -= std::min(boarded == sample.Boarded.end() ? 0u : boarded->second, index);
            }
            const auto moment = LiftBoarding::Waiting(plan, leaving, index, place ? place->Ordinal : 0, guest.Id, built ? built->RiderTime : now);
            glm::vec3 at;
            if (built)
                at = built->Stations[0].PointAt(moment.Place, built->Yaw);
            else
            {
                at = line.Bottom + forward * moment.Place.At.z + across * moment.Place.At.x;
                at.y = QueueGroundAt(line, -moment.Place.At.z);
            }
            const f32 yaw = (built ? built->Yaw : YawOf(forward)) + moment.Place.Yaw;
            // It comes over from where it stood when it chose this lift, which is
            // known since the end of that tick.
            const auto stand = place && line.From && world.TickSeconds > 0.0 ? StandBeside(world, line.From, guest.Id) : std::nullopt;
            if (stand)
            {
                const f64 since = now - KnownFrom(world, guest.Since);
                f32 seconds = std::clamp(glm::distance(stand->Position, at) / kJoinSpeed, kJoinLeast, kJoinMost);
                // A carrier that comes at once does not wait.
                if (index < leaving.size())
                    seconds = std::min(seconds, std::max(0.3f, static_cast<f32>(leaving[index].Pass - 1.6 - KnownFrom(world, guest.Since))));
                if (since < seconds)
                {
                    Glide(*stand, { at, yaw }, static_cast<f32>(std::max(since, 0.0)) / seconds, animation, guest.Id, out);
                    return true;
                }
            }
            out.Position = at;
            out.Yaw = yaw;
            Pose(moment, animation, guest.Id, out);
            return true;
        }

        // Each body's owner entity: the crowd renderer's input for that model.
        void CreateOwners(Scene& scene, CrowdState& state, bool loadModels)
        {
            state.Created = true;
            for (u32 body = 0; body < kBodyCount; ++body)
            {
                Entity owner = scene.CreateEntity(std::string("Kestrel Guest Crowd ") + std::string(kBodyNames[body]));
                scene.MarkRuntimeOwned(owner);
                state.Owners[body] = owner.GetUUID();
                // The far tier's box splats turn a skier's long skis into a brown
                // tent: keep the mid tier down to a few pixels (#1863 captures).
                // Guests cast into every CSM cascade (the default mask): #2086's
                // interim limit to cascades 0-1 ended with the GPU crowd
                // shadow path (#2085).
                auto& tiers = owner.AddComponent<CrowdAnimationComponent>();
                tiers.m_NearPixels = kNearPixels;
                tiers.m_FarPixels = kFarPixels;
                owner.AddComponent<InstancedMeshComponent>().CastShadows = true;
                auto& clips = state.Clips[body];
                clips.Index.fill(-1);
                clips.Duration.fill(1.0f);
                if (!loadModels)
                    continue;

                const std::string path = (Project::GetAssetDirectory() / std::string(kBodyModels[body])).generic_string();
                auto model = Ref<AnimatedModel>::Create(path);
                if (!model || model->GetMeshes().empty() || model->GetAnimations().empty())
                {
                    // Guests without a body are a broken package, not a style choice.
                    OLO_CORE_ERROR("[Kestrel] Guests on screen: the skier '{}' did not load; guests of this body are not drawn", path);
                    continue;
                }
                (void)ModelImporter::PopulateAnimatedEntity(owner, model, path, /*resetPlaybackState=*/false);
                // One MaterialComponent would paint every part (jacket, skin, skis)
                // with the first material: the crowd draws the model's own per part.
                if (owner.HasComponent<MaterialComponent>())
                    owner.RemoveComponent<MaterialComponent>();
                if (!owner.HasComponent<AnimationStateComponent>())
                {
                    OLO_CORE_ERROR("[Kestrel] Guests on screen: the skier '{}' has no skeleton or clips; guests of this body are not drawn", path);
                    continue;
                }
                auto& animation = owner.GetComponent<AnimationStateComponent>();
                for (u32 clip = 0; clip < kClipCount; ++clip)
                {
                    for (sizet i = 0; i < animation.m_AvailableClips.size(); ++i)
                    {
                        const auto& available = animation.m_AvailableClips[i];
                        if (available && available->Name == kClipNames[clip])
                        {
                            clips.Index[clip] = static_cast<i32>(i);
                            clips.Duration[clip] = available->Duration > 0.0f ? available->Duration : 1.0f;
                            break;
                        }
                    }
                    if (clips.Index[clip] < 0)
                        OLO_CORE_ERROR("[Kestrel] Guests on screen: the skier '{}' has no clip '{}'; those guests stand in its resting clip", path, kClipNames[clip]);
                }
                // The owner's clock stands still: every member's phase is its own
                // (InstanceData::Custom), so a paused world freezes its skiers and
                // a fallen skier holds its pose.
                const i32 rest = clips.Index[static_cast<u32>(Clip::Queue)];
                animation.m_IsPlaying = false;
                animation.m_Blending = false;
                animation.m_NextClip = nullptr;
                animation.m_CurrentTime = 0.0f;
                if (rest >= 0)
                {
                    animation.m_CurrentClipIndex = rest;
                    animation.m_CurrentClip = animation.m_AvailableClips[static_cast<sizet>(rest)];
                }
            }
        }

        // Once per displayed frame (GameModuleRegistry::SetFramePresentation).
        void PresentFrame(Scene& scene, f32 frameSeconds)
        {
            const Application* app = Application::TryGet();
            if (!app || app->IsHeadless())
                return;
            OLO_PERF_SCOPE_AUTO("Kestrel.GuestCrowd");
            if (!Stress::Preview(scene, frameSeconds))
                Present(scene, -1.0f, true);
        }
    } // namespace

    std::span<const std::string_view> ClipNames()
    {
        return kClipNames;
    }

    std::span<const std::string_view> BodyModels()
    {
        return kBodyModels;
    }

    void Refresh(const Scene& scene, ProxyWorld& world)
    {
        const auto* network = PisteNetwork::Find(scene);
        const u64 revision = PisteNetwork::RevisionOf(scene);
        const auto content = Content::ForScene(scene);
        const u64 fingerprint = content ? content->GetFingerprint().Value : 0;
        const auto* lifts = Lifts::Find(scene);

        // The ground the runs' cross slope and the stations' heights are read from.
        u64 groundKey = 0;
        if (const auto* site = Construction::Find(scene))
            groundKey = Mix(site->Revision ^ Mix(Construction::ReadHeightFingerprint(scene, *site)));

        // Which lifts exist, of which type and length, and the ground they stand
        // on (construction records and grading): a cheap key read every frame.
        u64 liftsKey = 0x6A09E667F3BCC909ull;
        if (lifts)
        {
            for (const auto& lift : lifts->Operated)
            {
                liftsKey = Mix(liftsKey ^ lift.Id ^ (static_cast<u64>(lift.LengthMetres) << 32));
                for (const char c : lift.Type.ToView())
                    liftsKey = liftsKey * 0x100000001B3ull ^ static_cast<u8>(c);
                // Its stations, once they are drawn.
                if (const auto record = world.Cableways.Records.find(lift.Id); record != world.Cableways.Records.end())
                    liftsKey = Mix(liftsKey ^ record->second);
            }
        }
        liftsKey = Mix(liftsKey ^ groundKey);

        if (revision != world.NetworkRevision || groundKey != world.GroundKey)
        {
            world.NetworkRevision = revision;
            world.GroundKey = groundKey;
            world.Runs.clear();
            world.Nodes.clear();
            if (network)
            {
                // A node's height is where the runs that meet it start or end.
                std::unordered_map<u64, std::pair<f64, u32>> heights;
                for (const auto& [id, corridor] : network->GetCorridors())
                {
                    Path path;
                    for (const auto& sample : corridor.Samples)
                    {
                        const glm::vec3 point = Metres(sample.Position, static_cast<f32>(sample.Height) * 0.01f);
                        path.Along.Add(path.Points.IsEmpty() ? 0.0f : path.Along.Last() + glm::distance(path.Points.Last(), point));
                        path.Points.Add(point);
                        path.HalfWidth.Add(static_cast<f32>(sample.Width) * 0.005f);
                    }
                    path.Length = path.Along.IsEmpty() ? 0.0f : path.Along.Last();
                    path.From = corridor.Edge.From;
                    path.To = corridor.Edge.To;
                    // The run's own bend at each corner: its change of heading per
                    // metre over the two segments that meet there (0 at the ends).
                    const i32 points = path.Points.Num();
                    path.Bend.Init(0.0f, points);
                    for (i32 i = 1; i + 1 < points; ++i)
                    {
                        const glm::vec3 in = path.Points[i] - path.Points[i - 1];
                        const glm::vec3 out = path.Points[i + 1] - path.Points[i];
                        const f32 span = 0.5f * (path.Along[i + 1] - path.Along[i - 1]);
                        if (span > 1e-3f)
                            path.Bend[i] = std::remainder(YawOf(out) - YawOf(in), 6.2831853f) / span;
                    }
                    if (!corridor.Samples.IsEmpty())
                    {
                        auto& from = heights[corridor.Edge.From];
                        from.first += corridor.Samples[0].Height;
                        ++from.second;
                        auto& to = heights[corridor.Edge.To];
                        to.first += corridor.Samples.Last().Height;
                        ++to.second;
                    }
                    world.Runs.emplace(id, std::move(path));
                }
                const auto* site = Construction::Find(scene);
                // A run's cross slope, where the terrain agrees with its height (it
                // was sampled from it): a skier off the centre line stands on the
                // ground, not level with the centre.
                if (site)
                {
                    for (auto& [id, path] : world.Runs)
                    {
                        const i32 count = path.Points.Num();
                        path.CrossGrade.Init(0.0f, count);
                        for (i32 i = 0; i < count && count > 1; ++i)
                        {
                            const glm::vec3 delta = path.Points[std::min(i + 1, count - 1)] - path.Points[std::max(i - 1, 0)];
                            const glm::vec2 along(delta.x, delta.z);
                            if (glm::dot(along, along) < 1e-6f)
                                continue;
                            const glm::vec2 side = glm::vec2(along.y, -along.x) / glm::length(along); // the skier's +X
                            const glm::vec3& at = path.Points[i];
                            const auto centre = Construction::ReadGroundHeight(scene, *site, { at.x, at.z });
                            if (!centre || std::abs(*centre - at.y) > kStationAgreement)
                                continue;
                            const auto left = Construction::ReadGroundHeight(scene, *site, glm::vec2(at.x, at.z) - side * kCrossProbeMetres);
                            const auto right = Construction::ReadGroundHeight(scene, *site, glm::vec2(at.x, at.z) + side * kCrossProbeMetres);
                            if (left && right)
                                path.CrossGrade[i] = (*right - *left) / (2.0f * kCrossProbeMetres);
                        }
                    }
                }
                for (const auto& [id, node] : network->GetNodes())
                {
                    f32 height = 0.0f;
                    if (const auto it = heights.find(id); it != heights.end())
                        height = static_cast<f32>(it->second.first / it->second.second) * 0.01f;
                    else if (const auto ground = site ? Construction::ReadGroundHeight(scene, *site, { node.Position.X * 0.01f, node.Position.Z * 0.01f })
                                                      : std::nullopt)
                        height = *ground;
                    world.Nodes.emplace(id, Metres(node.Position, height));
                }
            }
            world.LiftsKey = ~liftsKey; // the stations may have moved
        }

        if (liftsKey != world.LiftsKey || fingerprint != world.ContentFingerprint)
        {
            world.LiftsKey = liftsKey;
            world.ContentFingerprint = fingerprint;
            world.Lifts.clear();
            world.Places.clear();
            const auto* site = Construction::Find(scene);
            if (lifts && network)
            {
                const auto& segments = network->GetGraph().Segments;
                for (const auto& lift : lifts->Operated)
                {
                    const auto segment = segments.find(lift.Id);
                    if (segment == segments.end())
                        continue;
                    const auto bottom = world.Nodes.find(segment->second.From);
                    const auto top = world.Nodes.find(segment->second.To);
                    if (bottom == world.Nodes.end() || top == world.Nodes.end())
                        continue;
                    Line line;
                    line.Bottom = bottom->second;
                    line.Top = top->second;
                    line.From = segment->second.From;
                    line.To = segment->second.To;
                    const ContentDefinition* type = content ? content->Find(lift.Type.ToView()) : nullptr;
                    const auto machine = type ? Lifts::MachineOf(*type) : std::nullopt;
                    line.Aerial = machine && machine->Aerial;
                    if (machine)
                    {
                        // The stations as drawn, or a plain pair for a lift without a record.
                        constexpr f32 plainHalfGauge = 1.5f;
                        const auto record = world.Cableways.Records.find(lift.Id);
                        const auto drawn = record == world.Cableways.Records.end() ? world.Cableways.Lines.end() : world.Cableways.Lines.find(record->second);
                        const LiftVisuals::Line* built = drawn == world.Cableways.Lines.end() ? nullptr : &drawn->second;
                        line.Queue = LiftBoarding::PlanValley(*machine, plainHalfGauge, 0.0f, false);
                        const auto summit = built ? built->Top : LiftBoarding::PlanSummit(*machine, plainHalfGauge, false);
                        glm::vec2 forward(line.Top.x - line.Bottom.x, line.Top.z - line.Bottom.z);
                        forward = glm::length(forward) > 1e-3f ? glm::normalize(forward) : glm::vec2(0.0f, 1.0f);
                        const auto beside = [&](u64 node, const glm::vec3& at, i32 end)
                        {
                            auto& place = world.Places[node];
                            if (built && place.Record == 0)
                            {
                                place.Record = record->second;
                                place.End = end;
                                place.ByLift = end == 1;
                            }
                            else
                                place.ByLift = false;
                            if (end == 0)
                                LiftBoarding::AddAreas(built ? built->Bottom : line.Queue, { at.x, at.z }, forward, place.Areas);
                            else
                                LiftBoarding::AddAreas(summit, { at.x, at.z }, forward, place.Areas);
                        };
                        beside(line.From, line.Bottom, 0);
                        beside(line.To, line.Top, 1);
                    }
                    line.RideSeconds = machine ? Lifts::RideSeconds(*machine, lift.LengthMetres) : segment->second.TravelSeconds;
                    // The ground under the line, from the terrain when it agrees
                    // with both stations (the runs that meet them were sampled
                    // from it); otherwise the straight line between the stations.
                    const auto groundAt = [&](const glm::vec3& at)
                    { return site ? Construction::ReadGroundHeight(scene, *site, { at.x, at.z }) : std::nullopt; };
                    const auto bottomGround = groundAt(line.Bottom);
                    const auto topGround = groundAt(line.Top);
                    const bool terrain = bottomGround && topGround && std::abs(*bottomGround - line.Bottom.y) <= kStationAgreement &&
                                         std::abs(*topGround - line.Top.y) <= kStationAgreement;
                    line.Ground.Reserve(kGroundPoints);
                    for (u32 i = 0; i < kGroundPoints; ++i)
                    {
                        const f32 f = static_cast<f32>(i) / static_cast<f32>(kGroundPoints - 1);
                        const glm::vec3 at = glm::mix(line.Bottom, line.Top, f);
                        const auto ground = terrain ? groundAt(at) : std::nullopt;
                        line.Ground.Add(ground ? *ground : at.y);
                    }
                    // Behind the bottom station, where the queue stands: the
                    // terrain, or the line's own gradient carried on downhill.
                    glm::vec3 back = line.Bottom - line.Top;
                    const f32 run = glm::length(glm::vec2(back.x, back.z));
                    const glm::vec3 behind = run > 1e-3f ? glm::vec3(back.x, 0.0f, back.z) / run : glm::vec3(0.0f, 0.0f, -1.0f);
                    const f32 grade = run > 1e-3f ? back.y / run : 0.0f;
                    line.QueueGround.Reserve(kQueueGroundPoints);
                    for (u32 i = 0; i < kQueueGroundPoints; ++i)
                    {
                        const f32 distance = kQueueGroundStep * static_cast<f32>(i);
                        const glm::vec3 at = line.Bottom + behind * distance;
                        const auto ground = terrain ? groundAt(at) : std::nullopt;
                        line.QueueGround.Add(ground ? *ground : line.Bottom.y + grade * distance);
                    }
                    world.Lifts.emplace(lift.Id, std::move(line));
                }
                // Where a run ends, guests also set off who came by it.
                for (const auto& [id, path] : world.Runs)
                {
                    if (const auto place = world.Places.find(path.To); place != world.Places.end())
                        place->second.ByLift = false;
                }
            }
        }
        const auto* clock = Clock::Find(scene);
        world.TickSeconds = clock ? static_cast<f64>(Clock::ConfigOf(*clock).TickSeconds) : 0.0;

        world.Riders.Reset();
        if (lifts)
        {
            for (const auto& lift : lifts->Operated)
            {
                for (u32 i = lift.QueueHead; i < static_cast<u32>(lift.Queue.Num()); ++i)
                {
                    const auto& rider = lift.Queue[static_cast<i32>(i)];
                    if (rider.Id & Lifts::kGuestRiderBit)
                        world.Riders.Add({ rider.Id, lift.Id, i - lift.QueueHead, 0, 0.0f, false, lift.BoardedToday + (i - lift.QueueHead) });
                }
                // Riders who arrive together share a carrier (a T-bar's two, a double
                // chair's pair): seat them side by side across the line.
                for (u32 i = lift.LineHead; i < static_cast<u32>(lift.Line.Num());)
                {
                    u32 end = i + 1;
                    while (end < static_cast<u32>(lift.Line.Num()) && lift.Line[static_cast<i32>(end)].Since == lift.Line[static_cast<i32>(i)].Since)
                        ++end;
                    const f32 seats = static_cast<f32>(end - i);
                    for (u32 k = i; k < end; ++k)
                    {
                        const auto& rider = lift.Line[static_cast<i32>(k)];
                        const f32 across = kSeatSpacing * (static_cast<f32>(k - i) - 0.5f * (seats - 1.0f));
                        if (rider.Id & Lifts::kGuestRiderBit)
                            world.Riders.Add({ rider.Id, lift.Id, k - lift.LineHead, rider.Since, across, true });
                    }
                    i = end;
                }
            }
            RiderPlace* first = world.Riders.GetData();
            std::sort(first, first + world.Riders.Num(), [](const RiderPlace& a, const RiderPlace& b)
                      { return a.Rider < b.Rider; });
        }
    }

    f64 PresentationSeconds(const Scene& scene)
    {
        const auto* clock = Clock::Find(scene);
        if (!clock)
            return 0.0;
        // The owed part of a tick counts paused too: a pause keeps it, so the
        // crowd does not step back when the player pauses.
        const u64 tickMicros = static_cast<u64>(Clock::ConfigOf(*clock).TickSeconds) * 1'000'000ull;
        const f64 owed = static_cast<f64>(std::min(clock->Pacing.OwedMicroseconds, tickMicros)) / 1'000'000.0;
        return static_cast<f64>(clock->State.Now) + owed;
    }

    bool MapGuest(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, Proxy& out)
    {
        out = Proxy{};
        out.Body = static_cast<u8>(Mix(guest.Id) % kBodyCount);
        switch (guest.Act)
        {
            case Guests::Activity::Deciding:
            {
                const auto stand = StandBeside(world, guest.Where, guest.Id);
                if (!stand)
                    return false;
                Standing(stand->Position, stand->Yaw, animation, guest.Id, out);
                return true;
            }
            case Guests::Activity::Skiing:
                return MapSkiing(guest, world, now, animation, out);
            case Guests::Activity::WithLift:
                return MapWithLift(guest, world, now, animation, out);
            case Guests::Activity::Resting:  // inside a restaurant or hut
            case Guests::Activity::Departed: // gone home
                return false;
        }
        return false;
    }

    InstanceData ToMember(const Proxy& proxy, u64 stableId, const glm::vec3& rebasedOrigin, const BodyClips& clips, const glm::mat4* previous)
    {
        InstanceData member;
        // A turn about +Y and a translation, written out: rotate(), inverse() and
        // transpose() of a general matrix cost more than the rest of a member.
        const f32 c = std::cos(proxy.Yaw), sn = std::sin(proxy.Yaw);
        const glm::vec3 t = proxy.Position - rebasedOrigin;
        const glm::mat4 transform(glm::vec4(c, 0.0f, -sn, 0.0f), glm::vec4(0.0f, 1.0f, 0.0f, 0.0f), glm::vec4(sn, 0.0f, c, 0.0f),
                                  glm::vec4(t, 1.0f));
        member.Transform = transform;
        // transpose(inverse(T)) of a rigid T: the same rotation, and -(R^T t) in the bottom row.
        member.Normal = glm::mat4(glm::vec4(c, 0.0f, -sn, -(c * t.x - sn * t.z)), glm::vec4(0.0f, 1.0f, 0.0f, -t.y),
                                  glm::vec4(sn, 0.0f, c, -(sn * t.x + c * t.z)), glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
        if (std::abs(proxy.Roll) > 1e-7f)
        {
            member.Transform = glm::rotate(transform, proxy.Roll, glm::vec3(0, 0, 1));
            member.Normal = glm::transpose(glm::inverse(member.Transform));
        }
        member.PrevTransform = previous ? *previous : member.Transform;
        member.StableID = stableId;
        const auto pose = static_cast<u32>(proxy.Pose);
        member.SetCrowdClipIndex(clips.Index[pose]);
        if (proxy.Hold >= 0.0f)
            member.Custom = proxy.Hold;
        else
        {
            const f32 cycles = proxy.Seconds / std::max(clips.Duration[pose], 1e-3f);
            member.Custom = cycles - std::floor(cycles);
        }
        return member;
    }

    u32 BuildMembers(const Scene& scene, const ProxyWorld& world, f64 now, f32 animation,
                     const std::array<BodyClips, kBodyCount>& clips, const Frame& previous, Frame& out)
    {
        for (auto& members : out.Members)
            members.Reset();
        const auto* guests = Guests::Find(scene);
        if (!guests)
            return 0;
        // Absolute world metres to the renderer's rebased frame.
        const glm::vec3 origin = scene.RebasedToAbsolute(glm::vec3(0.0f));
        std::array<i32, kBodyCount> cursor{};
        u32 drawn = 0;
        Proxy proxy;
        for (const auto& guest : guests->Present)
        {
            if (!MapGuest(guest, world, now, animation, proxy))
                continue;
            const u32 body = proxy.Body;
            const u64 stable = guest.Id & ~Lifts::kGuestRiderBit;
            // Last frame's members are in the same (serial) order: walk them.
            const auto& before = previous.Members[body];
            i32& at = cursor[body];
            while (at < before.Num() && before[at].StableID < stable)
                ++at;
            const glm::mat4* last = at < before.Num() && before[at].StableID == stable ? &before[at].Transform : nullptr;
            out.Members[body].Add(ToMember(proxy, stable, origin, clips[body], last));
            ++drawn;
        }
        // The people at work: after every guest, by their lift, so the walk above holds for them too.
        auto& crew = out.Members[kAttendantBody];
        const i32 guestsOfBody = crew.Num();
        const auto& before = previous.Members[kAttendantBody];
        for (const auto& attendant : world.Cableways.Attendants)
        {
            proxy = Proxy{};
            proxy.Position = attendant.Position;
            proxy.Yaw = attendant.Yaw;
            proxy.Pose = Clip::Attendant;
            proxy.Hold = std::clamp(attendant.Share, 0.0f, kLastPhase);
            proxy.Body = kAttendantBody;
            const u64 stable = kAttendantIds | (attendant.Lift & (kAttendantIds - 1));
            const glm::mat4* last = nullptr;
            for (i32 i = before.Num() - 1; i >= 0 && before[i].StableID >= kAttendantIds; --i)
            {
                if (before[i].StableID == stable)
                    last = &before[i].Transform;
            }
            crew.Add(ToMember(proxy, stable, origin, clips[kAttendantBody], last));
        }
        std::sort(crew.GetData() + guestsOfBody, crew.GetData() + crew.Num(), [](const InstanceData& a, const InstanceData& b)
                  { return a.StableID < b.StableID; });
        return drawn;
    }

    void CreateRenderOwners(Scene& scene, std::array<UUID, kBodyCount>& owners, std::array<BodyClips, kBodyCount>& clips)
    {
        CrowdState state;
        CreateOwners(scene, state, true);
        owners = state.Owners;
        clips = state.Clips;
    }

    void Present(Scene& scene, f32 realSeconds, bool loadModels)
    {
        CrowdState* found = nullptr;
        {
            auto roots = scene.GetAllEntitiesWith<CrowdState>();
            if (roots.begin() != roots.end())
                found = &roots.get<CrowdState>(*roots.begin());
        }
        if (!found)
        {
            // Empty lifts run even before the first guest arrives.
            if (!Guests::Find(scene) && !Lifts::Find(scene) && !Construction::Find(scene))
                return;
            Entity root = scene.CreateEntity("Kestrel Guest Crowd");
            scene.MarkRuntimeOwned(root);
            found = &root.AddComponent<CrowdState>();
        }
        auto& state = *found;
        if (!state.Created && Guests::Find(scene))
            CreateOwners(scene, state, loadModels);

        // Real seconds since the last presentation: measured here when the
        // caller passes a negative value (the frame hook, which the render
        // throttle skips), capped so a hitch does not fling the crowd ahead.
        const auto wall = std::chrono::steady_clock::now();
        if (realSeconds < 0.0f)
        {
            const f64 measured = state.LastWall.time_since_epoch().count() == 0 ? 0.0 : std::chrono::duration<f64>(wall - state.LastWall).count();
            realSeconds = static_cast<f32>(std::clamp(measured, 0.0, 0.25));
        }
        state.LastWall = wall;
        if (!std::isfinite(realSeconds) || realSeconds < 0.0f)
            realSeconds = 0.0f;

        const auto* clock = Clock::Find(scene);
        // The clips play while the world runs: not while the game's clock or the
        // scene (the editor's pause) stands still.
        const bool running = clock && (clock->Pacing.Advancing || clock->Pacing.Speed > 0) && !scene.IsPaused();
        if (running)
            state.Animation += realSeconds;

        // The displayed instant moves every frame, not only when a step runs:
        // the clock's instant at the last step, carried on at the player's speed,
        // never past the next tick (the next step brings the real one).
        // Simulated seconds accumulate at the speed of the frame they pass in, so
        // a pause freezes the crowd where it is and a speed change does not
        // rescale what it has already shown.
        const f64 base = PresentationSeconds(scene);
        const u64 baseNow = clock ? clock->State.Now : 0;
        const u64 baseOwed = clock ? clock->Pacing.OwedMicroseconds : 0;
        if (baseNow != state.BaseNow || baseOwed != state.BaseOwed)
        {
            // A step moved the base on: keep the instant already shown when the
            // new base is still behind it. A base that moved back (a load, a
            // reset) or past it starts afresh.
            const bool forward = state.Base >= 0.0 && base >= state.Base;
            state.Carried = forward && state.Displayed > base ? state.Displayed - base : 0.0;
            state.BaseNow = baseNow;
            state.BaseOwed = baseOwed;
            state.Base = base;
        }
        else if (running && !clock->Pacing.Advancing)
            state.Carried += static_cast<f64>(realSeconds) * static_cast<f64>(Clock::RateOf(*clock, clock->Pacing.Speed));
        f64 displayed = base;
        if (clock && state.Carried > 0.0)
        {
            const f64 limit = static_cast<f64>(clock->State.Now) + static_cast<f64>(Clock::ConfigOf(*clock).TickSeconds);
            displayed = std::min(base + state.Carried, limit);
        }
        state.Displayed = displayed;

        LiftVisuals::Present(scene, state.World.Cableways, displayed, loadModels);
        if (!state.Created)
            return;
        Refresh(scene, state.World);

        std::array<InstancedMeshComponent*, kBodyCount> owners{};
        Frame previous;
        for (u32 body = 0; body < kBodyCount; ++body)
        {
            auto owner = scene.TryGetEntityWithUUID(state.Owners[body]);
            if (!owner || !owner->HasComponent<InstancedMeshComponent>())
                continue;
            owners[body] = &owner->GetComponent<InstancedMeshComponent>();
            // Last frame's members, moved out and back below: no copy.
            previous.Members[body] = std::move(owners[body]->Instances);
        }
        (void)BuildMembers(scene, state.World, displayed, static_cast<f32>(std::fmod(state.Animation, 86'400.0)),
                           state.Clips, previous, state.Scratch);
        for (u32 body = 0; body < kBodyCount; ++body)
        {
            if (!owners[body])
                continue;
            // Reuse last frame's storage so the instance buffer keeps its address
            // while the population stays within its capacity.
            auto& target = previous.Members[body];
            const auto& source = state.Scratch.Members[body];
            target.SetNum(source.Num(), EAllowShrinking::No);
            if (source.Num() > 0)
                std::memcpy(target.GetData(), source.GetData(), sizeof(InstanceData) * static_cast<sizet>(source.Num()));
            owners[body]->Instances = std::move(target);
        }
    }

    const LiftVisuals::World* LiftFrame(const Scene& scene)
    {
        const auto roots = scene.GetAllEntitiesWith<CrowdState>();
        if (roots.begin() == roots.end())
            return nullptr;
        return &roots.get<CrowdState>(*roots.begin()).World.Cableways;
    }

    std::array<std::span<const InstanceData>, kBodyCount> Members(const Scene& scene)
    {
        std::array<std::span<const InstanceData>, kBodyCount> out{};
        const auto roots = scene.GetAllEntitiesWith<CrowdState>();
        if (roots.begin() == roots.end())
            return out;
        const auto& state = roots.get<CrowdState>(*roots.begin());
        for (u32 body = 0; body < kBodyCount; ++body)
        {
            const auto owner = scene.TryGetEntityWithUUID(state.Owners[body]);
            if (owner && owner->HasComponent<InstancedMeshComponent>())
            {
                const auto& instances = owner->GetComponent<InstancedMeshComponent>().Instances;
                out[body] = { instances.GetData(), static_cast<sizet>(instances.Num()) };
            }
        }
        return out;
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetFramePresentation(&PresentFrame);
        // No scene names the bodies: the module opens them, so Build Game ships them.
        for (const std::string_view body : kBodyModels)
            registry.AddPackagedContent(std::string(body));
    }
} // namespace Kestrel::GuestCrowd
