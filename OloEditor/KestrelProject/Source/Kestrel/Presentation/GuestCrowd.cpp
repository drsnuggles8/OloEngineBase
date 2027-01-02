#include "OloEnginePCH.h"

#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Picture/PictureMode.h"
#include "Kestrel/Presentation/CameraObstacles.h"
#include "Kestrel/Playtest/KestrelStress.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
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
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>

namespace Kestrel::GuestCrowd
{
    // The presentation's own state, on its runtime-owned root entity. Not a
    // component of the module (never saved, digested or registered).
    struct CrowdState
    {
        ProxyWorld World;
        PisteMarks::World Marks;
        Signs::World Signposts;
        std::array<BodyClips, kMaxBodies> Clips{};
        std::array<OloEngine::UUID, kMaxBodies> Owners{}; // as many as there are bodies
        Frame Scratch;
        std::vector<Frame::Sidestep> SpareAside; // Scratch's of the frame before last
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
        // Whether the last frame was shown at the watch speed: choosing it is a cut,
        // and from then on everybody moves.
        bool Watched = false;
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
        constexpr f32 kTwoPi = 2.0f * std::numbers::pi_v<f32>;

        // ── Presentation tunables (look only; nothing here reaches the simulation) ──
        // Where across its lane a skier may be, as a share of the run's half width.
        constexpr f32 kLaneShare = 0.6f;
        constexpr f32 kEdgeShare = 0.9f;
        // The turn rhythm: a weave across the line of the run, as long and as wide as
        // the skier's turning clip was made for, a little different for everybody. The size
        // of a turn stays within these of the clip's: how far the skier leans still fits it.
        constexpr f32 kRhythmSpread = 0.14f;
        constexpr f32 kSmallestTurns = 0.9f;
        constexpr f32 kWidestTurns = 1.1f;
        // Pressed flatter than this share of its clip's line, the skier would lean for a bend that is not there.
        constexpr f32 kFlattestTurns = 0.6f;
        // Up to this far from the camera people stand on the ground as it is drawn, and from there on fades
        // to the runs' and stations' own heights.
        constexpr f32 kGroundNear = 130.0f;
        constexpr f32 kGroundFades = 30.0f;
        // Not everybody begins to turn at one place: over this stretch, or a whole cycle.
        constexpr f32 kFirstTurnSpread = 12.0f;
        // Seconds from riding straight to the turning pose, and the cycle of riding straight.
        constexpr f32 kJoinSeconds = 0.3f;
        constexpr f32 kStraightSeconds = 1.6f;
        // How far either side of a run's centre the terrain's cross slope is read.
        constexpr f32 kCrossProbeMetres = 2.0f;
        // An injured skier falls between these shares of its run.
        constexpr f32 kCrashFrom = 0.3f;
        constexpr f32 kCrashSpan = 0.4f;
        // A way to fall: its clip, how long that takes, and how long who falls slides on.
        struct Tumble
        {
            Clip Pose = Clip::Fall;
            f32 Seconds = 0.9f;
            f32 Slide = 1.2f;

            [[nodiscard]] constexpr f32 Lasts() const
            {
                return std::max(Seconds, Slide);
            }
        };
        // A beginner's, out of the snowplough; at speed, from kHeadlongSpeed; and everybody else's.
        constexpr Tumble kBeginnerFall{ Clip::FallBack, 1.7f, 0.9f };
        constexpr std::array kFastFalls{ Tumble{ Clip::FallForward, 1.7f, 1.6f }, Tumble{ Clip::FallTumble, 2.4f, 1.7f } };
        constexpr std::array kFalls{ Tumble{ Clip::Fall, 0.9f, 1.2f }, Tumble{ Clip::FallSlide, 3.6f, 2.9f },
                                     Tumble{ Clip::FallSpin, 2.6f, 1.8f }, Tumble{ Clip::FallLoseSki, 2.6f, 1.9f } };
        constexpr f32 kHeadlongSpeed = 7.0f;
        // The ski FallLoseSki leaves in the snow lies still there for who came at 5 m/s: slower, it
        // would slide back up the hill.
        constexpr f32 kLoseSkiSpeed = 5.0f;
        // A held phase stays short of 1: the sampler would wrap it to the start.
        constexpr f32 kLastPhase = 0.9995f;
        // A run begins and ends at the skier's own place by the node, joined to the
        // run's line over this stretch, and gets up to speed and stops over kRunStartSeconds.
        constexpr f32 kJoinRunMetres = 18.0f;
        constexpr f32 kTurnToRunMetres = 2.5f;
        // It stops with a swing over this stretch, and whoever then goes somewhere else turns round
        // in its first steps, or on the spot in this time.
        constexpr f32 kSwingMetres = 7.0f;
        constexpr f32 kTurnOnFootMetres = 2.5f;
        constexpr f64 kTurnOnFootSeconds = 2.4;
        // Over this share of it nearest its own place it stands upright on its skis,
        // and goes from standing to gliding or back.
        constexpr f32 kUprightShare = 0.4f;
        // Going on from one run to the next without a stop, it turns into the new one
        // over this stretch, and passes the junction this near to its middle.
        constexpr f32 kTurnThroughMetres = 6.0f;
        constexpr f32 kBendMetres = 12.0f; // and rounds the corner over this much of either
        constexpr f32 kPassMetres = 1.5f;
        // The room a walker with skis takes: the widest.
        constexpr f32 kWalkerRoom = 1.3f;
        // Watched, a run starts and ends no further than this from its own end: a place
        // further away (the back of a long queue) is walked to. Added to the last metres
        // of a short run, 40 m aside would be faster than anybody skis.
        constexpr f32 kEndReachMetres = 6.0f;
        // How far ahead the queues are worked out at the watch speed: a guest on the
        // last stretch of its run is on its way to its place in one.
        // As far as the longest walk to one: where its end will be is known when somebody sets out.
        constexpr f64 kWatchForecastSeconds = 65.0;
        constexpr f32 kRunStartSeconds = 5.0f;
        constexpr f32 kRunStartShare = 0.15f; // of a short run, at most
        // Metres a second over the snow that turns and the ramps of a short run may add up to:
        // a fast skier's turns get flatter. A run that is simulated faster is shown so.
        constexpr f32 kFastestSkiing = 14.5f;
        // The stretch in which who skis on makes up for not stopping: less than a tick.
        constexpr f32 kSkisOnSeconds = 30.0f;
        // Guests who set off in one tick leave over a few seconds, not at once.
        constexpr f32 kSetOffSpread = 5.0f;
        // Going over to the queue, metres a second and the seconds it may take.
        constexpr f32 kJoinSpeed = 1.8f;
        constexpr f32 kStepMetres = LiftBoarding::kStride;
        // On average, over the way to the queue: faster than that is three steps a second.
        constexpr f32 kFastestWalk = 2.6f;
        constexpr f32 kJoinLeast = 2.0f;
        constexpr f32 kJoinMost = 6.0f;
        // How long the clips of sitting in a chair and of being drawn up are.
        constexpr f64 kChairSeconds = 2.4;
        constexpr f64 kTBarSeconds = 2.0;
        // Being there this long before its carrier, or if that comes sooner, the least
        // seconds it takes. Glide is this much faster in the middle than on average.
        constexpr f32 kJoinSpare = 1.6f;
        constexpr f32 kJoinQuick = 0.3f;
        constexpr f32 kJoinPeak = LiftBoarding::kSteadyPeak;
        // A rescuer stands this far beside the casualty, and skis this far ahead of the sled, where it
        // gets to in the sled's first metres. Patrollers stand by this far from their node.
        // Beside is clear of the poles of whoever lies there: Lie reaches 1.9 m to that side (test_skier.py holds it to 2.0).
        constexpr f32 kBesideMetres = 2.6f;
        constexpr f32 kAheadMetres = 2.0f; // its grips, 1.78 m ahead, and HANDLES in people_motion.py behind who holds them
        constexpr f32 kSledStarts = 8.0f;
        constexpr f32 kPatrolRing = 6.0f;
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
            // Turned gradually from corner to corner: whoever skis metres beside the middle
            // would jump where two stretches meet.
            const glm::vec3 delta = path.Direction.Num() == count ? glm::mix(path.Direction[previous], path.Direction[next], f)
                                                                  : path.Points[next] - path.Points[previous];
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

        // The place in a queue of somebody who joins it at second `since`.
        [[nodiscard]] const RiderPlace* FindJoining(const ProxyWorld& world, u64 rider, u64 since)
        {
            const RiderPlace* first = world.Joining.GetData();
            const RiderPlace* last = first + world.Joining.Num();
            const RiderPlace* it = std::lower_bound(first, last, std::pair{ rider, since }, [](const RiderPlace& place, const std::pair<u64, u64>& key)
                                                    { return std::pair{ place.Rider, place.Since } < key; });
            return it != last && it->Rider == rider && it->Since == since ? it : nullptr;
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

        // The snow's normal in the queue of a lift that is not drawn.
        [[nodiscard]] glm::vec3 QueueNormalAt(const Line& line, const glm::vec3& forward, f32 distance)
        {
            const f32 rise = (QueueGroundAt(line, distance - 1.0f) - QueueGroundAt(line, distance + 1.0f)) * 0.5f;
            return glm::normalize(glm::vec3(-forward.x * rise, 1.0f, -forward.z * rise));
        }

        void Standing(const glm::vec3& at, f32 yaw, f32 animation, u64 id, Proxy& out)
        {
            out.Position = at;
            out.Yaw = yaw;
            out.Pose = Clip::Queue;
            out.Hold = -1.0f; // running freely, whatever it did before
            out.Seconds = animation + 10.0f * Unit(id, 3);
        }

        // A guest's own place by a node, on the snow of the station there.
        struct Stand
        {
            glm::vec3 Position{ 0.0f };
            f32 Yaw = 0.0f;
        };

        // The snow round a station or a junction: how high it is, and how it lies.
        struct SnowField
        {
            const LiftVisuals::GroundGrid* Grid = nullptr;
            glm::vec3 Origin{ 0.0f };
            f32 Yaw = 0.0f;
            f32 Raise = 0.0f; // metres on top of the grid's heights

            [[nodiscard]] glm::vec2 Local(const glm::vec3& at) const
            {
                const glm::vec2 offset(at.x - Origin.x, at.z - Origin.z);
                const f32 c = std::cos(Yaw), s = std::sin(Yaw);
                return { offset.x * c - offset.y * s, offset.x * s + offset.y * c };
            }
            [[nodiscard]] f32 Height(const glm::vec3& at) const
            {
                if (!Grid)
                    return Origin.y;
                // A little way past its edge the snow goes on as it lies there.
                const glm::vec2 local = Local(at), inside = Grid->Within(local);
                return Grid->At(inside) + glm::dot(Grid->RiseAt(inside), glm::clamp(local - inside, -10.0f, 10.0f)) + Raise;
            }
            [[nodiscard]] glm::vec3 Normal(const glm::vec3& at) const
            {
                if (!Grid)
                    return { 0.0f, 1.0f, 0.0f };
                const glm::vec2 rise = Grid->RiseAt(Local(at));
                const f32 c = std::cos(Yaw), s = std::sin(Yaw);
                return glm::normalize(glm::vec3(-(rise.x * c + rise.y * s), 1.0f, -(rise.y * c - rise.x * s)));
            }
        };

        [[nodiscard]] SnowField SnowOf(const LiftVisuals::Line& line, u32 end)
        {
            const auto& station = line.Stations[end];
            return { station.Ground.Heights.IsEmpty() ? nullptr : &station.Ground, station.Origin, line.Yaw, 0.0f };
        }

        [[nodiscard]] SnowField SnowBy(const ProxyWorld& world, u64 node)
        {
            const auto found = world.Places.find(node);
            const auto line = found == world.Places.end() ? world.Cableways.Lines.end() : world.Cableways.Lines.find(found->second.Record);
            if (line != world.Cableways.Lines.end())
                return SnowOf(line->second, found->second.End);
            const auto at = world.Nodes.find(node);
            const glm::vec3 origin = at == world.Nodes.end() ? glm::vec3(0.0f) : at->second;
            const auto grid = world.Snow.find(node);
            if (grid == world.Snow.end())
                return { nullptr, origin, 0.0f, 0.0f };
            // By the runs' own height at the node.
            return { &grid->second, origin, 0.0f, origin.y - grid->second.At({ 0.0f, 0.0f }) };
        }

        // Somebody who stands about or steps along: the skis on the snow, the body upright.
        void OnSnow(const glm::vec3& normal, Proxy& out)
        {
            out.Ground = normal;
            out.Upright = 1.0f;
            out.Snow = 1.0f;
        }

        // How far somebody stands on the ground itself where a ramp or a deck is `floor` of the way up:
        // not at all as soon as there is anything under them.
        [[nodiscard]] f32 GroundShare(f32 floor)
        {
            return 1.0f - std::min(20.0f * floor, 1.0f);
        }

        // The furthest a skier swings round to stop, and from the way people come to a node the
        // furthest anybody there stands turned.
        constexpr f32 kMostTurned = 1.4f;

        // `yaw`, or as near to it as somebody can swing who comes to that node.
        [[nodiscard]] f32 WithinTurn(const ProxyWorld& world, u64 node, f32 yaw)
        {
            const auto way = world.Ways.find(node);
            if (way == world.Ways.end())
                return yaw;
            const f32 came = std::atan2(way->second.x, way->second.y);
            return came + std::clamp(std::remainder(yaw - came, 6.2831853f), -kMostTurned, kMostTurned);
        }

        [[nodiscard]] std::span<const LiftBoarding::Area> AreasBy(const ProxyWorld& world, u64 node)
        {
            const auto found = world.Places.find(node);
            return found == world.Places.end() ? std::span<const LiftBoarding::Area>{}
                                               : std::span(found->second.Areas.GetData(), static_cast<sizet>(found->second.Areas.Num()));
        }

        [[nodiscard]] std::span<const LiftBoarding::KeepOut> KeepOutBy(const ProxyWorld& world, u64 node)
        {
            const auto found = world.Places.find(node);
            if (found != world.Places.end())
                return { found->second.KeepOut.GetData(), static_cast<sizet>(found->second.KeepOut.Num()) };
            const auto plain = world.Junctions.find(node);
            return plain == world.Junctions.end() ? std::span<const LiftBoarding::KeepOut>{}
                                                  : std::span(plain->second.GetData(), static_cast<sizet>(plain->second.Num()));
        }

        // By a station: where people who ski there stop, short of everything built and of the queue, on the side they
        // come from (#2377). Nothing by a plain node.
        [[nodiscard]] std::optional<glm::vec2> StopBefore(const ProxyWorld& world, u64 node)
        {
            const auto place = world.Places.find(node);
            return place == world.Places.end() || !world.Nodes.contains(node) ? std::nullopt : place->second.Stop;
        }

        // A guest of its own stops a little beside the others.
        [[nodiscard]] std::optional<glm::vec2> FindStop(const ProxyWorld& world, u64 node, u64 guest)
        {
            const auto place = world.Places.find(node);
            const auto at = world.Nodes.find(node);
            if (place == world.Places.end() || !place->second.Stop || at == world.Nodes.end())
                return std::nullopt;
            const glm::vec2 stop = *place->second.Stop;
            const glm::vec2 out = stop - glm::vec2(at->second.x, at->second.z);
            const glm::vec2 away = glm::length(out) > 1e-3f ? glm::normalize(out) : glm::vec2(0.0f, 1.0f);
            const auto keepOut = KeepOutBy(world, node);
            // Room for several who come at once; less of it where something is in the way.
            for (const f32 share : { 1.0f, 0.6f, 0.3f })
            {
                const glm::vec2 own = stop + share * (6.0f * (Unit(guest, 16) - 0.5f) * glm::vec2(away.y, -away.x) + 4.5f * Unit(guest, 17) * away);
                const bool onRoadOrPiste = std::ranges::any_of(keepOut, [&](const LiftBoarding::KeepOut& k)
                                                               { return k.Contains(own, 0.6f); });
                if (!onRoadOrPiste && std::ranges::none_of(AreasBy(world, node), [&](const LiftBoarding::Area& area)
                                                           { return area.Contains(own) || (!area.Contains(stop) && area.Crosses(stop, own)); }))
                    return own;
            }
            return stop;
        }

        // The place of a guest among those who take a break at the top of a lift (#2358): in a company of two to four side
        // by side, or alone, beside where the run begins. It joins people who stand there if they have room for one more.
        // Nothing where there is no room for that.
        [[nodiscard]] const Companies::Seat* SeatInCompany(const ProxyWorld& world, u64 node, u64 guest)
        {
            if (world.Standing.empty())
                return nullptr; // a world made by hand: everybody has a place of its own
            const auto place = world.Places.find(node);
            const auto way = world.Ways.find(node);
            const auto at = world.Nodes.find(node);
            if (place == world.Places.end() || place->second.End != 1 || way == world.Ways.end() || at == world.Nodes.end() || glm::length(way->second) < 0.1f)
                return nullptr;
            auto& book = world.Together;
            if (const auto known = book.Seats.find(guest); known != book.Seats.end() && known->second.Node == node)
                return known->second.Company ? &known->second : nullptr;
            auto& here = book.ByNode[node];
            Companies::Seat seat{ node, 0, 0, glm::vec2(0.0f) };
            const auto take = [&](Companies::Company& company)
            {
                for (u32 i = 0; i < company.Size; ++i)
                {
                    if (company.Members[i] == 0)
                    {
                        company.Members[i] = guest;
                        seat.Company = company.Id;
                        seat.Index = i;
                        seat.Heart = company.Heart;
                        return true;
                    }
                }
                return false;
            };
            const auto empty = [](const Companies::Company& company)
            { return std::ranges::all_of(company.Members, [](u64 member)
                                         { return member == 0; }); };
            for (auto& company : here)
            {
                if (!empty(company) && take(company))
                    return &(book.Seats[guest] = seat);
            }
            const glm::vec2 centre(at->second.x, at->second.z), ahead = glm::normalize(way->second), left(ahead.y, -ahead.x);
            const auto areas = AreasBy(world, node);
            const auto keepOut = KeepOutBy(world, node);
            constexpr f32 kRoom = 2.2f; // round the middle of a company, for four side by side
            std::erase_if(here, empty);
            for (u32 attempt = 0; attempt < 24; ++attempt)
            {
                const u64 draw = 80 + 4ull * attempt;
                const f32 side = Unit(guest, draw) < 0.5f ? 1.0f : -1.0f;
                const glm::vec2 heart = centre + glm::mix(3.0f, 20.0f, Unit(guest, draw + 1)) * ahead + side * glm::mix(5.5f, 16.0f, Unit(guest, draw + 2)) * left;
                if (std::ranges::any_of(areas, [&](const LiftBoarding::Area& area)
                                        { return area.Crosses(heart, heart, kRoom); }) ||
                    std::ranges::any_of(keepOut, [&](const LiftBoarding::KeepOut& one)
                                        { return one.Contains(heart, kRoom); }) ||
                    std::ranges::any_of(here, [&](const Companies::Company& other)
                                        { return glm::distance(other.Heart, heart) < 2.0f * kRoom; }))
                    continue;
                const f32 size = Unit(guest, 79);
                Companies::Company company{ ++book.Last, heart, size < 0.25f ? 1u : size < 0.5f ? 2u
                                                                                : size < 0.8f   ? 3u
                                                                                                : 4u,
                                            {} };
                (void)take(company);
                here.push_back(company);
                break;
            }
            const auto& kept = book.Seats[guest] = seat;
            return kept.Company ? &kept : nullptr;
        }

        // Where what is known of `guest` at `node` is kept, or belongs: one of two places, so that two of them that share one do
        // not drive each other out in every frame. Null for a world made by hand.
        [[nodiscard]] Settled* SlotOf(const ProxyWorld& world, u64 node, u64 guest)
        {
            if (world.Standing.empty())
                return nullptr;
            const sizet first = Mix(guest ^ Mix(node)) & (world.Standing.size() - 1);
            Settled &one = world.Standing[first], &other = world.Standing[first ^ 1u];
            if (one.Known && one.Node == node && one.Guest == guest)
                return &one;
            return (other.Known && other.Node == node && other.Guest == guest) || (one.Known && !other.Known) ? &other : &one;
        }

        // Who has skied off, or gone home, leaves room in its company for the next. Its own seat stays known for as long
        // as it is here: the run it is on began there.
        void LeaveCompanies(const KestrelGuestsComponent* guests, u64 now, ProxyWorld& world)
        {
            auto& book = world.Together;
            if (book.Seats.empty() || world.Standing.empty() || book.ReadAt == now)
                return;
            book.ReadAt = now;
            const auto find = [&](u64 id) -> const Guests::Guest*
            {
                if (!guests)
                    return nullptr;
                const auto known = std::ranges::lower_bound(guests->Present, id, {}, &Guests::Guest::Id);
                return known != guests->Present.end() && known->Id == id ? &*known : nullptr;
            };
            for (auto& [node, companies] : book.ByNode)
            {
                for (auto& company : companies)
                {
                    for (u64& member : company.Members)
                    {
                        const auto* guest = member ? find(member) : nullptr;
                        // Still on its way up or out of the lift, or standing there.
                        if (guest && (guest->Act == Guests::Activity::WithLift || (guest->Act == Guests::Activity::Deciding && guest->Where == node)))
                            continue;
                        member = 0;
                    }
                }
            }
            std::erase_if(book.Seats, [&](auto& entry)
                          {
                auto& [id, seat] = entry;
                const auto* guest = find(id);
                if (guest && guest->Act == Guests::Activity::Skiing)
                    seat.Left = true;
                // On its way up again it looks for company anew.
                if (guest && !(seat.Left && guest->Act == Guests::Activity::WithLift))
                    return false;
                if (Settled* kept = SlotOf(world, seat.Node, id); kept->Guest == id && kept->Node == seat.Node)
                    kept->Known = false;
                return true; });
        }

        // What it returns is good until the next call. `own` holds it where the world keeps nothing.
        [[nodiscard]] const Settled& Settle(const ProxyWorld& world, u64 node, u64 guest, Settled& own)
        {
            Settled& out = world.Standing.empty() ? own : *SlotOf(world, node, guest);
            if (out.Known && out.Node == node && out.Guest == guest)
                return out;
            out = { .Node = node, .Guest = guest, .Known = true, .Stop = FindStop(world, node, guest) };
            if (const auto* seat = SeatInCompany(world, node, guest))
            {
                out.Company = *seat;
                return out;
            }
            const auto at = world.Nodes.find(node);
            const glm::vec3 centre = at == world.Nodes.end() ? glm::vec3(0.0f) : at->second;
            // In sight of where people stop there: nobody has to go through anything to get to it.
            const auto stop = StopBefore(world, node);
            const std::array comes{ stop.value_or(glm::vec2(0.0f)), out.Stop.value_or(glm::vec2(0.0f)) };
            const auto keepOut = KeepOutBy(world, node);
            out.Beside = LiftBoarding::PlaceBeside(guest, { centre.x, centre.z }, AreasBy(world, node),
                                                   stop && out.Stop ? std::span<const glm::vec2>(comes) : std::span<const glm::vec2>{}, keepOut);
            return out;
        }

        [[nodiscard]] std::optional<glm::vec2> StopBefore(const ProxyWorld& world, u64 node, u64 guest)
        {
            Settled own;
            return world.Standing.empty() ? FindStop(world, node, guest) : Settle(world, node, guest, own).Stop;
        }

        [[nodiscard]] std::optional<Stand> StandBeside(const ProxyWorld& world, u64 node, u64 guest)
        {
            const auto at = world.Nodes.find(node);
            if (at == world.Nodes.end())
                return std::nullopt;
            const glm::vec3& centre = at->second;
            Settled own;
            const Settled& settled = Settle(world, node, guest, own);
            const auto* company = settled.Company.Company ? &settled.Company : nullptr;
            const auto place = company ? LiftBoarding::Place{ company->Heart - glm::vec2(centre.x, centre.z), 0.0f } : settled.Beside;
            Stand stand{ centre + glm::vec3(place.Offset.x, 0.0f, place.Offset.y), place.Yaw };
            const SnowField snow = SnowBy(world, node);
            stand.Position.y = snow.Height(stand.Position);
            if (const auto way = world.Ways.find(node); way != world.Ways.end())
            {
                // As it stopped: swung to one side of the way it came, on a slope across it. A company all to the same side.
                const u64 turned = company ? company->Company : guest;
                const f32 side = Unit(turned, 13) < 0.5f ? -1.0f : 1.0f;
                stand.Yaw = std::atan2(way->second.x, way->second.y) + side * glm::mix(0.8f, kMostTurned, Unit(turned, 14));
                const glm::vec3 normal = snow.Normal(stand.Position);
                if (glm::length(glm::vec2(normal.x, normal.z)) > 0.1f)
                {
                    const f32 across = std::atan2(normal.z, -normal.x);
                    const f32 off = std::remainder(stand.Yaw - across, std::numbers::pi_v<f32>); // from the nearer of the two ways across
                    stand.Yaw = WithinTurn(world, node, stand.Yaw - off + 0.3f * (Unit(turned, 15) - 0.5f));
                }
            }
            if (company)
            {
                // Side by side in a shallow bow, each turned a little to the others: they talk.
                constexpr std::array<f32, 4> kAbreast{ -0.55f, 0.55f, 1.65f, -1.65f };
                const f32 abreast = kAbreast[company->Index];
                const glm::vec2 forward(std::sin(stand.Yaw), std::cos(stand.Yaw));
                const f32 before = 0.18f * abreast * abreast + 0.3f * (Unit(guest, 77) - 0.5f);
                stand.Position.x += abreast * forward.y + before * forward.x;
                stand.Position.z += -abreast * forward.x + before * forward.y;
                stand.Position.y = snow.Height(stand.Position);
                stand.Yaw = std::remainder(stand.Yaw - 0.22f * abreast + 0.15f * (Unit(guest, 78) - 0.5f), kTwoPi);
            }
            return stand;
        }

        // The end of the tick in which a guest acted at second `at`: from then on it is
        // known. A tick's last second belongs to the next one. At the watch speed it is
        // known before.
        [[nodiscard]] f64 KnownFrom(const ProxyWorld& world, u64 at)
        {
            return world.TickSeconds > 0.0 && !world.Watching ? (std::floor(static_cast<f64>(at) / world.TickSeconds) + 1.0) * world.TickSeconds : static_cast<f64>(at);
        }

        // Upright on its skis from one place to another, `share` of the way there.
        void Glide(const SnowField& snow, const Stand& from, const Stand& to, f32 share, f32 animation, u64 id, Proxy& out)
        {
            const f32 w = LiftBoarding::Steadily(share);
            const glm::vec3 way = to.Position - from.Position;
            Standing(glm::mix(from.Position, to.Position, w), to.Yaw, animation, id, out);
            // Over the snow between them; both ends keep the height they have over a last step.
            const f32 length = glm::length(glm::vec2(way.x, way.z));
            out.Position.y = snow.Height(out.Position) + (from.Position.y - snow.Height(from.Position)) * (1.0f - Ease(w * std::max(length, 0.1f) / kStepMetres)) +
                             (to.Position.y - snow.Height(to.Position)) * (1.0f - Ease((1.0f - w) * std::max(length, 0.1f) / kStepMetres));
            OnSnow(snow.Normal(out.Position), out);
            if (glm::length(glm::vec2(way.x, way.z)) < 0.1f)
            {
                out.Yaw = MixAngle(from.Yaw, to.Yaw, w);
                return;
            }
            out.Yields = Ease(w * length / 1.5f) * Ease((1.0f - w) * length / 1.5f);
            // Turned into the way soon after it starts, and out of it at the end.
            out.Yaw = MixAngle(MixAngle(from.Yaw, YawOf(way), Ease(w / 0.2f)), to.Yaw, Ease((w - 0.8f) / 0.2f));
        }

        // A place by one of a lift's stations, 0 the valley's and 1 the top one, in that station's frame.
        [[nodiscard]] glm::vec2 InStation(const LiftVisuals::Line& line, const glm::vec3& at, u32 end = 0)
        {
            const glm::vec3 offset = at - line.Stations[end].Origin;
            const f32 c = std::cos(line.Yaw), s = std::sin(line.Yaw);
            return { offset.x * c - offset.z * s, offset.x * s + offset.z * c };
        }

        // Stepping along `way` by a lift's valley station, `lane` metres beside it, `share` of it done, over the
        // snow that is there: the straight line to the back of a queue leads through the hut,
        // and through the air where the queue stands on a hillside.
        void Walk(const LiftVisuals::Line& line, const LiftBoarding::Way& way, const Stand& from, const Stand& to, f32 share, f32 seconds, f32 lane, f32 ends, f32 floor, f32 animation, u64 id, Proxy& out)
        {
            const f32 w = LiftBoarding::Steadily(share);
            const f32 length = way.Length();
            const auto& station = line.Stations[0];
            auto stance = way.At(w * length);
            const f32 beside = lane * Ease(w * length / 3.0f) * Ease(((1.0f - w) * length - 1.5f) / 3.0f); // into its own file, not beside it
            stance.At.x += beside * std::cos(stance.Yaw);
            stance.At.z -= beside * std::sin(stance.Yaw);
            Standing(station.PointAt(stance, line.Yaw), to.Yaw, animation, id, out);
            out.Yields = Ease(w * length / 1.5f) * Ease((1.0f - w) * length / 1.5f);
            // Both ends keep the height they have (a run's end, a chair's deck), over a last step.
            const f32 rest = (1.0f - w) * length;
            OnSnow(station.NormalAt(stance, line.Yaw), out);
            const f32 leaves = (1.0f - w) * (1.0f - Ease(w * length / kStepMetres)), comes = w * (1.0f - Ease(rest / kStepMetres));
            out.Snow = GroundShare(floor * comes);
            out.Position.y += (from.Position.y - station.PointAt(way.At(0.0f), line.Yaw).y) * leaves +
                              (to.Position.y - station.PointAt(way.At(length), line.Yaw).y) * comes;
            out.Yaw = MixAngle(from.Yaw, line.Yaw + stance.Yaw, Ease(w * length / kTurnOnFootMetres));
            out.Yaw = MixAngle(out.Yaw, to.Yaw, Ease(1.0f - rest));
            if (length <= 0.5f)
            {
                // There already: round to where the queue looks, in steps on the spot.
                const f32 off = std::remainder(to.Yaw - from.Yaw, 6.2831853f);
                const f32 turned = std::min(share * std::max(seconds / static_cast<f32>(kTurnOnFootSeconds), 1.0f), 1.0f);
                out.Yaw = from.Yaw + off * Ease(turned);
                if (const f32 steps = turned * std::max(std::round(std::abs(off) / 0.8f), 1.0f); std::abs(off) > 0.2f && turned < 1.0f)
                {
                    out.Pose = Clip::Shuffle;
                    out.Hold = std::min(steps - std::floor(steps), kLastPhase);
                }
            }
            else if (length > kFastestWalk * seconds)
            {
                // In a hurry it skis over: off as from any stand, and to a stop.
                constexpr f32 starts = 0.2f;
                const f32 nearer = std::min(share, 1.0f - share) / starts;
                const f32 cycles = std::round((1.0f - 2.0f * starts) * seconds / kStraightSeconds);
                const f32 phase = cycles * (share - starts) / (1.0f - 2.0f * starts);
                out.Pose = nearer < 1.0f ? Clip::SetOff : Clip::Straight;
                out.Hold = std::min(nearer < 1.0f ? nearer : phase - std::floor(phase), kLastPhase);
                out.Upright = 1.0f - Ease(nearer);
            }
            else
            {
                // Whole steps, or as far into one as the row is that it comes into (`ends`).
                const f32 steps = w * (std::max(std::round(length / kStepMetres - ends), 1.0f) + ends);
                out.Pose = Clip::Shuffle;
                out.Hold = std::min(steps - std::floor(steps), kLastPhase);
            }
        }

        void Pose(const LiftBoarding::Moment& moment, f32 animation, u64 id, Proxy& out)
        {
            out.Seconds = animation + 10.0f * Unit(id, 3);
            out.Hold = std::clamp(moment.Share, 0.0f, kLastPhase);
            switch (moment.Look)
            {
                case LiftBoarding::Pose::Stand:
                    out.Pose = moment.Way > 0.0f ? Clip::AtEase : Clip::Queue;
                    out.Hold = moment.Way > 0.0f ? std::min(moment.Way, kLastPhase) : -1.0f;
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
                case LiftBoarding::Pose::WaitCold:
                    out.Pose = Clip::WaitCold;
                    break;
                case LiftBoarding::Pose::WaitTalk:
                    out.Pose = Clip::WaitTalk;
                    break;
                case LiftBoarding::Pose::SideStep:
                    out.Pose = Clip::SideStep;
                    break;
                // The first half of a quarter of GetOff: MapRider finds the quarter of a bar.
                case LiftBoarding::Pose::GetOffBar:
                    out.Pose = Clip::GetOff;
                    out.Hold = 0.125f * moment.Share;
                    break;
                case LiftBoarding::Pose::GetOffChair:
                    out.Pose = Clip::GetOff;
                    out.Hold = 0.75f + 0.125f * moment.Share;
                    break;
                case LiftBoarding::Pose::Slide:
                    out.Pose = Clip::GlideOut;
                    break;
                case LiftBoarding::Pose::Settle:
                    out.Pose = Clip::SetOff; // backwards
                    out.Hold = std::min(1.0f - moment.Share, kLastPhase);
                    break;
            }
        }

        // Standing about while it decides, with something to do now and then, in real time.
        // At the watch speed that is the world's own time, and nothing is begun that it could
        // not finish before it sets off.
        // Watched, nothing is begun before `from` or that would not be over by `until`.
        void PassTheTime(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, f64 from, f64 until, Proxy& out)
        {
            LiftBoarding::Moment moment;
            if (world.Watching)
                LiftBoarding::PassTheTime(guest.Id, now, moment, from, until);
            else
                LiftBoarding::PassTheTime(guest.Id, animation, moment);
            Pose(moment, animation, guest.Id, out);
        }

        // Clear of a lift's top station, where the way out ends of a guest the lift handed back
        // at second `since`: beside whoever
        // shared its carrier. Nowhere for whoever did not come out by that way: a lift that
        // stops for good hands everybody back at once.
        [[nodiscard]] std::optional<Stand> ClearOf(const LiftVisuals::World& cableways, u64 record, u64 guest, u64 since)
        {
            const auto line = cableways.Lines.find(record);
            if (line == cableways.Lines.end())
                return std::nullopt;
            // The way out has room for two abreast.
            const u32 seats = std::clamp(line->second.Machine.CarrierCapacity, 1u, 2u);
            const auto seat = cableways.Seats.find(guest);
            if (seat == cableways.Seats.end() || seat->second.Lift != line->second.Lift || seat->second.Index >= seats ||
                std::abs(seat->second.Delivery - static_cast<f64>(since)) > 1.0) // of an earlier ride
                return std::nullopt;
            const auto place = LiftBoarding::ClearPlace(line->second.Top, seats, seat->second.Index);
            return Stand{ line->second.Stations[1].PointAt(place, line->second.Yaw), line->second.Yaw + place.Yaw };
        }

        // `stand`, or the point towards it that is within reach of a run's end at `node`,
        // looking the way it goes on. By a station that is where `guest` stops before it.
        [[nodiscard]] Stand WithinReach(const ProxyWorld& world, u64 node, u64 guest, const Stand& stand)
        {
            const auto at = world.Nodes.find(node);
            if (at == world.Nodes.end())
                return stand;
            if (const auto stop = StopBefore(world, node, guest))
            {
                Stand edge{ { stop->x, 0.0f, stop->y }, stand.Yaw };
                const glm::vec3 on = stand.Position - edge.Position;
                if (glm::length(glm::vec2(on.x, on.z)) > 0.1f)
                    edge.Yaw = WithinTurn(world, node, YawOf(on));
                edge.Position.y = SnowBy(world, node).Height(edge.Position);
                return edge;
            }
            const glm::vec3 way = stand.Position - at->second;
            const f32 length = glm::length(glm::vec2(way.x, way.z));
            if (length <= kEndReachMetres)
                return { stand.Position, WithinTurn(world, node, stand.Yaw) };
            Stand edge{ at->second + way * (kEndReachMetres / length), WithinTurn(world, node, YawOf(way)) };
            edge.Position.y = SnowBy(world, node).Height(edge.Position);
            return edge;
        }

        // Where whoever is to queue stops at the end of `run`, with brief runs still before it.
        [[nodiscard]] std::optional<Stand> RestAt(const ProxyWorld& world, u64 run, u64 guest);

        // Where a guest crosses a node it does not stop at: one place for the run it
        // ends there and the run it begins. By a station, on the side it would stand.
        [[nodiscard]] std::optional<glm::vec3> PassAt(const ProxyWorld& world, u64 node, u64 guest)
        {
            const auto at = world.Nodes.find(node);
            if (at == world.Nodes.end())
                return std::nullopt;
            if (world.Places.contains(node))
            {
                const auto stand = StandBeside(world, node, guest);
                return stand ? std::optional(WithinReach(world, node, guest, *stand).Position) : std::nullopt;
            }
            glm::vec3 pass = at->second + 2.0f * kPassMetres * glm::vec3(Unit(guest, 11) - 0.5f, 0.0f, Unit(guest, 12) - 0.5f);
            pass.y = SnowBy(world, node).Height(pass);
            return pass;
        }

        std::optional<Stand> RestAt(const ProxyWorld& world, u64 run, u64 guest)
        {
            const auto path = world.Runs.find(run);
            const auto at = path == world.Runs.end() ? std::nullopt : PassAt(world, path->second.To, guest);
            if (!at)
                return std::nullopt;
            const auto& points = path->second.Points;
            const glm::vec3 way = points.Num() > 1 ? points.Last() - points[points.Num() - 2] : glm::vec3(0.0f, 0.0f, 1.0f);
            return Stand{ *at, YawOf(way) + (Unit(guest, 13) < 0.5f ? -1.1f : 1.1f) };
        }

        // Somebody's place in a lift's queue, or on the way from it to the carrier.
        struct InQueue
        {
            glm::vec3 At{ 0.0f };
            f32 Yaw = 0.0f;
            LiftBoarding::Moment Moment;
            u32 Index = 0;
        };

        [[nodiscard]] const LiftVisuals::Line* BuiltLine(const ProxyWorld& world, u64 lift)
        {
            const auto record = world.Cableways.Records.find(lift);
            const auto drawn = record == world.Cableways.Records.end() ? world.Cableways.Lines.end() : world.Cableways.Lines.find(record->second);
            return drawn == world.Cableways.Lines.end() ? nullptr : &drawn->second;
        }

        [[nodiscard]] std::span<const LiftBoarding::Departure> LeavingOf(const LiftVisuals::Line* built)
        {
            return built ? std::span(built->Leaving.GetData(), static_cast<sizet>(built->Leaving.Num())) : std::span<const LiftBoarding::Departure>{};
        }

        // At presentation second `time`, seen from `now`.
        [[nodiscard]] InQueue QueueAt(const ProxyWorld& world, const Line& line, u64 lift, const RiderPlace* place, u64 guest, f64 time, f64 now)
        {
            const LiftVisuals::Line* built = BuiltLine(world, lift);
            auto leaving = LeavingOf(built);
            InQueue out;
            out.Index = place ? place->Index : 0;
            bool foreseen = built && built->Foreseen;
            // The end of a long queue is kilometres from its head and the camera there.
            if (foreseen && world.Cableways.Eye)
            {
                // One answer for a row of four: two of them may be talking.
                const u32 row = out.Index - std::min(static_cast<u32>(place ? place->Ordinal % 4 : 0), out.Index);
                const auto behind = LiftBoarding::QueuePlace(built->Bottom, 0, static_cast<f32>(row), glm::vec2(0.5f));
                if (glm::distance(built->Stations[0].PointAt(behind, built->Yaw), *world.Cableways.Eye) >= LiftVisuals::kNearMetres + LiftVisuals::kNearSlack)
                {
                    // Nor does anybody pass the time there: that needs the forecast.
                    leaving = {};
                    foreseen = false;
                }
            }
            if (leaving.empty())
            {
                // Nobody is near enough to see them move: whoever boarded since the tick is just gone.
                const auto boarded = world.Cableways.Boarded.find(lift);
                out.Index -= std::min(boarded == world.Cableways.Boarded.end() ? 0u : boarded->second, out.Index);
            }
            out.Moment = LiftBoarding::Waiting(built ? built->Bottom : line.Queue, leaving, out.Index, place ? place->Ordinal : 0, guest,
                                               built ? built->RiderTime + (time - now) : time,
                                               { foreseen, place ? place->Together : std::numeric_limits<f64>::infinity() });
            if (built)
            {
                out.At = built->Stations[0].PointAt(out.Moment.Place, built->Yaw);
                out.Yaw = built->Yaw + out.Moment.Place.Yaw;
                return out;
            }
            glm::vec3 up = line.Top - line.Bottom;
            up.y = 0.0f;
            const glm::vec3 forward = glm::dot(up, up) > 1e-6f ? glm::normalize(up) : glm::vec3(0.0f, 0.0f, 1.0f);
            const glm::vec3 across{ forward.z, 0.0f, -forward.x };
            out.At = line.Bottom + forward * out.Moment.Place.At.z + across * out.Moment.Place.At.x;
            out.At.y = QueueGroundAt(line, -out.Moment.Place.At.z);
            out.Yaw = YawOf(forward) + out.Moment.Place.Yaw;
            return out;
        }

        // Where a skier who joins that queue at second `known` ends its run, and how many seconds later
        // it would be in that place: a little on, where the queue is then. The same for as long as it
        // is on its way, so that nobody runs after a place that moves.
        [[nodiscard]] std::pair<InQueue, f32> Arrives(const ProxyWorld& world, const Line& line, u64 lift, const RiderPlace* place, u64 guest, f64 known, f64 now)
        {
            f32 ahead = 4.0f;
            const auto leaving = LeavingOf(BuiltLine(world, lift));
            if (const u32 index = place ? place->Index : 0; index < leaving.size())
                ahead = std::clamp(static_cast<f32>(leaving[index].Pass - known) - kJoinSpare, 0.0f, ahead);
            // Nobody skis up a station's ramp: then to where it stands before it.
            InQueue there = QueueAt(world, line, lift, place, guest, known + ahead, now);
            while (there.Moment.Place.Floor > 0.0f && ahead > 0.0f)
            {
                ahead = std::max(ahead - 0.5f, 0.0f);
                there = QueueAt(world, line, lift, place, guest, known + ahead, now);
            }
            // On its way up already: to where that way begins.
            if (there.Moment.Place.Floor > 0.0f && there.Index < leaving.size())
                there = QueueAt(world, line, lift, place, guest, leaving[there.Index].Leave, now);
            return { there, ahead };
        }

        // The end of a lift's way out, for a guest it handed back at second `since`.
        [[nodiscard]] std::optional<Stand> OffLift(const ProxyWorld& world, const Guests::Guest& guest, u64 since)
        {
            const auto ridden = world.Cableways.Records.find(guest.Recent[0]);
            return ridden == world.Cableways.Records.end() ? std::nullopt : ClearOf(world.Cableways, ridden->second, guest.Id, since);
        }

        // A heading along a line is measured this far to either side.
        constexpr f32 kHeadingMetres = 0.25f;

        // A guest's line down a run: its lane and its weave, off the centre, joined at
        // each end to where it comes from and where it is going. It turns between Begin
        // and End, whole cycles, and rides straight before and after. Both ends of that lie at
        // GuestMotion::kTurnJoint, the one phase a turning clip can be entered and left at.
        // Nothing here may depend on what the guest does next, which is known late.
        struct RunLine
        {
            const Path& Run;
            const Guests::Guest& Guest;
            const GuestMotion::Turns& Manner;
            f32 Cruising = 0.0f; // metres a second between its ends
            f32 Start = 0.0f;    // from where on along the run: where it got up after a fall
            // The piece of the run it skis, standing at its ends: all of it, or as far as a breather or from there.
            f32 First = 0.0f;
            f32 Last = 0.0f;
            f32 Join = 0.0f;
            f32 Upright = 0.0f;
            f32 Lead = 0.0f;  // metres from riding straight to turning
            f32 Begin = 0.0f; // the turns, along the run
            f32 End = 0.0f;
            f32 Cycles = 0.0f;
            f32 Length = 0.0f; // metres a cycle
            f32 Width = 0.0f;
            f32 WidestLane = 0.0f;
            std::optional<Stand> From;
            std::optional<Stand> To;
            // Metres aside a metre along at its ends, where it goes on from one run to the next round a corner.
            f32 Enters = 0.0f;
            f32 Leaves = 0.0f;

            RunLine(const Path& run, const Guests::Guest& guest, const GuestMotion::Set& motion, f32 cruising, f32 start = 0.0f, f32 first = 0.0f, std::optional<f32> end = std::nullopt)
                : Run(run), Guest(guest), Manner(MannerOf(run, guest, motion, cruising)), Cruising(cruising), Start(std::max(start, first)), First(first), Last(end.value_or(run.Length))
            {
                Join = std::max(std::min(kJoinRunMetres, 0.45f * Piece()), 1e-3f);
                Upright = kUprightShare * Join;
                Lead = std::min(kJoinSeconds * cruising, 0.1f * Piece());
                const f32 from = Start + Upright + Lead;
                const f32 to = std::max(Last - Upright - Lead, from);
                const f32 usual = Manner.Length * (1.0f + kRhythmSpread * (Unit(guest.Id, 7) - 0.5f));
                Begin = from + std::min(std::min(usual, kFirstTurnSpread) * Unit(guest.Id, 6), 0.2f * (to - from));
                // As many cycles as fit, a little longer or shorter so that they fill the run.
                const f32 room = to - Begin;
                Cycles = std::round(room / usual);
                if (Cycles > 0.0f && room < kSmallestTurns * Manner.Length * Cycles)
                    Cycles -= 1.0f;
                const f32 size = Cycles > 0.0f ? std::min(room / (Manner.Length * Cycles), kWidestTurns) : 1.0f;
                // One size for both: then it crosses the run as steeply as in its clip.
                Length = Manner.Length * size;
                Width = Manner.Width * size;
                End = Begin + Cycles * Length;
                // Nobody is faster than that over the snow: at such a pace the turns get flatter. Too
                // flat for how it leans in them, there are none: it rides straight.
                const f32 steepest = SteepestAt(cruising);
                if (Manner.Ability >= GuestMotion::kParallelFrom && steepest < kFlattestTurns * SlopeOf(Manner))
                {
                    Cycles = 0.0f;
                    End = Begin;
                }
                Width = std::min(Width, steepest * Length / kTwoPi);
                WidestLane = steepest * Join / 1.5f; // over a join, at its steepest
            }

            [[nodiscard]] f32 Piece() const
            {
                return Last - First;
            }

            // Metres aside a metre along at which somebody cruising like that is as fast as anybody skis.
            [[nodiscard]] static f32 SteepestAt(f32 cruising)
            {
                return cruising < kFastestSkiing ? std::sqrt(kFastestSkiing * kFastestSkiing / std::max(cruising * cruising, 1e-6f) - 1.0f) : 0.0f;
            }

            // The same where such turns cross the run.
            [[nodiscard]] static f32 SlopeOf(const GuestMotion::Turns& turns)
            {
                return kTwoPi * turns.Width / turns.Length;
            }

            // How it turns there: its usual way, or the narrowest where that is too wide for the run
            // or for its pace.
            [[nodiscard]] static const GuestMotion::Turns& MannerOf(const Path& run, const Guests::Guest& guest, const GuestMotion::Set& motion, f32 cruising)
            {
                const auto& usual = motion.TurnsOf(guest.Skill, GradeOf(run), RoomOn(run));
                if (usual.Ability < GuestMotion::kParallelFrom || SteepestAt(cruising) >= kFlattestTurns * SlopeOf(usual))
                    return usual;
                const auto& narrow = motion.TurnsOf(guest.Skill, GradeOf(run), 0.0f);
                return SlopeOf(narrow) < SlopeOf(usual) ? narrow : usual;
            }

            [[nodiscard]] static glm::vec3 Flat(const PathSample& at)
            {
                return glm::length(glm::vec2(at.Tangent.x, at.Tangent.z)) > 1e-6f ? glm::normalize(glm::vec3(at.Tangent.x, 0.0f, at.Tangent.z))
                                                                                  : glm::vec3(0.0f, 0.0f, 1.0f);
            }

            // From where on along the run a place at its end counts: At evens out how far along
            // the run that place is, the furthest being beside a station.
            [[nodiscard]] f32 Reach() const
            {
                // A place is up to 13 m off (kRingOuter), more along a slope, over the share in At. On a
                // run too short for one after the other both count all the way: At takes them together.
                const f32 reach = std::max(Join, 36.0f) + kHeadingMetres;
                return Piece() < 2.0f * reach ? std::max(Piece(), reach) : reach;
            }

            // The place on the run's centre line, straight on past its two ends.
            [[nodiscard]] glm::vec3 Middle(f32 distance) const
            {
                const f32 inside = std::clamp(distance, 0.0f, Run.Length);
                const PathSample at = SampleAt(Run, inside);
                return at.Position + at.Tangent * (distance - inside);
            }

            // The run's mean fall, metres a metre along it.
            [[nodiscard]] static f32 GradeOf(const Path& run)
            {
                return run.Points.IsEmpty() || run.Length <= 0.0f ? 0.0f : (run.Points[0].y - run.Points.Last().y) / run.Length;
            }

            // How far to either side it can swing where the run is narrowest.
            [[nodiscard]] static f32 RoomOn(const Path& run)
            {
                return run.Narrowest > 0.0f ? kEdgeShare * run.Narrowest / kWidestTurns : std::numeric_limits<f32>::max();
            }

            // The phase of its turning clip there: the weave's own, so the skier leans
            // into the turn it is in and swings its pole forward where the next one begins.
            [[nodiscard]] f32 TurnPhase(f32 distance) const
            {
                const f32 turns = GuestMotion::kTurnJoint + (distance - Begin) / Length;
                return std::clamp(turns - std::floor(turns), 0.0f, kLastPhase);
            }

            // How much of its width the weave has there: it swings in and out over half a cycle.
            [[nodiscard]] f32 Swing(f32 distance) const
            {
                if (Cycles <= 0.0f)
                    return 0.0f;
                return Ease((distance - Begin + Lead) / (0.5f * Length)) * Ease((End + Lead - distance) / (0.5f * Length));
            }

            // How far off the centre it is, where the run is this wide.
            [[nodiscard]] f32 Aside(f32 distance, f32 halfWidth) const
            {
                const f32 wide = std::min(Width, kEdgeShare * halfWidth);
                const f32 laneRoom = std::min(std::max(kEdgeShare * halfWidth - wide, 0.0f), WidestLane);
                const f32 lane = std::clamp(static_cast<f32>(Guest.Lateral) / 127.0f * kLaneShare * halfWidth, -laneRoom, laneRoom);
                // Not by TurnPhase: that stays short of 1 for the clip, and the line would stand still there.
                return lane + wide * Swing(distance) * std::sin(kTwoPi * (GuestMotion::kTurnJoint + (distance - Begin) / std::max(Length, 1e-3f)));
            }

            [[nodiscard]] static glm::vec3 Beside(const PathSample& at, f32 aside)
            {
                const glm::vec3 flat = Flat(at);
                glm::vec3 point = at.Position + glm::vec3(flat.z, 0.0f, -flat.x) * aside; // the skier's local +X
                point.y += at.CrossGrade * aside;                                         // a run across a slope is tilted with it
                return point;
            }

            // Round the corner between two runs: half of it at the end of the one, half at the beginning of
            // the other. On neither side does it leave the node.
            [[nodiscard]] f32 Bend(f32 distance) const
            {
                const f32 reach = std::max(std::min(kBendMetres, 0.4f * Run.Length), 1e-3f);
                const auto side = [&](f32 slope, f32 from)
                { return from < reach ? slope * from * (1.0f - from / reach) * (1.0f - from / reach) : 0.0f; };
                return side(Enters, distance) - side(Leaves, Run.Length - distance);
            }
            // Leaves of the first run and Enters of the second, so that both go one way at the node.
            static void Meet(const Path& first, const Path& second, f32& leaves, f32& enters)
            {
                leaves = enters = 0.0f;
                const auto flat = [](const Path& path, i32 from, i32 to)
                { return path.Points.Num() > 1 ? glm::vec2(path.Points[to].x - path.Points[from].x, path.Points[to].z - path.Points[from].z) : glm::vec2(0.0f); };
                const glm::vec2 one = flat(first, std::max(first.Points.Num() - 2, 0), std::max(first.Points.Num() - 1, 0)), two = flat(second, 0, 1);
                if (glm::length(one) < 1e-3f || glm::length(two) < 1e-3f)
                    return;
                const glm::vec2 a = one / glm::length(one), b = two / glm::length(two);
                if (glm::dot(a, b) < 0.0f)
                    return; // a hairpin is no bend
                const glm::vec2 both = glm::normalize(a + b);
                const auto slope = [&](const glm::vec2& way)
                { return (both.x * way.y - both.y * way.x) / glm::dot(both, way); }; // aside: the skier's +X, (z, -x)
                leaves = slope(a);
                enters = slope(b);
            }

            // 0 to 1, evenly but for a soft beginning: with a corner there the skis turned by 10 degrees
            // within half a metre. Nowhere steeper than 1.22.
            [[nodiscard]] static f32 Evened(f32 x)
            {
                constexpr f32 soft = 0.35f;
                x = std::max(x, 0.0f);
                return (x < soft ? 0.5f * x * x / soft : x - 0.5f * soft) / (1.0f - 0.5f * soft);
            }

            [[nodiscard]] glm::vec3 At(f32 distance) const
            {
                distance = std::clamp(distance, First, Last);
                const f32 done = distance - First, remains = Last - distance;
                // Towards each end the line gives way to the place there. How far that is along
                // the run is evened out over the join, so it never goes backwards; what is left
                // is to the side and is added. A line drawn to the place itself would stand
                // still in it, and hurry before.
                const f32 begun = From ? Ease(done / Join) : 1.0f;
                const f32 left = To ? Ease(remains / Join) : 1.0f;
                // How far along the run each place lies past its end of it.
                f32 ahead = From ? glm::dot(From->Position - Middle(First), SampleAt(Run, First).Tangent) : 0.0f;
                f32 beyond = To ? glm::dot(To->Position - Middle(Last), SampleAt(Run, Last).Tangent) : 0.0f;
                constexpr f32 share = 0.4f; // of the way over which it is evened out, at most
                const f32 first = From ? std::max(Join, std::abs(ahead) / share) : 0.0f;
                const f32 last = To ? std::max(Join, std::abs(beyond) / share) : 0.0f;
                f32 along = distance;
                if (first + last <= Piece())
                {
                    if (From)
                        along += ahead * Evened(1.0f - done / first);
                    if (To)
                        along += beyond * Evened(1.0f - remains / last);
                }
                else if (Piece() + beyond - ahead > 0.0f)
                    along = glm::mix(First + ahead, Last + beyond, done / Piece()); // too short for that: evenly from place to place
                else
                    ahead = beyond = 0.0f; // the place to go to lies before the one it comes from
                glm::vec3 aside(0.0f);
                if (From)
                    aside += (From->Position - Middle(First + ahead)) * (1.0f - begun);
                if (To)
                    aside += (To->Position - Middle(Last + beyond)) * (1.0f - left);
                const PathSample at = SampleAt(Run, along);
                const f32 off = Aside(distance, at.HalfWidth) * begun * left + Bend(distance);
                const glm::vec3 flat = Flat(at);
                glm::vec3 point = Middle(along) + glm::vec3(flat.z, 0.0f, -flat.x) * off + aside; // the skier's local +X
                point.y += at.CrossGrade * off;                                                   // a run across a slope is tilted with it
                return point;
            }

            // The way it goes there, seen from above, without its ends.
            [[nodiscard]] f32 Heading(f32 distance, const PathSample& at) const
            {
                f32 slope = 0.0f; // metres aside a metre along
                if (distance > Begin - Lead && distance < End + Lead)
                {
                    constexpr f32 reach = 0.25f;
                    slope = (Aside(distance + reach, at.HalfWidth) - Aside(distance - reach, at.HalfWidth)) / (2.0f * reach);
                }
                // A metre along a steep run is less than one seen from above.
                return YawOf(Flat(at)) + std::atan2(slope, glm::length(glm::vec2(at.Tangent.x, at.Tangent.z)));
            }

            // Riding straight from `from` to `to`: whole cycles, so it begins and ends as every clip beside it.
            [[nodiscard]] f32 StraightPhase(f32 distance, f32 from, f32 to) const
            {
                const f32 cycles = std::round((to - from) / std::max(Cruising * kStraightSeconds, 1e-3f));
                if (cycles <= 0.0f || to <= from)
                    return 0.0f;
                const f32 phase = cycles * std::clamp((distance - from) / (to - from), 0.0f, 1.0f);
                return std::clamp(phase - std::floor(phase), 0.0f, kLastPhase);
            }

            // How it skis there. `sets` and `stops`: it begins and ends the run standing; `standing` is
            // how far it is from that in time, 0 to 1 over Upright.
            void Pose(f32 distance, bool sets, bool stops, f32 standing, Proxy& out) const
            {
                const f32 left = Last - distance;
                const f32 turning = GuestMotion::JoinTurning(Manner);
                const f32 straight = GuestMotion::JoinStraight(Manner);
                if ((sets && distance - Start < Upright) || (stops && left < Upright))
                {
                    out.Pose = Clip::SetOff;
                    out.Hold = std::clamp(standing, 0.0f, kLastPhase);
                }
                else if (Cycles > 0.0f && distance >= Begin && distance < End)
                {
                    out.Pose = Manner.Pose;
                    out.Hold = TurnPhase(distance);
                }
                else if (Cycles > 0.0f && distance >= Begin - Lead && distance < End + Lead)
                {
                    out.Pose = GuestMotion::JoinClip(Manner);
                    const f32 share = distance < Begin ? (Begin - distance) / Lead : (distance - End) / Lead;
                    out.Hold = std::min(glm::mix(turning, straight, share), kLastPhase);
                }
                else
                {
                    out.Pose = Clip::Straight;
                    const bool before = Cycles > 0.0f && distance < Begin;
                    const f32 from = before || Cycles <= 0.0f ? Start + (sets ? Upright : 0.0f) : End + Lead; // FallsAt too
                    const f32 to = before ? Begin - Lead : Last - (stops ? Upright : 0.0f);
                    out.Hold = StraightPhase(distance, from, to);
                }
            }

            // Where a fall begins that should begin near `distance`, and whether that is in a
            // turn: only where it can be joined to the pose before it, and not after `latest`.
            struct Crash
            {
                f32 At = 0.0f;
                bool Turned = false;
            };
            [[nodiscard]] Crash FallsAt(f32 distance, f32 latest, bool sets, bool stops) const
            {
                const f32 from = sets ? Upright : 0.0f;
                const auto place = [&](f32 first, f32 step)
                { return std::min(std::round((distance - first) / step), std::floor((latest - first) / step)); };
                // A run so short that it has to fall before its first turn: as soon as it has set off.
                if (Cycles > 0.0f)
                    return latest < Begin ? Crash{ from, false } : Crash{ Begin + Length * std::clamp(place(Begin, Length), 0.0f, Cycles), true };
                // On a run too short for a turn, a whole cycle of riding straight after its beginning.
                const f32 way = Run.Length - (stops ? Upright : 0.0f) - from;
                const f32 cycles = std::round(way / std::max(Cruising * kStraightSeconds, 1e-3f));
                const f32 cycle = way / std::max(cycles, 1.0f);
                return { from + (cycles > 0.0f ? cycle * std::max(place(from, cycle), 0.0f) : 0.0f), false };
            }
        };

        // Which quarter of Lie begins and ends as that fall ends (LIES in skier_motion.py).
        constexpr f32 kLieSeconds = 4.0f;
        [[nodiscard]] constexpr u32 LiesAs(Clip fall)
        {
            switch (fall)
            {
                case Clip::FallSlide:
                case Clip::FallTumble:
                    return 1;
                case Clip::FallBack:
                case Clip::FallSpin:
                    return 2;
                case Clip::FallLoseSki:
                    return 3;
                default:
                    return 0;
            }
        }

        // Who falls on a run that takes long enough is up again after this long and skis on, all in
        // the time the run takes. On a shorter one it lies there until the patrol has it.
        constexpr f32 kDownShare = 0.3f;
        constexpr f64 kDownLeast = 14.0;
        constexpr f64 kDownMost = 22.0;
        // GetUp from where somebody sits (SITS_AT in skier_moves.py), and how long the clips take.
        constexpr f32 kSitsAt = 0.24f;
        constexpr f32 kGetUpSeconds = 4.2f;
        constexpr f32 kRestSeconds = 5.0f;
        constexpr f32 kStepInSeconds = 8.0f;
        [[nodiscard]] constexpr f32 RisesIn(u32 lies)
        {
            return lies == 0 ? kGetUpSeconds : lies == 3 ? kStepInSeconds
                                                         : (1.0f - kSitsAt) * kGetUpSeconds + (lies == 1 ? kRestSeconds : 0.0f);
        }
        // `seconds` after it began to get up from lying that way, to standing as Queue.
        void Rise(u32 lies, f32 seconds, Proxy& out)
        {
            const bool rests = lies == 1 && seconds < kRestSeconds;
            out.Pose = lies == 3 ? Clip::StepBackIn : rests ? Clip::RestOnBack
                                                            : Clip::GetUp;
            const f32 from = lies == 1 || lies == 2 ? kSitsAt : 0.0f;
            const f32 phase = lies == 3 ? seconds / kStepInSeconds : rests ? seconds / kRestSeconds
                                                                           : from + (seconds - (lies == 1 ? kRestSeconds : 0.0f)) / kGetUpSeconds;
            out.Hold = std::clamp(phase, 0.0f, kLastPhase);
        }

        // On the back on the sled's floor.
        void OnSled(f32 animation, u64 id, Proxy& out)
        {
            out.Pose = Clip::OnSled;
            out.Seconds = animation + 10.0f * Unit(id, 3);
            out.Hold = -1.0f;
        }

        // Of the falls there are for the speed, the one drawn by `share`. A set may play another
        // fall's clip for it: then it is that one altogether, in its length and its slide.
        [[nodiscard]] Tumble FallOf(const GuestMotion::Set& motion, bool beginner, f32 speed, f32 seconds, f32 share)
        {
            const auto played = [&motion](const Tumble& fall)
            {
                const Clip clip = motion.PlayedFor(fall.Pose);
                for (const std::span<const Tumble> falls : { std::span<const Tumble>(kFalls), std::span<const Tumble>(kFastFalls) })
                {
                    if (const auto it = std::ranges::find(falls, clip, &Tumble::Pose); it != falls.end())
                        return *it;
                }
                return fall;
            };
            // Nothing else begins in the snowplough.
            // On a run of a second or two even the shortest is over with the run.
            const auto within = [seconds](Tumble fall)
            {
                const f32 share = std::min(std::max(seconds, 0.2f) / fall.Lasts(), 1.0f);
                return Tumble{ fall.Pose, fall.Seconds * share, fall.Slide * share };
            };
            if (beginner)
                return within(kBeginnerFall);
            const std::span<const Tumble> falls = speed >= kHeadlongSpeed ? std::span<const Tumble>(kFastFalls) : std::span<const Tumble>(kFalls);
            const auto which = std::min(static_cast<sizet>(share * static_cast<f32>(falls.size())), falls.size() - 1);
            // Down before the run is over, when the patrol has it back on its feet: MapSkiing
            // leaves time for the shortest.
            const auto fits = [&](const Tumble& fall)
            { return fall.Lasts() <= seconds && (fall.Pose != Clip::FallLoseSki || speed >= kLoseSkiSpeed); };
            if (const Tumble fall = played(falls[which]); fits(fall))
                return fall;
            for (const Tumble& other : kFalls)
            {
                if (const Tumble fall = played(other); fits(fall))
                    return fall;
            }
            return within(played(kFalls[0]));
        }

        // What the simulation and its ski patrol say of somebody hurt.
        [[nodiscard]] Casualty HurtBy(const Guests::Guest& guest, const Patrol::Task* rescue, f64 now)
        {
            Casualty hurt;
            hurt.Share = static_cast<f32>(Guests::FallPermille(guest)) / 1000.0f;
            if (rescue && rescue->State == Patrol::TaskState::Working)
            {
                const f64 leaves = static_cast<f64>(rescue->ReachedAt + Patrol::Tuning::kTreatSeconds);
                const f64 ride = static_cast<f64>(rescue->DoneAt) - leaves;
                hurt.Taken = ride > 0.0 ? static_cast<f32>(std::clamp((now - leaves) / ride, 0.0, 1.0)) : 0.0f;
            }
            return hurt;
        }

        // In a world with a ski patrol whoever is hurt lies where it fell until the patrol has it.
        [[nodiscard]] bool HelpComes(const Guests::Guest& guest)
        {
            return guest.Day.Injured == Guests::kFallsAtWake || guest.Day.Injured == Guests::kDown;
        }

        // How the snow lies at a place of a ski school's class: from its strip and the one beside it.
        [[nodiscard]] glm::vec3 ClassNormal(const SkiClass::Meadow& meadow, u32 at)
        {
            const glm::vec3 level(0.0f, 1.0f, 0.0f);
            const auto& lanes = meadow.Lanes;
            if (at >= static_cast<u32>(lanes.Num()))
                return level;
            const auto& lane = lanes[static_cast<i32>(at)];
            const glm::vec3 down = lane[2] - lane[0];
            const f32 length = glm::length(glm::vec2(down.x, down.z));
            if (length < 0.1f)
                return level;
            const glm::vec2 along = glm::vec2(down.x, down.z) / length, across(along.y, -along.x);
            const f32 falls = down.y / length;
            f32 rises = 0.0f;
            // In a group of lanes the next one, or for the last the one before.
            const auto place = static_cast<i32>(at);
            const i32 next = place % static_cast<i32>(SkiClass::kLanes) == static_cast<i32>(SkiClass::kLanes) - 1 || place + 1 >= lanes.Num() ? place - 1 : place + 1;
            if (next >= 0 && next / static_cast<i32>(SkiClass::kLanes) == place / static_cast<i32>(SkiClass::kLanes))
            {
                const glm::vec3 beside = lanes[next][0] - lane[0];
                const glm::vec2 flat(beside.x, beside.z);
                if (const f32 aside = glm::dot(flat, across); std::abs(aside) > 0.1f)
                    rises = (beside.y - falls * glm::dot(flat, along)) / aside;
            }
            const glm::vec2 slope = along * falls + across * rises;
            return glm::normalize(glm::vec3(-slope.x, 1.0f, -slope.y));
        }

        // The same for a pupil.
        [[nodiscard]] glm::vec3 ClassNormal(const SkiClass::World& classes, u64 guest)
        {
            const auto pupil = std::ranges::find(classes.Pupils, guest, &SkiClass::Attendance::Guest);
            if (pupil == classes.Pupils.end())
                return { 0.0f, 1.0f, 0.0f };
            const auto meadow = classes.Meadows.find(pupil->School);
            return meadow == classes.Meadows.end() ? glm::vec3(0.0f, 1.0f, 0.0f) : ClassNormal(meadow->second, pupil->Place);
        }

        // Where beside its run somebody takes a breather (#2358): near the place the simulation stops it at, where the piste
        // is wide, and not just below a crest, where nobody sees them from above. The simulation only stops people with a
        // wide place near (Guests::HasRoomToStop); without one that is right in every way it is the widest.
        [[nodiscard]] f32 BreatherAlong(const Path& path, const Guests::Guest& guest)
        {
            const f32 ends = std::min(Guests::Tuning::kBreatherClearOfEnds, 0.2f * path.Length);
            const f32 wanted = std::clamp(path.Length * (static_cast<f32>(Guests::BreatherPermille(guest)) / 1'000.0f), ends, path.Length - ends);
            f32 widest = wanted, width = 0.0f;
            for (f32 offset = 0.0f; offset <= Guests::Tuning::kBreatherReach; offset += 6.0f)
            {
                for (const f32 s : { wanted - offset, wanted + offset })
                {
                    if (s < ends || s > path.Length - ends)
                        continue;
                    const PathSample here = SampleAt(path, s), above = SampleAt(path, std::max(s - 14.0f, 0.0f));
                    if (here.HalfWidth >= Guests::Tuning::kBreatherHalfWidth && above.Tangent.y - here.Tangent.y <= 0.09f)
                        return s;
                    if (here.HalfWidth > width)
                    {
                        widest = s;
                        width = here.HalfWidth;
                    }
                }
            }
            return widest;
        }
        // And on which side of it, metres to the left of its middle.
        [[nodiscard]] f32 BreatherAside(const PathSample& sample, const Guests::Guest& guest)
        {
            return std::copysign(std::max(sample.HalfWidth - 1.4f, 0.75f * sample.HalfWidth), guest.Lateral >= 0 ? 1.0f : -1.0f);
        }

        bool MapSkiing(const Guests::Guest& guest, const ProxyWorld& world, const GuestMotion::Set& motion, f64 now, f32 animation, const Passage& passage, const Casualty* casualty, Proxy& out,
                       std::optional<f32> share = std::nullopt)
        {
            using LookAhead::Came;
            const auto run = world.Runs.find(guest.Where);
            if (run == world.Runs.end() || run->second.Points.IsEmpty())
            {
                // The corridor went away under the skier (an edit mid-run): it
                // still reaches the node it set off for, so draw it there.
                const auto stand = StandBeside(world, guest.Destination, guest.Id);
                if (!stand)
                    return false;
                Standing(stand->Position, stand->Yaw, animation, guest.Id, out);
                OnSnow(SnowBy(world, guest.Destination).Normal(out.Position), out);
                return true;
            }
            const Path& path = run->second;
            // On its way down to a breather beside the run, or down from it.
            const bool whole = casualty || guest.Day.Injured != 0 || share.has_value();
            const bool toBreather = !whole && guest.Day.Standing == Guests::Halt::OffLift, fromBreather = !whole && guest.Day.Standing == Guests::Halt::AfterBreather;
            const bool breathes = !whole && guest.Day.Standing == Guests::Halt::Breather;
            const f32 stopsAt = toBreather || fromBreather || breathes ? BreatherAlong(path, guest) : 0.0f;
            // Upright and clearly not hurt.
            const auto breather = [&]
            {
                const PathSample sample = SampleAt(path, stopsAt);
                // Face across/slightly down the run (skis across the fall line so they hold on the slope).
                const f32 yaw = YawOf(RunLine::Flat(sample)) - (guest.Lateral >= 0 ? 1.0f : -1.0f) * (1.25f + 0.3f * (Unit(guest.Id, 63) - 0.5f));
                return Stand{ RunLine::Beside(sample, BreatherAside(sample, guest)), yaw };
            };
            const auto breathe = [&]
            {
                const Stand stand = breather();
                const PathSample sample = SampleAt(path, stopsAt);
                const glm::vec3 flat = RunLine::Flat(sample);
                Standing(stand.Position, stand.Yaw, animation, guest.Id, out);
                OnSnow(glm::normalize(glm::cross(sample.Tangent, glm::vec3(flat.z, sample.CrossGrade, -flat.x))), out);
                out.Along = stopsAt;
            };
            if (breathes)
            {
                breathe();
                PassTheTime(guest, world, now, animation, static_cast<f64>(guest.Since), static_cast<f64>(guest.WakeAt), out);
                return true;
            }
            const f64 since = static_cast<f64>(guest.Since);
            const f64 duration = guest.WakeAt > guest.Since ? static_cast<f64>(guest.WakeAt - guest.Since) : 1.0;
            const auto place = world.Places.find(path.From);
            const bool byLift = place != world.Places.end() && place->second.ByLift;
            // Off a lift, also over runs so short that nobody is seen to ski them.
            const bool byPiece = world.Watching && passage.From == Came::Run && passage.By.OffLift != 0 && OffLift(world, guest, passage.By.OffLift);
            const bool offLift = byPiece || (world.Watching && passage.From != Came::Unknown ? passage.From == Came::Lift : byLift);
            if (world.Watching && !casualty && guest.Day.Injured == 0 && duration <= static_cast<f64>(LookAhead::kBriefSeconds))
            {
                auto rests = passage.By.Rest != 0 ? RestAt(world, passage.By.Rest, guest.Id) : std::nullopt;
                if (!rests && passage.By.OffLift != 0)
                    rests = OffLift(world, guest, passage.By.OffLift);
                if (rests)
                {
                    Standing(rests->Position, rests->Yaw, animation, guest.Id, out);
                    OnSnow(SnowBy(world, passage.By.Rest != 0 ? path.To : path.From).Normal(out.Position), out);
                    return true;
                }
            }
            // Watched, it skis on from the run it came by.
            const bool through = world.Watching && !offLift && !fromBreather && passage.From != Came::Other && passage.From != Came::Stood && passage.From != Came::Walked;
            // It set off inside a tick, and that is known only since the tick's end.
            // It leaves then, not part-way down the run, and still arrives in its
            // own second: a little faster than it is simulated, never twice as fast.
            // A run so short that this is not enough ends later instead: what the guest
            // does after it is known only from the end of another tick.
            // Watched, it is known at once and it leaves at once.
            f64 begin = since;
            f64 end = since + duration;
            if (path.From && world.TickSeconds > 0.0 && !world.Watching)
            {
                const f64 known = KnownFrom(world, guest.Since);
                begin = std::max(known, std::min(std::max(known, since + LiftBoarding::kSettleSeconds) + kSetOffSpread * Unit(guest.Id ^ guest.Since, 9),
                                                 since + 0.5 * duration));
                end = std::max(end, std::min(begin + 0.5 * duration, KnownFrom(world, guest.WakeAt)));
            }
            if (now < begin && fromBreather)
            {
                breathe();
                return true;
            }
            if (now < begin && !share)
            {
                const auto from = StandBeside(world, path.From, guest.Id);
                if (!from)
                    return false;
                // On its way out of the lift it came up with, or already in its place.
                const auto clear = byLift && now - since < LiftBoarding::kSettleSeconds ? ClearOf(world.Cableways, place->second.Record, guest.Id, guest.Since) : std::nullopt;
                if (clear)
                    Glide(SnowBy(world, path.From), *clear, *from, static_cast<f32>((now - since) / LiftBoarding::kSettleSeconds), animation, guest.Id, out);
                else
                {
                    Standing(from->Position, from->Yaw, animation, guest.Id, out);
                    OnSnow(SnowBy(world, path.From).Normal(out.Position), out);
                }
                return true;
            }
            f64 moving = std::max(end - begin, 1.0);
            // Down in the snow for this long, if it is up again before the run is over.
            f64 down = 0.0;
            if (casualty)
            {
                // Its time is up where it falls: as fast as if it skied the whole run.
                const f32 falls = std::clamp(casualty->Share, 0.05f, 0.95f);
                const f64 until = moving;
                moving = until / falls;
                for (u32 i = 0; i < 4; ++i)
                {
                    const f32 slow = std::min(kRunStartSeconds / static_cast<f32>(moving), kRunStartShare);
                    const f32 lost = through ? 0.0f : slow;
                    moving = until / std::max(falls * (1.0f - 0.5f * (lost + slow)) + 0.5f * lost, 0.05f);
                }
            }
            else if (guest.Day.Injured != 0 && kDownShare * moving >= kDownLeast)
            {
                const f64 pause = std::min(kDownShare * moving, kDownMost);
                if (path.Length / static_cast<f32>(moving - pause) < 0.7f * kFastestSkiing)
                {
                    down = pause;
                    moving -= pause;
                }
            }
            const LookAhead::Act* next = world.Watching && passage.Next && passage.Next->At == guest.WakeAt ? passage.Next : nullptr;
            const auto onward = next && next->After.Act == Guests::Activity::Skiing ? world.Runs.find(next->After.Where) : world.Runs.end();
            const bool injured = casualty || guest.Day.Injured != 0;
            // Before a queue it stops at the end of the last real run.
            const bool restsHere = next && next->By.Rest == guest.Where;
            const bool passes = !injured && !restsHere && !toBreather && onward != world.Runs.end() && !onward->second.Points.IsEmpty();
            // The share of the run behind it: up to speed, or at speed where it skis on
            // from another run, along, and to a stop.
            const f32 x = static_cast<f32>(std::clamp((now - begin) / moving, 0.0, 1.0));
            // The metres it skis now, from `begins` on: the whole run, or as far as the breather, or from there.
            const f32 begins = fromBreather ? stopsAt : 0.0f, metres = toBreather ? stopsAt : path.Length - begins;
            f32 ramp = std::min(kRunStartSeconds / static_cast<f32>(moving), kRunStartShare);
            // What getting up to speed takes is made up for on the way: not on a run that is
            // as fast as anybody skis already.
            if (world.Watching)
                ramp = std::clamp(1.0f - metres / (static_cast<f32>(moving) * kFastestSkiing), 0.0f, ramp);
            const f32 up = through ? 0.0f : ramp;
            const f32 full = 1.0f / (1.0f - 0.5f * (up + ramp));
            const auto covered = [&](f32 time)
            {
                return time < up            ? 0.5f * full * time * time / up
                       : time > 1.0f - ramp ? 1.0f - 0.5f * full * (1.0f - time) * (1.0f - time) / ramp
                                            : full * (time - 0.5f * up);
            };
            f32 t = covered(x);
            // Where it skis on it makes no stop, and takes its last stretch a little slower
            // instead. Only there: what it does next is known no more than a tick or two
            // before, and nobody may change places when it is.
            const f32 last = std::min(kSkisOnSeconds / static_cast<f32>(moving), 0.5f);
            if (passes && x > 1.0f - last)
            {
                const f32 from = full * (1.0f - last - 0.5f * up);
                t = from + (1.0f - from) * (x - (1.0f - last)) / last;
            }

            if (share)
                t = std::clamp(*share, 0.0f, 1.0f);
            else
                t = (begins + t * metres) / std::max(path.Length, 1e-3f);

            // Whoever is hurt lies in one place, however it came to this run: the rescuers, and the picture an
            // hour later, do not know that. So its line and its fall go by the simulation's pace alone.
            const f32 cruising = casualty ? path.Length * std::clamp(casualty->Share, 0.05f, 0.95f) / std::max(static_cast<f32>(duration), 1.0f) : full * metres / static_cast<f32>(moving);
            const f32 ends = begins + metres;
            RunLine line(path, guest, motion, cruising, 0.0f, begins, ends);

            if (const auto came = through && passage.By.Run != 0 ? world.Runs.find(passage.By.Run) : world.Runs.end(); came != world.Runs.end())
            {
                f32 leaves = 0.0f;
                RunLine::Meet(came->second, path, leaves, line.Enters);
            }
            f32 enters = 0.0f;
            if (passes)
                RunLine::Meet(path, onward->second, line.Leaves, enters);

            // Whether it stands at the ends of its run: the same all the way down it.
            const bool sets = fromBreather || (!through && path.From && world.Nodes.contains(path.From));
            const bool stops = toBreather || (!passes && path.To && world.Nodes.contains(path.To));

            // An injured skier falls part-way down and lies there until the
            // patrol's abstract recovery at the run's end (guests.md).
            const bool turns = line.Cycles > 0.0f;
            const f32 least = (turns ? kJoinSeconds : 0.0f) + (turns && line.Manner.Ability == 0 ? kBeginnerFall : kFalls[0]).Lasts();
            const f32 latest = path.Length * covered(std::max(1.0f - least / static_cast<f32>(moving), 0.0f));
            const auto [crashAt, turned] = line.FallsAt(path.Length * (casualty ? std::clamp(casualty->Share, 0.05f, 0.95f) : kCrashFrom + (down > 0.0 ? 0.5f : 1.0f) * kCrashSpan * Unit(guest.Id ^ guest.Since, 5)), latest, casualty || sets, stops);
            const bool fallen = injured && t * path.Length >= crashAt;
            const f32 s = fallen ? crashAt : t * path.Length;

            const PathSample sample = SampleAt(path, s);
            // Its places at the two ends, worked out only for the few who are near one.
            // On a run too short to even out one end after the other, both count all the way.
            const bool brief = metres < 2.0f * line.Reach();
            const f32 skied = s - begins, left = ends - s;
            if (fromBreather)
                line.From = breather();
            else if (path.From && (brief || skied < line.Reach()))
            {
                if (through)
                {
                    if (const auto at = PassAt(world, path.From, guest.Id))
                        line.From = Stand{ *at, 0.0f };
                }
                else if (world.Watching)
                {
                    // From where the lift's way out ends. More than one lift can end
                    // there: the one it rode last.
                    const auto ridden = world.Cableways.Records.find(guest.Recent[0]);
                    line.From = byPiece                                              ? OffLift(world, guest, passage.By.OffLift)
                                : offLift && ridden != world.Cableways.Records.end() ? ClearOf(world.Cableways, ridden->second, guest.Id, guest.Since)
                                                                                     : std::nullopt;
                    if (!line.From)
                    {
                        line.From = StandBeside(world, path.From, guest.Id);
                        if (line.From && passage.From != Came::Walked)
                            line.From = WithinReach(world, path.From, guest.Id, *line.From);
                    }
                }
                else
                    line.From = StandBeside(world, path.From, guest.Id);
            }
            if (toBreather)
                line.To = breather();
            else if (path.To && (brief || left < line.Reach()))
            {
                if (passes)
                {
                    if (const auto at = PassAt(world, path.To, guest.Id))
                    {
                        // Turned into the next run where that one begins.
                        RunLine ahead(onward->second, next->After, motion, cruising);
                        ahead.From = Stand{ *at, 0.0f };
                        ahead.Enters = enters;
                        line.To = Stand{ *at, YawOf(ahead.At(kHeadingMetres) - ahead.At(0.0f)) };
                    }
                }
                else if (restsHere)
                    line.To = RestAt(world, guest.Where, guest.Id);
                else if (const auto lift = next && next->After.Act == Guests::Activity::WithLift ? world.Lifts.find(next->After.Where) : world.Lifts.end();
                         lift != world.Lifts.end())
                {
                    // Straight to its place in the queue, or towards it.
                    const auto queue = Arrives(world, lift->second, lift->first, FindJoining(world, guest.Id, next->At), guest.Id, static_cast<f64>(next->At), now).first;
                    line.To = WithinReach(world, path.To, guest.Id, { queue.At, queue.Yaw });
                }
                else
                {
                    line.To = StandBeside(world, path.To, guest.Id);
                    if (world.Watching && line.To)
                        line.To = WithinReach(world, path.To, guest.Id, *line.To);
                }
            }
            out.Position = line.At(s);
            out.Along = s;
            out.Snow = 1.0f;
            out.Yaw = line.Heading(s, sample);
            const f32 reach = line.Reach();
            if ((line.From && skied < reach) || (line.To && left < reach))
            {
                const glm::vec3 heading = line.At(s + kHeadingMetres) - line.At(s - kHeadingMetres);
                // Into the heading of the run itself over the last metres in which At evens it out.
                const f32 within = std::min(line.From ? skied : reach, line.To ? left : reach);
                if (glm::length(glm::vec2(heading.x, heading.z)) > 1e-4f)
                    out.Yaw = MixAngle(YawOf(heading), out.Yaw, Ease((within - reach) / kTurnToRunMetres + 1.0f));
                // Out of and into how it stands there, always the same way round: by the nearest it would turn over when its
                // own heading passes the opposite one.
                const auto turning = [&](const Stand& stand, f32 end, f32 weight)
                {
                    if (weight >= 1.0f)
                        return;
                    const f32 down = YawOf(RunLine::Flat(SampleAt(path, end)));
                    out.Yaw = std::remainder(down + glm::mix(std::remainder(stand.Yaw - down, kTwoPi), std::remainder(out.Yaw - down, kTwoPi), weight), kTwoPi);
                };
                if (line.From && !through)
                    turning(*line.From, begins, Ease(skied / kTurnToRunMetres));
                if (line.To)
                    turning(*line.To, ends, Ease(left / (passes ? kTurnThroughMetres : kSwingMetres)));
            }
            out.Seconds = animation + 10.0f * Unit(guest.Id, 3);
            // On the slope: along the run by its fall, across it by its cross slope.
            // Who stands about at its ends stands upright, on the snow that is there.
            const glm::vec3 flat = RunLine::Flat(sample);
            const glm::vec3 slope = glm::normalize(glm::cross(sample.Tangent, glm::vec3(flat.z, sample.CrossGrade, -flat.x)));
            const f32 tilted = Ease(std::min(sets ? skied / line.Upright : 1.0f, stops ? left / line.Upright : 1.0f));
            out.Upright = 1.0f - tilted;
            out.Ground = slope;
            const bool nearFrom = sets && skied < line.Upright;
            if (tilted < 1.0f && !(nearFrom ? fromBreather : toBreather)) // on the run itself there is only its own slope
                out.Ground = glm::normalize(glm::mix(SnowBy(world, nearFrom ? path.From : path.To).Normal(out.Position), slope, tilted));
            // The share of the time after which so much of the run is behind it: `covered` turned round.
            const auto reached = [&](f32 way)
            {
                return way < 0.5f * full * up            ? std::sqrt(2.0f * way * up / full)
                       : way > 1.0f - 0.5f * full * ramp ? 1.0f - std::sqrt(2.0f * std::max(1.0f - way, 0.0f) * ramp / full)
                                                         : way / full + 0.5f * up;
            };
            // Setting off and stopping are as even in time as their clip, however it gets up to speed.
            f32 standing = 1.0f;
            if (nearFrom)
                standing = reached(skied / metres) / std::max(reached(line.Upright / metres), 1e-6f);
            if (stops && left < line.Upright)
                standing = std::min(standing, (1.0f - reached(skied / metres)) / std::max(1.0f - reached(1.0f - line.Upright / metres), 1e-6f));
            line.Pose(s, sets, stops, standing, out);
            if (!fallen)
                return true;

            // One of the falls there are for its skill and speed. A run too short for a turn
            // has nothing that leads into a beginner's fall.
            const f32 crash = crashAt / std::max(path.Length, 1e-3f);
            const f32 began = reached(crash);
            const f32 after = std::max(static_cast<f32>(now - begin - began * moving), 0.0f);
            const bool beginner = line.Manner.Ability == 0 && turned;
            // It rises out of the turn, still at speed, and then goes down.
            const f32 caught = turned ? kJoinSeconds : 0.0f;
            const Tumble fall = FallOf(motion, beginner, cruising, (down > 0.0 ? static_cast<f32>(kDownLeast) - kStepInSeconds : (1.0f - began) * static_cast<f32>(moving)) - caught, Unit(guest.Id ^ guest.Since, 6));
            const u32 lying = LiesAs(motion.PlayedFor(fall.Pose));
            const f32 rises = down > 0.0 ? static_cast<f32>(down) - RisesIn(lying) : std::numeric_limits<f32>::max(); // and stands at `down`
            if (after < caught)
            {
                out.Pose = GuestMotion::JoinClip(line.Manner);
                out.Hold = std::min(glm::mix(GuestMotion::JoinTurning(line.Manner), beginner ? 0.0f : GuestMotion::JoinStraight(line.Manner), after / caught), kLastPhase);
            }
            else
            {
                out.Pose = fall.Pose;
                out.Hold = std::clamp((after - caught) / fall.Seconds, 0.0f, kLastPhase);
                // Down, and still alive: it lifts its head and wipes the snow off now and then.
                if (const f32 lies = after - caught - std::max(fall.Lasts(), fall.Seconds) - 0.6f; lies > 0.0f)
                {
                    const f32 every = kLieSeconds * (1.3f + 0.9f * Unit(guest.Id, 16));
                    const f32 into = std::fmod(lies, every);
                    // Only what is over before it gets up. It ends a little before the next quarter begins.
                    const f32 stirs = after - into + kLieSeconds < rises && into < 0.98f * kLieSeconds ? into / kLieSeconds : 0.0f;
                    out.Pose = Clip::Lie;
                    out.Hold = 0.25f * (static_cast<f32>(lying) + stirs);
                }
                if (after >= rises)
                {
                    Rise(lying, after - rises, out);
                    out.Upright = Ease((after - rises) / RisesIn(lying));
                }
            }
            // Straight on, the way it was going, until the snow has stopped it.
            const f32 slid = std::clamp((after - caught) / fall.Slide, 0.0f, 1.0f);
            // As fast as it went over the snow, from side to side as well: more than along the run.
            const f32 went = std::max(cruising * glm::distance(line.At(s + 0.25f), line.At(s - 0.25f)) / 0.5f, cruising);
            const f32 gone = went * (std::min(after, caught) + 0.5f * fall.Slide * (1.0f - (1.0f - slid) * (1.0f - slid)));
            // Its heading is seen from above, and the run's own metres lie on the slope.
            const f32 seen = out.Yaw - YawOf(RunLine::Flat(sample));
            const f32 bearing = std::atan2(std::sin(seen) * glm::length(glm::vec2(sample.Tangent.x, sample.Tangent.z)), std::cos(seen));
            // From where it is, the way the skis point; the run gives the height and the edge.
            const auto across = [](const PathSample& at)
            {
                const glm::vec3 ahead = RunLine::Flat(at);
                return glm::vec3(ahead.z, 0.0f, -ahead.x);
            };
            const f32 further = std::clamp(gone * std::cos(bearing), 0.0f, path.Length - crashAt);
            const PathSample stopped = SampleAt(path, crashAt + further);
            const glm::vec3 there = out.Position + flat * (further * glm::length(glm::vec2(sample.Tangent.x, sample.Tangent.z))) + across(sample) * (gone * std::sin(bearing));
            const auto over = [&](const PathSample& at, const glm::vec3& point, f32 edge)
            {
                const glm::vec3 offset = point - at.Position;
                const f32 aside = std::clamp(glm::dot(offset, across(at)), -edge, edge);
                const f32 along = glm::dot(offset, RunLine::Flat(at));
                const f32 rise = at.Tangent.y / std::max(glm::length(glm::vec2(at.Tangent.x, at.Tangent.z)), 1e-3f);
                glm::vec3 on = at.Position + across(at) * aside + RunLine::Flat(at) * along;
                on.y = at.Position.y + at.CrossGrade * aside + rise * along;
                return on;
            };
            const f32 edge = std::max(kEdgeShare * stopped.HalfWidth, std::abs(glm::dot(out.Position - sample.Position, across(sample))));
            const f32 height = out.Position.y - over(sample, out.Position, std::numeric_limits<f32>::max()).y;
            out.Position = over(stopped, there, edge) + glm::vec3(0.0f, height, 0.0f);
            out.Along = crashAt + further;
            if (casualty && casualty->Taken > 0.0f)
            {
                // On the sled, on its back, straight down its lane. However it lay, it is laid on it at
                // once: the rescuers stand before them.
                RunLine sled(path, guest, motion, cruising);
                sled.Cycles = sled.Width = 0.0f;
                const f32 from = out.Along;
                out.Along = glm::mix(from, path.Length, std::min(casualty->Taken, 1.0f));
                const f32 joined = Ease((out.Along - from) / std::max(std::min(12.0f, 0.5f * (path.Length - from)), 0.1f));
                const PathSample here = SampleAt(path, out.Along);
                const glm::vec3 lane = sled.At(out.Along);
                out.Position = over(here, lane + (out.Position - sled.At(from)) * (1.0f - joined), std::numeric_limits<f32>::max()) + glm::vec3(0.0f, height * (1.0f - joined), 0.0f);
                out.Yaw = MixAngle(out.Yaw, YawOf(RunLine::Flat(here)), joined);
                const glm::vec3 level = RunLine::Flat(here);
                out.Ground = glm::normalize(glm::cross(here.Tangent, glm::vec3(level.z, here.CrossGrade, -level.x)));
                out.Upright = 0.0f;
                OnSled(animation, guest.Id, out);
                return true;
            }
            if (down <= 0.0 || after < down)
                return true;

            // On its feet again, and on down the run in the time that is left, from where it lay.
            const f32 start = crashAt + further;
            const f32 room = path.Length - start;
            const f32 rest = std::max(static_cast<f32>(end - begin - down - began * moving), 1e-3f);
            const f32 passed = std::clamp((after - static_cast<f32>(down)) / rest, 0.0f, 1.0f);
            const f32 off = std::min(kRunStartSeconds / rest, 0.3f);
            const f32 pace = 1.0f / (1.0f - off);
            const f32 way = passed < off ? 0.5f * pace * passed * passed / off : passed > 1.0f - off ? 1.0f - 0.5f * pace * (1.0f - passed) * (1.0f - passed) / off
                                                                                                     : pace * (passed - 0.5f * off);
            RunLine onwards(path, guest, motion, pace * room / rest, start);
            onwards.To = path.To ? StandBeside(world, path.To, guest.Id) : std::nullopt;
            const f32 at = start + way * room;
            const f32 to = path.Length - at;
            const PathSample here = SampleAt(path, at);
            const glm::vec3 lay = out.Position - onwards.At(start);
            const f32 yaw = out.Yaw;
            const f32 rejoins = std::min(std::max(12.0f, 4.0f * glm::length(glm::vec2(lay.x, lay.z))), 0.8f * room);
            const glm::vec3 onLine = onwards.At(at);
            const f32 above = onLine.y - over(here, onLine, std::numeric_limits<f32>::max()).y;
            out.Along = at;
            out.Position = over(here, onLine + lay * (1.0f - Ease((at - start) / rejoins)), std::numeric_limits<f32>::max()) + glm::vec3(0.0f, above, 0.0f);
            const glm::vec3 heading = onwards.At(at + kHeadingMetres) - onwards.At(at - kHeadingMetres);
            out.Yaw = MixAngle(yaw, YawOf(heading), Ease((at - start) / kSwingMetres));
            if (onwards.To)
                out.Yaw = MixAngle(onwards.To->Yaw, out.Yaw, Ease(to / kSwingMetres));
            const glm::vec3 level = RunLine::Flat(here);
            const glm::vec3 lies = glm::normalize(glm::cross(here.Tangent, glm::vec3(level.z, here.CrossGrade, -level.x)));
            const f32 glides = Ease(std::min((at - start) / onwards.Upright, stops ? to / onwards.Upright : 1.0f));
            out.Upright = 1.0f - glides;
            out.Ground = stops && to < onwards.Upright ? glm::normalize(glm::mix(SnowBy(world, path.To).Normal(out.Position), lies, glides)) : lies;
            // As even in time as the clip of setting off and of stopping.
            const f32 nearer = std::min(at - start, to);
            onwards.Pose(at, true, stops, std::sqrt(std::clamp(nearer / std::max(onwards.Upright, 1e-3f), 0.0f, 1.0f)), out);
            return true;
        }

        // A surface lift's clips are for who has the stem of the T-bar on the left hand. The
        // other of two has it on the right, and the rope tow's handle hangs on the right too.
        [[nodiscard]] Clip OnThisSide(Clip clip, LiftBoarding::Kind lift, u32 seat)
        {
            const bool tow = lift == LiftBoarding::Kind::RopeTow;
            const bool right = lift == LiftBoarding::Kind::TBar && seat == 1;
            if (clip == Clip::TBar)
                return tow ? Clip::RopeTow : right ? Clip::TBarRight
                                                   : clip;
            if (clip == Clip::BoardBar)
                return tow ? Clip::BoardRope : right ? Clip::BoardBarRight
                                                     : clip;
            return clip;
        }

        // The phase of a rider's clip: whole cycles from the moment the carrier has it for good
        // to the moment it lets go. The clips of getting on and off end and begin in the clip's
        // first pose, so a clip that ran by itself would jump there. By the lift's own time: when
        // the lift stops, its riders hang still.
        [[nodiscard]] f32 RidePhase(const LiftVisuals::Line& line, const LiftVisuals::RiderPose& pose)
        {
            const f64 speed = static_cast<f64>(line.Bottom.RopeSpeed) * line.ArcScale;
            const f64 taken = line.TakenAt / speed;
            const f64 released = pose.Since + static_cast<f64>(line.Top.Release - pose.FromTop) / speed;
            if (released <= taken)
                return 0.0f;
            // Counted from the line alone, which does not change from frame to frame.
            const f64 cycles = std::max(std::round(line.Rope.Outgoing() / speed / (pose.Seated ? kChairSeconds : kTBarSeconds)), 1.0);
            const f64 phase = cycles * std::clamp((pose.Since - taken) / (released - taken), 0.0, 1.0);
            return std::min(static_cast<f32>(phase - std::floor(phase)), kLastPhase);
        }

        // On its carrier, on the way onto it, or on the way out at the top.
        void MapRider(const Guests::Guest& guest, const ProxyWorld& world, const LiftVisuals::RiderPose& pose, const LiftVisuals::Line* line, u64 top,
                      f32 animation, Proxy& out)
        {
            // Towed up a slope the skis are ahead of the carrier, on the snow there.
            out.Position = glm::vec3(pose.Transform[3]) + pose.Ahead;
            out.Ground = pose.Snow;
            out.Upright = pose.Upright;
            out.Yaw = YawOf(glm::vec3(pose.Transform[2]));
            out.Roll = std::atan2(pose.Transform[0].y, pose.Transform[1].y);
            out.Pose = pose.Grip < 0 ? Clip::Queue : pose.Seated ? Clip::Chair
                                                                 : Clip::TBar;
            out.Seconds = animation + 10.0f * Unit(guest.Id, 3);
            if (!line)
                return;
            if (pose.Grip >= 0)
                out.Hold = RidePhase(*line, pose);
            out.Pose = OnThisSide(out.Pose, line->Bottom.Type, pose.Seat);
            const f32 speed = line->Bottom.RopeSpeed * static_cast<f32>(line->ArcScale);
            const f32 letGo = line->Top.Release;
            if (line->Near && pose.Grip >= 0 && pose.Since <= line->TakenAt / speed + 0.1)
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
                    OnSnow(glm::normalize(glm::mix(station.NormalAt(moment.Place, line->Yaw), pose.Snow, w)), out);
                    out.Snow = (1.0f - w) * GroundShare(moment.Place.Floor);
                    out.Yaw = MixAngle(line->Yaw, out.Yaw, w);
                    out.Roll *= w;
                    Pose(moment, animation, guest.Id, out);
                    out.Pose = OnThisSide(out.Pose, line->Bottom.Type, pose.Seat);
                    return;
                }
            }
            else if (line->Near && pose.FromTop >= letGo)
            {
                const f64 since = (pose.FromTop - letGo) / speed;
                const auto moment = LiftBoarding::Leaving(line->Top, line->Machine.CarrierCapacity, pose.Seat, since);
                const glm::vec3 own = line->Stations[1].PointAt(moment.Place, line->Yaw);
                // Off the carrier over the first moments: it is higher than the
                // ground, and on a steep line not quite where the way begins.
                const f32 w = pose.Grip < 0 ? 1.0f : Ease(static_cast<f32>(since) / 0.4f);
                out.Position = glm::mix(out.Position, own, w);
                OnSnow(glm::normalize(glm::mix(pose.Snow, line->Stations[1].NormalAt(moment.Place, line->Yaw), w)), out);
                out.Snow = w * GroundShare(moment.Place.Floor);
                out.Yaw = MixAngle(out.Yaw, line->Yaw + moment.Place.Yaw, w);
                out.Roll *= 1.0f - w;
                Pose(moment, animation, guest.Id, out);
                // Which quarter of the clip (LETS_GO in skier_motion.py).
                if (out.Pose == Clip::GetOff && line->Bottom.Type != LiftBoarding::Kind::Chair)
                    out.Hold += line->Bottom.Type == LiftBoarding::Kind::RopeTow ? 0.5f : pose.Seat == 1 ? 0.25f
                                                                                                         : 0.0f;
            }
            // Handed back, though the guest's next move is only known at the end of
            // the tick: over to its own place, out of the way of the next riders.
            const f64 settled = line->RiderTime - pose.Delivery;
            if (settled > 0.0 && pose.FromTop >= letGo)
            {
                if (const auto stand = StandBeside(world, top, guest.Id))
                {
                    const Proxy before = out;
                    Glide(SnowBy(world, top), { out.Position, out.Yaw }, *stand, static_cast<f32>(settled / LiftBoarding::kSettleSeconds), animation, guest.Id, out);
                    out.Roll = before.Roll * (1.0f - Ease(static_cast<f32>(settled / LiftBoarding::kSettleSeconds)));
                    out.Snow = glm::mix(before.Snow, 1.0f, Ease(static_cast<f32>(settled / LiftBoarding::kSettleSeconds)));
                    // Handed back while it still slides or gets up: it goes on with that.
                    if (before.Pose == Clip::GetOff || before.Pose == Clip::GlideOut || before.Pose == Clip::SetOff)
                    {
                        out.Pose = before.Pose;
                        out.Hold = before.Hold;
                    }
                }
            }
        }

        bool MapWithLift(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, const Passage& passage, Proxy& out)
        {
            using LookAhead::Came;
            const auto& sample = world.Cableways;
            const auto found = world.Lifts.find(guest.Where);
            const LiftVisuals::Line* built = BuiltLine(world, guest.Where);
            // A ride that ended before it queued here again is over.
            if (const auto it = sample.Riders.find(guest.Id);
                it != sample.Riders.end() && it->second.Lift == guest.Where && it->second.Delivery > static_cast<f64>(guest.Since))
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
            const RiderPlace* place = world.Watching ? FindJoining(world, guest.Id, guest.Since) : nullptr;
            if (!place)
                place = FindRider(world, guest.Id);
            if (place && place->OnLine)
            {
                const f64 ride = std::max<f64>(line.RideSeconds * place->Slower, 1.0);
                const f32 f = static_cast<f32>(std::clamp(1.0 - (static_cast<f64>(place->Arrival) - now) / ride, 0.0, 1.0));
                if (f >= 1.0f)
                {
                    // Off the line, waiting for the lift to hand it back at the next
                    // tick: standing around the top station, not piled on its end.
                    const auto stand = StandBeside(world, line.To, guest.Id);
                    Standing(stand ? stand->Position : line.Top, stand ? stand->Yaw : YawOf(forward), animation, guest.Id, out);
                    OnSnow(SnowBy(world, line.To).Normal(out.Position), out);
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
                {
                    at.y = ground;
                    const f32 length = std::max(glm::distance(glm::vec2(line.Bottom.x, line.Bottom.z), glm::vec2(line.Top.x, line.Top.z)), 1.0f);
                    const f32 metre = 1.0f / length;
                    const f32 rise = (GroundAlong(line, f + metre) - GroundAlong(line, f - metre)) * 0.5f;
                    out.Ground = glm::normalize(glm::vec3(-forward.x * rise, 1.0f, -forward.z * rise));
                    out.Upright = LiftBoarding::UprightOnTow(f * length, (1.0f - f) * length);
                }
                out.Position = at;
                out.Yaw = YawOf(forward);
                out.Pose = line.Aerial ? Clip::Chair : OnThisSide(Clip::TBar, line.Queue.Type, place->Across > 0.0f ? 1u : 0u);
                out.Seconds = animation + 10.0f * Unit(guest.Id, 3);
                return true;
            }
            // In the queue, or on the way from it to the carrier. A guest the lift has
            // just handed back within this tick stands at the head until the guests take it.
            auto queue = QueueAt(world, line, guest.Where, place, guest.Id, now, now);
            const auto leaving = LeavingOf(built);
            // It comes over from where it stood when it chose this lift, which is
            // known since the end of that tick. Watched, it comes over from where its
            // run or its ride ended, at the second it did.
            std::optional<Stand> stand;
            f32 soonest = 0.0f; // seconds until the place it skied to is its own
            if (place && line.From && world.TickSeconds > 0.0)
            {
                if (world.Watching && passage.From == Came::Lift)
                {
                    const auto ridden = sample.Records.find(guest.Recent[0]);
                    stand = ridden == sample.Records.end() ? std::nullopt : ClearOf(sample, ridden->second, guest.Id, guest.Since);
                    if (!stand)
                        stand = StandBeside(world, line.From, guest.Id);
                }
                else if (world.Watching && passage.From != Came::Other && passage.From != Came::Stood && passage.From != Came::Walked)
                {
                    if (passage.By.Rest != 0)
                        stand = RestAt(world, passage.By.Rest, guest.Id);
                    else if (passage.By.OffLift != 0)
                        stand = OffLift(world, guest, passage.By.OffLift);
                    if (!stand)
                    {
                        const auto [there, ahead] = Arrives(world, line, guest.Where, place, guest.Id, KnownFrom(world, guest.Since), now);
                        stand = WithinReach(world, line.From, guest.Id, { there.At, there.Yaw });
                        soonest = ahead;
                    }
                }
                else
                {
                    stand = StandBeside(world, line.From, guest.Id);
                    if (stand && passage.From == Came::Stood)
                        stand = WithinReach(world, line.From, guest.Id, *stand);
                }
            }
            const auto wayBetween = [&](const glm::vec3& from, const glm::vec3& to)
            {
                return built ? LiftBoarding::WayToQueue(built->Bottom, InStation(*built, from), InStation(*built, to)) : LiftBoarding::Way{};
            };
            // Who comes from a lesson, was turned away by a lift or has just arrived was not on its way in the picture. If it is
            // too late for the way round the station it comes into the picture on the way every
            // passenger takes to the carrier, a little behind, and catches up.
            const bool unseen = world.Watching && passage.From == Came::Other;
            if (stand && built && unseen && queue.Index < leaving.size())
            {
                const auto& own = leaving[queue.Index];
                const f64 known = KnownFrom(world, guest.Since);
                const f64 left = own.Pass - known;
                // By where it would be when it came, so that the answer stays the same all the way.
                if (own.Leave <= known &&
                    wayBetween(stand->Position, QueueAt(world, line, guest.Where, place, guest.Id, known, now).At).Length() / kJoinSpeed > left - kJoinSpare)
                {
                    const f64 behind = std::min(known - own.Leave, 0.5 * std::max(left, 0.0));
                    const f64 caught = std::clamp((now - known) / std::max(0.8 * left, 1e-3), 0.0, 1.0);
                    queue = QueueAt(world, line, guest.Where, place, guest.Id, now - behind * (1.0 - caught), now);
                    stand.reset();
                }
            }
            f64 settling = 0.0; // seconds it takes to get to its place
            // Later than that it has long been there, and done with what it does on coming.
            // By the lift's own time where that stands still.
            if (stand && (built ? std::min(now, built->RiderTime) : now) - KnownFrom(world, guest.Since) < (world.Watching ? 60.0 : static_cast<f64>(kJoinMost)) + 20.0)
            {
                const f64 known = KnownFrom(world, guest.Since);
                const f64 since = now - known;
                // It goes to where its place will be when it gets there, not after a place that moves with
                // the queue: then the way round the station, and the steps on it, stay the same.
                // Estimate distance first and call WayToQueue at most once (or twice if a detour round
                // the station changed the walk duration), keeping the endpoint exact at `known + seconds`.
                f32 seconds = 6.0f;
                const auto updateSeconds = [&](f32 length)
                {
                    f32 next = std::clamp(length / kJoinSpeed, std::max(kJoinLeast, soonest), world.Watching ? 60.0f : kJoinMost);
                    if (queue.Index < leaving.size())
                    {
                        const f32 left = static_cast<f32>(leaving[queue.Index].Pass - known);
                        const f32 quickest = unseen ? kJoinQuick : kJoinPeak * length / kFastestSkiing;
                        next = std::min(next, std::max(left - kJoinSpare, std::min(left, quickest)));
                    }
                    return next;
                };
                for (u32 i = 0; i < 2; ++i)
                {
                    const glm::vec3 to = QueueAt(world, line, guest.Where, place, guest.Id, known + seconds, now).At;
                    seconds = updateSeconds(glm::distance(stand->Position, to));
                }
                InQueue then = QueueAt(world, line, guest.Where, place, guest.Id, known + seconds, now);
                LiftBoarding::Way way = wayBetween(stand->Position, then.At);
                if (built)
                {
                    const f32 detoured = updateSeconds(way.Length());
                    if (std::abs(detoured - seconds) > 0.01f)
                    {
                        seconds = detoured;
                        then = QueueAt(world, line, guest.Where, place, guest.Id, known + seconds, now);
                        way = wayBetween(stand->Position, then.At);
                    }
                }
                const Stand there{ then.At, then.Yaw };
                settling = seconds;
                if (since < seconds)
                {
                    const f32 share = static_cast<f32>(std::max(since, 0.0)) / seconds;
                    if (built)
                    {
                        // Who comes at the same time goes beside the others, not in their place.
                        const f32 lane = 0.42f * (static_cast<f32>(place->Ordinal * 2 % 5) - 2.0f);
                        Walk(*built, way, *stand, there, share, seconds, lane, then.Moment.Look == LiftBoarding::Pose::Shuffle ? then.Moment.Share : 0.0f, then.Moment.Place.Floor, animation, guest.Id, out);
                    }
                    else
                        Glide(SnowBy(world, line.From), *stand, there, share, animation, guest.Id, out);
                    return true;
                }
            }
            out.Position = queue.At;
            out.Yaw = queue.Yaw;
            OnSnow(built ? built->Stations[0].NormalAt(queue.Moment.Place, built->Yaw) : QueueNormalAt(line, forward, -queue.Moment.Place.At.z), out);
            out.Snow = GroundShare(queue.Moment.Place.Floor);
            // It comes to its place standing as everybody does.
            LiftBoarding::Moment moment = queue.Moment;
            const f64 stands = now - KnownFrom(world, guest.Since) - settling;
            if (moment.Way > 0.0f)
                moment.Way = LiftBoarding::WayTo(moment.Way, Ease(static_cast<f32>(stands / LiftBoarding::kIntoWay)));
            Pose(moment, animation, guest.Id, out);
            if (built && queue.Index < leaving.size())
                out.Pose = OnThisSide(out.Pose, built->Bottom.Type, leaving[queue.Index].Seat);
            // What it would have been doing already when it came is not begun in the middle.
            // By the lift's own time, as what it does: a stop holds both.
            if (queue.Moment.Into > 0.0 && queue.Moment.Into > (built ? built->RiderTime : now) - KnownFrom(world, guest.Since) - settling)
                Standing(queue.At, queue.Yaw, animation, guest.Id, out);
            return true;
        }

        // The sled's floor is this far above the snow.
        constexpr f32 kSledHeight = 0.08f;

        // Steps on skis to a shelter and back. At the watch speed a step is as long as the way it covers.
        void Step(f32 walked, bool watching, f32 animation, u64 id, Proxy& out)
        {
            out.Pose = Clip::Shuffle;
            if (watching)
                out.Hold = std::min(walked / kStepMetres - std::floor(walked / kStepMetres), kLastPhase);
            else
                out.Seconds = animation + 10.0f * Unit(id, 3);
        }

        // The metres of two steps, SKIS_LENGTH and WALK_LENGTH in people_motion.py: played by the way walked, so no
        // foot slides.
        constexpr f32 kStepsWithSkis = 1.16f;
        constexpr f32 kStepsWithout = 1.30f;
        void OnFoot(Clip clip, f32 cycles, bool watching, Proxy& out)
        {
            out.Pose = clip;
            // Faster than the watch speed a way goes by in no time: then the legs keep their own.
            if (watching)
                out.Hold = std::min(cycles - std::floor(cycles), kLastPhase);
        }

        // Where somebody stands by a node after a run that ended there: at the watch speed a
        // run ends within reach of where it leads (MapSkiing).
        [[nodiscard]] std::optional<Stand> StoppedBeside(const ProxyWorld& world, u64 node, u64 guest)
        {
            const auto stand = StandBeside(world, node, guest);
            return stand && world.Watching ? std::optional(WithinReach(world, node, guest, *stand)) : stand;
        }

        // Over to the hut or restaurant from the place it stopped at, and back again before
        // its break is over. Inside in between.
        bool MapResting(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, Proxy& out)
        {
            constexpr f32 kPace = 1.4f;
            const auto shelter = world.Shelters.find(guest.Day.Facility);
            const f64 gone = std::max(now - KnownFrom(world, guest.Since), 0.0), left = std::max(static_cast<f64>(guest.WakeAt) - now, 0.0);
            const bool back = left < gone;
            const auto stand = shelter == world.Shelters.end() ? std::nullopt
                               : back                          ? StandBeside(world, guest.Where, guest.Id)
                                                               : StoppedBeside(world, guest.Where, guest.Id);
            if (!stand)
                return false;
            const glm::vec3 way = shelter->second.Middle - stand->Position;
            const glm::vec2 flat(way.x, way.z);
            const f32 length = glm::length(flat);
            // Where that line meets the wall (in the shelter's rotated frame).
            const f32 c = std::cos(shelter->second.Heading), s = std::sin(shelter->second.Heading);
            const glm::vec2 localFlat(flat.x * c - flat.y * s, flat.x * s + flat.y * c);
            const glm::vec2 share = shelter->second.Half / glm::max(glm::abs(localFlat), glm::vec2(1e-3f));
            const f32 outside = length * std::max(1.0f - std::min(share.x, share.y), 0.0f);
            const f32 done = static_cast<f32>(std::min(gone, left)) * kPace;
            if (done > outside)
                return false;
            const f32 yaw = back ? YawOf(-way) : YawOf(way);
            Standing(stand->Position + way * (length > 1e-3f ? done / length : 0.0f), MixAngle(stand->Yaw, yaw, Ease(done / 1.0f)), animation, guest.Id, out);
            OnSnow(SnowBy(world, guest.Where).Normal(out.Position), out);
            if (done > 0.0f)
                Step(back ? outside - done : done, world.Watching, animation, guest.Id, out);
            return true;
        }

        // In a class: over from the place it stopped at, in the class from its next round on, and back again before the
        // lesson is over.
        bool MapLearning(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, Proxy& out)
        {
            constexpr f32 kPace = 1.4f;     // metres a second
            constexpr f64 kJustCame = 30.0; // seconds: later than that nobody saw it set off
            const f64 known = KnownFrom(world, guest.Since), left = static_cast<f64>(guest.WakeAt) - now;
            const auto pupil = std::ranges::lower_bound(world.Classes.Pupils, guest.Id, {}, &SkiClass::Attendance::Guest);
            if (pupil == world.Classes.Pupils.end() || pupil->Guest != guest.Id)
            {
                // The picture is ahead of the school's register, or the school was demolished during the lesson.
                const auto stand = now - known < kJustCame ? StandBeside(world, guest.Where, guest.Id) : std::nullopt;
                if (!stand)
                    return false;
                Standing(stand->Position, stand->Yaw, animation, guest.Id, out);
                OnSnow(SnowBy(world, guest.Where).Normal(out.Position), out);
                return true;
            }
            const auto meadow = world.Classes.Meadows.find(pupil->School);
            // The top of its lane: where it stands when its turn comes.
            const auto first = meadow == world.Classes.Meadows.end() ? std::nullopt : SkiClass::At(meadow->second, pupil->Place, SkiClass::NextTurn(pupil->Place, 0.0f));
            if (!first)
                return false; // no room outside for its group: it is in the school
            auto& visit = world.Classes.Visits[guest.Id];
            const auto between = [&](const glm::vec3& from, const glm::vec3& to, std::vector<glm::vec3>& way)
            {
                TArray<LiftBoarding::Area> solids;
                solids.Append(AreasBy(world, guest.Where).data(), static_cast<i32>(AreasBy(world, guest.Where).size()));
                for (const LiftBoarding::Area& one : world.Buildings)
                {
                    const auto box = LiftBoarding::Solid(one);
                    if (box.Crosses({ from.x, from.z }, { to.x, to.z }, 15.0f) && std::ranges::none_of(solids, [&](const LiftBoarding::Area& other)
                                                                                                       { return glm::distance(other.Origin, one.Origin) < 0.01f; }))
                        solids.Add(one);
                }
                TArray<glm::vec2> corners;
                (void)LiftBoarding::RoundAreas({ solids.GetData(), static_cast<sizet>(solids.Num()) }, { from.x, from.z }, { to.x, to.z }, corners);
                way.assign(1, from);
                for (const glm::vec2 at : corners)
                    way.push_back({ at.x, 0.0f, at.y });
                way.push_back(to);
                f32 length = 0.0f, along = 0.0f;
                for (sizet i = 1; i < way.size(); ++i)
                    length += glm::distance(glm::vec2(way[i].x, way[i].z), glm::vec2(way[i - 1].x, way[i - 1].z));
                for (sizet i = 1; i + 1 < way.size(); ++i)
                {
                    along += glm::distance(glm::vec2(way[i].x, way[i].z), glm::vec2(way[i - 1].x, way[i - 1].z));
                    way[i].y = glm::mix(from.y, to.y, along / std::max(length, 0.1f));
                }
                return length;
            };
            // `done` metres of the way, in steps; turned out of `before` and into `after` at its ends.
            const auto walk = [&](const std::vector<glm::vec3>& way, f32 length, f32 done, f32 before, f32 after)
            {
                f32 rest = done;
                sizet piece = 1;
                const auto metres = [&](sizet i)
                { return glm::distance(glm::vec2(way[i].x, way[i].z), glm::vec2(way[i - 1].x, way[i - 1].z)); };
                while (piece + 1 < way.size() && rest > metres(piece))
                    rest -= metres(piece++);
                const glm::vec3 along = way[piece] - way[piece - 1];
                f32 yaw = YawOf(along);
                if (piece > 1)
                    yaw = MixAngle(YawOf(way[piece - 1] - way[piece - 2]), yaw, Ease(rest / 1.0f));
                yaw = MixAngle(MixAngle(before, yaw, Ease(done / 1.0f)), after, Ease(1.0f - (length - done) / 1.0f));
                Standing(glm::mix(way[piece - 1], way[piece], std::clamp(rest / std::max(metres(piece), 1e-3f), 0.0f, 1.0f)), yaw, animation, guest.Id, out);
                OnSnow(ClassNormal(world.Classes, guest.Id), out);
                out.Yields = Ease(done / 1.5f) * Ease((length - done) / 1.5f);
                Step(done, world.Watching, animation, guest.Id, out);
            };
            const auto stand = StandBeside(world, guest.Where, guest.Id);
            if (visit.Since != guest.Since || visit.Place != pupil->Place || visit.Key != world.Classes.GroundKey)
            {
                // A class whose ground was built over goes on at its new place.
                const bool moved = visit.Since == guest.Since;
                visit = { .Since = guest.Since, .Key = world.Classes.GroundKey, .Place = pupil->Place };
                visit.Begins = now - known < kJustCame && !moved ? -1.0f : 0.0f;
                visit.Sets = now;
                if (const auto from = StoppedBeside(world, guest.Where, guest.Id); visit.Begins < 0.0f && from)
                {
                    visit.Yaw = from->Yaw;
                    visit.Length = between(from->Position, first->Position, visit.Way);
                }
                else
                    visit.Begins = 0.0f;
            }
            // No more than a quarter of the lesson each way, and home in time.
            const f64 quarter = 0.25 * std::max(static_cast<f64>(guest.WakeAt - guest.Since), 1.0);
            if (visit.Begins < 0.0f && !visit.Leaves)
            {
                const f64 takes = std::clamp(static_cast<f64>(visit.Length) / kPace, 0.1, quarter);
                if (now < visit.Sets + takes)
                {
                    walk(visit.Way, visit.Length, visit.Length * static_cast<f32>(std::max(now - visit.Sets, 0.0) / takes), visit.Yaw, first->Yaw);
                    return true;
                }
                visit.Begins = SkiClass::NextTurn(pupil->Place, animation);
            }
            auto pose = animation < visit.Begins ? *first : *SkiClass::At(meadow->second, pupil->Place, animation);
            if (stand)
            {
                const f64 takes = std::min(static_cast<f64>(1.3f * glm::distance(pose.Position, stand->Position)) / kPace + 2.0, quarter);
                if (!visit.Leaves && left < takes)
                {
                    visit.Leaves = pose;
                    visit.Sets = now;
                    visit.Length = between(pose.Position, stand->Position, visit.Way);
                }
                if (visit.Leaves && static_cast<f64>(guest.WakeAt) > visit.Sets)
                {
                    const f64 share = std::clamp((now - visit.Sets) / (static_cast<f64>(guest.WakeAt) - visit.Sets), 0.0, 1.0);
                    walk(visit.Way, visit.Length, visit.Length * static_cast<f32>(share), visit.Leaves->Yaw, stand->Yaw);
                    return true;
                }
            }
            Standing(pose.Position, pose.Yaw, animation, guest.Id, out);
            OnSnow(ClassNormal(world.Classes, guest.Id), out);
            if (pose.Skiing)
            {
                out.Pose = Clip::Snowplough;
                out.Upright = 0.0f;
            }
            else if (pose.Steps >= 0.0f)
            {
                // Up the slope sideways, ski by ski, or round on the spot.
                out.Pose = pose.Aside ? Clip::SideStep : Clip::Shuffle;
                out.Hold = std::min(pose.Steps - std::floor(pose.Steps), kLastPhase);
            }
            return true;
        }

        // In the start valley, between the edge of the map or the village and the lift.
        bool MapOnTheWay(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, const Passage& passage, Proxy& out)
        {
            ValleyVisuals::Seen seen;
            seen.From = KnownFrom(world, guest.Since);
            seen.AtOnce = world.Watching || world.TickSeconds <= 0.0;
            seen.Coaches = passage.Coaches;
            seen.Calendar = world.Calendar;
            // It comes to its own place by the station, and goes home from where it stopped.
            if (const auto stand = guest.About == Guests::Errand::Home ? StoppedBeside(world, guest.Home, guest.Id) : StandBeside(world, guest.Home, guest.Id))
                seen.Station = ValleyVisuals::Spot{ stand->Position, stand->Yaw };
            const auto figure = ValleyVisuals::Person(world.Valley, guest, now, seen);
            if (!figure)
                return false;
            Standing(figure->At.Position, figure->At.Yaw, animation, guest.Id, out);
            switch (figure->Pose)
            {
                case ValleyVisuals::Look::Stand:
                    break;
                case ValleyVisuals::Look::Walk:
                {
                    out.Yields = Ease(figure->Walked / 3.0f) * Ease(figure->Left / 3.0f);
                    // Mostly on the shoulder (the owner, #2209).
                    const f32 way = Unit(guest.Id, 50);
                    OnFoot(way < 0.7f ? Clip::Walk : way < 0.85f ? Clip::WalkUnderArm
                                                                 : Clip::WalkInHand,
                           figure->Walked / kStepsWithSkis, world.Watching, out);
                    break;
                }
                case ValleyVisuals::Look::OnFoot:
                    out.Yields = Ease(figure->Walked / 3.0f) * Ease(figure->Left / 3.0f);
                    OnFoot(Clip::OnFoot, figure->Walked / kStepsWithout, world.Watching, out);
                    break;
                case ValleyVisuals::Look::Carry:
                    out.Pose = Clip::StandWithSkis;
                    break;
                case ValleyVisuals::Look::TakeSkis:
                case ValleyVisuals::Look::PutOnSkis:
                    out.Pose = figure->Pose == ValleyVisuals::Look::TakeSkis ? Clip::TakeSkis : Clip::PutOnSkis;
                    out.Hold = std::clamp(figure->Share, 0.0f, kLastPhase);
                    break;
                case ValleyVisuals::Look::Lie:
                    OnSled(animation, guest.Id, out);
                    break;
            }
            out.Ground = figure->Up;
            out.Upright = figure->Pose == ValleyVisuals::Look::Lie ? 0.0f : 1.0f;
            if (guest.About == Guests::Errand::Opening)
                OnSnow(SnowBy(world, guest.Home).Normal(out.Position), out);
            return true;
        }

        // Each body's owner entity: the crowd renderer's input for that model.
        void CreateOwners(Scene& scene, CrowdState& state, bool loadModels)
        {
            state.Created = true;
            const auto& motion = GuestMotion::Active();
            for (u32 body = 0; body < motion.Bodies.size(); ++body)
            {
                const auto& wears = motion.Bodies[body];
                const auto& names = motion.Sets[wears.Set].Clips;
                Entity owner = scene.CreateEntity("Kestrel Guest Crowd " + wears.Name);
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

                const std::string path = (Project::GetAssetDirectory() / wears.Model).generic_string();
                auto model = Ref<AnimatedModel>::Create(path);
                if (!model || model->GetMeshes().empty() || model->GetAnimations().empty())
                {
                    // Guests without a body are a broken package, not a style choice.
                    OLO_ERROR("[Kestrel] Guests on screen: the skier '{}' did not load; guests of this body are not drawn", path);
                    continue;
                }
                (void)ModelImporter::PopulateAnimatedEntity(owner, model, path, /*resetPlaybackState=*/false);
                // One MaterialComponent would paint every part (jacket, skin, skis)
                // with the first material: the crowd draws the model's own per part.
                if (owner.HasComponent<MaterialComponent>())
                    owner.RemoveComponent<MaterialComponent>();
                if (!owner.HasComponent<AnimationStateComponent>())
                {
                    OLO_ERROR("[Kestrel] Guests on screen: the skier '{}' has no skeleton or clips; guests of this body are not drawn", path);
                    continue;
                }
                auto& animation = owner.GetComponent<AnimationStateComponent>();
                for (u32 clip = 0; clip < kClipCount; ++clip)
                {
                    for (sizet i = 0; i < animation.m_AvailableClips.size(); ++i)
                    {
                        const auto& available = animation.m_AvailableClips[i];
                        if (available && available->Name == names[clip])
                        {
                            clips.Index[clip] = static_cast<i32>(i);
                            clips.Duration[clip] = available->Duration > 0.0f ? available->Duration : 1.0f;
                            break;
                        }
                    }
                    if (clips.Index[clip] < 0)
                        OLO_ERROR("[Kestrel] Guests on screen: the skier '{}' has no clip '{}'; those guests stand in its resting clip", path, names[clip]);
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

    } // namespace

    // Once per displayed frame (called from KestrelModule's GameModuleRegistry::SetFramePresentation).
    void PresentFrame(Scene& scene, f32 frameSeconds)
    {
        // The module's one frame hook, so what the camera must not enter goes out from here too.
        CameraObstacles::Present(scene);
        // A host that steps time itself (a film) has no Application and no real
        // seconds to measure: everything the player sees, by the step it passes.
        // Its dry run renders nothing, so it loads no lift or guest models. It has
        // the buildings, which a camera can stand in.
        if (GameModuleHost::IsHostTimeFixed())
        {
            // Here and not on the next step, which only draws them in a window:
            // the film's first frame shows them.
            Construction::DrawBuildings(scene);
            WinterLook::Present(scene, frameSeconds);
            Present(scene, frameSeconds, scene.IsRenderingEnabled());
            Picture::Mode::PresentFrame(scene);
            return;
        }
        const Application* app = Application::TryGet();
        if (!app || app->IsHeadless())
            return;
        WinterLook::Present(scene, frameSeconds);
        OLO_PERF_SCOPE_AUTO("Kestrel.GuestCrowd");
        if (!Stress::Preview(scene, frameSeconds))
            Present(scene, -1.0f, true);
        // After everyone is in place: a picture mode's camera may follow one of them.
        Picture::Mode::PresentFrame(scene);
    }

    u32 BodyCount()
    {
        return static_cast<u32>(GuestMotion::Active().Bodies.size());
    }

    TArray<glm::vec3> DirectionsOf(std::span<const glm::vec3> points)
    {
        TArray<glm::vec3> out;
        out.Init(glm::vec3(0.0f), static_cast<i32>(points.size()));
        for (sizet i = 1; i < points.size(); ++i)
        {
            const glm::vec3 stretch = points[i] - points[i - 1];
            if (glm::dot(stretch, stretch) <= 1e-8f)
                continue;
            out[static_cast<i32>(i - 1)] += glm::normalize(stretch);
            out[static_cast<i32>(i)] += glm::normalize(stretch);
        }
        return out;
    }

    void RecallSeats(const KestrelGuestsComponent& guests, u64 now, ProxyWorld& world)
    {
        auto& cableways = world.Cableways;
        // Who shared a carrier: the lift, and the second it handed them back.
        using Carrier = std::pair<u64, u64>;
        std::map<Carrier, std::set<u32>> taken;
        struct Unseated
        {
            u64 Guest;
            u64 Lift;
            u64 Since;
        };
        TArray<Unseated> without;
        for (const auto& guest : guests.Present)
        {
            const u64 lift = guest.Recent[0];
            if (lift == 0 || guest.Since + LiftVisuals::kSeatKnownSeconds < now)
                continue;
            const auto ridden = world.Lifts.find(lift);
            const LiftVisuals::Line* built = BuiltLine(world, lift);
            if (ridden == world.Lifts.end() || !built)
                continue;
            // Its record begins with the end of that ride only if it is, or sets off from,
            // where the lift let it off. Later it began with something else.
            u64 from = 0;
            if (guest.Act == Guests::Activity::Deciding)
                from = guest.Where;
            else if (const auto run = guest.Act == Guests::Activity::Skiing ? world.Runs.find(guest.Where) : world.Runs.end(); run != world.Runs.end())
                from = run->second.From;
            else if (const auto next = guest.Act == Guests::Activity::WithLift ? world.Lifts.find(guest.Where) : world.Lifts.end(); next != world.Lifts.end())
                from = next->second.From;
            if (from == 0 || from != ridden->second.To)
                continue;
            const Carrier carrier{ lift, guest.Since };
            const auto seat = cableways.Seats.find(guest.Id);
            if (seat != cableways.Seats.end() && seat->second.Lift == lift && std::abs(seat->second.Delivery - static_cast<f64>(guest.Since)) < 0.5)
                taken[carrier].insert(seat->second.Index);
            else
                without.Add({ guest.Id, lift, guest.Since });
        }
        for (const auto& [guest, lift, since] : without)
        {
            // The first free one. More than a carrier holds came off together: see ClearOf.
            auto& seats = taken[{ lift, since }];
            u32 index = 0;
            while (seats.contains(index))
                ++index;
            seats.insert(index);
            cableways.Seats.insert_or_assign(guest, LiftVisuals::World::Seat{ lift, index, static_cast<f64>(since) });
        }
    }

    static void RefreshKeepOut(const Scene& scene, ProxyWorld& world)
    {
        ValleyVisuals::Refresh(scene, world.Valley);
        const auto* site = Construction::Find(scene);
        const u64 read = Mix(PisteNetwork::RevisionOf(scene) ^ Mix((world.Valley.Valley ? world.Valley.GroundKey : 0) ^ Mix(site ? site->Revision : 0)));
        if (read == world.KeepOutRead)
            return;
        world.KeepOutRead = read;
        world.KeepOut.Reset();
        world.Aprons.Reset();
        world.Buildings.Reset();
        ValleyVisuals::CollectBuildings(scene, world.Valley, world.Buildings);
        ValleyVisuals::CollectKeepOuts(scene, world.Valley, world.KeepOut, &world.Aprons);
        ValleyVisuals::ReadOffices(scene, world.Valley);
        ValleyVisuals::FitOffices(world.Valley, { world.KeepOut.GetData(), static_cast<sizet>(world.KeepOut.Num()) });
        ValleyVisuals::CollectForecourts(world.Valley, world.Aprons);
        // By what is there: most new revisions of the network move no piste.
        u64 key = 0x510E527FADE682D1ull;
        for (const auto* all : { &world.KeepOut, &world.Aprons })
        {
            for (const auto& one : *all)
            {
                for (const f32 value : { one.A.x, one.A.y, one.B.x, one.B.y, one.HalfWidth })
                    key = Mix(key ^ std::bit_cast<u32>(value));
            }
        }
        world.KeepOutKey = key;
        world.Cableways.KeepOut = { world.KeepOut.GetData(), static_cast<sizet>(world.KeepOut.Num()) };
        world.Cableways.Aprons = { world.Aprons.GetData(), static_cast<sizet>(world.Aprons.Num()) };
        world.Cableways.Buildings = { world.Buildings.GetData(), static_cast<sizet>(world.Buildings.Num()) };
        world.Cableways.KeepOutKey = key;
    }

    // Where no class is taught: where nobody waits, and the lifts with these queues (in the order of LiftVisuals::World::Drawn).
    static TArray<LiftBoarding::KeepOut> ClassKeepOutOf(const LiftVisuals::World& cableways, std::span<const LiftBoarding::KeepOut> keepOut, std::span<const LiftBoarding::KeepOut> aprons,
                                                        const std::function<const LiftBoarding::Valley&(i32)>& queueOf)
    {
        TArray<LiftBoarding::KeepOut> out;
        out.Append(keepOut.data(), static_cast<i32>(keepOut.size()));
        out.Append(aprons.data(), static_cast<i32>(aprons.size()));
        for (i32 i = 0; i < cableways.Drawn.Num(); ++i)
        {
            const auto& line = cableways.Lines.at(cableways.Drawn[i]);
            const LiftBoarding::Valley& queue = queueOf(i);
            const glm::vec2 ahead(line.Layout.Direction()), bottom(line.Layout.Bottom), top(line.Layout.Top);
            LiftBoarding::AddKeepOuts(queue, bottom, ahead, true, out);
            LiftBoarding::AddNearby(queue, bottom, ahead, 120, out);
            LiftBoarding::AddKeepOuts(line.Top, top, ahead, out);
            // All of the line: those who ride a tow are on the snow under it.
            out.Add({ bottom, top, queue.HalfGauge + 1.5f, false, false, true });
        }
        return out;
    }

    void Refresh(const Scene& scene, ProxyWorld& world)
    {
        RefreshKeepOut(scene, world);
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
        liftsKey = Mix(liftsKey ^ groundKey ^ Mix(world.KeepOutKey ^ Mix(world.Cableways.QueueKey)));

        // What was built changes much that is worked out once. In the game no picture does all of it: first the ground, then
        // picture by picture the queues (LiftVisuals::World::Laying), then who stands where beside them, then the classes.
        bool busy = false;
        const auto later = [&]
        { return world.Cableways.Gradual && (busy || world.Cableways.Laying); };
        if (revision != world.NetworkRevision || groundKey != world.GroundKey)
        {
            busy = true;
            world.NetworkRevision = revision;
            world.GroundKey = groundKey;
            world.Runs.clear();
            world.Nodes.clear();
            world.Snow.clear();
            world.Ways.clear();
            world.Aside.clear();
            world.Shelters.clear();
            if (const auto* site = Construction::Find(scene))
            {
                // Demolished ones too: somebody may still be inside.
                for (const auto& record : site->Records)
                {
                    if (record.Kind == Construction::Kind::Building && Guests::ServesFood(record.Definition.ToView()))
                        world.Shelters.emplace(record.Id, Shelter{ record.Center - glm::vec3(0.0f, 0.5f * record.Size.y, 0.0f),
                                                                   0.5f * glm::vec2(record.Size.x, record.Size.z), record.TargetHeight });
                }
            }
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
                        path.Narrowest = path.Points.Num() == 1 ? path.HalfWidth.Last() : std::min(path.Narrowest, path.HalfWidth.Last());
                    }
                    path.Length = path.Along.IsEmpty() ? 0.0f : path.Along.Last();
                    path.From = corridor.Edge.From;
                    path.To = corridor.Edge.To;
                    path.Direction = DirectionsOf({ path.Points.GetData(), static_cast<sizet>(path.Points.Num()) });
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
                            const glm::vec3& delta = path.Direction[i]; // as the skiers beside the middle are placed
                            const glm::vec2 along(delta.x, delta.z);
                            if (glm::dot(along, along) < 1e-6f)
                                continue;
                            const glm::vec2 side = glm::vec2(along.y, -along.x) / glm::length(along); // the skier's +X
                            const glm::vec3& at = path.Points[i];
                            const auto centre = Construction::ReadDrawnHeight(scene, *site, { at.x, at.z });
                            if (!centre || std::abs(*centre - at.y) > kStationAgreement)
                                continue;
                            const auto left = Construction::ReadDrawnHeight(scene, *site, glm::vec2(at.x, at.z) - side * kCrossProbeMetres);
                            const auto right = Construction::ReadDrawnHeight(scene, *site, glm::vec2(at.x, at.z) + side * kCrossProbeMetres);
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
                    else if (const auto ground = site ? Construction::ReadDrawnHeight(scene, *site, { node.Position.X * 0.01f, node.Position.Z * 0.01f })
                                                      : std::nullopt)
                        height = *ground;
                    world.Nodes.emplace(id, Metres(node.Position, height));
                    if (!site)
                        continue;
                    // As far round it as anybody stands or passes there.
                    LiftVisuals::GroundGrid grid;
                    grid.Step = 2.0f;
                    grid.First = { -8.0f, -8.0f };
                    grid.Across = grid.Down = 9;
                    grid.Heights.Init(height, grid.Across * grid.Down);
                    bool all = true;
                    for (i32 i = 0; i < grid.Heights.Num() && all; ++i)
                    {
                        const glm::vec2 offset = grid.First + grid.Step * glm::vec2(static_cast<f32>(i % grid.Across), static_cast<f32>(i / grid.Across));
                        const auto ground = Construction::ReadDrawnHeight(scene, *site, glm::vec2(node.Position.X, node.Position.Z) * 0.01f + offset);
                        all = ground.has_value();
                        if (ground)
                            grid.Heights[i] = *ground;
                    }
                    if (all)
                        world.Snow.emplace(id, std::move(grid));
                }
                FindWays(world);
            }
            world.LiftsKey = ~liftsKey; // the stations may have moved
        }
        bool placesDue = liftsKey != world.LiftsKey || fingerprint != world.ContentFingerprint;
        u64 linksKey = world.LinksKey;
        if (placesDue)
        {
            // By the lifts and where they begin and end: with others than before nothing can wait.
            linksKey = Mix(world.Nodes.size() ^ fingerprint);
            for (const auto& [id, at] : world.Nodes)
                linksKey += Mix(id ^ Mix((static_cast<u64>(std::bit_cast<u32>(at.x)) << 32) | std::bit_cast<u32>(at.z)));
            for (const Lifts::Lift& lift : lifts ? std::span(lifts->Operated.GetData(), static_cast<sizet>(lifts->Operated.Num())) : std::span<const Lifts::Lift>{})
            {
                const auto record = world.Cableways.Records.find(lift.Id);
                linksKey = Mix(linksKey ^ lift.Id ^ Mix(lift.LengthMetres ^ Mix(record == world.Cableways.Records.end() ? 0 : record->second)));
            }
            placesDue = !later() || linksKey != world.LinksKey;
        }
        const auto* visitors = Guests::Find(scene);
        const sizet room = std::bit_ceil(std::max<sizet>(4 * (visitors ? static_cast<sizet>(visitors->Present.Num()) : 0), 1'024));
        if (room > world.Standing.size() || placesDue)
            world.Standing.assign(std::max(room, world.Standing.size()), {});

        if (placesDue)
        {
            busy = true;
            world.LinksKey = linksKey;
            world.LiftsKey = liftsKey;
            world.ContentFingerprint = fingerprint;
            world.Lifts.clear();
            world.Places.clear();
            world.Junctions.clear();
            world.Together = {};
            const std::span<const LiftBoarding::KeepOut> keepOut(world.KeepOut.GetData(), static_cast<sizet>(world.KeepOut.Num()));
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
                        LiftVisuals::Line* built = drawn == world.Cableways.Lines.end() ? nullptr : &drawn->second;
                        glm::vec2 forward(line.Top.x - line.Bottom.x, line.Top.z - line.Bottom.z);
                        forward = glm::length(forward) > 1e-3f ? glm::normalize(forward) : glm::vec2(0.0f, 1.0f);
                        line.Queue = LiftBoarding::PlanValley(*machine, plainHalfGauge);
                        if (!built)
                            {
                            LiftBoarding::FitQueue(line.Queue, { line.Bottom.x, line.Bottom.z }, forward, keepOut, { world.Aprons.GetData(), static_cast<sizet>(world.Aprons.Num()) });
                            LiftBoarding::KeepHouses(line.Queue, { line.Bottom.x, line.Bottom.z }, forward, world.Cableways.Buildings);
                        }
                        const auto summit = built ? built->Top : LiftBoarding::PlanSummit(*machine, plainHalfGauge);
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
                    { return site ? Construction::ReadDrawnHeight(scene, *site, { at.x, at.z }) : std::nullopt; };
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
                // At a plain node people stand on the pistes that meet there, but in no building.
                for (const auto& [node, at] : world.Nodes)
                {
                    if (world.Places.contains(node))
                        continue;
                    const glm::vec2 here(at.x, at.z);
                    for (const LiftBoarding::Area& one : world.Buildings)
                    {
                        if (const auto solid = LiftBoarding::Solid(one); solid.Contains(here, 10.0f))
                            world.Junctions[node].Add(solid);
                    }
                }
                // Where people stop there. What those on foot go round, and where their way ends.
                for (auto& [node, place] : world.Places)
                {
                    const auto at = world.Nodes.find(node);
                    if (at == world.Nodes.end() || place.Areas.IsEmpty())
                        continue;
                    // Cache only the few keep-out capsules within 35 m of this node so Settle/FindStop are O(1).
                    const glm::vec2 nodeXZ(at->second.x, at->second.z);
                    // Nobody has to go through a building to get to where it stands.
                    for (const LiftBoarding::Area& one : world.Buildings)
                    {
                        if (LiftBoarding::Solid(one).Contains(nodeXZ, 35.0f))
                            place.Areas.Add(one);
                    }
                    place.KeepOut.Reset();
                    for (const LiftBoarding::KeepOut& k : keepOut)
                    {
                        if (LiftBoarding::KeepOut{ k.A, k.B, k.HalfWidth }.Contains(nodeXZ, 35.0f))
                            place.KeepOut.Add(k);
                    }
                    const std::span<const LiftBoarding::KeepOut> localKeep(place.KeepOut.GetData(), static_cast<sizet>(place.KeepOut.Num()));
                    const auto known = world.Aside.find(node);
                    const glm::vec2 forward = place.Areas[0].Forward;
                    place.Stop = LiftBoarding::StopBefore(AreasBy(world, node), nodeXZ, known == world.Aside.end() ? glm::vec2(forward.y, -forward.x) : known->second,
                                                          glm::vec2(0.5f, 0.0f), localKeep);
                }
                world.Valley.Stations.clear();
                for (const auto& [id, line] : world.Lifts)
                {
                    const auto stop = StopBefore(world, line.From);
                    const glm::vec2 at(line.Bottom.x, line.Bottom.z), up(line.Top.x - line.Bottom.x, line.Top.z - line.Bottom.z);
                    if (!stop)
                        continue;
                    // Two lifts can begin at one place.
                    auto station = std::ranges::find_if(world.Valley.Stations, [&](const auto& other)
                                                        { return glm::distance(other.At, at) < 0.1f; });
                    if (station == world.Valley.Stations.end())
                    {
                        world.Valley.Stations.push_back({ at, *stop, {} });
                        station = std::prev(world.Valley.Stations.end());
                    }
                    const auto drawn = BuiltLine(world, id);
                    LiftBoarding::AddSolids(drawn ? drawn->Bottom : line.Queue, at, glm::length(up) > 1e-3f ? glm::normalize(up) : glm::vec2(0.0f, 1.0f), station->Solids);
                    for (const LiftBoarding::Area& one : world.Buildings)
                    {
                        if (LiftBoarding::Solid(one).Contains(at, 35.0f))
                            station->Solids.Add(one);
                    }
                }
                world.Valley.WaysKey = ~0ull;
                // Where a run ends, guests also set off who came by it.
                for (const auto& [id, path] : world.Runs)
                {
                    if (const auto place = world.Places.find(path.To); place != world.Places.end())
                        place->second.ByLift = false;
                }
            }
        }
        const auto* clock = Clock::Find(scene);
        world.Calendar = clock ? Clock::ConfigOf(*clock) : CalendarConfig{};
        world.TickSeconds = clock ? static_cast<f64>(world.Calendar.TickSeconds) : 0.0;
        world.Year = clock ? Calendar::DateOf(clock->State.Now, world.Calendar).Year : 0;
        world.Motion = &GuestMotion::Active();
        ValleyVisuals::Refresh(scene, world.Valley);
        if (const auto* guests = Guests::Find(scene))
            ValleyVisuals::LayWays(scene, world.Valley, *guests);
        if (world.Watching)
        {
            for (const LookAhead::Act& act : world.Ahead.Known())
                ValleyVisuals::LayWay(scene, world.Valley, act.After);
        }
        ValleyVisuals::GiveSpots(world.Valley, Guests::Find(scene), world.Watching ? world.Ahead.Known() : std::span<const LookAhead::Act>{}, PresentationSeconds(scene));
        // Once a tick: that is when guests come off a lift's line.
        if (const auto* guests = Guests::Find(scene); guests && clock && world.SeatsAt != clock->State.Now)
        {
            RecallSeats(*guests, clock->State.Now, world);
            world.SeatsAt = clock->State.Now;
        }

        u64 classKey = Mix(groundKey ^ Mix(world.KeepOutKey ^ Mix(world.Cableways.QueueKey)));
        if (world.ClassKey != ~0ull && later())
            classKey = world.ClassKey;
        world.Busy = later() || classKey != world.ClassKey;
        if (classKey != world.ClassKey)
        {
            world.ClassKey = classKey;
            world.ClassKeepOut = ClassKeepOutOf(world.Cableways, { world.KeepOut.GetData(), static_cast<sizet>(world.KeepOut.Num()) }, { world.Aprons.GetData(), static_cast<sizet>(world.Aprons.Num()) },
                                                [&](i32 i) -> const LiftBoarding::Valley&
                                                { return world.Cableways.Lines.at(world.Cableways.Drawn[i]).Bottom; });
        }
        SkiClass::Refresh(scene, world.Classes, world.Nodes, classKey, { world.ClassKeepOut.GetData(), static_cast<sizet>(world.ClassKeepOut.Num()) });

        LeaveCompanies(Guests::Find(scene), Clock::Now(scene), world);
        world.Riders.Reset();
        if (lifts)
        {
            for (const auto& lift : lifts->Operated)
            {
                for (u32 i = lift.QueueHead; i < static_cast<u32>(lift.Queue.Num()); ++i)
                {
                    const auto& rider = lift.Queue[static_cast<i32>(i)];
                    if (!(rider.Id & Lifts::kGuestRiderBit))
                        continue;
                    const u64 ordinal = lift.BoardedToday + (i - lift.QueueHead);
                    RiderPlace place{ rider.Id, lift.Id, i - lift.QueueHead, 0, 0.0f, false, ordinal };
                    if (const auto later = LiftBoarding::LaterOfTwo(ordinal))
                    {
                        const u64 at = i + (*later - ordinal);
                        if (at < static_cast<u64>(lift.Queue.Num()))
                            place.Together = static_cast<f64>(lift.Queue[static_cast<i32>(at)].Since);
                    }
                    world.Riders.Add(place);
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
                        {
                            RiderPlace place{ rider.Id, lift.Id, k - lift.LineHead, rider.Since, across, true };
                            place.Slower = 100.0f / static_cast<f32>(std::max(lift.SpeedPercent, 1u));
                            world.Riders.Add(place);
                        }
                    }
                    i = end;
                }
            }
            RiderPlace* first = world.Riders.GetData();
            std::sort(first, first + world.Riders.Num(), [](const RiderPlace& a, const RiderPlace& b)
                      { return a.Rider < b.Rider; });
        }
        // Behind them, those who are known to come, in the order they will.
        world.Joining.Reset();
        for (const auto& [id, joining] : world.Ahead.Joining)
        {
            const auto* lift = lifts ? Lifts::FindLift(*lifts, id) : nullptr;
            for (i32 i = 0; lift && i < joining.Num(); ++i)
            {
                const u32 index = lift->QueueLength() + static_cast<u32>(i);
                RiderPlace place;
                place.Rider = joining[i].Id;
                place.Lift = id;
                place.Index = index;
                place.Ordinal = lift->BoardedToday + index;
                place.Since = joining[i].Since;
                world.Joining.Add(place);
            }
        }
        std::sort(world.Joining.begin(), world.Joining.end(), [](const RiderPlace& a, const RiderPlace& b)
                  { return std::pair{ a.Rider, a.Since } < std::pair{ b.Rider, b.Since }; });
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

    bool MapPatroller(const Patrol::Patroller& patroller, u32 index, const ProxyWorld& world, f64 now, f32 animation, Proxy& out)
    {
        out = Proxy{};
        const u64 id = kPatrolMember | index;
        const auto& library = world.Motion ? *world.Motion : GuestMotion::Active();
        if (library.Bodies.empty())
            return false;
        const u32 body = library.Patroller;
        bool drawn = false;
        if (patroller.Does == Patrol::Duty::Idle)
        {
            if (const auto node = world.Nodes.find(patroller.At); node != world.Nodes.end())
            {
                // The golden angle keeps any number of neighbours in the crew apart. Clear of
                // what is built there, on the snow that is there.
                const f32 angle = 2.3999632f * (static_cast<f32>(index) + 0.5f);
                const glm::vec3 way(std::sin(angle), 0.0f, std::cos(angle));
                const auto around = world.Places.find(patroller.At);
                f32 radius = kPatrolRing;
                const auto taken = [&]
                {
                    const glm::vec3 at = node->second + way * radius;
                    return around != world.Places.end() && std::ranges::any_of(around->second.Areas, [&](const LiftBoarding::Area& area)
                                                                               { return area.Contains({ at.x, at.z }); });
                };
                while (radius < 3.0f * kPatrolRing && taken())
                    radius += 1.0f;
                const SnowField snow = SnowBy(world, patroller.At);
                glm::vec3 at = node->second + way * radius;
                at.y = snow.Height(at);
                Standing(at, angle, animation, id, out);
                LiftBoarding::Moment moment;
                LiftBoarding::PassTheTime(id, animation, moment);
                Pose(moment, animation, id, out);
                OnSnow(snow.Normal(at), out);
                drawn = true;
            }
        }
        else if (patroller.Does == Patrol::Duty::Sweeping && now >= static_cast<f64>(patroller.Since))
        {
            // As an expert guest skis, at a sweep's slow pace.
            Guests::Guest skier;
            skier.Id = id;
            skier.Where = patroller.Subject;
            skier.Destination = patroller.At;
            skier.Since = patroller.Since;
            skier.WakeAt = patroller.Until;
            skier.Skill = 900;
            drawn = MapSkiing(skier, world, library.Sets[library.Bodies[body].Set], now, animation, { LookAhead::Came::Other, nullptr }, nullptr, out);
        }
        out.Body = static_cast<u8>(body);
        return drawn;
    }

    bool MapRescuer(const Patrol::Task& task, const Guests::Guest& casualty, const ProxyWorld& world, f64 now, f32 animation, Proxy& out)
    {
        out = Proxy{};
        const auto run = world.Runs.find(casualty.Where);
        if (casualty.Day.Injured != Guests::kDown || run == world.Runs.end() || run->second.Length <= 0.0f)
            return false;
        // Where the patient is drawn, not where the simulation has it: the two are up to 30 m apart.
        Proxy patient;
        if (!MapGuest(casualty, world, now, animation, patient, &task))
            return false;
        const auto& library = world.Motion ? *world.Motion : GuestMotion::Active();
        const u32 body = library.Patroller;
        const u64 id = kRescuerMember | task.Id;
        // So many metres to the patient's left and ahead of it, on the snow.
        const auto from = [&](f32 left, f32 ahead)
        {
            const f32 c = std::cos(patient.Yaw), s = std::sin(patient.Yaw);
            glm::vec3 offset(left * c + ahead * s, 0.0f, ahead * c - left * s);
            offset.y = -(patient.Ground.x * offset.x + patient.Ground.z * offset.z) / std::max(patient.Ground.y, 0.1f);
            return patient.Position + offset;
        };
        bool drawn = false;
        if (task.State == Patrol::TaskState::OnTheWay)
        {
            const f64 enters = static_cast<f64>(task.ReachedAt) - static_cast<f64>(task.BeyondSeconds);
            if (now < enters || task.BeyondSeconds == 0)
                return false;
            // The casualty's own lane, upright, as fast as it takes to be there in time.
            const f32 lies = std::clamp(patient.Along / run->second.Length, 0.01f, 1.0f);
            const f32 gone = static_cast<f32>(std::clamp((now - enters) / task.BeyondSeconds, 0.0, 1.0));
            Guests::Guest skier = casualty;
            skier.Day.Injured = 0;
            skier.Skill = 900;
            skier.Since = task.ReachedAt - task.BeyondSeconds;
            skier.WakeAt = skier.Since + std::max<u64>(static_cast<u64>(static_cast<f32>(task.BeyondSeconds) / lies), 1);
            drawn = MapSkiing(skier, world, library.Sets[library.Bodies[body].Set], now, animation, { LookAhead::Came::Other, nullptr }, nullptr, out,
                              lies * LiftBoarding::Steadily(gone));
            // Over to the patient's side at the end.
            const f32 there = Ease((gone - 0.9f) / 0.1f);
            out.Position = glm::mix(out.Position, from(kBesideMetres, 0.0f), there);
            out.Yaw = MixAngle(out.Yaw, patient.Yaw, there);
        }
        else if (task.State == Patrol::TaskState::Working)
        {
            // Beside the patient, then in front of the sled, braking it.
            // First ahead and only then across, or they would ski over the sled's front.
            const f32 leads = std::clamp(HurtBy(casualty, &task, now).Taken * run->second.Length / kSledStarts, 0.0f, 1.0f);
            const f32 ahead = Ease(leads / 0.5f), across = Ease((leads - 0.5f) / 0.5f);
            Standing(from(kBesideMetres * (1.0f - across), kAheadMetres * ahead), patient.Yaw, animation, id, out);
            OnSnow(patient.Ground, out);
            if (leads > 0.0f)
            {
                // The handles are in the clip: they come with who has got there.
                out.Pose = across < 1.0f ? Clip::Snowplough : Clip::Sled;
                out.Upright = 0.0f;
            }
            drawn = true;
        }
        out.Body = static_cast<u8>(body);
        return drawn;
    }

    bool MapInstructor(const SkiClass::Teaching& teaching, const ProxyWorld& world, f32 animation, Proxy& out)
    {
        out = Proxy{};
        const auto& library = world.Motion ? *world.Motion : GuestMotion::Active();
        const auto meadow = world.Classes.Meadows.find(teaching.School);
        if (library.Bodies.empty() || meadow == world.Classes.Meadows.end())
            return false;
        const auto stand = SkiClass::TeacherAt(meadow->second, teaching.Group);
        if (!stand)
            return false;
        // The lengths of the two clips; both begin and end in the same pose, so one can follow the other.
        constexpr f32 kInstructs = 7.0f;
        constexpr f32 kWatches = 3.2f;
        constexpr f32 kRound = kInstructs + 2.0f * kWatches;
        const f32 at = std::fmod(std::max(animation, 0.0f) + 4.3f * static_cast<f32>(teaching.Group), kRound);
        out.Position = stand->Position;
        out.Yaw = stand->Yaw;
        out.Pose = at < kInstructs ? Clip::Instruct : Clip::Queue;
        out.Hold = std::min(at < kInstructs ? at / kInstructs : std::fmod((at - kInstructs) / kWatches, 1.0f), kLastPhase);
        OnSnow(ClassNormal(meadow->second, teaching.Group * SkiClass::kLanes), out);
        out.Body = static_cast<u8>(library.SkiInstructor);
        return true;
    }

    bool MapGuest(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, Proxy& out, const Patrol::Task* rescue, const Passage& passage)
    {
        if (!HelpComes(guest))
            return MapGuest(guest, world, now, animation, out, passage, nullptr);
        const Casualty hurt = HurtBy(guest, rescue, now);
        return MapGuest(guest, world, now, animation, out, passage, &hurt);
    }

    bool MapGuest(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, Proxy& out, const Passage& passage, const Casualty* casualty)
    {
        out = Proxy{};
        const auto& library = world.Motion ? *world.Motion : GuestMotion::Active();
        const auto body = library.BodyOf(Mix(guest.Id), world.Year);
        if (!body)
            return false;
        out.Body = static_cast<u8>(*body);
        switch (guest.Act)
        {
            case Guests::Activity::Deciding:
            {
                const auto stand = StandBeside(world, guest.Where, guest.Id);
                if (!stand)
                    return false;
                // Just off a lift, it goes over from where the way out ends (#2293).
                const auto ridden = world.Cableways.Records.find(guest.Recent[0]);
                const auto clear = ridden == world.Cableways.Records.end() ? std::nullopt : ClearOf(world.Cableways, ridden->second, guest.Id, guest.Since);
                if (clear && now - static_cast<f64>(guest.Since) < LiftBoarding::kSettleSeconds)
                {
                    Glide(SnowBy(world, guest.Where), *clear, *stand, static_cast<f32>((now - static_cast<f64>(guest.Since)) / LiftBoarding::kSettleSeconds), animation, guest.Id, out);
                    return true;
                }
                f64 from = static_cast<f64>(guest.Since), until = static_cast<f64>(guest.WakeAt);
                // Watched, a run ends and begins within reach of the node (WithinReach). Whoever stops for longer
                // goes on from there to its own place, and is back when it sets off: else they all stand in a ring.
                if (world.Watching && (guest.Day.Standing == Guests::Halt::Looking || guest.Day.Standing == Guests::Halt::Queue))
                {
                    constexpr f64 kAsideSpeed = 1.5; // metres a second
                    const Stand edge = WithinReach(world, guest.Where, guest.Id, *stand);
                    const f64 since = from;
                    const f64 takes = std::min(static_cast<f64>(glm::distance(edge.Position, stand->Position)) / kAsideSpeed, 0.4 * (until - since));
                    const bool byRun = !clear && passage.From != LookAhead::Came::Lift && passage.From != LookAhead::Came::Other && passage.From != LookAhead::Came::Walked;
                    if (takes > 0.0 && until - now < takes)
                    {
                        Glide(SnowBy(world, guest.Where), *stand, edge, static_cast<f32>(std::clamp(1.0 - (until - now) / takes, 0.0, 1.0)), animation, guest.Id, out);
                        return true;
                    }
                    if (takes > 0.0 && byRun && now - since < takes)
                    {
                        Glide(SnowBy(world, guest.Where), edge, *stand, static_cast<f32>(std::max(now - since, 0.0) / takes), animation, guest.Id, out);
                        return true;
                    }
                    // By whether it glided, not by where it is known to come from: a loaded save does not know that.
                    from += clear ? static_cast<f64>(LiftBoarding::kSettleSeconds) : byRun ? takes
                                                                                           : 0.0;
                    until -= takes;
                }
                else if (world.Watching && !clear && StopBefore(world, guest.Where) && passage.From != LookAhead::Came::Lift && passage.From != LookAhead::Came::Other &&
                         passage.From != LookAhead::Came::Walked)
                {
                    // No time to go anywhere: it stays where its run ended, and goes on from there.
                    const Stand edge = WithinReach(world, guest.Where, guest.Id, *stand);
                    Standing(edge.Position, edge.Yaw, animation, guest.Id, out);
                    OnSnow(SnowBy(world, guest.Where).Normal(out.Position), out);
                    PassTheTime(guest, world, now, animation, from, until, out);
                    return true;
                }
                Standing(stand->Position, stand->Yaw, animation, guest.Id, out);
                OnSnow(SnowBy(world, guest.Where).Normal(out.Position), out);
                PassTheTime(guest, world, now, animation, from, until, out);
                return true;
            }
            case Guests::Activity::Skiing:
            {
                // Also for who asks without a word of the patrol.
                const Casualty hurt = HurtBy(guest, nullptr, now);
                return MapSkiing(guest, world, library.Sets[library.Bodies[*body].Set], now, animation, passage, casualty || !HelpComes(guest) ? casualty : &hurt, out);
            }
            case Guests::Activity::WithLift:
                return MapWithLift(guest, world, now, animation, passage, out);
            case Guests::Activity::Learning:
            {
                return MapLearning(guest, world, now, animation, out);
            }
            case Guests::Activity::Resting:
                return MapResting(guest, world, now, animation, out);
            case Guests::Activity::Travelling:
            case Guests::Activity::Walking:
            case Guests::Activity::Waiting:
            case Guests::Activity::Brought:
                return MapOnTheWay(guest, world, now, animation, passage, out);
            case Guests::Activity::Departed: // gone home
                return false;
        }
        return false;
    }

    namespace
    {
        // How somebody stands on the snow under them: what the body leans with it, and what is left
        // for the legs, both as metres up a metre ahead or to the side.
        struct SnowLean
        {
            glm::vec3 Up{ 0.0f, 1.0f, 0.0f };
            f32 Ahead = 0.0f;
            f32 RestAhead = 0.0f;
            f32 RestAside = 0.0f;
        };

        [[nodiscard]] SnowLean LeanOn(const Proxy& proxy)
        {
            const f32 c = std::cos(proxy.Yaw), sn = std::sin(proxy.Yaw);
            const glm::vec3 level(sn, 0.0f, c), right(c, 0.0f, -sn);
            const glm::vec3& up = proxy.Ground;
            const f32 rise = -glm::dot(level, up) / up.y;
            const f32 aside = -glm::dot(right, up) / up.y;
            SnowLean lean;
            lean.Ahead = std::tan(LiftBoarding::LeanOf(rise, proxy.Upright));
            const f32 tipped = aside * (1.0f - proxy.Upright);
            lean.Up = glm::normalize(glm::vec3(0.0f, 1.0f, 0.0f) - level * lean.Ahead - right * tipped);
            lean.RestAhead = rise - lean.Ahead;
            // Across a slope one knee bends more than the other: between both boots, not the shoulders with them.
            lean.RestAside = 0.5f * (aside - tipped);
            return lean;
        }

        // The body's axes in the world. Seen from above the skis keep their heading: straight down onto the
        // slope, not square to it, or on a steep run they would point past the way the skier goes. What the
        // body does not lean, the knees and ankles take up: everything goes down or up as the snow does
        // under it, and stays upright.
        [[nodiscard]] glm::mat3 BodyFrame(const Proxy& proxy, const SnowLean& lean)
        {
            const f32 c = std::cos(proxy.Yaw), sn = std::sin(proxy.Yaw);
            const glm::vec3 level(sn, 0.0f, c), right(c, 0.0f, -sn);
            const glm::vec3 ahead = glm::normalize(level + glm::vec3(0.0f, lean.Ahead, 0.0f));
            glm::mat3 frame(glm::cross(lean.Up, ahead), lean.Up, ahead);
            for (i32 axis = 0; axis < 3; ++axis)
                frame[axis].y += lean.RestAhead * glm::dot(level, frame[axis]) + lean.RestAside * glm::dot(right, frame[axis]);
            return frame;
        }
    } // namespace

    glm::vec3 BodyUp(const Proxy& proxy)
    {
        return LeanOn(proxy).Up;
    }

    glm::vec3 BodyPoint(const Proxy& proxy, const glm::vec3& local)
    {
        return proxy.Position + BodyFrame(proxy, LeanOn(proxy)) * local;
    }

    void FindWays(ProxyWorld& world)
    {
        world.Ways.clear();
        world.Aside.clear();
        std::unordered_map<u64, glm::vec2> leaving;
        const auto add = [](std::unordered_map<u64, glm::vec2>& ways, u64 node, const glm::vec3& way)
        {
            const glm::vec2 flat(way.x, way.z);
            if (node && glm::length(flat) > 1e-4f)
                ways[node] += glm::normalize(flat);
        };
        for (const auto& [id, path] : world.Runs)
        {
            const i32 count = path.Points.Num();
            if (count < 2)
                continue;
            add(world.Ways, path.To, path.Points[count - 1] - path.Points[count - 2]);
            add(leaving, path.From, path.Points[1] - path.Points[0]);
        }
        std::erase_if(world.Ways, [](const auto& way)
                      { return glm::length(way.second) < 0.1f; });
        for (const auto& [node, way] : world.Ways)
            world.Aside.emplace(node, -way);
        for (const auto& [node, way] : leaving)
        {
            if (glm::length(way) >= 0.1f && world.Ways.try_emplace(node, way).second)
                world.Aside.emplace(node, way);
        }
    }

    namespace
    {
        // `maxGap`: how far the ground may be from where the proxy is, in height, to be its ground at all.
        void FollowGroundWithin(const GroundHeight& ground, f32 weight, f32 maxGap, Proxy& proxy, const ValleyVisuals::World* valley)
        {
            weight *= proxy.Snow;
            if (weight <= 0.0f)
                return;
            const glm::vec2 at(proxy.Position.x, proxy.Position.z);
            const glm::vec2 ahead(std::sin(proxy.Yaw), std::cos(proxy.Yaw)), side(ahead.y, -ahead.x);
            const auto rawBoots = ground(at);
            if (!rawBoots)
                return;
            const f32 roadRise = valley ? ValleyVisuals::SurfaceRise(*valley, at, *rawBoots) : 0.0f;
            const f32 boots = *rawBoots + roadRise;
            if (std::abs(*rawBoots - proxy.Position.y) > maxGap && std::abs(boots - proxy.Position.y) > maxGap)
                return; // off the map, or not on this ground at all
            const auto sampleAt = [&](glm::vec2 p) -> f32
            {
                const auto h = ground(p);
                if (!h)
                    return boots;
                return *h + (valley ? ValleyVisuals::SurfaceRise(*valley, p, *h) : 0.0f);
            };
            const auto along = [&](const glm::vec2& way)
            { return [&sampleAt, at, way](f32 further)
              { return sampleAt(at + further * way); }; };
            const auto skis = LiftVisuals::StandOn(along(ahead));
            const glm::vec2 slope = skis.Rise * ahead + LiftVisuals::RiseAcross(along(side)) * side;
            proxy.Position.y = glm::mix(proxy.Position.y, skis.Height, weight);
            proxy.Ground = glm::normalize(glm::mix(proxy.Ground, glm::normalize(glm::vec3(-slope.x, 1.0f, -slope.y)), weight));
        }
    } // namespace

    void FollowGround(const GroundHeight& ground, f32 weight, Proxy& proxy, const ValleyVisuals::World* valley)
    {
        FollowGroundWithin(ground, weight, kStationAgreement, proxy, valley);
    }

    InstanceData ToMember(const Proxy& proxy, u64 stableId, const glm::vec3& rebasedOrigin, const BodyClips& clips, const glm::mat4* previous)
    {
        InstanceData member;
        // A turn about +Y and a translation, written out: rotate(), inverse() and
        // transpose() of a general matrix cost more than the rest of a member.
        const f32 c = std::cos(proxy.Yaw), sn = std::sin(proxy.Yaw);
        const glm::vec3 t = proxy.Position - rebasedOrigin;
        glm::mat4 transform(glm::vec4(c, 0.0f, -sn, 0.0f), glm::vec4(0.0f, 1.0f, 0.0f, 0.0f), glm::vec4(sn, 0.0f, c, 0.0f),
                            glm::vec4(t, 1.0f));
        member.Transform = transform;
        // transpose(inverse(T)) of a rigid T: the same rotation, and -(R^T t) in the bottom row.
        member.Normal = glm::mat4(glm::vec4(c, 0.0f, -sn, -(c * t.x - sn * t.z)), glm::vec4(0.0f, 1.0f, 0.0f, -t.y),
                                  glm::vec4(sn, 0.0f, c, -(sn * t.x + c * t.z)), glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
        if (proxy.Ground.y < 0.99999f)
        {
            // Tilted with the snow.
            const SnowLean lean = LeanOn(proxy);
            const glm::mat3 frame = BodyFrame(proxy, lean);
            transform = glm::mat4(glm::vec4(frame[0], 0.0f), glm::vec4(frame[1], 0.0f), glm::vec4(frame[2], 0.0f), glm::vec4(t, 1.0f));
            if (std::abs(lean.RestAhead) + std::abs(lean.RestAside) < 1e-5f)
            {
                // Still a rigid turn, so its inverse is written out the same way.
                const glm::vec3 &side = frame[0], &up = frame[1], &ahead = frame[2];
                member.Normal = glm::mat4(glm::vec4(side, -glm::dot(side, t)), glm::vec4(up, -glm::dot(up, t)), glm::vec4(ahead, -glm::dot(ahead, t)),
                                          glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
            }
            else
                member.Normal = glm::transpose(glm::inverse(transform));
            member.Transform = transform;
        }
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

    namespace
    {
        // Whoever walks steps aside for people who stand or walk in their way: where they are least in anybody's, and
        // no faster than a step to the side (#2377). `out` holds everybody where they would be without that.
        void StepAside(const ProxyWorld& world, const glm::vec3& origin, const Frame& previous, Frame& out)
        {
            constexpr f32 kCell = 3.2f;       // no less than anybody in a walker's way can be from it
            constexpr f32 kAhead = 1.6f;      // it is seen to so far ahead
            constexpr f32 kStepsAside = 1.3f; // metres a second
            constexpr std::array<f32, 7> kWays{ 0.0f, 0.3f, -0.3f, 0.6f, -0.6f, 0.9f, -0.9f };
            static_assert((kCell - kWalkerRoom) * (kCell - kWalkerRoom) > kAhead * kAhead + kWays[5] * kWays[5]);
            out.Aside.clear();
            const auto& walkers = out.Walkers;
            if (walkers.empty())
                return;
            const auto cell = [](const glm::vec3& at)
            { return std::pair{ static_cast<i32>(std::floor(at.x / kCell)), static_cast<i32>(std::floor(at.z / kCell)) }; };
            const auto key = [](i32 x, i32 z)
            { return static_cast<u64>(static_cast<u32>(x)) << 32 | static_cast<u32>(z); };
            const auto placeOf = [&](const Frame::Walker& walker)
            { return glm::vec3(out.Members[walker.Body][walker.Index].Transform[3]); };
            // Everybody near one of them, by cells: of 20,000 people only a few stand there.
            auto& cells = out.Cells;
            auto& around = out.Around;
            cells.clear();
            around.clear();
            glm::vec2 low(std::numeric_limits<f32>::max()), high(std::numeric_limits<f32>::lowest());
            for (const Frame::Walker& walker : walkers)
            {
                const glm::vec3 at = placeOf(walker);
                low = glm::min(low, glm::vec2(at.x, at.z) - 2.0f * kCell);
                high = glm::max(high, glm::vec2(at.x, at.z) + 2.0f * kCell);
                const auto [x, z] = cell(at);
                for (i32 i = 0; i < 9; ++i)
                    cells.push_back(key(x + i % 3 - 1, z + i / 3 - 1));
            }
            std::ranges::sort(cells);
            cells.erase(std::ranges::unique(cells).begin(), cells.end());
            constexpr u64 kMarks = 1ull << 16;
            auto& marks = out.CellMarks;
            marks.assign(kMarks / 64, 0);
            for (const u64 one : cells)
            {
                const u64 bit = Mix(one) % kMarks;
                marks[bit / 64] |= 1ull << (bit % 64);
            }
            for (const Frame::Spot& spot : out.Spots)
            {
                if (spot.At.x < low.x || spot.At.y < low.y || spot.At.x > high.x || spot.At.y > high.y)
                    continue;
                const auto [x, z] = cell({ spot.At.x, 0.0f, spot.At.y });
                const u64 here = key(x, z), bit = Mix(here) % kMarks;
                if ((marks[bit / 64] >> (bit % 64) & 1) == 0 || !std::ranges::binary_search(cells, here))
                    continue;
                const auto& member = out.Members[spot.Body][spot.Index];
                around.push_back({ here, member.StableID, glm::vec3(member.Transform[3]), { member.Transform[2].x, member.Transform[2].z } });
            }
            std::ranges::sort(around, [](const Frame::Neighbour& a, const Frame::Neighbour& b)
                              { return std::pair(a.Cell, a.Id) < std::pair(b.Cell, b.Id); });
            // After a gap in what was shown (a load, another speed) everybody is at once where they would be.
            const bool gap = out.At < previous.At || out.At - previous.At > 0.5;
            const f32 passed = gap ? 10.0f : static_cast<f32>(out.At - previous.At);
            // No room to step into: what is built at a lift, a coach, and the way to a door.
            const auto built = [&](const glm::vec3& at)
            {
                const glm::vec3 place = at + origin;
                const auto inStation = [&](const auto& line)
                {
                    const auto in = [&](const glm::vec4& box, u32 end)
                    {
                        const glm::vec2 here = InStation(line.second, place, end);
                        return here.x > box.x - 0.25f && here.y > box.y - 0.25f && here.x < box.z + 0.25f && here.y < box.w + 0.25f;
                    };
                    return in(line.second.Bottom.Footprint, 0) || in(line.second.Top.Footprint, 1);
                };
                const auto inCoach = [&](const ValleyVisuals::Coach& coach)
                {
                    const glm::vec2 away(place.x - coach.At.Position.x, place.z - coach.At.Position.z), along(std::sin(coach.At.Yaw), std::cos(coach.At.Yaw));
                    return std::abs(glm::dot(away, along)) < 4.4f && std::abs(glm::dot(away, glm::vec2(along.y, -along.x))) < 1.4f;
                };
                const auto atDoor = [&](const ValleyVisuals::World::Entrance& door)
                { return glm::distance(place, door.Threshold) < 4.0f; };
                return std::ranges::any_of(world.Cableways.Lines, inStation) || std::ranges::any_of(out.Coaches, inCoach) || std::ranges::any_of(world.Valley.Doors, atDoor);
            };
            for (const Frame::Walker& walker : walkers)
            {
                const glm::vec2 stood = gap ? glm::vec2(0.0f) : previous.AsideOf(walker.Id);
                const glm::vec3 at = placeOf(walker);
                const glm::vec2 ahead(std::sin(walker.Yaw), std::cos(walker.Yaw)), left(ahead.y, -ahead.x);
                const f32 before = glm::dot(stood, left);
                std::array<f32, kWays.size()> crowded{};
                const auto stepped = [&](f32 metres)
                { return at + metres * glm::vec3(left.x, 0.0f, left.y); };
                const bool within = built(at); // along the queue's head and up to the carrier
                for (sizet way = 1; way < kWays.size(); ++way)
                    crowded[way] = within || built(stepped(kWays[way])) ? 10.0f : 0.0f;
                const auto [x, z] = cell(at);
                for (i32 i = 0; i < 9; ++i)
                {
                    for (const Frame::Neighbour& other : std::ranges::equal_range(around, key(x + i % 3 - 1, z + i / 3 - 1), {}, &Frame::Neighbour::Cell))
                    {
                        if (other.Id == walker.Id || std::abs(other.At.y - at.y) > 1.2f)
                            continue;
                        const glm::vec2 offset(other.At.x - at.x, other.At.z - at.z);
                        const f32 along = glm::dot(offset, ahead);
                        f32 beside = glm::dot(offset, left);
                        const f32 beyond = along - std::clamp(along, 0.0f, kAhead);
                        if (std::abs(beyond) >= walker.Room || std::abs(beside) >= walker.Room + kWays[5])
                            continue;
                        // Two on one line: who meet both keep to their right, who go the same way part by their numbers.
                        if (std::abs(beside) < 0.12f)
                            beside = glm::dot(ahead, other.Ahead) < 0.0f || walker.Id < other.Id ? 0.12f : -0.12f;
                        for (sizet way = 0; way < kWays.size(); ++way)
                            crowded[way] += std::max(walker.Room - std::hypot(beyond, beside - kWays[way]), 0.0f);
                    }
                }
                f32 best = 0.0f, least = std::numeric_limits<f32>::max();
                for (sizet way = 0; way < kWays.size(); ++way)
                {
                    // Rather a small step, and rather the one it has begun.
                    const f32 price = crowded[way] + 0.08f * std::abs(kWays[way]) + 0.10f * std::abs(kWays[way] - before);
                    if (price < least)
                    {
                        least = price;
                        best = kWays[way];
                    }
                }
                // Back faster than aside, where its way ends or something came up beside it, but never in one leap.
                const auto towards = [&](glm::vec2 wanted, f32 most)
                {
                    const glm::vec2 way = wanted - stood;
                    const f32 length = glm::length(way);
                    return length > most ? stood + way * (most / length) : wanted;
                };
                const f32 most = kWays[5] * walker.Yields;
                glm::vec2 aside = towards(std::clamp(best, -most, most) * left, kStepsAside * passed);
                if (glm::length(aside) > most || built(at + glm::vec3(aside.x, 0.0f, aside.y)))
                    aside = towards(glm::vec2(0.0f), 1.5f * kStepsAside * passed);
                if (glm::length(aside) < 1e-3f)
                    continue;
                out.Aside.push_back({ walker.Id, aside });
                glm::vec3 step(aside.x, 0.0f, aside.y);
                step.y = -(walker.Ground.x * step.x + walker.Ground.z * step.z) / std::max(walker.Ground.y, 0.3f);
                auto& member = out.Members[walker.Body][walker.Index];
                member.Transform[3] += glm::vec4(step, 0.0f);
                for (i32 axis = 0; axis < 3; ++axis)
                    member.Normal[axis].w -= glm::dot(glm::vec3(member.Normal[axis]), step);
            }
            std::ranges::sort(out.Aside, {}, &Frame::Sidestep::Id);
        }
    } // namespace

    glm::vec2 Frame::AsideOf(u64 id) const
    {
        const auto known = std::ranges::lower_bound(Aside, id, {}, &Sidestep::Id);
        return known != Aside.end() && known->Id == id ? known->By : glm::vec2(0.0f);
    }

    u32 BuildMembers(const Scene& scene, const ProxyWorld& world, f64 now, f32 animation,
                     const std::array<BodyClips, kMaxBodies>& clips, const Frame& previous, Frame& out, f32 reach)
    {
        for (auto& members : out.Members)
            members.Reset();
        out.Sleds.Reset();
        out.Aside.clear();
        out.At = now;
        out.Walkers.clear();
        out.Spots.clear();
        const auto* guests = Guests::Find(scene);
        const std::span<const Guests::CoachRun> aheadCoaches =
            world.Watching ? std::span<const Guests::CoachRun>(world.Ahead.Coaches.GetData(), static_cast<sizet>(world.Ahead.Coaches.Num()))
                           : std::span<const Guests::CoachRun>{};
        ValleyVisuals::PlaceCoaches(world.Valley, guests, world.Calendar, now, out.Coaches, aheadCoaches);
        const auto* patrol = Patrol::Find(scene);
        if (!guests && !patrol)
            return 0;
        // Absolute world metres to the renderer's rebased frame.
        const glm::vec3 origin = scene.RebasedToAbsolute(glm::vec3(0.0f));
        // Last safety: no coach drives through anybody on the road. By where people were drawn last, because who gets out of
        // a coach goes by where it is.
        if (world.Valley.Valley)
        {
            auto& people = world.Valley.OnRoad;
            people.Reset();
            if (ValleyVisuals::CoachesMove(world.Valley, { out.Coaches.GetData(), static_cast<sizet>(out.Coaches.Num()) }))
            {
                for (const auto& body : previous.Members)
                {
                    for (const auto& m : body)
                    {
                        const glm::vec3 at = glm::vec3(m.Transform[3]) + origin;
                        if (at.x >= world.Valley.RoadMin.x && at.x <= world.Valley.RoadMax.x && at.z >= world.Valley.RoadMin.y && at.z <= world.Valley.RoadMax.y)
                            people.Add(at);
                    }
                }
            }
            ValleyVisuals::HoldCoachesForPeople(world.Valley, now, { people.GetData(), static_cast<sizet>(people.Num()) }, out.Coaches);
        }
        const std::span<const ValleyVisuals::Coach> coaches(out.Coaches.GetData(), static_cast<sizet>(out.Coaches.Num()));
        std::array<i32, kMaxBodies> cursor{};
        u32 drawn = 0;
        Proxy proxy;
        const Construction::GroundHeightQuery* ground = nullptr;
        const auto follow = [&](f32 maxGap = kStationAgreement, bool alwaysNear = false)
        {
            if (!ground || proxy.Snow <= 0.0f)
                return;
            // Only near the camera, where a hand's breadth shows; over the last metres it fades out.
            // Guests walking up to 80 m across a slope to a hut or a class follow the ground over the whole walk.
            const auto& eye = world.Cableways.Eye;
            const f32 weight = alwaysNear || !eye ? 1.0f : 1.0f - Ease((glm::distance(*eye, proxy.Position) - kGroundNear) / kGroundFades);
            FollowGroundWithin(*ground, weight, maxGap, proxy, &world.Valley);
        };
        // Whoever is on the way stands on the snow itself where no road is. Asked only where it can be seen.
        const auto onSnow = [&](const glm::vec3& at)
        {
            const auto& eye = world.Cableways.Eye;
            return ground && (!eye || glm::distance(*eye, at) < kGroundNear + kGroundFades) ? ValleyVisuals::OffRoad(world.Valley, at) : 0.0f;
        };
        const auto spotted = [&](u32 body, i32 index)
        {
            const auto& at = out.Members[body][index].Transform[3];
            out.Spots.push_back({ { at.x, at.z }, body, index });
        };
        // Puts `proxy` among the members of its body. `sled`: what it lies on, moved with it.
        const auto place = [&](u64 stable, ValleyVisuals::Sled* sled = nullptr, f32 maxGap = kStationAgreement, bool alwaysNear = false)
        {
            follow(maxGap, alwaysNear);
            const u32 body = proxy.Body;
            // Last frame's members are in the same (serial) order: walk them.
            const auto& before = previous.Members[body];
            i32& at = cursor[body];
            while (at < before.Num() && before[at].StableID < stable)
                ++at;
            const glm::mat4* last = at < before.Num() && before[at].StableID == stable ? &before[at].Transform : nullptr;
            if (last && reach >= 0.0f && reach <= 0.0f)
            {
                // The instant stands still, and so does everybody in it.
                out.Members[body].Add(before[at]);
                out.Members[body].Last().PrevTransform = before[at].Transform;
                ++drawn;
                if (sled)
                    sled->At.Position = glm::vec3((*last)[3]) + origin;
                return;
            }
            const glm::vec2 stood = previous.AsideOf(stable);
            const bool aside = std::abs(stood.x) + std::abs(stood.y) > 0.0f;
            if (last && reach > 0.0f)
            {
                const glm::vec3 there = glm::vec3((*last)[3]) + origin - glm::vec3(stood.x, 0.0f, stood.y);
                const f32 way = glm::distance(there, proxy.Position);
                if (way > reach)
                    proxy.Position = glm::mix(there, proxy.Position, reach / way);
            }
            // Skis on the shoulder or under the arm reach out in front and behind, and swing.
            const bool carries = proxy.Pose == Clip::Walk || proxy.Pose == Clip::WalkUnderArm || proxy.Pose == Clip::WalkInHand;
            if (world.Watching && (proxy.Yields > 0.0f || aside))
                out.Walkers.push_back({ stable, body, out.Members[body].Num(), proxy.Yields, carries ? kWalkerRoom : 0.75f, proxy.Yaw, proxy.Ground });
            out.Members[body].Add(ToMember(proxy, stable, origin, clips[body], last));
            if (world.Watching)
                spotted(body, out.Members[body].Num() - 1);
            ++drawn;
            if (sled)
                sled->At.Position = proxy.Position;
        };
        const auto draw = [&](const Guests::Guest& guest, const Passage& passage)
        {
            const Patrol::Task* rescue = nullptr;
            if (patrol && guest.Day.Injured == Guests::kDown)
            {
                const auto call = std::ranges::find_if(patrol->Tasks, [&](const Patrol::Task& task)
                                                       { return task.Kind != Patrol::TaskKind::AvalancheControl && task.Subject == guest.Id; });
                rescue = call != patrol->Tasks.end() ? &*call : nullptr;
            }
            if (!MapGuest(guest, world, now, animation, proxy, rescue, passage))
                return;
            const u64 stable = guest.Id & ~Lifts::kGuestRiderBit;
            const f32 taken = rescue ? HurtBy(guest, rescue, now).Taken : 0.0f;
            if (taken <= 0.0f && guest.Act != Guests::Activity::Brought)
            {
                if (guest.About != Guests::Errand::None)
                    proxy.Snow = std::max(proxy.Snow, onSnow(proxy.Position));
                // These walk a way of which only the ends and corners are known.
                if (guest.Act == Guests::Activity::Resting || guest.Act == Guests::Activity::Learning)
                    place(stable, nullptr, 25.0f, true);
                else
                    place(stable);
                return;
            }
            // Down its run with the ski patrol, and from there on to the coach stop.
            // The sled is on the ground, and whoever lies on it above that.
            if (taken <= 0.0f)
                proxy.Snow = onSnow(proxy.Position);
            follow();
            proxy.Snow = 0.0f;
            ValleyVisuals::Sled sled{ stable, { proxy.Position, proxy.Yaw }, proxy.Ground, taken > 0.0f };
            const f32 lies = kSledHeight * (sled.OnRun ? Ease(std::min(20.0f * taken, 1.0f)) : 1.0f);
            proxy.Position.y += lies;
            place(stable, &sled);
            sled.At.Position.y -= lies;
            // A pause holds the sled as well as who lies on it.
            const auto held = reach >= 0.0f && reach <= 0.0f ? std::ranges::find(previous.Sleds, stable, &ValleyVisuals::Sled::Guest) : previous.Sleds.end();
            out.Sleds.Add(held != previous.Sleds.end() ? *held : sled);
        };
        // Each guest as its record is now, or as it will be from an act the world's
        // clock has yet to reach but the picture has (LookAhead). Both by ID.
        const auto known = world.Watching ? world.Ahead.Known() : std::span<const LookAhead::Act>{};
        sizet act = 0;
        const auto show = [&](u64 id, const Guests::Guest* shown)
        {
            Passage passage;
            passage.Coaches = coaches;
            if (shown && world.Watching)
            {
                const auto arrival = world.Ahead.Arrivals.find(id);
                if (arrival != world.Ahead.Arrivals.end() && arrival->second.Since == shown->Since)
                {
                    passage.From = arrival->second.From;
                    passage.By = arrival->second.By;
                }
                // Nobody saw it come (a loaded save). Skiing and riding make cold, and it is
                // not cold at all: it has just arrived, on foot from the coach where there is one, or comes out of a building.
                else if (shown->Day.Cold == 0)
                    passage.From = world.Valley.Valley && shown->Runs == 0 && shown->Rides == 0 ? LookAhead::Came::Walked : LookAhead::Came::Other;
                // The lift it rode last ends where it now sets off or queues: nobody skis back up.
                else if (const auto ridden = world.Lifts.find(shown->Recent[0]); ridden != world.Lifts.end())
                {
                    u64 from = 0;
                    if (const auto run = shown->Act == Guests::Activity::Skiing ? world.Runs.find(shown->Where) : world.Runs.end(); run != world.Runs.end())
                        from = run->second.From;
                    else if (const auto lift = shown->Act == Guests::Activity::WithLift ? world.Lifts.find(shown->Where) : world.Lifts.end(); lift != world.Lifts.end())
                        from = lift->second.From;
                    if (from != 0 && from == ridden->second.To)
                        passage.From = LookAhead::Came::Lift;
                }
            }
            for (; act < known.size() && known[act].After.Id == id; ++act)
            {
                if (static_cast<f64>(known[act].At) <= now)
                {
                    shown = &known[act].After;
                    passage.From = known[act].From;
                    passage.By = known[act].By;
                }
                else if (!passage.Next)
                    passage.Next = &known[act];
            }
            if (shown)
                draw(*shown, passage);
        };
        u32 guestsDrawn = 0;
        const auto everybody = [&]
        {
            if (guests)
            {
                for (const auto& guest : guests->Present)
                {
                    while (act < known.size() && known[act].After.Id < guest.Id)
                        ++act;
                    show(guest.Id, &guest);
                }
            }
            // And those who arrive before the clock gets there.
            while (act < known.size())
                show(known[act].After.Id, nullptr);
            // The people at work: after every guest, by their lift, so the walk above holds for them too.
            const u32 attendantBody = (world.Motion ? *world.Motion : GuestMotion::Active()).LiftAttendant;
            auto& crew = out.Members[attendantBody];
            const i32 guestsOfBody = crew.Num();
            const auto& before = previous.Members[attendantBody];
            for (const auto& attendant : world.Cableways.Attendants)
            {
                proxy = Proxy{};
                proxy.Position = attendant.Position;
                proxy.Yaw = attendant.Yaw;
                OnSnow(attendant.Snow, proxy);
                using enum LiftBoarding::Duty::Work;
                proxy.Pose = attendant.Doing.What == Waits ? Clip::Attendant : attendant.Doing.What == Helps ? Clip::AttendantHelp
                                                                                                             : Clip::AttendantBar;
                proxy.Hold = std::clamp(attendant.Doing.Share, 0.0f, kLastPhase);
                proxy.Body = static_cast<u8>(attendantBody);
                const u64 stable = kAttendantIds | (attendant.Lift & kStaffSerial);
                const glm::mat4* last = nullptr;
                for (i32 i = before.Num() - 1; i >= 0 && before[i].StableID >= kAttendantIds; --i) // the patrol's too
                {
                    if (before[i].StableID == stable)
                        last = &before[i].Transform;
                }
                crew.Add(ToMember(proxy, stable, origin, clips[attendantBody], last));
            }
            std::sort(crew.GetData() + guestsOfBody, crew.GetData() + crew.Num(), [](const InstanceData& a, const InstanceData& b)
                      { return a.StableID < b.StableID; });
            for (i32 i = guestsOfBody; world.Watching && i < crew.Num(); ++i)
                spotted(attendantBody, i);
            // The ski schools' instructors and the patrol, after everybody else; not counted among the guests.
            guestsDrawn = drawn;
            for (const auto& teaching : world.Classes.Instructors)
            {
                if (MapInstructor(teaching, world, animation, proxy))
                    place(kInstructorIds | ((teaching.School * (SkiSchool::kMaxPlaces / SkiClass::kLanes + 1) + teaching.Group) & kStaffSerial));
            }
            if (patrol)
            {
                for (i32 i = 0; i < patrol->Crew.Num(); ++i)
                {
                    if (MapPatroller(patrol->Crew[i], static_cast<u32>(i), world, now, animation, proxy))
                        place(kPatrolMember | static_cast<u64>(i));
                }
                for (const auto& task : patrol->Tasks)
                {
                    const auto* casualty = guests && task.Subject != 0 && task.Kind != Patrol::TaskKind::AvalancheControl ? Guests::FindGuest(*guests, task.Subject) : nullptr;
                    if (casualty && MapRescuer(task, *casualty, world, now, animation, proxy))
                        place(kRescuerMember | task.Id);
                }
            }
            // And whoever takes a sled on to the coach stop, a little ahead of it.
            for (i32 i = 0; i < out.Sleds.Num(); ++i)
            {
                const auto sled = out.Sleds[i];
                if (sled.OnRun)
                    continue; // MapRescuer's
                const glm::vec3 ahead(std::sin(sled.At.Yaw), 0.0f, std::cos(sled.At.Yaw));
                const f32 rise = -glm::dot(sled.Up, ahead) / std::max(sled.Up.y, 0.1f);
                proxy = Proxy{};
                Standing(sled.At.Position + kAheadMetres * (ahead + glm::vec3(0.0f, rise, 0.0f)), sled.At.Yaw, animation, kHelperMember | sled.Guest, proxy);
                proxy.Ground = sled.Up;
                // On the sled's own slope, which the ground has already given it: so the hands stay at its grips.
                proxy.Pose = Clip::Sled;
                proxy.Upright = 0.0f;
                proxy.Body = static_cast<u8>((world.Motion ? *world.Motion : GuestMotion::Active()).Patroller);
                place(kHelperMember | sled.Guest);
            }
        };
        bool read = false;
        if (const auto* site = Construction::Find(scene))
        {
            (void)Construction::WithDrawnHeights(scene, *site, [&](const Construction::GroundHeightQuery& query)
                                                 {
                                                     ground = &query;
                                                     read = true;
                                                     everybody();
                                                     ground = nullptr; });
        }
        if (!read)
            everybody();
        if (reach >= 0.0f && reach <= 0.0f)
            out.Aside = previous.Aside;
        else
            StepAside(world, origin, previous, out);
        return guestsDrawn;
    }

    void CreateRenderOwners(Scene& scene, std::array<UUID, kMaxBodies>& owners, std::array<BodyClips, kMaxBodies>& clips)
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
            if (!Guests::Find(scene) && !Lifts::Find(scene) && !Construction::Find(scene) && !Patrol::Find(std::as_const(scene)))
                return;
            Entity root = scene.CreateEntity("Kestrel Guest Crowd");
            scene.MarkRuntimeOwned(root);
            found = &root.AddComponent<CrowdState>();
        }
        auto& state = *found;
        // Before anything reads it: the ticks ahead run on a copy, which has no terrain to read.
        Arrival::PrepareIfReadable(scene);
        // A new game has a patrol before it has a run: the models load with the first people.
        const auto* patrol = Patrol::Find(std::as_const(scene));
        if (!state.Created && (Guests::Find(scene) || (patrol && !patrol->Crew.IsEmpty())))
            CreateOwners(scene, state, loadModels);

        // Real seconds since the last presentation: measured here when the
        // caller passes a negative value (the frame hook, which the render
        // throttle skips), capped so a hitch does not fling the crowd ahead.
        const auto wall = std::chrono::steady_clock::now();
        // Only in the game: whoever steps the time itself sees the whole of what it built in the next picture.
        state.World.Cableways.Gradual = realSeconds < 0.0f;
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
        // A host that drives the clock (a trace, a film with a pace_level) runs it whatever the
        // player's speed says.
        const bool driven = clock && clock->Rate.DrivePace != kDriveOwnPace;
        const bool running = clock && (driven || clock->Pacing.Advancing || clock->Pacing.Speed > 0) && !scene.IsPaused();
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
        else if (running && !driven && !clock->Pacing.Advancing)
            state.Carried += static_cast<f64>(realSeconds) * static_cast<f64>(Clock::RateOf(*clock, clock->Pacing.Speed));
        f64 displayed = base;
        if (clock && state.Carried > 0.0)
        {
            const f64 limit = static_cast<f64>(clock->State.Now) + static_cast<f64>(Clock::ConfigOf(*clock).TickSeconds);
            displayed = std::min(base + state.Carried, limit);
        }
        const f64 prevDisplayed = state.Displayed;
        const f64 passed = prevDisplayed < 0.0 ? 0.0 : displayed - prevDisplayed;
        state.Displayed = displayed;

        // Where a tick takes seconds nobody waits for its end (#2182, #2283).
        state.World.Watching = clock && Clock::LooksAhead(*clock);
        if (state.World.Watching)
            LookAhead::Refresh(scene, state.World.Ahead);
        else
            state.World.Ahead.Clear();
        state.World.Cableways.Joining = &state.World.Ahead.Joining;
        state.World.Cableways.ForecastSeconds = state.World.Watching ? kWatchForecastSeconds : LiftVisuals::kForecastSeconds;
        const bool sameMode = std::exchange(state.Watched, state.World.Watching) == state.World.Watching;
        // How far anybody may have come since the last frame goes by the time shown, not by
        // the real time: in a pause nobody moves, whatever is ordered in it. An instant
        // before the last one (or a huge jump after a load/advance) is a cut. At non-watch speeds,
        // passed == 0 keeps clips playing instead of freezing the previous frame's instance.
        const bool clampMove = state.World.Watching ? (sameMode && passed >= 0.0)
                                                    : (prevDisplayed >= 0.0 && sameMode && passed > 0.0 && passed < 30.0);
        const f32 reach = clampMove ? static_cast<f32>(passed) * kWatchMetresPerSecond : -1.0f;

        RefreshKeepOut(scene, state.World);
        LiftVisuals::Present(scene, state.World.Cableways, displayed, loadModels);
        PisteMarks::Present(scene, state.Marks, loadModels);
        Signs::Present(scene, state.Signposts, loadModels);
        Refresh(scene, state.World);
        // The road last: its snow lies a little other than the ground for some pictures, and nobody stands in anything.
        const bool gradual = state.World.Cableways.Gradual;
        if (loadModels && !(gradual && state.World.Busy && !state.World.Valley.Movers.IsEmpty()))
            ValleyVisuals::Build(scene, state.World.Valley, gradual);
        const auto drawValley = [&]
        {
            const auto& coaches = state.Scratch.Coaches;
            const auto& sleds = state.Scratch.Sleds;
            ValleyVisuals::Draw(scene, state.World.Valley, { coaches.GetData(), static_cast<sizet>(coaches.Num()) },
                                { sleds.GetData(), static_cast<sizet>(sleds.Num()) });
        };
        if (!state.Created)
        {
            // The coaches drive before the first guest is there.
            ValleyVisuals::PlaceCoaches(state.World.Valley, nullptr, state.World.Calendar, displayed, state.Scratch.Coaches);
            drawValley();
            return;
        }

        std::array<InstancedMeshComponent*, kMaxBodies> owners{};
        Frame previous;
        previous.Sleds = std::move(state.Scratch.Sleds);
        previous.Aside = std::move(state.Scratch.Aside);
        state.Scratch.Aside = std::move(state.SpareAside); // the two take turns, for their memory
        previous.At = state.Scratch.At;
        for (u32 body = 0; body < kMaxBodies; ++body)
        {
            auto owner = scene.TryGetEntityWithUUID(state.Owners[body]);
            if (!owner || !owner->HasComponent<InstancedMeshComponent>())
                continue;
            owners[body] = &owner->GetComponent<InstancedMeshComponent>();
            // Last frame's members, moved out and back below: no copy.
            previous.Members[body] = std::move(owners[body]->Instances);
        }
        (void)BuildMembers(scene, state.World, displayed, static_cast<f32>(std::fmod(state.Animation, 86'400.0)),
                           state.Clips, previous, state.Scratch, reach);
        state.SpareAside = std::move(previous.Aside);
        drawValley();
        for (u32 body = 0; body < kMaxBodies; ++body)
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

    u32 LookAheadRuns(const Scene& scene)
    {
        const auto roots = scene.GetAllEntitiesWith<CrowdState>();
        return roots.begin() == roots.end() ? 0u : roots.get<CrowdState>(*roots.begin()).World.Ahead.Runs;
    }

    const LiftVisuals::World* LiftFrame(const Scene& scene)
    {
        const auto roots = scene.GetAllEntitiesWith<CrowdState>();
        if (roots.begin() == roots.end())
            return nullptr;
        return &roots.get<CrowdState>(*roots.begin()).World.Cableways;
    }

    const ValleyVisuals::World* ValleyFrame(const Scene& scene)
    {
        const auto roots = scene.GetAllEntitiesWith<CrowdState>();
        return roots.begin() == roots.end() ? nullptr : &roots.get<CrowdState>(*roots.begin()).World.Valley;
    }

    const Guests::Guest* GuestShown(const Scene& scene, u64 id)
    {
        const auto* guests = Guests::Find(scene);
        const auto* shown = guests ? Guests::FindGuest(*guests, id) : nullptr;
        const auto roots = scene.GetAllEntitiesWith<CrowdState>();
        if (roots.begin() == roots.end())
            return shown;
        const auto& state = roots.get<CrowdState>(*roots.begin());
        if (!state.World.Watching)
            return shown;
        // As BuildMembers chooses it: the last act that has happened by the instant shown.
        const auto known = state.World.Ahead.Known();
        for (auto act = std::ranges::lower_bound(known, id, {}, [](const LookAhead::Act& each)
                                                 { return each.After.Id; });
             act != known.end() && act->After.Id == id && static_cast<f64>(act->At) <= state.Displayed; ++act)
            shown = &act->After;
        return shown;
    }

    static const ProxyWorld* ShownWorld(const Scene& scene)
    {
        const auto roots = scene.GetAllEntitiesWith<CrowdState>();
        return roots.begin() == roots.end() ? nullptr : &roots.get<CrowdState>(*roots.begin()).World;
    }

    const SkiClass::Meadow* MeadowOf(const Scene& scene, u64 school)
    {
        const auto* world = ShownWorld(scene);
        if (!world)
            return nullptr;
        const auto meadow = world->Classes.Meadows.find(school);
        return meadow == world->Classes.Meadows.end() ? nullptr : &meadow->second;
    }

    std::optional<SkiClass::Meadow> MeadowFor(const Scene& scene, const SkiSchool::School& school, f32 heading)
    {
        const auto* world = ShownWorld(scene);
        const auto rules = SkiSchool::RulesOf(scene);
        if (!world || !rules)
            return std::nullopt;
        // As it will be once the school stands: every queue goes round it, and then the class goes round the queues.
        const glm::vec2 half = 0.5f * glm::vec2(school.Size.x, school.Size.z);
        const LiftBoarding::Area house{ { school.Center.x, school.Center.z }, { std::sin(heading), std::cos(heading) }, { -half.x, -half.y, half.x, half.y } };
        TArray<LiftBoarding::KeepOut> keepOut = world->KeepOut;
        keepOut.Add(LiftBoarding::Solid(house));
        TArray<LiftBoarding::Area> buildings = world->Buildings;
        buildings.Add(house);
        const auto span = [](const auto& all)
        { return std::span(all.GetData(), static_cast<sizet>(all.Num())); };
        const auto queues = LiftVisuals::PlanQueues(world->Cableways, span(keepOut), span(world->Aprons), span(buildings), &house);
        const auto around = ClassKeepOutOf(world->Cableways, span(keepOut), span(world->Aprons), [&](i32 i) -> const LiftBoarding::Valley&
                                           { return queues[static_cast<sizet>(i)]; });
        // The schools that stand come first, as they will then.
        const auto standing = SkiSchool::SchoolsOf(scene);
        std::vector<SkiSchool::School> schools(standing.begin(), standing.end());
        schools.push_back(school);
        auto meadows = SkiClass::Find(scene, schools, SkiClass::PlacesOf(*rules), world->Nodes, span(around));
        return meadows ? std::optional(std::move(meadows->back())) : std::nullopt;
    }

    std::span<const ValleyVisuals::Coach> CoachFrame(const Scene& scene)
    {
        const auto roots = scene.GetAllEntitiesWith<CrowdState>();
        if (roots.begin() == roots.end())
            return {};
        const auto& coaches = roots.get<CrowdState>(*roots.begin()).Scratch.Coaches;
        return { coaches.GetData(), static_cast<sizet>(coaches.Num()) };
    }

    const Signs::World* SignFrame(const Scene& scene)
    {
        const auto roots = scene.GetAllEntitiesWith<CrowdState>();
        return roots.begin() == roots.end() ? nullptr : &roots.get<CrowdState>(*roots.begin()).Signposts;
    }

    const PisteMarks::World* MarkFrame(const Scene& scene)
    {
        const auto roots = scene.GetAllEntitiesWith<CrowdState>();
        return roots.begin() == roots.end() ? nullptr : &roots.get<CrowdState>(*roots.begin()).Marks;
    }

    std::array<std::span<const InstanceData>, kMaxBodies> Members(const Scene& scene)
    {
        std::array<std::span<const InstanceData>, kMaxBodies> out{};
        const auto roots = scene.GetAllEntitiesWith<CrowdState>();
        if (roots.begin() == roots.end())
            return out;
        const auto& state = roots.get<CrowdState>(*roots.begin());
        for (u32 body = 0; body < kMaxBodies; ++body)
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
        ValleyVisuals::Register(registry);
        // No scene names the bodies: the module opens them, so Build Game ships them.
        // It follows the list to its sets and from there to the bodies.
        registry.AddPackagedContent(std::string(GuestMotion::kListPath));
    }
} // namespace Kestrel::GuestCrowd
