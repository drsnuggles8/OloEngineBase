#include "OloEnginePCH.h"

#include "Kestrel/Presentation/ValleyVisuals.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/Presentation/OverlayPlacement.h"
#include "Kestrel/Snow/KestrelSnowpack.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Instancing/RopeRenderer.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Kestrel::ValleyVisuals
{
    using namespace OloEngine;

    namespace
    {
        using LiftBoarding::Ease;
        using LiftBoarding::MixAngle;
        using LiftBoarding::Unit;

        constexpr f32 kPi = std::numbers::pi_v<f32>;

        // ── Look only: nothing here reaches the simulation ──
        constexpr f32 kRoadStep = 4.0f;
        constexpr f32 kDriveStep = 2.0f;
        constexpr f32 kWayStep = 3.0f;
        constexpr f32 kRoadRise = 0.14f; // packed snow over the ground
        // Half the road: where the coaches drive, and the track on to the village.
        constexpr f32 kHalfRoad = 3.0f;
        constexpr f32 kHalfTrack = 2.1f;
        constexpr f32 kLane = 1.5f;
        // The turning circle's radius, and where a coach leaves the road for it.
        constexpr f32 kTurn = 11.0f;
        constexpr f32 kTurnFrom = 30.0f;
        constexpr f32 kJoinsAt = 17.5f; // from its middle: a coach leaves its lane for the circle
        constexpr f32 kTurnGround = 15.0f;
        // So far out its driven snow is as high as in the middle, above the road, whose own snow would cut off the tracks.
        constexpr f32 kCircleLevel = 16.4f;
        // The gallery at the edge of the map: open at one end, with a dark partition a whole
        // coach fits behind.
        constexpr f32 kGallery = 44.0f;
        constexpr f32 kPartition = 20.0f;
        constexpr f32 kHiddenAt = 8.0f; // along the coaches' way: where one waits behind it
        constexpr f32 kHalfCoach = 4.3f;
        // Coaches of one run, one behind the other. More than this are not drawn: their
        // passengers share these.
        constexpr f32 kConvoyGap = 11.0f;
        constexpr u32 kMostCoaches = 12;
        constexpr f32 kBrakeSeconds = 10.0f;
        // The door, from the coach's middle: on its right, behind the front wheel.
        constexpr f32 kDoorForward = 2.1f;
        constexpr f32 kDoorOutside = 1.75f;
        constexpr f32 kDoorInside = 0.5f;
        // From the circle to the middle of the people waiting. They stand up to kCrowd from it; the sign and the bench are among them (metres to the left and back).
        constexpr f32 kPlatform = 7.5f;
        constexpr f32 kCrowd = 20.0f;
        constexpr glm::vec2 kSignAt{ 9.1f, -3.0f };
        constexpr glm::vec2 kBenchAt{ 9.3f, -0.6f };
        // Their places by the office's door.
        constexpr f32 kByTheOffice = 2.2f;
        // Before its windows, in metres from its middle (build_ticket_office.py: two hatches in the wall at z = 2.35).
        constexpr std::array<f32, 2> kWindows{ -0.7f, 0.7f };
        constexpr f32 kAtTheWindow = 3.25f;
        constexpr f32 kHalfBoards = 1.5f, kBoardsEnd = 3.9f; // the duckboards there, across and outwards
        // Rails keep the two apart, 1.5 m out from the wall. Who has paid turns aside behind them, and the next one waits further back.
        constexpr f32 kPastTheRails = 4.35f;
        constexpr f32 kFirstInLine = 5.3f;
        constexpr f32 kInLine = 1.0f;                  // between two who queue
        constexpr glm::vec2 kOfficeGate{ 0.0f, 8.4f }; // the ways to it end there, and those from it begin
        constexpr glm::vec2 kOfficeCorner{ 7.6f, 6.6f };
        constexpr i32 kBesideColumns = 5, kBesideForBuyers = 2 * kBesideColumns, kMostBeside = World::Office::kBeside;
        constexpr f64 kStepsUp = 2.0;
        constexpr f64 kNextAfter = 1.6;    // the window is free that long before the next one steps up
        constexpr f64 kShortestTurn = 8.0; // with more people than that leaves room for, friends buy for each other
        constexpr f64 kLongestTurn = 12.0; // nobody keeps those behind waiting, who may come a little later
        constexpr f64 kLeavesBefore = 4.0; // the end of the simulation's minute
        constexpr f32 kAsidePace = 1.3f;
        constexpr f32 kStroll = 1.5f; // metres a second over a few steps
        // As long as the clips TakeSkis and PutOnSkis.
        constexpr f64 kTakesSkis = 4.0;
        constexpr f64 kPutsOnSkis = 9.0;
        // Boarding begins this long after the coach stopped, spread over this long, and ends
        // this long before it leaves.
        constexpr f64 kBoardFrom = 75.0;
        constexpr f64 kBoardSpread = 100.0;
        constexpr f64 kBoardUntil = 14.0;
        // A way begins and ends at a person's own place, joined to the common line over this.
        constexpr f32 kJoin = 14.0f;
        constexpr f32 kAbreast = 1.6f; // and nobody straight: 0.45 m more
        // Walkers keep this far from the middle of the coaches' road.
        constexpr f32 kRoadside = 5.2f;
        // A way to a house ends this far behind its door, and nobody is drawn over the last of it.
        constexpr f32 kBehindDoor = 0.7f;
        constexpr f32 kIndoors = 0.5f;
        // Nobody walks nearer to a wall that has no door: they stray up to 2.05 m from their way.
        constexpr f32 kBesideHouse = 2.45f;
        // The village's houses, by model: log house, rendered house, house with barn, inn. Metres in the model's
        // frame, X to its left and Z ahead, from build_farmhouse.py and build_gasthof.py.
        struct HousePlan
        {
            glm::vec2 Half{ 0.0f };   // of its walls
            f32 Back = 0.0f;          // their middle along Z
            glm::vec2 Door{ 0.0f };   // the middle of the door, in the wall
            glm::vec2 Out{ 0.0f };    // away from it
            f32 Sill = 0.0f;          // above the model's ground
            f32 Steps = 0.0f;         // from the wall to the foot of the steps
            f32 Yard = 0.0f;          // the bench, the fence and the steps are within this of the door's wall
            glm::vec2 Corner{ 0.0f }; // half of what stands on the ground
        };
        constexpr std::array<HousePlan, 4> kHousePlans = { {
            { { 4.10f, 3.80f }, -0.10f, { 4.10f, 2.19f }, { 1.0f, 0.0f }, 0.80f, 1.30f, 3.3f, { 4.5f, 5.5f } },
            { { 4.50f, 5.10f }, -0.70f, { -2.84f, 4.40f }, { 0.0f, 1.0f }, 0.32f, 0.70f, 4.0f, { 4.5f, 5.5f } },
            { { 4.30f, 6.80f }, -0.35f, { -1.46f, 6.45f }, { 0.0f, 1.0f }, 0.30f, 0.70f, 3.0f, { 4.5f, 5.5f } },
            { { 7.20f, 5.50f }, -0.55f, { 0.0f, 4.95f }, { 0.0f, 1.0f }, 0.38f, 1.00f, 3.4f, { 7.5f, 6.5f } },
        } };

        [[nodiscard]] glm::vec2 Metres(Arrival::Point point)
        {
            return glm::vec2(static_cast<f32>(point.X), static_cast<f32>(point.Z)) * 0.01f;
        }

        [[nodiscard]] f32 YawOf(const glm::vec3& direction)
        {
            return std::atan2(direction.x, direction.z);
        }

        // The skier's local +X: to the left of the way it looks.
        [[nodiscard]] glm::vec3 LeftOf(const glm::vec3& forward)
        {
            const glm::vec2 flat(forward.x, forward.z);
            const f32 length = glm::length(flat);
            return length > 1e-6f ? glm::vec3(flat.y / length, 0.0f, -flat.x / length) : glm::vec3(1.0f, 0.0f, 0.0f);
        }

        [[nodiscard]] glm::vec3 Heading(f32 yaw)
        {
            return { std::sin(yaw), 0.0f, std::cos(yaw) };
        }

        using GroundAt = std::function<f32(glm::vec2)>;

        // Corners rounded (Chaikin, ends kept), then one point every `step` metres.
        [[nodiscard]] TArray<glm::vec2> Rounded(TArray<glm::vec2> line, u32 passes, f32 step)
        {
            for (u32 pass = 0; pass < passes && line.Num() > 2; ++pass)
            {
                TArray<glm::vec2> next;
                next.Reserve(2 * line.Num());
                next.Add(line[0]);
                for (i32 i = 0; i + 1 < line.Num(); ++i)
                {
                    if (i > 0)
                        next.Add(glm::mix(line[i], line[i + 1], 0.25f));
                    if (i + 2 < line.Num())
                        next.Add(glm::mix(line[i], line[i + 1], 0.75f));
                }
                next.Add(line.Last());
                line = std::move(next);
            }
            TArray<glm::vec2> out;
            if (line.IsEmpty())
                return out;
            out.Add(line[0]);
            f32 left = step;
            for (i32 i = 1; i < line.Num(); ++i)
            {
                const f32 span = glm::distance(line[i - 1], line[i]);
                f32 done = 0.0f;
                while (span - done >= left)
                {
                    done += left;
                    out.Add(glm::mix(line[i - 1], line[i], done / span));
                    left = step;
                }
                left -= span - done;
            }
            if (glm::distance(out.Last(), line.Last()) > 0.1f * step)
                out.Add(line.Last());
            else
                out.Last() = line.Last();
            return out;
        }

        [[nodiscard]] Track Laid(const TArray<glm::vec2>& line, const GroundAt& ground)
        {
            Track track;
            for (const glm::vec2 point : line)
                track.Add({ point.x, ground(point), point.y });
            return track;
        }

        [[nodiscard]] f32 NearestAlong(const Track& track, glm::vec2 point, f32 from = 0.0f)
        {
            f32 best = 0.0f, least = std::numeric_limits<f32>::max();
            for (i32 i = 0; i < track.Points.Num(); ++i)
            {
                if (track.Along[i] < from)
                    continue;
                const f32 away = glm::distance(glm::vec2(track.Points[i].x, track.Points[i].z), point);
                if (away < least)
                {
                    least = away;
                    best = track.Along[i];
                }
            }
            return best;
        }

        // Metres done after `u` of `whole` seconds along `length`, braking at the end.
        [[nodiscard]] f32 Braking(f64 u, f64 whole, f32 length)
        {
            const f64 speed = length / (whole - 0.5 * kBrakeSeconds);
            const f64 left = std::clamp(whole - u, 0.0, whole);
            return static_cast<f32>(left > kBrakeSeconds ? speed * (whole - left) : length - speed * left * left / (2.0 * kBrakeSeconds));
        }

        // How much of a point is on the made road, which is level across, and not on the open
        // ground of the turning circle: 0 there, 1 a little way out.
        [[nodiscard]] f32 OnBed(const World& world, glm::vec2 point)
        {
            return Ease((glm::distance(point, glm::vec2(world.Circle.x, world.Circle.z)) - kTurnGround) / kTurnGround);
        }

        // Inside this the yard at the road's end is as high as the road.
        constexpr f32 kYardLevel = 5.5f;

        constexpr f32 kRoadCell = 4.0f;  // a side of World::RoadCells, metres
        constexpr f32 kRoadReach = 5.0f; // the furthest beside the road, the circle and the yard that anything rises

        // The square of the road's bounds `point` is in, or null outside them.
        [[nodiscard]] const World::RoadCell* RoadCellAt(const World& world, glm::vec2 point)
        {
            if (world.RoadCells.IsEmpty() || point.x < world.RoadMin.x || point.x > world.RoadMax.x || point.y < world.RoadMin.y || point.y > world.RoadMax.y)
                return nullptr;
            const glm::vec2 cell = (point - world.RoadMin) / kRoadCell;
            return &world.RoadCells[static_cast<i32>(cell.y) * world.RoadColumns + static_cast<i32>(cell.x)];
        }

        // The snow of the road over the ground at `point`, metres, and 0 beside it; it ends over
        // `edge` metres. Only the stretches that end in [first, last) are near enough to matter.
        [[nodiscard]] f32 RoadRiseAt(const World& world, f32 rawHeight, glm::vec2 point, f32 edge, i32 first, i32 last)
        {
            const f32 bed = OnBed(world, point);
            f32 rise = kRoadRise * (1.0f - Ease((glm::distance(point, glm::vec2(world.Circle.x, world.Circle.z)) - kCircleLevel) / edge));
            f32 nearest = std::numeric_limits<f32>::max();
            for (i32 i = first; i < last; ++i)
            {
                const glm::vec3 &from = world.Road.Points[i - 1], &to = world.Road.Points[i];
                const glm::vec2 a(from.x, from.z), way = glm::vec2(to.x, to.z) - a;
                const f32 f = std::clamp(glm::dot(point - a, way) / std::max(glm::dot(way, way), 1e-6f), 0.0f, 1.0f);
                const f32 away = glm::distance(point, a + f * way) - (world.Road.Along[i] < world.StopAlong ? kHalfRoad : kHalfTrack);
                if (away >= nearest || away >= edge)
                    continue;
                nearest = away;
                const f32 over = bed * std::max(glm::mix(from.y, to.y, f) - rawHeight, 0.0f) + kRoadRise;
                rise = std::max(rise, over * (1.0f - Ease(away / edge)));
            }
            // And the yard where it ends: up to the road on the valley's side, on the slope as it is on the other.
            if (!world.Road.Points.IsEmpty())
            {
                const glm::vec3& end = world.Road.Points.Last();
                const f32 away = glm::distance(point, glm::vec2(end.x, end.z));
                if (away < 9.0f)
                    rise = std::max(rise, (1.0f - Ease((away - 3.0f) / 6.0f)) * std::max(end.y - rawHeight, 0.0f) + kRoadRise * (1.0f - Ease((away - kYardLevel) / 3.5f)));
            }
            return rise;
        }

        [[nodiscard]] f32 RoadRise(const World& world, const GroundAt& ground, glm::vec2 point, f32 edge)
        {
            const World::RoadCell* cell = RoadCellAt(world, point);
            return RoadRiseAt(world, ground(point), point, std::min(edge, kRoadReach), cell ? std::max(cell->First, 1) : 1, cell ? cell->Last : 1);
        }

        // The road is level across. On a hillside it lies on a bank, as high as the ground at
        // its upper edge, and evens out the bumps along it.
        void LevelRoad(Track& road, const GroundAt& ground)
        {
            constexpr i32 kReach = 6; // points either way
            const i32 count = road.Points.Num();
            TArray<f32> top;
            for (i32 i = 0; i < count; ++i)
            {
                const glm::vec3& at = road.Points[i];
                const glm::vec3 left = LeftOf(road.At(road.Along[i]).Forward);
                f32 highest = at.y;
                for (f32 aside = -kHalfRoad; aside <= kHalfRoad; aside += 1.0f)
                    highest = std::max(highest, ground({ at.x + left.x * aside, at.z + left.z * aside }));
                top.Add(highest);
            }
            Track level;
            for (i32 i = 0; i < count; ++i)
            {
                f32 sum = 0.0f, weight = 0.0f;
                for (i32 k = std::max(i - kReach, 0); k <= std::min(i + kReach, count - 1); ++k)
                {
                    const f32 share = static_cast<f32>(kReach + 1 - std::abs(k - i));
                    sum += share * top[k];
                    weight += share;
                }
                level.Add({ road.Points[i].x, std::max(top[i], sum / weight), road.Points[i].z });
            }
            road = std::move(level);
        }

        // Which model stands there. The inn is the house nearest to where the road comes through.
        [[nodiscard]] sizet PlanOf(sizet house)
        {
            const auto away = [](const Arrival::Places::House& each)
            { return glm::distance(Metres(each.At), Metres(Arrival::Places::kGate)); };
            const auto inn = std::ranges::min_element(Arrival::Places::kHouses, {}, away) - Arrival::Places::kHouses.begin();
            return static_cast<std::ptrdiff_t>(house) == inn ? 3 : house % 3;
        }

        // A house stands on its lowest corner: in the hill, not on stilts.
        [[nodiscard]] f32 FloorOf(const Arrival::Places::House& house, glm::vec2 half, const GroundAt& ground)
        {
            const glm::vec3 forward = Heading(static_cast<f32>(house.Yaw) * 0.001f), left = LeftOf(forward);
            const glm::vec2 at = Metres(house.At);
            f32 height = ground(at);
            for (const glm::vec2 corner : { glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(1, 1), glm::vec2(-1, 1) })
                height = std::min(height, ground(at + glm::vec2(left.x, left.z) * (corner.x * half.x) + glm::vec2(forward.x, forward.z) * (corner.y * half.y)));
            return height + 0.05f;
        }

        void LayDoors(World& world, const GroundAt& ground)
        {
            world.Doors.Reset();
            for (sizet i = 0; i < Arrival::Places::kHouses.size(); ++i)
            {
                const auto& house = Arrival::Places::kHouses[i];
                const HousePlan& plan = kHousePlans[PlanOf(i)];
                const glm::vec3 forward = Heading(static_cast<f32>(house.Yaw) * 0.001f), left = LeftOf(forward);
                const glm::vec2 at = Metres(house.At);
                const glm::vec3 door = glm::vec3(at.x, 0.0f, at.y) + left * plan.Door.x + forward * plan.Door.y;
                World::Entrance entrance;
                entrance.Out = left * plan.Out.x + forward * plan.Out.y;
                entrance.Threshold = { door.x, std::max(FloorOf(house, plan.Corner, ground) + plan.Sill, ground({ door.x, door.z })), door.z };
                entrance.Steps = plan.Steps;
                world.Doors.Add(entrance);
            }
        }

        // The ground nobody walks on round a building, in its own frame: X to its left, Z ahead.
        struct Yard
        {
            glm::vec2 At{ 0.0f }, Left{ 0.0f }, Ahead{ 0.0f }; // absolute metres
            glm::vec2 Low{ 0.0f }, High{ 0.0f };               // own frame

            [[nodiscard]] glm::vec2 In(glm::vec2 point) const
            {
                return { glm::dot(point - At, Left), glm::dot(point - At, Ahead) };
            }
            [[nodiscard]] glm::vec2 Out(glm::vec2 own) const
            {
                return At + Left * own.x + Ahead * own.y;
            }
            [[nodiscard]] bool Has(glm::vec2 own, f32 margin = 0.0f) const
            {
                return own.x > Low.x - margin && own.x < High.x + margin && own.y > Low.y - margin && own.y < High.y + margin;
            }
            // The nearest point beside it; one that is beside it stays.
            [[nodiscard]] glm::vec2 Beside(glm::vec2 own) const
            {
                if (!Has(own))
                    return own;
                const std::array<f32, 4> ways{ own.x - Low.x, High.x - own.x, own.y - Low.y, High.y - own.y };
                switch (std::ranges::min_element(ways) - ways.begin())
                {
                    case 0:
                        return { Low.x, own.y };
                    case 1:
                        return { High.x, own.y };
                    case 2:
                        return { own.x, Low.y };
                    default:
                        return { own.x, High.y };
                }
            }
            // Whether the straight way between two points of its frame crosses it.
            [[nodiscard]] bool Between(glm::vec2 a, glm::vec2 b) const
            {
                f32 enters = 0.0f, leaves = 1.0f;
                for (i32 axis = 0; axis < 2; ++axis)
                {
                    const f32 way = b[axis] - a[axis], low = Low[axis] + 0.01f - a[axis], high = High[axis] - 0.01f - a[axis];
                    if (std::abs(way) < 1e-5f)
                    {
                        if (low > 0.0f || high < 0.0f)
                            return false;
                        continue;
                    }
                    enters = std::max(enters, std::min(low / way, high / way));
                    leaves = std::min(leaves, std::max(low / way, high / way));
                }
                return enters < leaves;
            }
        };

        [[nodiscard]] Yard YardOf(const Arrival::Places::House& house, glm::vec2 half, f32 back, glm::vec2 out, f32 before)
        {
            const glm::vec3 forward = Heading(static_cast<f32>(house.Yaw) * 0.001f), left = LeftOf(forward);
            Yard yard{ Metres(house.At), { left.x, left.z }, { forward.x, forward.z } };
            yard.Low = glm::vec2(-half.x, back - half.y) - kBesideHouse;
            yard.High = glm::vec2(half.x, back + half.y) + kBesideHouse + out * (before - kBesideHouse);
            return yard;
        }
        [[nodiscard]] Yard YardOf(sizet house)
        {
            const HousePlan& plan = kHousePlans[PlanOf(house)];
            return YardOf(Arrival::Places::kHouses[house], plan.Half, plan.Back, plan.Out, plan.Yard);
        }

        // `area`, at most `most` metres less on every side, so that neither end of a way lies in it: whoever goes to a door goes
        // round the house and not through it.
        [[nodiscard]] LiftBoarding::Area Without(LiftBoarding::Area area, f32 most, glm::vec2 from, glm::vec2 to)
        {
            f32 less = 0.0f;
            for (const glm::vec2 end : { from, to })
            {
                const glm::vec2 offset = end - area.Origin;
                const f32 x = glm::dot(offset, glm::vec2(area.Forward.y, -area.Forward.x)), z = glm::dot(offset, area.Forward);
                const f32 deep = std::min({ x - area.Bounds.x, area.Bounds.z - x, z - area.Bounds.y, area.Bounds.w - z });
                if (deep > 0.0f)
                    less = std::max(less, deep + 0.01f);
            }
            if (less <= most)
                area.Bounds += glm::vec4(less, less, -less, -less);
            return area;
        }

        // Metres from an area's middle, less its half width, to the straight line between two points.
        [[nodiscard]] f32 FromLine(const LiftBoarding::Area& area, glm::vec2 a, glm::vec2 b)
        {
            const glm::vec2 half = 0.5f * glm::vec2(area.Bounds.z - area.Bounds.x, area.Bounds.w - area.Bounds.y), middle = glm::vec2(area.Bounds.x, area.Bounds.y) + half;
            const glm::vec2 at = area.Origin + middle.x * glm::vec2(area.Forward.y, -area.Forward.x) + middle.y * area.Forward, way = b - a;
            const f32 share = std::clamp(glm::dot(at - a, way) / std::max(glm::dot(way, way), 1e-4f), 0.0f, 1.0f);
            return glm::distance(at, a + share * way) - glm::length(half);
        }

        // The corners to pass from `from` to `to` without crossing the yard, the shorter way round.
        void RoundTheYard(const Yard& yard, glm::vec2 from, glm::vec2 to, TArray<glm::vec2>& line)
        {
            // An end within it (the door of a building right beside the house) goes out of it first.
            const glm::vec2 a = yard.Beside(yard.In(from)), b = yard.Beside(yard.In(to));
            if (yard.Has(yard.In(from)))
                line.Add(yard.Out(a));
            const std::array<glm::vec2, 4> corners{ yard.Low, glm::vec2(yard.High.x, yard.Low.y), yard.High, glm::vec2(yard.Low.x, yard.High.y) };
            f32 shortest = std::numeric_limits<f32>::max();
            std::array<glm::vec2, 3> best{};
            sizet count = 0;
            for (sizet first = 0; first < 4 && yard.Between(a, b); ++first)
            {
                for (const sizet turn : { sizet{ 1 }, sizet{ 3 } })
                {
                    std::array<glm::vec2, 3> way{};
                    f32 length = 0.0f;
                    glm::vec2 last = a;
                    for (sizet i = 0; i < 3; ++i)
                    {
                        const glm::vec2 corner = corners[(first + i * turn) % 4];
                        if (yard.Between(last, corner))
                            break;
                        way[i] = corner;
                        length += glm::distance(last, corner);
                        last = corner;
                        if (const f32 whole = length + glm::distance(last, b); whole < shortest && !yard.Between(last, b))
                        {
                            shortest = whole;
                            best = way;
                            count = i + 1;
                        }
                    }
                }
            }
            for (sizet i = 0; i < count; ++i)
                line.Add(yard.Out(best[i]));
            if (yard.Has(yard.In(to)))
                line.Add(yard.Out(b));
        }

        // Beside the middle of the people waiting.
        [[nodiscard]] glm::vec2 ByPlatform(const World& world, glm::vec2 leftAndBack)
        {
            const glm::vec3 ahead = Heading(world.Platform.Yaw);
            const glm::vec3 at = world.Platform.Position + LeftOf(ahead) * leftAndBack.x - ahead * leftAndBack.y;
            return { at.x, at.z };
        }

        // The skis on the shoulder of somebody who stands (StandWithSkis in people_motion.py), seen from above: on the
        // right, from behind the back to the hand before it.
        struct Shouldered
        {
            glm::vec2 At{ 0.0f }, Back{ 0.0f }, Tip{ 0.0f };
        };
        [[nodiscard]] Shouldered SkisOf(glm::vec2 at, f32 yaw)
        {
            const glm::vec2 ahead(std::sin(yaw), std::cos(yaw)), right(-ahead.y, ahead.x);
            return { at, at + 0.22f * right - 1.21f * ahead, at + 0.22f * right + 0.73f * ahead };
        }
        [[nodiscard]] f32 Between(glm::vec2 point, glm::vec2 a, glm::vec2 b)
        {
            const glm::vec2 way = b - a;
            return glm::distance(point, a + std::clamp(glm::dot(point - a, way) / glm::dot(way, way), 0.0f, 1.0f) * way);
        }
        // Whether two people stand `people` metres apart and no ski comes nearer than `skis` to the other's or to them.
        [[nodiscard]] bool HaveRoom(const Shouldered& a, const Shouldered& b, f32 people, f32 skis)
        {
            const f32 away = glm::distance(a.At, b.At);
            if (away < people)
                return false;
            if (away > 2.6f + skis)
                return true;
            const auto cross = [](glm::vec2 u, glm::vec2 v)
            { return u.x * v.y - u.y * v.x; };
            const glm::vec2 way = a.Tip - a.Back, other = b.Tip - b.Back;
            const bool crossed = cross(way, b.Back - a.Back) * cross(way, b.Tip - a.Back) < 0.0f && cross(other, a.Back - b.Back) * cross(other, a.Tip - b.Back) < 0.0f;
            const f32 nearest = std::min({ Between(a.Back, b.Back, b.Tip), Between(a.Tip, b.Back, b.Tip), Between(b.Back, a.Back, a.Tip), Between(b.Tip, a.Back, a.Tip) });
            return !crossed && nearest >= skis && std::min(Between(a.At, b.Back, b.Tip), Between(b.At, a.Back, a.Tip)) >= 0.3f + skis;
        }

        // Where people can stand at the stop: thrown at random, alone, in pairs and in threes, as people stand who wait.
        // Then, for a very large crowd, closer and all the same way. Each set from the middle outwards.
        void LaySpots(World& world, const GroundAt& ground)
        {
            world.Spots.Reset();
            const glm::vec2 middle(world.Platform.Position.x, world.Platform.Position.z), circle(world.Circle.x, world.Circle.z);
            const std::array things{ ByPlatform(world, kSignAt), ByPlatform(world, kBenchAt) };
            // The road there, not all of it: it is asked for twelve thousand times.
            std::vector<glm::vec2> beside;
            for (const glm::vec3& road : world.Road.Points)
            {
                if (glm::distance(middle, glm::vec2(road.x, road.z)) < kCrowd + kHalfRoad + 2.1f)
                    beside.push_back({ road.x, road.z });
            }
            const auto free = [&](glm::vec2 point)
            {
                // Not where coaches drive or their doors open, and not in the sign.
                return glm::distance(point, middle) <= kCrowd && glm::distance(point, circle) >= kTurn + 3.6f &&
                       std::ranges::none_of(things, [&](glm::vec2 thing)
                                            { return glm::distance(point, thing) < 1.6f; }) &&
                       std::ranges::none_of(beside, [&](glm::vec2 road)
                                            { return glm::distance(point, road) < kHalfRoad + 2.0f; });
            };
            const auto towards = [&](glm::vec2 from, const glm::vec3& to)
            { return std::atan2(to.x - from.x, to.z - from.y); };
            // Where the coach is seen first, on its way in.
            const glm::vec3 comes = world.Drive.At(world.StandsAt - 24.0f).Position;
            std::vector<Shouldered> all;
            i32 group = 0;
            const auto throwIn = [&](u64 throws, bool close)
            {
                struct Party
                {
                    std::vector<World::Standing> People;
                    f32 Away = 0.0f;
                };
                std::vector<Party> parties;
                for (u64 n = 0; n < throws; ++n)
                {
                    const u64 lot = n + (close ? 1'000'000 : 0);
                    const f32 radius = kCrowd * std::sqrt(Unit(lot, 81)), angle = 2.0f * kPi * Unit(lot, 82);
                    const glm::vec2 heart = middle + radius * glm::vec2(std::sin(angle), std::cos(angle));
                    const f32 kind = close ? 0.0f : Unit(lot, 83), turned = 2.0f * kPi * Unit(lot, 84);
                    const u32 count = kind < 0.50f ? 1 : kind < 0.82f ? 2
                                                                      : 3;
                    if (count == 1 && !free(heart))
                        continue;
                    // Most of those alone look to where the coach comes from, or to the one that stands there.
                    const f32 looks = close                  ? world.Platform.Yaw + 0.3f * (Unit(lot, 85) - 0.5f)
                                      : Unit(lot, 86) < 0.2f ? turned
                                                             : towards(heart, Unit(lot, 86) < 0.65f ? comes : world.Circle) + 0.9f * (Unit(lot, 85) - 0.5f);
                    Party party;
                    party.Away = radius;
                    std::vector<Shouldered> skis;
                    for (u32 k = 0; k < count; ++k)
                    {
                        // Round the middle between them, each turned to it: the skis are all on the right then, and pass.
                        const f32 way = turned + 2.0f * kPi * static_cast<f32>(k) / static_cast<f32>(count);
                        const glm::vec2 at = count == 1 ? heart : heart + (count == 2 ? 0.80f : 0.98f) * glm::vec2(std::sin(way), std::cos(way));
                        const f32 yaw = count == 1 ? looks : way + kPi + 0.24f * (Unit(lot, 90 + k) - 0.5f);
                        skis.push_back(SkisOf(at, yaw));
                        party.People.push_back({ { at.x, 0.0f, at.y }, yaw, group });
                    }
                    const bool room = std::ranges::all_of(skis, [&](const Shouldered& one)
                                                          { return free(one.At) && std::ranges::all_of(all, [&](const Shouldered& other)
                                                                                                       { return HaveRoom(one, other, close ? 0.9f : 1.9f, close ? 0.10f : 0.45f); }); });
                    if (!room)
                        continue;
                    all.insert(all.end(), skis.begin(), skis.end());
                    parties.push_back(std::move(party));
                    ++group;
                }
                std::ranges::stable_sort(parties, {}, &Party::Away);
                for (Party& party : parties)
                {
                    for (World::Standing& one : party.People)
                    {
                        const glm::vec2 at(one.At.x, one.At.z);
                        one.At.y = ground(at) + kRoadRise * (1.0f - Ease((glm::distance(at, circle) - kCircleLevel) / 0.6f));
                        world.Spots.Add(one);
                    }
                }
            };
            throwIn(3'000, false);
            world.WideSpots = world.Spots.Num();
            throwIn(9'000, true);
        }

        void LayRoad(World& world, const GroundAt& ground)
        {
            TArray<glm::vec2> middle;
            for (const Arrival::Point point : Arrival::Places::kRoad)
                middle.Add(Metres(point));
            world.Road = Laid(Rounded(std::move(middle), 2, kRoadStep), ground);
            LevelRoad(world.Road, ground);
            const glm::vec2 circle = Metres(Arrival::Places::kStop);
            world.Circle = { circle.x, ground(circle), circle.y };
            world.StopAlong = NearestAlong(world.Road, circle);
            // Cache XZ bounds of the road, turning circle and yard for O(1) rejection in SurfaceRise.
            glm::vec2 rmin(circle - glm::vec2(kCircleLevel + 5.0f));
            glm::vec2 rmax(circle + glm::vec2(kCircleLevel + 5.0f));
            for (const glm::vec3& pt : world.Road.Points)
            {
                rmin = glm::min(rmin, glm::vec2(pt.x, pt.z) - glm::vec2(kHalfRoad + 6.0f));
                rmax = glm::max(rmax, glm::vec2(pt.x, pt.z) + glm::vec2(kHalfRoad + 6.0f));
            }
            world.RoadMin = rmin;
            world.RoadMax = rmax;
            world.RoadColumns = static_cast<i32>((rmax.x - rmin.x) / kRoadCell) + 1;
            const i32 rows = static_cast<i32>((rmax.y - rmin.y) / kRoadCell) + 1;
            world.RoadCells.Reset();
            world.RoadCells.SetNum(rows * world.RoadColumns);
            const f32 reach = kRoadReach + kRoadCell * 0.7072f; // from a square's middle to its corners
            // Calls fn(cell, its middle) for the squares around what lies between `low` and `high`.
            const auto around = [&](glm::vec2 low, glm::vec2 high, f32 by, const auto& fn)
            {
                const glm::ivec2 first = glm::max(glm::ivec2(glm::floor((low - by - rmin) / kRoadCell)), glm::ivec2(0));
                const glm::ivec2 last = glm::min(glm::ivec2(glm::floor((high + by - rmin) / kRoadCell)), glm::ivec2(world.RoadColumns - 1, rows - 1));
                for (i32 row = first.y; row <= last.y; ++row)
                {
                    for (i32 column = first.x; column <= last.x; ++column)
                        fn(world.RoadCells[row * world.RoadColumns + column], rmin + (glm::vec2(column, row) + 0.5f) * kRoadCell);
                }
            };
            for (i32 i = 1; i < world.Road.Points.Num(); ++i)
            {
                const glm::vec3 &from = world.Road.Points[i - 1], &to = world.Road.Points[i];
                const LiftBoarding::KeepOut stretch{ { from.x, from.z }, { to.x, to.z }, std::max(kHalfRoad, kHalfTrack) };
                around(glm::min(stretch.A, stretch.B), glm::max(stretch.A, stretch.B), stretch.HalfWidth + reach, [&](World::RoadCell& cell, glm::vec2 centre)
                       {
                    if (!stretch.Contains(centre, reach))
                        return;
                    if (!cell.Reached)
                        cell.First = i;
                    cell.Last = i + 1;
                    cell.Reached = true; });
            }
            const glm::vec3& yard = world.Road.Points.Last();
            const auto disc = [&](glm::vec2 middle, f32 radius)
            {
                around(middle, middle, radius + reach, [&](World::RoadCell& cell, glm::vec2 centre)
                       { cell.Reached = cell.Reached || glm::distance(centre, middle) < radius + reach; });
            };
            disc(circle, kCircleLevel);
            disc({ yard.x, yard.z }, 9.0f);

            // In on the right, round to the left, out on the right.
            const auto approach = world.Road.At(std::max(world.StopAlong - kTurnFrom, 0.0f));
            const glm::vec3 to = world.Circle - approach.Position;
            const glm::vec3 up3 = glm::normalize(glm::vec3(to.x, 0.0f, to.z));
            const glm::vec2 up(up3.x, up3.z);
            const glm::vec2 right(-up.y, up.x);
            TArray<glm::vec2> way;
            const auto lane = [&](f32 along, f32 side)
            {
                const auto at = world.Road.At(along);
                const glm::vec3 left = LeftOf(at.Forward);
                way.Add({ at.Position.x - left.x * side, at.Position.z - left.z * side });
            };
            // On its lane until just before the circle, then onto it without a corner: a straight line from
            // there touches the circle this far round.
            f32 leaves = std::max(world.StopAlong - 2.0f * kTurnFrom, 0.0f);
            while (leaves < world.StopAlong && glm::distance(glm::vec2(world.Road.At(leaves).Position.x, world.Road.At(leaves).Position.z), circle) > kJoinsAt)
                leaves += 0.25f;
            const f32 touches = std::acos(kTurn / kJoinsAt);
            const auto turnOf = [&](glm::vec2 point)
            { return std::atan2(glm::dot(point - circle, up), glm::dot(point - circle, right)); };
            for (f32 along = 0.0f; along < leaves; along += kRoadStep)
                lane(along, kLane);
            lane(leaves, kLane);
            const f32 in = turnOf(way.Last()) + touches;
            lane(leaves, -kLane);
            const glm::vec2 out = way.Last();
            way.Pop();
            const f32 round = turnOf(out) - touches + 2.0f * kPi - in;
            constexpr i32 kArc = 14;
            for (i32 i = 0; i <= kArc; ++i)
            {
                const f32 angle = in + round * static_cast<f32>(i) / static_cast<f32>(kArc);
                way.Add(circle + (right * std::cos(angle) + up * std::sin(angle)) * kTurn);
            }
            way.Add(out);
            for (f32 along = leaves - kRoadStep; along > 0.0f; along -= kRoadStep)
                lane(along, -kLane);
            lane(0.0f, -kLane);
            const auto drivable = [&](glm::vec2 point)
            { return ground(point) + std::max(RoadRise(world, ground, point, 0.6f), kRoadRise); };
            world.Drive = Laid(Rounded(std::move(way), 2, kDriveStep), drivable);
            const f32 half = 0.5f * world.Drive.Length();
            // The top of the circle, not the same spot on the way in or out.
            world.StandsAt = NearestAlong(world.Drive, circle + up * kTurn, half - 60.0f);
            world.StandsAt = std::min(world.StandsAt, half + 60.0f);

            const glm::vec2 platform = circle + up * (kTurn + 2.2f + kPlatform);
            world.Platform = { { platform.x, ground(platform), platform.y }, YawOf(-up3) };
            world.PlatformGrade = { (ground(platform + glm::vec2(4.0f, 0.0f)) - ground(platform - glm::vec2(4.0f, 0.0f))) / 8.0f,
                                    (ground(platform + glm::vec2(0.0f, 4.0f)) - ground(platform - glm::vec2(0.0f, 4.0f))) / 8.0f };
            LaySpots(world, ground);
            LayDoors(world, ground);
        }

        // ── The things that stand there ─────────────────────────────────────

        Entity Owner(Scene& scene, World& world, const std::string& name)
        {
            Entity entity = scene.CreateEntity(name);
            scene.MarkRuntimeOwned(entity);
            world.Owners[world.Part].Add(static_cast<u64>(entity.GetUUID()));
            return entity;
        }

        struct MeshDraft
        {
            TArray<Vertex> Vertices;
            TArray<u32> Indices;

            void Triangle(u32 a, u32 b, u32 c)
            {
                Indices.Add(a);
                Indices.Add(b);
                Indices.Add(c);
            }
        };

        struct Asset
        {
            std::string_view Path;
            u64 Handle = 0;
        };

        // What a mesh is made of: a library material or one of the road's own sheets, darkened by its tint.
        struct Finish
        {
            Asset Color;
            Asset Relief;
            Asset Orm;
            glm::vec3 Tint{ 1.0f };
            f32 Roughness = 0.85f;
            f32 Metal = 0.0f;
            f32 Light = 1.0f;    // how much of the sky's light gets there
            bool Ragged = false; // ends where its colour map has no alpha
            bool Snow = false;   // stays matte in rain, like the snow beside it (#2266)
        };
        [[nodiscard]] constexpr Finish OfSnow(Finish finish)
        {
            finish.Snow = true;
            return finish;
        }
        // By their registry handles. The road's are painted by Tools/Valley/build_road_snow.py.
        constexpr Finish kRoadSheet = OfSnow({ { "Materials/ValleyRoad/RoadColor.png", 12643215589445646001ull }, { "Materials/ValleyRoad/RoadNormal.png", 1970279229355123039ull } });
        constexpr Finish kLaneSheet = OfSnow({ { "Materials/ValleyRoad/LaneColor.png", 7026088184843535109ull }, { "Materials/ValleyRoad/LaneNormal.png", 15353693694516989632ull } });
        constexpr Finish kCircleSheet = OfSnow({ { "Materials/ValleyRoad/CircleColor.png", 3573888511789468549ull }, { "Materials/ValleyRoad/CircleNormal.png", 5587986661362504578ull } });
        constexpr Finish kYardSheet = OfSnow({ { "Materials/ValleyRoad/YardColor.png", 10689681262480129597ull }, { "Materials/ValleyRoad/YardNormal.png", 3221861254283623017ull } });
        constexpr Finish kStone{ { "Materials/Library/RubbleStoneColor.png", 14017051971456282864ull }, { "Materials/Library/RubbleStoneNormal.png", 13803855583457579341ull }, { "Materials/Library/RubbleStoneORM.png", 8508783978690545701ull } };
        constexpr Finish kBoards{ { "Materials/Library/LarchBoardsColor.png", 1300182001205523318ull }, { "Materials/Library/LarchBoardsNormal.png", 9455147327390857789ull }, { "Materials/Library/LarchBoardsORM.png", 10862824776669539313ull }, { 0.62f, 0.52f, 0.44f } };
        // The same without snow: gravel, and grass where no wheel goes.
        constexpr Finish kRoadBare{ { "Materials/ValleyRoad/RoadBareColor.png", 8762057438243492780ull }, { "Materials/ValleyRoad/RoadBareNormal.png", 3212883126365649827ull }, {}, glm::vec3(1.0f), 0.95f, 0.0f, 1.0f, true };
        constexpr Finish kLaneBare{ { "Materials/ValleyRoad/LaneBareColor.png", 16242809464234639159ull }, { "Materials/ValleyRoad/LaneBareNormal.png", 5940049653408106915ull }, {}, glm::vec3(1.0f), 0.95f, 0.0f, 1.0f, true };
        constexpr Finish kCircleBare{ { "Materials/ValleyRoad/CircleBareColor.png", 17136081280835915349ull }, { "Materials/ValleyRoad/CircleBareNormal.png", 1440180897042449501ull }, {}, glm::vec3(1.0f), 0.95f, 0.0f, 1.0f, true };
        // Not ragged: it meets the slope only at the end of its sheet.
        constexpr Finish kYardBare{ { "Materials/ValleyRoad/YardBareColor.png", 5784752315029882752ull }, { "Materials/ValleyRoad/YardBareNormal.png", 6149152210482787608ull }, {}, glm::vec3(1.0f), 0.95f };
        // Tinted as the terrain shows its snow, or its outline would be seen on the ground.
        constexpr Finish kLooseSnow = OfSnow({ { "Materials/Library/SnowSettledColor.png", 15201045599499341542ull }, { "Materials/Library/SnowSettledNormal.png", 4683668278741521565ull }, { "Materials/Library/SnowSettledORM.png", 3840870716329760751ull }, { 0.87f, 0.90f, 0.925f } });
        // Reflects nothing, not even the sky: a metal without a colour.
        constexpr Finish kNight{ {}, {}, {}, { 0.0f, 0.0f, 0.0f }, 1.0f, 1.0f };
        constexpr f32 kTile = 2.0f; // the library's sheets repeat after this many metres

        [[nodiscard]] Finish Darkened(Finish finish, f32 light)
        {
            finish.Light = light;
            finish.Tint *= 0.5f + 0.5f * light;
            return finish;
        }

        void AddMesh(Scene& scene, World& world, const std::string& name, MeshDraft draft, const glm::vec3& origin, const Finish& finish)
        {
            if (draft.Indices.IsEmpty())
                return;
            for (Vertex& vertex : draft.Vertices)
                vertex.Normal = glm::vec3(0.0f);
            for (i32 i = 0; i + 2 < draft.Indices.Num(); i += 3)
            {
                auto& a = draft.Vertices[static_cast<i32>(draft.Indices[i])];
                auto& b = draft.Vertices[static_cast<i32>(draft.Indices[i + 1])];
                auto& c = draft.Vertices[static_cast<i32>(draft.Indices[i + 2])];
                const glm::vec3 normal = glm::cross(b.Position - a.Position, c.Position - a.Position);
                a.Normal += normal;
                b.Normal += normal;
                c.Normal += normal;
            }
            for (Vertex& vertex : draft.Vertices)
            {
                const f32 length = glm::length(vertex.Normal);
                vertex.Normal = length > 1e-8f ? vertex.Normal / length : glm::vec3(0.0f, 1.0f, 0.0f);
            }
            Submesh whole;
            whole.m_IndexCount = static_cast<u32>(draft.Indices.Num());
            whole.m_VertexCount = static_cast<u32>(draft.Vertices.Num());
            auto mesh = Ref<MeshSource>::Create(std::move(draft.Vertices), std::move(draft.Indices));
            mesh->AddSubmesh(whole);
            mesh->Build();
            Entity entity = Owner(scene, world, name);
            entity.GetComponent<TransformComponent>().Translation = scene.AbsoluteToRebased(origin);
            entity.AddComponent<MeshComponent>(mesh);
            auto& material = entity.AddComponent<MaterialComponent>().m_Material;
            const auto picture = [&](const Asset& asset)
            {
                auto map = asset.Handle && Project::HasAssetManager() ? AssetManager::GetAsset<Texture2D>(AssetHandle(asset.Handle)) : Ref<Texture2D>{};
                if (!map && asset.Handle && Project::HasAssetManager())
                    OLO_ERROR("[Kestrel] '{}' did not load; '{}' is drawn without it", asset.Path, name);
                return map;
            };
            material.SetBaseColorFactor(glm::vec4(finish.Tint, 1.0f));
            if (finish.Ragged)
            {
                material.SetAlphaMode(AlphaMode::Mask);
                material.SetAlphaCutoff(0.5f);
            }
            if (const auto map = picture(finish.Color))
                material.SetAlbedoMap(map);
            if (const auto map = picture(finish.Relief))
                material.SetNormalMap(map);
            const auto orm = picture(finish.Orm);
            if (orm)
                material.SetMetallicRoughnessMap(orm);
            // Occlusion takes the reflection of the sky with it, which a darker colour would leave.
            if (finish.Light < 1.0f && Project::HasAssetManager())
            {
                if (!world.Unlit)
                {
                    u32 black = 0xFF00'0000u;
                    TextureSpecification pixel;
                    pixel.GenerateMips = false;
                    auto map = Texture2D::Create(pixel);
                    if (map && map->TrySetData(&black, sizeof(black)))
                        world.Unlit = map;
                }
                material.SetAOMap(world.Unlit);
                material.SetOcclusionStrength(1.0f - finish.Light);
            }
            material.SetMetallicFactor(orm ? 1.0f : finish.Metal);
            material.SetRoughnessFactor(orm ? 1.0f : finish.Roughness);
            material.SetFlag(MaterialFlag::SoaksRain, finish.Snow);
        }

        [[nodiscard]] glm::mat4 FrameOf(const glm::vec3& at, f32 yaw, f32 pitch)
        {
            const auto turned = glm::rotate(glm::translate(glm::mat4(1.0f), at), yaw, glm::vec3(0.0f, 1.0f, 0.0f));
            return glm::rotate(turned, -pitch, glm::vec3(1.0f, 0.0f, 0.0f));
        }

        // Between 0 and 1, smooth, the same every time: how high a heap of snow is there.
        [[nodiscard]] f32 Lumpy(f32 x, f32 y, u64 salt)
        {
            const f32 fx = std::floor(x), fy = std::floor(y);
            const auto at = [&](f32 dx, f32 dy)
            { return Unit((static_cast<u64>(static_cast<i64>(fx + dx)) * 73'856'093ull) ^ (static_cast<u64>(static_cast<i64>(fy + dy)) * 19'349'663ull), salt); };
            const f32 u = Ease(x - fx), v = Ease(y - fy);
            return glm::mix(glm::mix(at(0, 0), at(1, 0), u), glm::mix(at(0, 1), at(1, 1), u), v);
        }

        // Rows of `columns` points, row for row beside each other.
        void Weave(MeshDraft& draft, u32 base, u32 rows, u32 columns)
        {
            for (u32 row = 0; row + 1 < rows; ++row)
            {
                for (u32 column = 0; column + 1 < columns; ++column)
                {
                    const u32 here = base + row * columns + column;
                    draft.Triangle(here, here + columns, here + 1);
                    draft.Triangle(here + columns, here + columns + 1, here + 1);
                }
            }
        }

        // As in build_road_snow.py: how far a sheet goes on beside the road, after how many metres it
        // repeats, and half the side of the circle's and the yard's.
        constexpr f32 kSheetMargin = 1.2f;
        constexpr f32 kSheetLength = 24.0f;
        constexpr f32 kCircleReach = 17.0f;
        constexpr f32 kYardReach = 10.0f;
        // From here on into the gallery it gets dark: metres along the road, and how much light is left before.
        constexpr std::array<std::pair<f32, f32>, 6> kGloom{ { { 24.0f, 0.03f }, { 28.0f, 0.08f }, { 32.0f, 0.18f }, { 36.0f, 0.34f }, { 40.0f, 0.56f }, { kGallery, 0.82f } } };
        // Up to here its valley side is boarded up: a coach waits in the dark behind it.
        constexpr f32 kShut = 28.0f;

        // A heap round a round place. `radii` and `heights` from the inside out; `grows` 0 to 1 there.
        template<sizet N>
        void Heap(MeshDraft& draft, const glm::vec3& middle, const std::array<f32, N>& radii, const std::array<f32, N>& heights, const auto& ground, const auto& grows, u64 salt)
        {
            constexpr u32 kSteps = 96;
            const auto base = static_cast<u32>(draft.Vertices.Num());
            for (u32 step = 0; step <= kSteps; ++step)
            {
                const f32 turn = static_cast<f32>(step % kSteps) / static_cast<f32>(kSteps);
                // Backwards round, so that it faces up.
                const glm::vec2 way(-std::sin(2.0f * kPi * turn), std::cos(2.0f * kPi * turn));
                for (sizet ring = 0; ring < N; ++ring)
                {
                    const f32 along = turn * 2.0f * kPi * radii[ring];
                    // Both ends of the ring are the same place.
                    const f32 lump = glm::mix(Lumpy(along / 2.3f, static_cast<f32>(ring) * 0.8f, salt), Lumpy(0.0f, static_cast<f32>(ring) * 0.8f, salt), Ease((turn - 0.94f) / 0.06f));
                    const glm::vec2 offset = way * (radii[ring] + (ring > 0 ? 0.9f * (lump - 0.5f) : 0.0f));
                    const glm::vec2 point = glm::vec2(middle.x, middle.z) + offset;
                    const f32 over = heights[ring] > 0.0f ? heights[ring] * (0.45f + 1.1f * lump) : heights[ring];
                    const f32 height = ground(point) + glm::mix(-0.18f, over, grows(point));
                    draft.Vertices.Add(Vertex{ { offset.x, height - middle.y, offset.y }, {}, point / kTile });
                }
            }
            Weave(draft, base, kSteps + 1, static_cast<u32>(N));
        }

        constexpr f32 kPiece = 240.0f; // metres of road in one mesh

        // Whether snow lies nearest to there. The first two are the stop and the village.
        constexpr sizet kStopCover = 0;
        constexpr sizet kVillageCover = 1;
        [[nodiscard]] bool SnowAt(const World& world, glm::vec2 point)
        {
            const auto nearest = std::ranges::min_element(world.Covers, {}, [&](const World::Cover& cover)
                                                          { return glm::distance(cover.At, point); });
            return nearest == world.Covers.end() || nearest->Snow;
        }

        // Asks the simulation how much snow lies; true when something has to look different now.
        bool ReadCovers(const Scene& scene, World& world)
        {
            if (world.Covers.empty())
            {
                world.Covers.push_back({ Metres(Arrival::Places::kStop) });
                world.Covers.push_back({ Metres(Arrival::Places::kGate) });
                for (f32 along = 0.0f; along < world.Road.Length(); along += kPiece)
                {
                    const glm::vec3 at = world.Road.At(along).Position;
                    world.Covers.push_back({ { at.x, at.z } });
                }
            }
            bool changed = false;
            // A world without a snowpack is a winter's.
            const bool measured = Snow::Find(scene) != nullptr;
            for (World::Cover& cover : world.Covers)
            {
                const bool snow = !measured || ShowsSnow(Snow::DepthAt(scene, cover.At), cover.Known, cover.Snow);
                changed = changed || !cover.Known || snow != cover.Snow;
                cover.Snow = snow;
                cover.Known = true;
            }
            return changed;
        }

        // The stretches of World::Part, or its round places.
        void BuildRoad(Scene& scene, World& world, const GroundAt& ground)
        {
            const auto& road = world.Road;
            const f32 length = road.Length();
            const auto end = road.At(length);
            const auto flat = [](const glm::vec3& point)
            { return glm::vec2(point.x, point.z); };
            world.Banked.Reset();
            for (f32 from = 0.0f, to = 0.0f; from < length - 0.01f; from = to)
            {
                // A piece ends where the road changes: inside the gallery, at its mouth and at the stop.
                to = std::min(from + kPiece, length);
                const auto endAt = [&](f32 change)
                {
                    if (from < change - 0.01f)
                        to = std::min(to, change);
                };
                endAt(world.StopAlong);
                for (const auto& [until, left] : kGloom)
                    endAt(until);
                const f32 middle = 0.5f * (from + to);
                const glm::vec3 origin = road.At(from).Position;
                const bool lower = middle < world.StopAlong;
                const f32 half = lower ? kHalfRoad : kHalfTrack;
                // `aside` metres to the left of its middle, `over` metres over the road or, with `bed` 0, over the ground.
                struct Shape
                {
                    f32 Aside, Over, Bed;
                };
                const auto lay = [&](MeshDraft& draft, f32 step, u32 columns, const auto& shapeOf, const auto& uvOf)
                {
                    const auto base = static_cast<u32>(draft.Vertices.Num());
                    const auto rows = static_cast<u32>(std::ceil((to - from) / step)) + 1;
                    for (u32 row = 0; row < rows; ++row)
                    {
                        const f32 along = std::min(from + static_cast<f32>(row) * step, to);
                        const auto at = road.At(along);
                        const glm::vec3 left = LeftOf(at.Forward);
                        for (u32 column = 0; column < columns; ++column)
                        {
                            const Shape shape = shapeOf(along, column);
                            const glm::vec3 point = at.Position + left * shape.Aside;
                            const f32 under = ground(flat(point));
                            const f32 bed = shape.Bed * OnBed(world, flat(point));
                            const f32 height = under + bed * (at.Position.y - under) + shape.Over;
                            draft.Vertices.Add(Vertex{ glm::vec3(point.x, height, point.z) - origin, {}, uvOf(along, shape.Aside) });
                        }
                    }
                    Weave(draft, base, rows, columns);
                };

                MeshDraft surface, banks;
                const bool snow = SnowAt(world, flat(road.At(middle).Position));
                while (world.Banked.Num() < road.Points.Num() && (road.Along[world.Banked.Num()] <= to || to >= length - 0.01f))
                    world.Banked.Add(snow);
                if (world.Part != std::min(static_cast<u32>(middle / length * static_cast<f32>(World::kRoadParts)), World::kRoadParts - 1))
                    continue;
                const f32 wide = half + kSheetMargin;
                // Without snow it is down on the ground before its sheet ends.
                const f32 foot = half + (snow ? kSheetMargin : 0.6f * kSheetMargin);
                const std::array<Shape, 5> across{ { { -foot, -0.06f, 0.0f }, { -half, kRoadRise, 1.0f }, { 0.0f, kRoadRise, 1.0f }, { half, kRoadRise, 1.0f }, { foot, -0.06f, 0.0f } } };
                lay(
                    surface, 2.0f, static_cast<u32>(across.size()),
                    [&](f32 along, u32 column)
                    {
                        Shape shape = across[column];
                        const auto at = road.At(along);
                        const glm::vec2 point = flat(at.Position + LeftOf(at.Forward) * shape.Aside);
                        // Below the turning circle and the yard, not as high as they: the two would flicker.
                        if (glm::distance(point, flat(world.Circle)) < kCircleLevel || glm::distance(point, flat(end.Position)) < kYardLevel + 2.5f)
                            shape.Over -= 0.12f;
                        return shape;
                    },
                    [&](f32 along, f32 aside)
                    { return glm::vec2(along / kSheetLength, 0.5f + 0.5f * aside / wide); });

                // What the plough pushed aside, in heaps; none where the coaches turn and people cross, and
                // none in the gallery. It runs out towards them.
                const f32 high = lower ? 0.62f : 0.42f;
                const std::array<Shape, 7> heap{ { { -0.30f, kRoadRise - 0.04f, 1.0f }, { 0.15f, 0.70f * high, 1.0f }, { 0.60f, high, 1.0f }, { 1.15f, 0.92f * high, 0.8f }, { 1.80f, 0.52f * high, 0.5f }, { 2.70f, 0.15f * high, 0.2f }, { 4.40f, -0.12f, 0.0f } } };
                for (const f32 side : { 1.0f, -1.0f })
                {
                    const auto last = static_cast<u32>(heap.size()) - 1;
                    lay(
                        banks, 0.8f, last + 1,
                        [&](f32 along, u32 column)
                        {
                            // From the right to the left on both sides, so that they face up.
                            const u32 out = side > 0.0f ? column : last - column;
                            const u64 salt = side > 0.0f ? 61 : 62;
                            const f32 grows = Ease((std::abs(along - world.StopAlong) - 17.0f) / 11.0f) * Ease((length - along - 5.0f) / 7.0f) * Ease((along - kGallery - 0.5f) / 5.0f);
                            const f32 broad = Lumpy(along / 5.3f, 0.0f, salt), lump = Lumpy(along / 1.7f, static_cast<f32>(out) * 0.9f, salt + 2), crumb = Lumpy(along / 0.8f, static_cast<f32>(out) * 1.7f, salt + 4);
                            Shape shape = heap[out];
                            if (out > 0 && out < last)
                            {
                                shape.Over *= 0.40f + 0.62f * broad + 0.55f * lump + 0.22f * crumb;
                                shape.Aside += 0.55f * (lump - 0.5f) + 0.3f * (broad - 0.5f);
                            }
                            shape.Over = glm::mix(-0.18f, shape.Over, grows);
                            shape.Aside = side * (half + shape.Aside);
                            return shape;
                        },
                        [&](f32 along, f32 aside)
                        { return glm::vec2(along, aside) / kTile; });
                }
                f32 light = 1.0f;
                for (const auto& [until, left] : kGloom)
                {
                    if (light >= 1.0f && middle < until)
                        light = left;
                }
                AddMesh(scene, world, "Valley road", std::move(surface), origin, Darkened(snow ? (lower ? kRoadSheet : kLaneSheet) : lower ? kRoadBare
                                                                                                                                           : kLaneBare,
                                                                                          light));
                if (snow)
                    AddMesh(scene, world, "Valley road banks", std::move(banks), origin, kLooseSnow);
            }

            if (world.Part != World::kPlacesPart)
                return;

            // A round place, laid on the ground from its middle outwards.
            constexpr u32 kSpokes = 96;
            const auto disc = [&](std::span<const glm::vec2> rings, const auto& pointOf)
            {
                MeshDraft draft;
                draft.Vertices.Add(pointOf(glm::vec2(0.0f), rings[0].y));
                for (const glm::vec2& ring : rings)
                {
                    for (u32 i = 0; i < kSpokes; ++i)
                    {
                        const f32 angle = 2.0f * kPi * static_cast<f32>(i) / static_cast<f32>(kSpokes);
                        draft.Vertices.Add(pointOf(glm::vec2(std::sin(angle), std::cos(angle)) * ring.x, ring.y));
                    }
                }
                for (u32 i = 0; i < kSpokes; ++i)
                {
                    const u32 next = (i + 1) % kSpokes;
                    draft.Triangle(0, 1 + i, 1 + next);
                    for (u32 ring = 0; ring + 1 < static_cast<u32>(rings.size()); ++ring)
                    {
                        const u32 inner = 1 + ring * kSpokes, outer = inner + kSpokes;
                        draft.Triangle(inner + i, outer + i, inner + next);
                        draft.Triangle(outer + i, outer + next, inner + next);
                    }
                }
                return draft;
            };

            // The turning circle, out to the platform. Rings: radius and height over the ground. A picture's top
            // is v = 1, and the circle's has -Z there.
            constexpr std::array<glm::vec2, 6> kCircle{ { { 5.0f, kRoadRise }, { 10.0f, kRoadRise }, { 13.0f, kRoadRise }, { kTurnGround, kRoadRise }, { kCircleLevel, 0.12f }, { kCircleReach, -0.12f } } };
            AddMesh(scene, world, "Coach stop", disc(kCircle, [&](glm::vec2 offset, f32 over)
                                                     { return Vertex{ { offset.x, ground(flat(world.Circle) + offset) + over - world.Circle.y, offset.y }, {}, glm::vec2(0.5f) + 0.5f * glm::vec2(offset.x, -offset.y) / kCircleReach }; }),
                    world.Circle, world.Covers[kStopCover].Snow ? kCircleSheet : kCircleBare);

            // The yard where the road ends: level with it in the middle, down to the ground outside.
            const glm::vec3 left = LeftOf(end.Forward);
            const glm::vec2 onward = glm::normalize(flat(end.Forward));
            // Never under the slope: pressed down to the road, the ground cut through it in long straight pieces. And
            // over the road's own sheet as far as its dark snow goes, or the two cut each other.
            const auto yardGround = [&](glm::vec2 point)
            { return ground(point) + RoadRise(world, ground, point, 1.2f) - kRoadRise * (1.0f - Ease((glm::distance(point, flat(end.Position)) - kYardLevel) / 3.5f)); };
            constexpr std::array<glm::vec2, 13> kYard{ { { 1.0f, kRoadRise }, { 2.0f, kRoadRise }, { 3.0f, kRoadRise }, { 4.0f, kRoadRise }, { 4.8f, kRoadRise }, { kYardLevel, kRoadRise }, { 6.2f, kRoadRise }, { 6.9f, 0.10f }, { 7.6f, 0.08f }, { 8.3f, 0.03f }, { 8.9f, -0.02f }, { 9.5f, -0.08f }, { kYardReach, -0.14f } } };
            AddMesh(scene, world, "Village yard", disc(kYard, [&](glm::vec2 offset, f32 over)
                                                       {
                const glm::vec2 uv(glm::dot(offset, flat(left)), -glm::dot(offset, onward)); // its picture has the road at the top
                return Vertex{ { offset.x, yardGround(flat(end.Position) + offset) + over - end.Position.y, offset.y }, {}, 0.5f + 0.5f * uv / kYardReach }; }),
                    end.Position, SnowAt(world, flat(end.Position)) ? kYardSheet : kYardBare);

            // Snow pushed up round both, open for the road, for the people at the stop and for the houses.
            const auto besideRoad = [&](glm::vec2 point, f32 half)
            {
                f32 least = std::numeric_limits<f32>::max();
                for (const glm::vec3& at : road.Points)
                    least = std::min(least, glm::distance(point, flat(at)));
                return Ease((least - half - 1.4f) / 2.2f);
            };
            MeshDraft pushed, pushedYard;
            Heap(pushed, world.Circle, std::array{ 14.2f, 14.9f, 15.6f, 16.5f, 17.8f, 19.8f }, std::array{ kRoadRise - 0.03f, 0.34f, 0.46f, 0.32f, 0.10f, -0.12f }, ground, [&](glm::vec2 point)
                 {
                     f32 coach = std::numeric_limits<f32>::max();
                     for (const glm::vec3& at : world.Drive.Points)
                         coach = std::min(coach, glm::distance(point, flat(at)));
                     // Open before the people's place, and as far back as three coaches stand one behind the other.
                     const auto turnTo = [&](const glm::vec3& at)
                     { return std::atan2(at.x - world.Circle.x, at.z - world.Circle.z); };
                     const auto between = [](f32 a, f32 b)
                     { return std::remainder(a - b, 2.0f * kPi); };
                     const f32 middle = turnTo(world.Platform.Position), here = between(std::atan2(point.x - world.Circle.x, point.y - world.Circle.z), middle);
                     const f32 behind = between(turnTo(world.Drive.At(world.StandsAt - 2.0f * kConvoyGap).Position), middle);
                     const bool back = (here < 0.0f) == (behind < 0.0f);
                     const f32 open = Ease((std::abs(here) - (back ? std::abs(behind) + 0.25f : 0.75f)) / 0.3f);
                     return besideRoad(point, kHalfRoad) * Ease((coach - 2.2f) / 1.5f) * open; }, 71);
            Heap(pushedYard, end.Position, std::array{ 6.2f, 6.9f, 7.6f, 8.4f, 9.6f, 11.4f }, std::array{ 0.06f, 0.34f, 0.50f, 0.32f, 0.10f, -0.12f }, yardGround, [&](glm::vec2 point)
                 { return besideRoad(point, kHalfTrack); }, 72);
            if (world.Covers[kStopCover].Snow)
                AddMesh(scene, world, "Coach stop banks", std::move(pushed), world.Circle, kLooseSnow);
            if (SnowAt(world, flat(end.Position)))
                AddMesh(scene, world, "Village yard banks", std::move(pushedYard), end.Position, kLooseSnow);
        }

        // A gallery against avalanches at the edge of the map, where the coaches come from: a stone wall
        // towards the mountain, posts towards the valley, a boarded roof with snow. It gets dark inside, and a
        // coach fits behind the dark.
        void BuildGallery(Scene& scene, World& world, const GroundAt& ground)
        {
            const auto middle = world.Road.At(0.5f * kGallery);
            const glm::vec3 left = LeftOf(middle.Forward);
            const auto high = [&](f32 aside)
            { const glm::vec3 at = middle.Position + left * aside; return ground({ at.x, at.z }); };
            const f32 hill = high(9.0f) >= high(-9.0f) ? 1.0f : -1.0f;
            constexpr f32 half = 0.5f * kGallery, foot = -2.2f, eaves = 4.9f, wall = 4.3f;
            // It bends with the road: x metres to the left of the road's middle, y over it, z along it.
            const auto bent = [&](const glm::vec3& local)
            {
                const f32 along = std::clamp(local.z + half, 0.0f, world.Road.Length());
                const auto at = world.Road.At(along);
                const glm::vec3 chord = world.Road.At(along + 3.0f).Position - world.Road.At(along - 3.0f).Position;
                const glm::vec3 ahead = glm::normalize(glm::vec3(chord.x, 0.0f, chord.z));
                return at.Position + ahead * (local.z + half - along) + LeftOf(ahead) * local.x + glm::vec3(0.0f, local.y, 0.0f) - middle.Position;
            };
            const auto quad = [&](auto&& self, MeshDraft& draft, const std::array<glm::vec3, 4>& corners, const glm::vec3& out, glm::vec2 u, glm::vec2 v) -> void
            {
                // Short enough to bend.
                constexpr f32 kLongest = 2.5f;
                if (std::abs(corners[1].z - corners[0].z) > kLongest)
                {
                    const glm::vec3 low = 0.5f * (corners[0] + corners[1]), high = 0.5f * (corners[3] + corners[2]);
                    const f32 half = 0.5f * (u.x + u.y);
                    self(self, draft, { corners[0], low, high, corners[3] }, out, { u.x, half }, v);
                    self(self, draft, { low, corners[1], corners[2], high }, out, { half, u.y }, v);
                    return;
                }
                if (std::abs(corners[3].z - corners[0].z) > kLongest)
                {
                    const glm::vec3 first = 0.5f * (corners[0] + corners[3]), away = 0.5f * (corners[1] + corners[2]);
                    const f32 half = 0.5f * (v.x + v.y);
                    self(self, draft, { corners[0], corners[1], away, first }, out, u, { v.x, half });
                    self(self, draft, { first, away, corners[2], corners[3] }, out, u, { half, v.y });
                    return;
                }
                const auto base = static_cast<u32>(draft.Vertices.Num());
                const std::array<glm::vec2, 4> uv{ { { u.x, v.x }, { u.y, v.x }, { u.y, v.y }, { u.x, v.y } } };
                for (sizet i = 0; i < 4; ++i)
                    draft.Vertices.Add(Vertex{ bent(corners[i]), {}, uv[i] / kTile });
                if (glm::dot(glm::cross(corners[1] - corners[0], corners[2] - corners[0]), out) > 0.0f)
                {
                    draft.Triangle(base, base + 1, base + 2);
                    draft.Triangle(base, base + 2, base + 3);
                }
                else
                {
                    draft.Triangle(base, base + 2, base + 1);
                    draft.Triangle(base, base + 3, base + 2);
                }
            };
            const auto box = [&](MeshDraft& draft, const glm::vec3& low, const glm::vec3& top)
            {
                for (i32 axis = 0; axis < 3; ++axis)
                {
                    const i32 a = (axis + 1) % 3, b = (axis + 2) % 3;
                    // Boards and courses run the way they would be laid: v is the height, or the length of the roof.
                    const i32 up = axis == 1 ? 2 : 1, over = a == up ? b : a;
                    for (const bool upper : { false, true })
                    {
                        glm::vec3 corner(0.0f), out(0.0f);
                        corner[axis] = upper ? top[axis] : low[axis];
                        out[axis] = upper ? 1.0f : -1.0f;
                        std::array<glm::vec3, 4> corners{ corner, corner, corner, corner };
                        for (sizet i = 0; i < 4; ++i)
                        {
                            corners[i][over] = i == 1 || i == 2 ? top[over] : low[over];
                            corners[i][up] = i >= 2 ? top[up] : low[up];
                        }
                        quad(quad, draft, corners, out, { low[over], top[over] }, { low[up], top[up] });
                    }
                }
            };
            const auto spans = [&](f32 a, f32 b)
            { return glm::vec2(std::min(a, b), std::max(a, b)); };

            MeshDraft stone, boards;
            // Its foot goes down into the slope, its end is the pillar beside the mouth.
            const auto hillWall = spans(hill * wall, hill * (wall + 0.7f)), valley = spans(-hill * wall, -hill * (wall + 0.5f));
            box(stone, { hillWall.x, foot, -half }, { hillWall.y, eaves, half });
            box(stone, { valley.x, foot, -half }, { valley.y, 1.05f, half });
            // Closed towards the valley where a coach waits in the dark, posts from there on.
            const f32 closed = -half + kShut;
            const auto shut = spans(-hill * (wall + 0.12f), -hill * (wall + 0.24f));
            box(boards, { shut.x, 1.05f, -half }, { shut.y, eaves, closed });
            for (i32 post = 0; post <= 4; ++post)
            {
                const f32 at = glm::mix(closed, half - 0.2f, static_cast<f32>(post) / 4.0f);
                box(boards, { valley.x + 0.08f, 1.05f, at - 0.18f }, { valley.y - 0.08f, eaves, at + 0.18f });
            }
            box(boards, { -wall - 0.9f, eaves + 0.32f, -half - 0.5f }, { wall + 0.9f, eaves + 0.46f, half + 0.6f });
            for (i32 beam = 0; beam <= 11; ++beam)
            {
                const f32 at = glm::mix(-half + 0.2f, half - 0.2f, static_cast<f32>(beam) / 11.0f);
                box(boards, { -wall - 0.7f, eaves, at - 0.15f }, { wall + 0.7f, eaves + 0.32f, at + 0.15f });
            }
            box(boards, { -wall, foot, -half - 0.1f }, { wall, eaves, -half });

            // The linings one sees from outside, darker from piece to piece.
            f32 from = kPartition;
            for (const auto& [until, light] : kGloom)
            {
                MeshDraft inStone, inBoards;
                const f32 a = from - half, b = until - half;
                const f32 inner = hill * (wall - 0.06f), other = -hill * (wall - 0.06f);
                quad(quad, inStone, { glm::vec3(inner, foot, a), { inner, foot, b }, { inner, eaves, b }, { inner, eaves, a } }, { -hill, 0.0f, 0.0f }, { a, b }, { foot, eaves });
                quad(quad, inStone, { glm::vec3(other, foot, a), { other, foot, b }, { other, 1.05f, b }, { other, 1.05f, a } }, { hill, 0.0f, 0.0f }, { a, b }, { foot, 1.05f });
                if (until <= kShut)
                    quad(quad, inBoards, { glm::vec3(other, 1.05f, a), { other, 1.05f, b }, { other, eaves, b }, { other, eaves, a } }, { hill, 0.0f, 0.0f }, { a, b }, { 1.05f, eaves });
                quad(quad, inBoards, { glm::vec3(-wall, eaves + 0.27f, a), { wall, eaves + 0.27f, a }, { wall, eaves + 0.27f, b }, { -wall, eaves + 0.27f, b } }, { 0.0f, -1.0f, 0.0f }, { -wall, wall }, { a, b });
                AddMesh(scene, world, "Valley gallery inside", std::move(inStone), middle.Position, Darkened(kStone, light));
                AddMesh(scene, world, "Valley gallery inside", std::move(inBoards), middle.Position, Darkened(kBoards, light));
                from = until;
            }
            MeshDraft night;
            const f32 behind = kPartition - half;
            quad(quad, night, { glm::vec3(-wall, foot, behind), { wall, foot, behind }, { wall, eaves + 0.32f, behind }, { -wall, eaves + 0.32f, behind } }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f }, { 0.0f, 1.0f });

            // A winter's snow on the roof, round at its edges.
            MeshDraft snow;
            constexpr std::array<glm::vec2, 11> kRoof{ { { -5.30f, 0.0f }, { -5.42f, 0.16f }, { -5.32f, 0.36f }, { -4.95f, 0.54f }, { -2.6f, 0.68f }, { 0.0f, 0.74f }, { 2.6f, 0.68f }, { 4.95f, 0.54f }, { 5.32f, 0.36f }, { 5.42f, 0.16f }, { 5.30f, 0.0f } } };
            constexpr u32 kRows = 64;
            for (u32 row = 0; row <= kRows; ++row)
            {
                const f32 z = glm::mix(-half - 0.62f, half + 0.72f, static_cast<f32>(row) / static_cast<f32>(kRows));
                const f32 away = std::min(z + half + 0.62f, half + 0.72f - z);
                const f32 round = std::sqrt(std::clamp(away / 0.9f, 0.0f, 1.0f));
                for (sizet column = 0; column < kRoof.size(); ++column)
                {
                    const f32 lump = Lumpy(z / 2.9f, static_cast<f32>(column) * 0.7f, 81);
                    const f32 x = kRoof[column].x + (column > 0 && column + 1 < kRoof.size() ? 0.22f * (lump - 0.5f) : 0.0f);
                    const f32 y = eaves + 0.45f + kRoof[column].y * round * (0.78f + 0.44f * lump);
                    snow.Vertices.Add(Vertex{ bent({ x, y, z }), {}, glm::vec2(z, x) / kTile });
                }
            }
            Weave(snow, 0, kRows + 1, static_cast<u32>(kRoof.size()));
            AddMesh(scene, world, "Valley gallery", std::move(stone), middle.Position, kStone);
            AddMesh(scene, world, "Valley gallery", std::move(boards), middle.Position, kBoards);
            AddMesh(scene, world, "Valley gallery", std::move(night), middle.Position, kNight);
            if (SnowAt(world, { middle.Position.x, middle.Position.z }))
                AddMesh(scene, world, "Valley gallery snow", std::move(snow), middle.Position, kLooseSnow);
        }

        // The village's models, by their registry handles (Tools/ArtPipeline/register_assets.py).
        struct Model
        {
            std::string_view Path;
            u64 Asset;
        };
        constexpr std::array<Model, 5> kModels = { {
            { "Models/Buildings/Farmhouse/FarmhouseLogSnow.gltf", 2730325488423193925ull },
            { "Models/Buildings/Farmhouse/FarmhouseRenderedSnow.gltf", 12636026211223771839ull },
            { "Models/Buildings/Farmhouse/FarmhouseBarnSnow.gltf", 5358576385153913588ull },
            { "Models/Buildings/Gasthof/GasthofSnow.gltf", 7535044992156317765ull },
            { "Models/Buildings/Church/ChurchSnow.gltf", 5864991036369394200ull },
        } };
        // The same without snow.
        constexpr std::array<Model, 5> kBareModels = { {
            { "Models/Buildings/Farmhouse/FarmhouseLog.gltf", 10131542498600269034ull },
            { "Models/Buildings/Farmhouse/FarmhouseRendered.gltf", 6244599804680934032ull },
            { "Models/Buildings/Farmhouse/FarmhouseBarn.gltf", 11302209283305296497ull },
            { "Models/Buildings/Gasthof/Gasthof.gltf", 444437097273687047ull },
            { "Models/Buildings/Church/Church.gltf", 6055086461681254555ull },
        } };
        constexpr Model kBench{ "Models/Props/Bench/LogBenchSnow.gltf", 18270910195991208740ull };
        constexpr Model kBareBench{ "Models/Props/Bench/LogBench.gltf", 8548954698406520643ull };
        constexpr sizet kGasthof = 3;
        constexpr sizet kChurch = 4;

        void BuildVillage(Scene& scene, World& world, const GroundAt& ground)
        {
            if (!Project::HasAssetManager())
                return;
            const auto& models = world.Covers[kVillageCover].Snow ? kModels : kBareModels;
            const auto place = [&](const Arrival::Places::House& house, sizet model, glm::vec2 corner)
            {
                const auto source = AssetManager::GetAsset<MeshSource>(AssetHandle(models[model].Asset));
                if (!source)
                {
                    OLO_ERROR("[Kestrel] The village's '{}' did not load; it is not drawn", models[model].Path);
                    return;
                }
                const f32 yaw = static_cast<f32>(house.Yaw) * 0.001f;
                const glm::vec2 at = Metres(house.At);
                Entity entity = Owner(scene, world, "Village house");
                auto& transform = entity.GetComponent<TransformComponent>();
                transform.Translation = scene.AbsoluteToRebased({ at.x, FloorOf(house, corner, ground), at.y });
                transform.SetRotationEuler({ 0.0f, yaw, 0.0f });
                entity.AddComponent<MeshComponent>(source);
                Construction::ShareLods(scene, entity, source);
            };
            static_assert(kHousePlans.size() == kGasthof + 1, "the houses are the first models, in the order of their plans");
            for (sizet i = 0; i < Arrival::Places::kHouses.size(); ++i)
                place(Arrival::Places::kHouses[i], PlanOf(i), kHousePlans[PlanOf(i)].Corner);
            place(Arrival::Places::kChurch, kChurch, { 5.3f, 11.0f });
        }

        struct Box
        {
            glm::vec3 Center;
            glm::vec3 Size;
            glm::vec3 Color;
        };

        constexpr glm::vec3 kYellow{ 0.86f, 0.60f, 0.10f };
        constexpr glm::vec3 kBlack{ 0.03f, 0.03f, 0.035f };

        // The stand-in for the post coach (#2147): its size, its axles and its door's side.
        // +Z drives, +X is its left. The last box is the load on the roof.
        // The coach and the rescue sled (#2147), by their registry handles.
        enum Part : u8
        {
            CoachBody,
            CoachDoor,
            CoachWheelFront,
            CoachWheelRear,
            CoachLoad,
            RescueSled
        };
        constexpr std::array<Model, 6> kMovers = { {
            { "Models/Vehicles/PostCoach/PostCoachBody.gltf", 13892574474432130788ull },
            { "Models/Vehicles/PostCoach/PostCoachDoor.gltf", 7668413478961679508ull },
            { "Models/Vehicles/PostCoach/PostCoachWheelFront.gltf", 13958069003460486667ull },
            { "Models/Vehicles/PostCoach/PostCoachWheelRear.gltf", 6107258561257032077ull },
            { "Models/Vehicles/PostCoach/PostCoachLoad.gltf", 4852507153988047519ull },
            { "Models/Props/RescueSled/RescueSled.gltf", 6834447783753753797ull },
        } };
        // The roof is unloaded in so many steps.
        constexpr u32 kLoadShares = 8;
        // Where they are on it (Models/Vehicles/PostCoach/README.md).
        constexpr std::array<std::pair<Part, glm::vec3>, 7> kCoachParts = { {
            { CoachBody, { 0.0f, 0.0f, 0.0f } },
            { CoachDoor, { -1.046f, 0.640f, 2.092f } },
            { CoachWheelFront, { 0.985f, 0.442f, 3.110f } },
            { CoachWheelFront, { -0.985f, 0.442f, 3.110f } },
            { CoachWheelRear, { 1.030f, 0.442f, -1.620f } },
            { CoachWheelRear, { -1.030f, 0.442f, -1.620f } },
            { CoachLoad, { 0.0f, 2.862f, -1.430f } },
        } };
        constexpr f32 kWheelRadius = 0.470f;
        constexpr f32 kDoorOpens = 1.6f; // radians about its front edge

        [[nodiscard]] InstanceData BoxAt(u64 id, const glm::mat4& frame, const Box& box)
        {
            return MakeRopeInstance(id, frame * glm::scale(glm::translate(glm::mat4(1.0f), box.Center), box.Size), glm::vec4(box.Color, 1.0f));
        }

        // Which share of the load each vertex belongs to. Whatever hangs together stays together, and what is
        // fastened to something bigger (a binding, a strap, a pocket) stays with that.
        [[nodiscard]] TArray<u32> ThingsOf(const TArray<Vertex>& all, const TArray<u32>& order)
        {
            TArray<u32> above, place;
            above.SetNum(all.Num());
            place.SetNum(all.Num());
            // By place, to the tenth of a millimetre: a hard edge has two vertices there.
            std::map<std::array<i32, 3>, u32> at;
            for (i32 i = 0; i < all.Num(); ++i)
            {
                const glm::vec3 p = all[i].Position * 10'000.0f;
                above[i] = static_cast<u32>(i);
                place[i] = at.try_emplace({ static_cast<i32>(std::lround(p.x)), static_cast<i32>(std::lround(p.y)), static_cast<i32>(std::lround(p.z)) }, static_cast<u32>(i)).first->second;
            }
            const auto top = [&](u32 vertex)
            {
                while (above[static_cast<i32>(vertex)] != vertex)
                    vertex = above[static_cast<i32>(vertex)] = above[static_cast<i32>(above[static_cast<i32>(vertex)])];
                return vertex;
            };
            for (i32 i = 0; i + 2 < order.Num(); i += 3)
            {
                const u32 a = top(place[static_cast<i32>(order[i])]);
                for (const i32 corner : { 1, 2 })
                    above[static_cast<i32>(top(place[static_cast<i32>(order[i + corner])]))] = a;
            }
            struct Thing
            {
                u32 Top = 0;
                glm::vec3 Low{ std::numeric_limits<f32>::max() }, High{ std::numeric_limits<f32>::lowest() };
                [[nodiscard]] f32 Size() const
                {
                    const glm::vec3 size = glm::max(High - Low, glm::vec3(0.01f));
                    return size.x * size.y * size.z;
                }
            };
            std::map<u32, Thing> things;
            for (i32 i = 0; i < all.Num(); ++i)
            {
                Thing& thing = things[top(place[i])];
                thing.Top = top(place[i]);
                thing.Low = glm::min(thing.Low, all[i].Position);
                thing.High = glm::max(thing.High, all[i].Position);
            }
            std::vector<Thing> bySize;
            for (const auto& [id, thing] : things)
                bySize.push_back(thing);
            std::ranges::stable_sort(bySize, [](const Thing& a, const Thing& b)
                                     { return a.Size() > b.Size(); });
            std::map<u32, u32> share;
            std::vector<Thing> whole;
            for (const Thing& thing : bySize)
            {
                constexpr f32 kFastened = 0.03f;
                const glm::vec3 middle = 0.5f * (thing.Low + thing.High);
                const auto on = std::ranges::find_if(whole, [&](const Thing& bigger)
                                                     { return glm::all(glm::greaterThan(middle, bigger.Low - kFastened)) && glm::all(glm::lessThan(middle, bigger.High + kFastened)); });
                if (on != whole.end())
                {
                    share[thing.Top] = share.at(on->Top);
                    continue;
                }
                share[thing.Top] = static_cast<u32>(whole.size()) % kLoadShares;
                whole.push_back(thing);
            }
            TArray<u32> out;
            out.SetNum(all.Num());
            for (i32 i = 0; i < all.Num(); ++i)
                out[i] = share.at(top(place[i]));
            return out;
        }

        // One batch for each material of each part, empty until a coach or a sled is on the map. Their
        // instances carry the place themselves: an entity moved here would be drawn where it was a frame ago.
        void BuildMovers(Scene& scene, World& world)
        {
            if (!Project::HasAssetManager())
                return;
            for (sizet part = 0; part < kMovers.size(); ++part)
            {
                const auto model = AssetManager::GetAsset<MeshSource>(AssetHandle(kMovers[part].Asset));
                if (!model)
                {
                    OLO_ERROR("[Kestrel] The valley's '{}' did not load; it is not drawn", kMovers[part].Path);
                    continue;
                }
                const auto& all = model->GetVertices();
                const auto& order = model->GetIndices();
                // Each ski and each case of the load whole in one of its shares.
                const TArray<u32> shareOf = part == CoachLoad ? ThingsOf(all, order) : TArray<u32>{};
                for (i32 piece = 0; piece < model->GetSubmeshes().Num(); ++piece)
                {
                    const auto& submesh = model->GetSubmeshes()[piece];
                    const u32 last = std::min(submesh.m_BaseIndex + submesh.m_IndexCount, static_cast<u32>(order.Num()));
                    for (u32 share = 0; share < (part == CoachLoad ? kLoadShares : 1u); ++share)
                    {
                        TArray<Vertex> vertices;
                        TArray<u32> indices;
                        std::unordered_map<u32, u32> kept;
                        for (u32 index = submesh.m_BaseIndex; index < last; ++index)
                        {
                            const u32 vertex = order[static_cast<i32>(index)];
                            if (part == CoachLoad && shareOf[static_cast<i32>(vertex)] != share)
                                continue;
                            const auto [slot, fresh] = kept.try_emplace(vertex, static_cast<u32>(vertices.Num()));
                            if (fresh)
                                vertices.Add(all[static_cast<i32>(vertex)]);
                            indices.Add(slot->second);
                        }
                        if (indices.IsEmpty())
                            continue;
                        Submesh whole;
                        whole.m_IndexCount = static_cast<u32>(indices.Num());
                        whole.m_VertexCount = static_cast<u32>(vertices.Num());
                        auto mesh = Ref<MeshSource>::Create(std::move(vertices), std::move(indices));
                        mesh->AddSubmesh(whole);
                        mesh->Build();
                        Entity owner = Owner(scene, world, "Valley traffic");
                        auto& batch = owner.AddComponent<InstancedMeshComponent>();
                        batch.UseGPUSceneHistory = true;
                        batch.MeshSource = mesh;
                        batch.OverrideMaterial = model->GetImportedMaterialForSubmesh(static_cast<u32>(piece));
                        world.Movers.Add({ static_cast<u64>(owner.GetUUID()), static_cast<u32>(part), share });
                    }
                }
            }
        }

        // The stop's sign, a board on a post until its model is there, and the bench beside it.
        void BuildStop(Scene& scene, World& world, const GroundAt& ground)
        {
            Entity owner = Owner(scene, world, "Valley stop");
            auto& batch = owner.AddComponent<InstancedMeshComponent>();
            batch.UseGPUSceneHistory = true;
            batch.CastShadows = true;
            batch.MeshSource = MeshPrimitives::CreateSharedDefault(MeshPrimitives::SharedDefault::Cube)->GetMeshSource();
            const glm::vec3 origin = scene.RebasedToAbsolute(glm::vec3(0.0f));
            const auto add = [&](const glm::mat4& frame, const Box& box)
            { batch.Instances.Add(BoxAt(static_cast<u64>(batch.Instances.Num() + 1), frame, box)); };

            // Beside the platform, out of the way of the coach.
            const auto stands = [&](glm::vec2 leftAndBack)
            {
                const glm::vec2 at = ByPlatform(world, leftAndBack);
                return FrameOf(glm::vec3(at.x, ground(at), at.y) - origin, world.Platform.Yaw, 0.0f);
            };
            const auto sign = stands(kSignAt);
            add(sign, { { 0.0f, 1.3f, 0.0f }, { 0.09f, 2.6f, 0.09f }, kBlack });
            add(sign, { { 0.0f, 2.5f, 0.0f }, { 0.62f, 0.62f, 0.05f }, kYellow });
            // It looks at the coach, like the people beside it.
            const Model& model = world.Covers[kStopCover].Snow ? kBench : kBareBench;
            if (const auto source = Project::HasAssetManager() ? AssetManager::GetAsset<MeshSource>(AssetHandle(model.Asset)) : nullptr)
            {
                Entity bench = Owner(scene, world, "Valley stop bench");
                auto& transform = bench.GetComponent<TransformComponent>();
                transform.Translation = glm::vec3(stands(kBenchAt)[3]);
                transform.SetRotationEuler({ 0.0f, world.Platform.Yaw, 0.0f });
                bench.AddComponent<MeshComponent>(source);
                Construction::ShareLods(scene, bench, source);
            }
            else if (Project::HasAssetManager())
                OLO_ERROR("[Kestrel] The stop's '{}' did not load; it is not drawn", model.Path);
        }

        void ClearPart(Scene& scene, World& world)
        {
            for (const u64 id : world.Owners[world.Part])
            {
                if (auto owner = scene.TryGetEntityWithUUID(UUID(id)))
                    scene.DestroyEntity(*owner);
            }
            world.Owners[world.Part].Reset();
        }

        void Clear(Scene& scene, World& world)
        {
            for (world.Part = 0; world.Part < world.Owners.size(); ++world.Part)
                ClearPart(scene, world);
            world.Part = 0;
            world.Movers.Reset();
            world.Built = false;
        }

        // ── People ──────────────────────────────────────────────────────────

        // How the ground lies along a way, level across it.
        [[nodiscard]] glm::vec3 UpOf(const glm::vec3& forward)
        {
            return glm::normalize(glm::cross(forward, LeftOf(forward)));
        }

        // How the ground lies at the stop.
        [[nodiscard]] glm::vec3 PlatformUp(const World& world)
        {
            return glm::normalize(glm::vec3(-world.PlatformGrade.x, 1.0f, -world.PlatformGrade.y));
        }

        [[nodiscard]] Spot PlatformSpot(const World& world, u64 guest)
        {
            if (world.Spots.IsEmpty())
                return { world.Platform.Position, world.Platform.Yaw };
            const auto given = world.StandsOn.find(guest & ~Lifts::kGuestRiderBit);
            i32 number = given != world.StandsOn.end() ? given->second : static_cast<i32>(Unit(guest, 40) * static_cast<f32>(world.WideSpots - 1));
            for (i32 tries = 0; !world.Spots[number].Free && tries < world.Spots.Num(); ++tries)
                number = (number + 1) % world.Spots.Num();
            const World::Standing& spot = world.Spots[number];
            return { spot.At, spot.Yaw };
        }

        // From metres across and before a turned office to the world's, as a direction, and back.
        [[nodiscard]] glm::vec2 FromOffice(f32 heading, glm::vec2 local)
        {
            const f32 c = std::cos(heading), s = std::sin(heading);
            return { c * local.x + s * local.y, c * local.y - s * local.x };
        }

        [[nodiscard]] glm::vec2 ToOffice(const World::Office& office, glm::vec2 point)
        {
            return FromOffice(-office.Heading, point - office.Middle);
        }

        // A place before a ticket office, in metres from its middle, on the ground or on the boards at its windows.
        [[nodiscard]] glm::vec3 BeforeOffice(const World::Office& office, glm::vec2 local)
        {
            const f32 x = std::clamp(local.x * 0.5f + 4.0f, 0.0f, static_cast<f32>(World::Office::kAcross - 1) - 0.001f);
            const f32 z = std::clamp((local.y - 2.0f) * 0.5f, 0.0f, static_cast<f32>(World::Office::kDeep - 1) - 0.001f);
            const auto column = static_cast<sizet>(x), row = static_cast<sizet>(z);
            const auto at = [&](sizet across, sizet deep)
            { return office.Ground[deep * World::Office::kAcross + across]; };
            const f32 right = x - static_cast<f32>(column), out = z - static_cast<f32>(row);
            const f32 y = glm::mix(glm::mix(at(column, row), at(column + 1, row), right), glm::mix(at(column, row + 1), at(column + 1, row + 1), right), out);
            const f32 boards = std::abs(local.x) < kHalfBoards ? Ease((kBoardsEnd - local.y) / 0.2f) : 0.0f;
            const glm::vec2 place = office.Middle + FromOffice(office.Heading, local);
            return { place.x, glm::mix(y, std::max(y, office.Boards), boards), place.y };
        }

        // In rows on both sides of the lines, those near the office first.
        [[nodiscard]] glm::vec2 BesideTheLine(i32 beside, i32 side, u64 guest)
        {
            const auto column = static_cast<f32>(beside % kBesideColumns), row = static_cast<f32>(beside / kBesideColumns);
            const f32 across = 2.4f + 0.95f * column + 0.25f * (Unit(guest, 44) - 0.5f);
            return { side == 0 ? -across : across, 5.5f + 0.95f * row + 0.25f * (Unit(guest, 45) - 0.5f) };
        }

        // `beside`, or the next place after it that is free of roads, pistes and buildings.
        [[nodiscard]] i32 FreeBeside(const World::Office& office, i32 side, i32 beside)
        {
            const auto& taken = office.Taken[static_cast<sizet>(side)];
            for (i32 i = 0; i < kMostBeside; ++i)
            {
                if (const i32 at = (beside + i) % kMostBeside; !taken[static_cast<sizet>(at)])
                    return at;
            }
            return beside;
        }

        [[nodiscard]] World::Turn TurnOf(const World& world, u64 guest)
        {
            if (const auto known = world.Turns.find(guest); known != world.Turns.end())
                return known->second;
            // Not looked at yet, or a game that was loaded while it was there.
            World::Turn turn;
            turn.Beside = static_cast<i32>(guest % static_cast<u64>(kMostBeside));
            return turn;
        }

        [[nodiscard]] i32 SideOf(const World::Turn& turn, u64 guest)
        {
            return turn.Window >= 0 ? turn.Window : static_cast<i32>(guest / 7u % 2u);
        }

        // Where it waits at a ticket office until all of them go on.
        [[nodiscard]] Spot OfficeSpot(const World& world, u64 place, u64 guest)
        {
            const auto office = world.Offices.find(place);
            if (office == world.Offices.end())
            {
                const auto known = world.Points.find(place);
                const glm::vec2 at = Metres(Arrival::Unpack(place));
                const f32 angle = 2.0f * kPi * Unit(guest, 44), radius = kByTheOffice * std::sqrt(Unit(guest, 45));
                return { { at.x + std::sin(angle) * radius, known != world.Points.end() ? known->second : 0.0f, at.y + std::cos(angle) * radius }, angle + kPi };
            }
            const World::Turn turn = TurnOf(world, guest);
            const i32 side = SideOf(turn, guest);
            const glm::vec2 local = BesideTheLine(FreeBeside(office->second, side, turn.Beside), side, guest);
            // Who has paid looks where it goes on, the others at the windows.
            const glm::vec2 looks = turn.Window >= 0 ? glm::vec2(Unit(guest, 46) - 0.5f, 1.0f) : glm::vec2(kWindows[static_cast<sizet>(side)], kAtTheWindow) - local;
            return { BeforeOffice(office->second, local), YawOf({ looks.x, 0.0f, looks.y }) + office->second.Heading };
        }

        // In the line at its window at `now`: how many places from the window, less than one while it steps up.
        [[nodiscard]] f32 PlaceInLine(const World::Office& office, const World::Turn& turn, u64 guest, f64 now, bool& moves)
        {
            const auto& line = office.Lines[static_cast<sizet>(turn.Window)];
            // Those before it who still step up count in part, those who have not begun in full.
            f32 places = 0.0f;
            for (auto at = std::ranges::upper_bound(line, now - kStepsUp, {}, &std::pair<f64, u64>::first); at != line.end(); ++at)
            {
                if (at->first >= now)
                {
                    const auto own = std::ranges::lower_bound(at, line.end(), std::pair{ turn.From, guest });
                    return places + (turn.From >= now ? static_cast<f32>(own - at) + 1.0f : 0.0f);
                }
                if (at->first > turn.From)
                    break;
                places += 1.0f - Ease(static_cast<f32>((now - at->first) / kStepsUp));
                moves = true;
            }
            return places;
        }

        [[nodiscard]] Spot InLine(const World::Office& office, const World::Turn& turn, f32 places)
        {
            return { BeforeOffice(office, { kWindows[static_cast<sizet>(turn.Window)], kAtTheWindow + std::min(places, 1.0f) * (kFirstInLine - kAtTheWindow) + std::max(places - 1.0f, 0.0f) * office.Spacing }), kPi + office.Heading };
        }

        // The minute at the ticket office: forward in the line, up to the window, and aside to wait for the others.
        [[nodiscard]] Figure PayingAtOffice(const World& world, const Guests::Guest& guest, f64 now, bool atOnce)
        {
            const Spot aside = OfficeSpot(world, guest.Where, guest.Id);
            const auto office = world.Offices.find(guest.Where);
            const auto known = world.Turns.find(guest.Id);
            // From speed 2 on its minute is known only when it is over.
            if (!atOnce || office == world.Offices.end() || known == world.Turns.end() || known->second.Window < 0)
                return { aside, Look::Carry };
            const World::Turn& turn = known->second;
            if (now < turn.To)
            {
                bool moves = false;
                const f32 places = PlaceInLine(office->second, turn, guest.Id, now, moves);
                return { InLine(office->second, turn, places), moves ? Look::Walk : Look::Carry, std::max(200.0f - std::min(places, 1.0f) * (kFirstInLine - kAtTheWindow) - std::max(places - 1.0f, 0.0f) * office->second.Spacing, 0.0f) };
            }
            // Back out between the rails, past the next one in the line and round to its place.
            const f32 window = kWindows[static_cast<sizet>(turn.Window)];
            const glm::vec2 to = BesideTheLine(FreeBeside(office->second, turn.Window, turn.Beside), turn.Window, guest.Id);
            const std::array<glm::vec2, 4> way{ glm::vec2(window, kAtTheWindow), glm::vec2(window, kPastTheRails), glm::vec2(to.x, kPastTheRails), to };
            f32 length = 0.0f;
            for (sizet i = 1; i < way.size(); ++i)
                length += glm::distance(way[i - 1], way[i]);
            const f32 walked = static_cast<f32>(now - turn.To) * kAsidePace;
            if (walked >= length)
                return { aside, Look::Carry };
            const auto along = [&](f32 metres)
            {
                for (sizet i = 1; i < way.size(); ++i)
                {
                    const f32 piece = glm::distance(way[i - 1], way[i]);
                    if (metres <= piece)
                        return glm::mix(way[i - 1], way[i], piece > 0.0f ? metres / piece : 1.0f);
                    metres -= piece;
                }
                return way.back();
            };
            // Not round a corner on the spot.
            const f32 cuts = std::min({ 0.5f, walked, length - walked });
            const glm::vec2 at = (along(walked - cuts) + along(walked) + along(walked + cuts)) / 3.0f;
            const glm::vec2 runs = along(std::min(walked + 0.5f, length)) - along(std::max(walked - 0.5f, 0.0f));
            const f32 yaw = MixAngle(MixAngle(kPi, YawOf({ runs.x, 0.0f, runs.y }), Ease(walked / 0.8f)) + office->second.Heading, aside.Yaw, Ease(1.0f - (length - walked) / 0.6f));
            return { { BeforeOffice(office->second, at), yaw }, Look::Walk, walked };
        }

        // The valley station at a place people walk to, or null.
        [[nodiscard]] const World::Station* StationAt(const World& world, u64 place)
        {
            const glm::vec2 at = Metres(Arrival::Unpack(place));
            const auto found = std::ranges::find_if(world.Stations, [&](const World::Station& station)
                                                    { return glm::distance(station.At, at) < 1.5f; });
            return found != world.Stations.end() ? &*found : nullptr;
        }

        [[nodiscard]] const Arrival::Places::House* HouseAt(u64 place)
        {
            const auto at = Arrival::Unpack(place);
            const auto found = std::ranges::find(Arrival::Places::kHouses, at, &Arrival::Places::House::At);
            return found != Arrival::Places::kHouses.end() ? &*found : nullptr;
        }

        constexpr u64 kStopPlace = Arrival::Pack(Arrival::Places::kStop);

        // Beside a coach's door: outside it, or on its step.
        [[nodiscard]] glm::vec3 DoorOf(const Coach& coach, f32 out)
        {
            const glm::vec3 forward = Heading(coach.At.Yaw);
            return coach.At.Position + forward * kDoorForward - LeftOf(forward) * out;
        }

        // The coach this guest rides in: one of its run's, the same whenever it is asked for.
        [[nodiscard]] const Coach* CoachOf(std::span<const Coach> coaches, u64 run, u64 guest)
        {
            const auto count = static_cast<u64>(std::ranges::count(coaches, run, &Coach::Run));
            const auto found = std::ranges::find_if(coaches, [&](const Coach& coach)
                                                    { return coach.Run == run && coach.Index == guest % count; });
            return found != coaches.end() ? &*found : nullptr;
        }

        // A few points one after the other, on the stack: many people walk at the stop at once.
        struct Path
        {
            std::array<glm::vec3, 24> Points{};
            std::array<f32, 24> Along{};
            sizet Count = 0;

            void Add(const glm::vec3& point)
            {
                if (Count == Points.size())
                    return;
                Along[Count] = Count ? Along[Count - 1] + glm::distance(Points[Count - 1], point) : 0.0f;
                Points[Count++] = point;
            }
            [[nodiscard]] f32 Length() const
            {
                return Count ? Along[Count - 1] : 0.0f;
            }
            [[nodiscard]] glm::vec3 At(f32 distance) const
            {
                const auto end = Along.begin() + static_cast<std::ptrdiff_t>(Count);
                const auto next = std::clamp<sizet>(static_cast<sizet>(std::upper_bound(Along.begin(), end, distance) - Along.begin()), 1, Count - 1);
                const f32 span = Along[next] - Along[next - 1];
                return glm::mix(Points[next - 1], Points[next], span > 0.0f ? std::clamp((distance - Along[next - 1]) / span, 0.0f, 1.0f) : 0.0f);
            }
        };

        // On round the outside of the circle to `place`, past the coaches and not through them.
        void RoundTheCircle(const World& world, const glm::vec3& place, f32 further, Path& way)
        {
            const glm::vec3 start = way.Points[way.Count - 1];
            const auto polar = [&](const glm::vec3& at)
            {
                const glm::vec2 offset(at.x - world.Circle.x, at.z - world.Circle.z);
                return glm::vec2(glm::length(offset), std::atan2(offset.x, offset.y));
            };
            const auto level = [&](glm::vec2 point)
            { return glm::dot(point - glm::vec2(world.Platform.Position.x, world.Platform.Position.z), world.PlatformGrade); };
            const glm::vec2 from = polar(start), to = polar(place);
            f32 turn = to.y - from.y;
            turn -= 2.0f * kPi * std::round(turn / (2.0f * kPi));
            // As far out as the coaches' doors open, and a step more.
            const f32 clear = std::max(kTurn + 3.4f + further, from.x);
            const f32 low = start.y - level({ start.x, start.z }), high = place.y - level({ place.x, place.z });
            constexpr i32 kRound = 13;
            for (i32 i = 0; i < kRound; ++i)
            {
                const f32 share = static_cast<f32>(i) / static_cast<f32>(kRound - 1);
                const f32 radius = std::max(glm::mix(clear, to.x, share), std::min(clear, to.x)), angle = from.y + turn * share;
                const glm::vec2 point(world.Circle.x + std::sin(angle) * radius, world.Circle.z + std::cos(angle) * radius);
                way.Add({ point.x, level(point) + glm::mix(low, high, share), point.y });
            }
            way.Add(place);
        }

        // Beside or behind a coach: metres to its left and ahead of its middle.
        [[nodiscard]] glm::vec3 ByCoach(const Coach& coach, f32 left, f32 ahead)
        {
            const glm::vec3 forward = Heading(coach.At.Yaw);
            return coach.At.Position + LeftOf(forward) * left + forward * (ahead * std::cos(coach.Pitch)) + glm::vec3(0.0f, ahead * std::sin(coach.Pitch), 0.0f);
        }

        // Where somebody takes the skis from the coach, or puts them up: behind it, in one of four places, one after
        // the other: they come out in the order of their numbers, and two at one place stand in each other. TakeSkis
        // (people_motion.py) is made for this distance, with the skis leaning at its back.
        [[nodiscard]] Spot RackOf(const Coach& coach, u64 guest)
        {
            constexpr f32 kBack = -4.16f, kReach = 0.62f;
            // Its number among those of this coach (CoachOf).
            const u64 number = guest / std::max(coach.Of, 1u);
            return { ByCoach(coach, -0.9f + 0.6f * static_cast<f32>(number % 4), kBack - kReach), coach.At.Yaw };
        }

        // Between the coach's door and its rack, along its side; and between the rack and somebody's place at the stop.
        [[nodiscard]] Path DoorToRack(const Coach& coach, u64 guest)
        {
            Path way;
            way.Add(DoorOf(coach, kDoorInside));
            // Each on a line of their own, or all of them walk through whoever waits for the skis.
            const f32 lane = -2.1f - 1.5f * Unit(guest, 52);
            way.Add(ByCoach(coach, lane, kDoorForward));
            way.Add(ByCoach(coach, lane, -4.9f - 0.8f * Unit(guest, 53)));
            way.Add(RackOf(coach, guest).Position);
            return way;
        }
        [[nodiscard]] Path RackToPlace(const World& world, const Coach& coach, u64 guest, const glm::vec3& place)
        {
            Path way;
            way.Add(RackOf(coach, guest).Position);
            way.Add(ByCoach(coach, -2.0f - 0.8f * Unit(guest, 53), -5.6f - 0.9f * Unit(guest, 52)));
            RoundTheCircle(world, place, 1.6f * Unit(guest, 53), way);
            return way;
        }

        // `done` metres along it, or along it backwards.
        [[nodiscard]] Figure Along(const Path& way, bool back, f32 done, Look look)
        {
            const f32 length = way.Length(), at = back ? length - done : done;
            // Round its corners, not on the spot.
            const glm::vec3 heading = (way.At(std::min(at + 0.4f, length)) - way.At(std::max(at - 0.4f, 0.0f))) * (back ? -1.0f : 1.0f);
            Figure figure{ { way.At(at), YawOf(heading) }, look, done };
            figure.Left = length - done;
            return figure;
        }

        // From the coach to `place`: on foot to the rack, the skis down onto the shoulder, and on with them. Backwards
        // with `back`: that is how one gets in. Nothing before it began and once somebody is inside.
        [[nodiscard]] std::optional<Figure> WithTheCoach(const World& world, const Coach& coach, u64 guest, const Spot& place, bool back, f64 seconds, f64 within)
        {
            const Path beside = DoorToRack(coach, guest), on = RackToPlace(world, coach, guest, place.Position);
            const f64 takes = std::min(kTakesSkis, 0.25 * within);
            // More than a stroll only from the last coach of a row, or when it is late.
            const f64 pace = std::max<f64>(kStroll, (beside.Length() + on.Length()) / std::max(within - takes, 0.5));
            const f64 first = (back ? on : beside).Length() / pace, second = (back ? beside : on).Length() / pace;
            if (seconds < first)
            {
                Figure figure = Along(back ? on : beside, back, static_cast<f32>(seconds * pace), back ? Look::Walk : Look::OnFoot);
                if (back) // it stood turned to somebody
                    figure.At.Yaw = MixAngle(place.Yaw, figure.At.Yaw, Ease(static_cast<f32>(seconds) / 1.0f));
                return figure;
            }
            if (seconds < first + takes)
            {
                Figure figure{ RackOf(coach, guest), Look::TakeSkis };
                const f32 share = static_cast<f32>((seconds - first) / takes);
                figure.Share = back ? 1.0f - share : share;
                return figure;
            }
            if (seconds < first + takes + second)
                return Along(back ? beside : on, back, static_cast<f32>((seconds - first - takes) * pace), back ? Look::OnFoot : Look::Walk);
            if (back)
                return std::nullopt;
            Figure stands{ place, Look::Carry };
            const f32 came = Along(on, false, on.Length(), Look::Carry).At.Yaw;
            stands.At.Yaw = MixAngle(came, place.Yaw, Ease(static_cast<f32>((seconds - first - takes - second) / 1.2)));
            return stands;
        }
        // How long that takes at a stroll.
        [[nodiscard]] f64 WithTheCoachTakes(const World& world, const Coach& coach, u64 guest, const Spot& place)
        {
            return (DoorToRack(coach, guest).Length() + RackToPlace(world, coach, guest, place.Position).Length()) / kStroll + kTakesSkis;
        }
    } // namespace

    void Track::Add(const glm::vec3& point)
    {
        Along.Add(Points.IsEmpty() ? 0.0f : Along.Last() + glm::distance(Points.Last(), point));
        Points.Add(point);
    }

    Track::Place Track::At(f32 distance) const
    {
        const i32 count = Points.Num();
        if (count == 0)
            return {};
        if (count == 1)
            return { Points[0], { 0.0f, 0.0f, 1.0f } };
        distance = std::clamp(distance, 0.0f, Along.Last());
        const f32* first = Along.GetData();
        const i32 next = std::clamp(static_cast<i32>(std::upper_bound(first, first + count, distance) - first), 1, count - 1);
        const f32 span = Along[next] - Along[next - 1];
        const f32 f = span > 0.0f ? (distance - Along[next - 1]) / span : 0.0f;
        const glm::vec3 delta = Points[next] - Points[next - 1];
        return { glm::mix(Points[next - 1], Points[next], f), glm::dot(delta, delta) > 1e-8f ? glm::normalize(delta) : glm::vec3(0.0f, 0.0f, 1.0f) };
    }

    // So far along the drive, on its axles.
    static void PutAt(const World& world, f32 along, Coach& coach)
    {
        const glm::vec3 ahead = world.Drive.At(along + 2.4f).Position, behind = world.Drive.At(along - 2.4f).Position;
        const glm::vec3 axis = ahead - behind;
        coach.Along = along;
        coach.At = { 0.5f * (ahead + behind), YawOf(axis) };
        coach.Pitch = std::atan2(axis.y, glm::length(glm::vec2(axis.x, axis.z)));
        coach.Hidden = std::min(along, world.Drive.Length() - along) + kHalfCoach < kPartition;
    }

    void PlaceCoaches(const World& world, const KestrelGuestsComponent* guests, const CalendarConfig& config, f64 now, TArray<Coach>& out,
                      std::span<const Guests::CoachRun> ahead)
    {
        out.Reset();
        if (!world.Valley || world.Drive.Points.Num() < 2 || now < 0.0)
            return;
        const auto second = static_cast<u64>(now);
        const f32 length = world.Drive.Length();
        const f32 last = length - kHiddenAt;
        for (const Arrival::Run& run : Arrival::RunsOf(second - second % kSecondsPerDay, config))
        {
            if (static_cast<f64>(run.Enters()) > now || static_cast<f64>(run.Gone()) <= now)
                continue;
            const Guests::CoachRun* known = nullptr;
            if (guests)
            {
                const auto found = std::ranges::find(guests->Coaches, run.At, &Guests::CoachRun::At);
                known = found != guests->Coaches.end() ? &*found : nullptr;
            }
            const Guests::CoachRun* forecast = nullptr;
            if (!ahead.empty())
            {
                const auto found = std::ranges::find(ahead, run.At, &Guests::CoachRun::At);
                forecast = found != ahead.end() ? &*found : nullptr;
            }
            const f64 stops = static_cast<f64>(run.At), leaves = static_cast<f64>(run.Leaves);
            f32 front = world.StandsAt;
            if (now < stops)
                front = kHiddenAt + Braking(now - static_cast<f64>(run.Enters()), Arrival::Tuning::kRideSeconds, world.StandsAt - kHiddenAt);
            else if (now >= leaves)
            {
                // The way out is the way in, seen backwards: away from standing still.
                const f32 out2 = last - world.StandsAt;
                front = last - Braking(Arrival::Tuning::kRideSeconds - std::min(now - leaves, static_cast<f64>(Arrival::Tuning::kRideSeconds)),
                                       Arrival::Tuning::kRideSeconds, out2);
                if (now - leaves > static_cast<f64>(Arrival::Tuning::kRideSeconds))
                    front += static_cast<f32>(now - leaves - Arrival::Tuning::kRideSeconds) * out2 / static_cast<f32>(Arrival::Tuning::kRideSeconds);
            }
            const u32 incoming = std::max(known ? known->In : 0u, forecast ? forecast->In : 0u);
            const u32 outgoing = std::max(known ? known->Out : 0u, forecast ? forecast->Out : 0u);
            // The skis come off the roof one after the other once people are out, and go up as they board.
            using namespace Arrival::Tuning;
            const f32 left = incoming > 0 ? 1.0f - static_cast<f32>(std::clamp((now - stops - 25.0) / (kAlightSeconds + 0.6 * kSkisSeconds - 25.0), 0.0, 1.0)) : 0.0f;
            // Most of them come when boarding begins, the others until it leaves: five minutes later, or forty in the evening.
            const f64 most = stops + kBoardFrom + kBoardSpread + 30.0;
            const f32 loaded = outgoing > 0 ? static_cast<f32>(0.7 * std::clamp((now - stops - kBoardFrom - 8.0) / (kBoardSpread + 22.0), 0.0, 1.0) +
                                                               0.3 * std::clamp((now - most) / std::max(leaves - 25.0 - most, 1.0), 0.0, 1.0))
                                            : 0.0f;
            u32 coaches = known ? known->Coaches : 0u;
            if (coaches == 0 && forecast)
                coaches = forecast->Coaches;
            // The tick it enters in has not run yet, and will send as many as this.
            if (coaches == 0 && guests && static_cast<f64>(run.Enters() + config.TickSeconds) > now)
                coaches = Guests::CoachesNeeded(*guests, config, run);
            if (coaches == 0 && incoming > 0)
                coaches = (incoming + Arrival::Tuning::kCoachSeats - 1) / Arrival::Tuning::kCoachSeats;
            const u32 count = std::clamp(coaches, 1u, kMostCoaches);
            for (u32 i = 0; i < count; ++i)
            {
                const f32 along = std::clamp(front - static_cast<f32>(i) * kConvoyGap, kHiddenAt, last);
                Coach coach;
                coach.Run = run.At;
                coach.Leaves = run.Leaves;
                coach.Index = i;
                coach.Of = count;
                PutAt(world, along, coach);
                coach.Load = std::max(left, loaded);
                // It stands, and nobody is inside its door any more when it closes.
                coach.Door = Ease(static_cast<f32>(now - stops - 1.0) / 1.5f) * Ease(static_cast<f32>(leaves - 0.2 - now) / 1.5f);
                out.Add(coach);
            }
        }
    }

    f32 SurfaceRise(const World& world, glm::vec2 point, f32 rawHeight)
    {
        if (!world.Valley || world.Road.Points.IsEmpty())
            return 0.0f;
        const World::RoadCell* cell = RoadCellAt(world, point);
        if (!cell || !cell->Reached)
            return 0.0f;
        f32 rise = RoadRiseAt(world, rawHeight, point, 1.2f, cell->First, cell->Last);
        // Also match the plough snow bank envelope along the road (BuildRoad: heap reaches half + 4.4 m).
        const f32 length = world.Road.Length();
        const f32 bed = OnBed(world, point);
        f32 bestAway = 4.4f;
        for (i32 i = cell->First; i < cell->Last; ++i)
        {
            if (world.Banked.Num() > i && !world.Banked[i])
                continue;
            const glm::vec3 &from = world.Road.Points[i - 1], &to = world.Road.Points[i];
            const glm::vec2 a(from.x, from.z), way = glm::vec2(to.x, to.z) - a;
            const f32 f = std::clamp(glm::dot(point - a, way) / std::max(glm::dot(way, way), 1e-6f), 0.0f, 1.0f);
            const f32 along = glm::mix(world.Road.Along[i - 1], world.Road.Along[i], f);
            const bool lower = along < world.StopAlong;
            const f32 half = lower ? kHalfRoad : kHalfTrack;
            const f32 away = glm::distance(point, a + f * way) - half;
            if (away < -0.30f || away >= bestAway)
                continue;
            bestAway = away;
            const f32 grows = Ease((std::abs(along - world.StopAlong) - 17.0f) / 11.0f) * Ease((length - along - 5.0f) / 7.0f) * Ease((along - kGallery - 0.5f) / 5.0f);
            const f32 roadOver = std::max(glm::mix(from.y, to.y, f) - rawHeight, 0.0f);
            // Match BuildRoad's bank profile (bed fades from 1.0 at edge to 0.0 at 4.4 m, plough mound peaks at 0.6 m).
            f32 bankBed = 0.0f;
            f32 mound = 0.0f;
            const f32 high = lower ? 0.62f : 0.42f;
            if (away <= 0.60f)
            {
                bankBed = 1.0f;
                mound = high * glm::mix(0.45f, 1.0f, std::clamp((away + 0.30f) / 0.90f, 0.0f, 1.0f));
            }
            else if (away <= 1.80f)
            {
                const f32 t = (away - 0.60f) / 1.20f;
                bankBed = glm::mix(1.0f, 0.5f, t);
                mound = high * glm::mix(1.0f, 0.52f, t);
            }
            else
            {
                const f32 t = (away - 1.80f) / 2.60f;
                bankBed = glm::mix(0.5f, 0.0f, t);
                mound = high * glm::mix(0.52f, 0.0f, t);
            }
            rise = std::max(rise, bed * bankBed * roadOver + grows * mound);
        }
        return std::max(rise, 0.0f);
    }

    void CollectBuildings(const Scene& scene, const World& valley, TArray<LiftBoarding::Area>& out)
    {
        if (const auto* site = Construction::Find(scene))
        {
            for (const auto& record : site->Records)
            {
                if (!record.Present || record.Kind != Construction::Kind::Building)
                    continue;
                const glm::vec2 half = 0.5f * glm::vec2(record.Size.x, record.Size.z);
                out.Add({ { record.Center.x, record.Center.z }, { std::sin(record.TargetHeight), std::cos(record.TargetHeight) }, { -half.x, -half.y, half.x, half.y } });
            }
        }
        if (!valley.Valley)
            return;
        const auto add = [&](const Yard& yard)
        {
            out.Add({ yard.At, yard.Ahead, { yard.Low.x + kBesideHouse, yard.Low.y + kBesideHouse, yard.High.x - kBesideHouse, yard.High.y - kBesideHouse } });
        };
        for (sizet i = 0; i < Arrival::Places::kHouses.size(); ++i)
            add(YardOf(i));
        add(YardOf(Arrival::Places::kChurch, { 5.3f, 11.0f }, 0.0f, { 0.0f, 0.0f }, 0.0f));
    }

    void CollectForecourts(const World& valley, TArray<LiftBoarding::KeepOut>& out)
    {
        const auto add = [&](LiftBoarding::KeepOut one)
        {
            one.Road = false; // where there is no other room at all a queue passes there
            out.Add(one);
        };
        for (const auto& known : valley.Offices)
        {
            const auto& office = known.second;
            add(LiftBoarding::Solid({ office.Middle, { std::sin(office.Heading), std::cos(office.Heading) }, { -4.5f, 4.0f, 4.5f, 11.0f } }));
        }
        if (valley.Valley && !valley.Road.Points.IsEmpty())
        {
            const glm::vec2 stop(valley.Platform.Position.x, valley.Platform.Position.z);
            add({ stop, stop, 8.0f });
        }
    }

    void FitOffices(World& world, std::span<const LiftBoarding::KeepOut> keepOut)
    {
        for (auto& known : world.Offices)
        {
            auto& office = known.second;
            const auto blocked = [&](glm::vec2 local, f32 margin)
            {
                const glm::vec2 at = office.Middle + FromOffice(office.Heading, local);
                return std::ranges::any_of(keepOut, [&](const LiftBoarding::KeepOut& one)
                                           { return one.Contains(at, margin); });
            };
            for (i32 side = 0; side < 2; ++side)
            {
                for (i32 i = 0; i < World::Office::kBeside; ++i)
                {
                    const auto column = static_cast<f32>(i % kBesideColumns), row = static_cast<f32>(i / kBesideColumns);
                    const f32 across = 2.4f + 0.95f * column;
                    office.Taken[static_cast<sizet>(side)][static_cast<sizet>(i)] = blocked({ side == 0 ? -across : across, 5.5f + 0.95f * row }, 0.5f);
                }
            }
            // As many as a window serves in the minute, one behind the other.
            constexpr f32 kLongestLine = 7.0f;
            f32 room = 0.0f;
            while (room < kLongestLine && !blocked({ 0.0f, kFirstInLine + room + 0.5f }, 0.8f))
                room += 0.5f;
            office.Spacing = std::clamp(room / kLongestLine, 0.5f, 1.0f) * kInLine;
            // Whoever waits where something was built goes to a place that nobody has.
            std::array<std::array<bool, static_cast<sizet>(World::Office::kBeside)>, 2> held = office.Taken;
            std::vector<u64> homeless;
            for (const auto& [guest, turn] : world.Turns)
            {
                if (turn.Place != known.first)
                    continue;
                const auto side = static_cast<sizet>(SideOf(turn, guest)), at = static_cast<sizet>(turn.Beside);
                if (office.Taken[side][at])
                    homeless.push_back(guest);
                held[side][at] = true;
            }
            std::ranges::sort(homeless);
            for (const u64 guest : homeless)
            {
                auto& turn = world.Turns.at(guest);
                auto& places = held[static_cast<sizet>(SideOf(turn, guest))];
                if (const auto free = std::ranges::find(places, false); free != places.end())
                {
                    turn.Beside = static_cast<i32>(free - places.begin());
                    *free = true;
                }
            }
        }
    }

    void CollectKeepOuts(const Scene& scene, const World& valley, TArray<LiftBoarding::KeepOut>& out, TArray<LiftBoarding::KeepOut>* aprons)
    {
        {
            TArray<LiftBoarding::Area> buildings;
            CollectBuildings(scene, valley, buildings);
            for (const auto& one : buildings)
                out.Add(LiftBoarding::Solid(one));
        }
        const auto road = [&](glm::vec2 a, glm::vec2 b, f32 half)
        { out.Add({ a, b, half, false, false, true }); };
        if (valley.Valley && !valley.Road.Points.IsEmpty())
        {
            const auto& points = valley.Road.Points;
            for (i32 i = 1; i < points.Num(); ++i)
                road({ points[i - 1].x, points[i - 1].z }, { points[i].x, points[i].z }, valley.Road.Along[i] < valley.StopAlong ? kHalfRoad + 2.0f : kHalfTrack + 1.5f);
            const glm::vec2 circle(valley.Circle.x, valley.Circle.z), yard(points.Last().x, points.Last().z);
            road(circle, circle, kTurnGround + 2.5f);
            road(yard, yard, kYardLevel + 3.0f);
        }
        // Past the edge of the land there is nothing to stand on.
        Overlays::ParcelTerrain parcel;
        if (std::string reason; Overlays::FindParcelTerrain(scene, parcel, reason))
        {
            constexpr f32 kPast = 50.0f;
            const glm::mat4 toWorld = glm::inverse(parcel.WorldToLocal);
            const auto corner = [&](f32 x, f32 z)
            {
                const glm::vec3 at = scene.RebasedToAbsolute(glm::vec3(toWorld * glm::vec4(x * parcel.Extent.x, 0.0f, z * parcel.Extent.y, 1.0f)));
                return glm::vec2(at.x, at.z);
            };
            const std::array corners{ corner(0.0f, 0.0f), corner(1.0f, 0.0f), corner(1.0f, 1.0f), corner(0.0f, 1.0f) };
            const glm::vec2 middle = corner(0.5f, 0.5f);
            for (sizet i = 0; i < corners.size(); ++i)
            {
                const glm::vec2 a = corners[i], b = corners[(i + 1) % corners.size()];
                const glm::vec2 out = kPast * glm::normalize(0.5f * (a + b) - middle);
                road(a + out, b + out, kPast);
            }
        }
        const auto* network = PisteNetwork::Find(scene);
        if (!network)
            return;
        const auto& segments = network->GetGraph().Segments;
        std::unordered_set<u64> stations;
        for (const auto& [id, segment] : segments)
        {
            if (segment.Kind == PisteNetwork::SegmentKind::Lift)
                stations.insert({ segment.From, segment.To });
        }
        for (const auto& [id, corridor] : network->GetCorridors())
        {
            const auto& samples = corridor.Samples;
            const auto segment = segments.find(id);
            if (samples.Num() < 2 || (segment != segments.end() && segment->second.Kind != PisteNetwork::SegmentKind::Ski))
                continue;
            const auto at = [&](i32 i)
            { return glm::vec2(static_cast<f32>(samples[i].Position.X), static_cast<f32>(samples[i].Position.Z)) * 0.01f; };
            // Its last metres before a station, and its first ones after it, are where people come together.
            constexpr f32 kApron = 12.0f;
            const auto apron = [&](u64 node)
            { return segment != segments.end() && stations.contains(node) ? kApron : 0.0f; };
            f32 length = 0.0f;
            for (i32 i = 1; i < samples.Num(); ++i)
                length += glm::distance(at(i - 1), at(i));
            const f32 begins = segment != segments.end() ? apron(segment->second.From) : 0.0f;
            const f32 ends = length - (segment != segments.end() ? apron(segment->second.To) : 0.0f);
            f32 along = 0.0f;
            for (i32 i = 1; i < samples.Num(); ++i)
            {
                const glm::vec2 a = at(i - 1), b = at(i);
                const f32 piece = glm::distance(a, b);
                const f32 from = std::max(begins - along, 0.0f), to = std::min(ends - along, piece);
                along += piece;
                if (piece < 1e-3f)
                    continue;
                const f32 half = static_cast<f32>(std::max(samples[i - 1].Width, samples[i].Width)) * 0.005f + 0.6f;
                if (aprons && from > 1e-3f)
                    aprons->Add({ a, glm::mix(a, b, std::min(from / piece, 1.0f)), half, true, true, false });
                if (aprons && to < piece - 1e-3f)
                    aprons->Add({ glm::mix(a, b, std::max(to / piece, 0.0f)), b, half, true, true, false });
                if (to - from < 1e-3f)
                    continue;
                // It ends square. So does every piece so close to the end that its round one would reach past it.
                constexpr f32 kBeside = 4.0f;
                const bool nearBegin = along - piece + from - begins < half + kBeside, nearEnd = ends - (along - piece + to) < half + kBeside;
                out.Add({ glm::mix(a, b, from / piece), glm::mix(a, b, to / piece), half, nearBegin, nearEnd, false });
            }
        }
    }

    bool CoachesMove(const World& world, std::span<const Coach> coaches)
    {
        const auto moves = [](const Coach& coach)
        { return !coach.Hidden && coach.Door <= 0.01f; };
        return std::ranges::any_of(coaches, moves) || std::ranges::any_of(world.CoachesWere, moves);
    }

    void HoldCoachesForPeople(const World& world, f64 now, std::span<const glm::vec3> people, TArray<Coach>& coaches)
    {
        if (!world.Valley || world.Drive.Points.Num() < 2)
            return;
        constexpr f32 kMaxResumeSpeed = 14.0f;
        constexpr f32 kCoachHalfWidth = 2.0f; // 1.35 m coach half-width + person clearance
        constexpr f32 kStopBuffer = 2.2f;     // stop this far in front of a person on the road
        constexpr f64 kLateStands = Arrival::Tuning::kAlightSeconds + 15.0;
        // Back in time everything is where the timetable has it. However far forward, one that was held was still there.
        if (world.CoachAt < 0.0 || now < world.CoachAt)
        {
            world.CoachesWere.Reset();
            world.Aboard.clear();
            world.CoachAt = now;
        }
        const f64 before = world.CoachAt;
        const f32 step = kMaxResumeSpeed * static_cast<f32>(now - world.CoachAt);
        world.CoachAt = now;

        const f32 driveLen = world.Drive.Length();
        const f32 last = std::max(driveLen - kHiddenAt, kHiddenAt);
        // How far along the drive the first of them on the lane is, between two places on it.
        const auto firstBlocker = [&](f32 fromAlong, f32 toAlong) -> std::optional<f32>
        {
            std::optional<f32> earliest;
            if (toAlong <= fromAlong)
                return earliest;
            for (const glm::vec3& person : people)
            {
                if (person.x < world.RoadMin.x || person.x > world.RoadMax.x || person.z < world.RoadMin.y || person.z > world.RoadMax.y)
                    continue;
                const glm::vec2 p2(person.x, person.z);
                const f32* along0 = world.Drive.Along.GetData();
                const auto begins = static_cast<i32>(std::lower_bound(along0, along0 + world.Drive.Along.Num(), fromAlong - 4.0f) - along0);
                for (i32 i = std::max(begins, 1); i < world.Drive.Points.Num() && world.Drive.Along[i - 1] <= toAlong + 4.0f; ++i)
                {
                    const glm::vec3 &a3 = world.Drive.Points[i - 1], &b3 = world.Drive.Points[i];
                    const glm::vec2 a(a3.x, a3.z), way = glm::vec2(b3.x, b3.z) - a;
                    const f32 len2 = glm::dot(way, way);
                    const f32 f = len2 > 1e-6f ? std::clamp(glm::dot(p2 - a, way) / len2, 0.0f, 1.0f) : 0.0f;
                    if (glm::distance(p2, a + f * way) > kCoachHalfWidth || std::abs(person.y - glm::mix(a3.y, b3.y, f)) > 3.5f)
                        continue;
                    const f32 along = glm::mix(world.Drive.Along[i - 1], world.Drive.Along[i], f);
                    if (along >= fromAlong && along <= toAlong)
                        earliest = earliest ? std::min(*earliest, along) : along;
                }
            }
            return earliest;
        };

        // Where the coach ahead is, of whatever run: there is one lane, and they are in order, the front one first.
        std::optional<f32> front;
        const auto drive = [&](Coach& coach)
        {
            const auto found = std::ranges::find_if(world.CoachesWere, [&](const Coach& other)
                                                    { return other.Run == coach.Run && other.Index == coach.Index; });
            const Coach* was = found == world.CoachesWere.end() ? nullptr : &*found;
            const f32 timetable = coach.Along, stop = std::clamp(world.StandsAt - static_cast<f32>(coach.Index) * kConvoyGap, kHiddenAt, last);
            const auto at = static_cast<f64>(coach.Run);
            // As far as `goal`, behind the one ahead and before whoever is on the road. Nobody pushes it back.
            const auto onTo = [&](f32 from, f32 goal)
            {
                if (front)
                    goal = std::min(goal, *front - kConvoyGap);
                // From its middle on: whoever is beside its back does not stop it.
                if (const auto blocker = goal > from ? firstBlocker(from, std::min(last, goal + kHalfCoach + kStopBuffer)) : std::nullopt)
                    goal = std::min(goal, *blocker - kHalfCoach - kStopBuffer);
                return std::max(from, goal);
            };
            coach.Came = was && was->Came;
            coach.Delay = was ? was->Delay : 0.0;
            f64 departs = static_cast<f64>(coach.Leaves);
            f32 along = timetable;
            if (!was || (!was->Late && coach.Delay <= 0.0))
            {
                // On time so far.
                if (was)
                    along = onTo(was->Along, timetable);
                else if (!coach.Hidden && std::abs(timetable - stop) > 0.5f)
                    along = onTo(std::max(kHiddenAt, std::min(timetable, front ? *front - kConvoyGap : timetable) - 40.0f), timetable);
                else if (front)
                    along = std::max(kHiddenAt, std::min(timetable, *front - kConvoyGap));
                coach.Came |= now >= at && along >= stop - 0.01f;
            }
            else
            {
                // It drives on from where it was held, stops however late it is, and stands until everybody is out.
                along = was->Along;
                f64 then = before;
                if (!coach.Came)
                {
                    along = onTo(along, std::min(along + step, now < at ? std::min(timetable, stop) : stop));
                    if (now >= at && along >= stop - 0.01f)
                    {
                        then = std::clamp(before + static_cast<f64>((stop - was->Along) / kMaxResumeSpeed), std::min(std::max(at, before), now), now);
                        coach.Came = true;
                        coach.Delay = then - at;
                    }
                }
                if (coach.Delay > 0.0)
                    departs = std::max(departs, at + coach.Delay + kLateStands);
                if (coach.Came && now > departs)
                    along = onTo(along, std::min(timetable, along + kMaxResumeSpeed * static_cast<f32>(now - std::max(then, departs))));
            }
            coach.Late = timetable - along > 0.01f;
            coach.Inbound = !coach.Came && now >= at;
            // Its door opens when it is there.
            if (coach.Delay > 0.0)
                coach.Door = Ease(static_cast<f32>(now - at - coach.Delay - 1.0) / 1.5f) * Ease(static_cast<f32>(departs - 0.2 - now) / 1.5f);
            else if (coach.Late)
                coach.Door = 0.0f;
            if (std::abs(along - timetable) > 1e-4f)
                PutAt(world, along, coach);
            // One that is over the edge of the map is in nobody's way.
            front = along < last - 0.01f ? std::optional(along) : std::nullopt;
        };
        // One that should have left the map by now drives on until it has. It is ahead of all the others.
        TArray<Coach> overdue;
        for (const Coach& was : world.CoachesWere)
        {
            if ((was.Hidden && (was.Came || !was.Late)) || std::any_of(coaches.begin(), coaches.end(), [&](const Coach& coach)
                                                                       { return coach.Run == was.Run; }))
                continue;
            Coach coach = was;
            PutAt(world, last, coach); // where it is by now, and not where it was seen last
            drive(coach);
            if (!coach.Hidden || !coach.Came)
                overdue.Add(coach);
        }
        for (Coach& coach : coaches)
            drive(coach);
        coaches.Append(overdue);
        world.CoachesWere.Reset();
        world.CoachesWere.Append(coaches);
        // In the order they drive in, or a later run that is overdue as well would be let go before the one ahead of it.
        std::ranges::stable_sort(world.CoachesWere, {}, [](const Coach& coach)
                                 { return std::pair(coach.Run, coach.Index); });
        std::erase_if(world.Aboard, [&](const auto& one)
                      { return std::ranges::find(coaches, one.second.first, &Coach::Run) == coaches.end(); });
    }

    f32 OffRoad(const World& world, const glm::vec3& at)
    {
        if (!world.Valley || world.Road.Points.IsEmpty())
            return 1.0f;
        const glm::vec2 point(at.x, at.z);
        const auto from = [&](const glm::vec3& place)
        { return glm::distance(point, glm::vec2(place.x, place.z)); };
        f32 off = std::min(Ease((from(world.Circle) - kCircleLevel) / 0.8f), Ease((from(world.Road.Points.Last()) - 9.0f) / 0.8f));
        // On the steps of a house the model says how high one stands.
        for (const auto& door : world.Doors)
            off = std::min(off, Ease((from(door.Threshold) - door.Steps - 0.5f) / 0.8f));
        // On the boards at a ticket office's windows its own height holds (BeforeOffice), a hand above the ground.
        for (const auto& known : world.Offices)
        {
            const glm::vec2 local = ToOffice(known.second, point);
            if (local.y > 2.0f)
                off = std::min(off, Ease(std::max(std::abs(local.x) - kHalfBoards, local.y - kBoardsEnd) / 0.5f));
        }
        if (off <= 0.0f)
            return 0.0f;
        // Its points are kRoadStep apart: far from the road most of them need no look.
        constexpr f32 kReach = kHalfRoad + 2.0f;
        f32 least = std::numeric_limits<f32>::max();
        for (i32 i = 0; i < world.Road.Points.Num();)
        {
            const f32 away = from(world.Road.Points[i]);
            least = std::min(least, away);
            i += std::max(1, static_cast<i32>((away - kReach) / kRoadStep));
        }
        return std::min(off, Ease((least - kHalfRoad - 1.2f) / 0.8f));
    }

    std::optional<Figure> Person(const World& world, const Guests::Guest& guest, f64 now, const Seen& seen)
    {
        using Guests::Activity;
        using Guests::Errand;
        if (!world.Valley || guest.Act == Activity::Travelling || now < static_cast<f64>(guest.Since))
            return std::nullopt;
        const f64 since = static_cast<f64>(guest.Since), until = static_cast<f64>(guest.WakeAt);
        // What is known only from the end of a tick begins then, and still ends in its second.
        const f64 begin = seen.AtOnce ? since : std::clamp(seen.From, since, until);
        const auto leaning = [&](Figure figure)
        {
            figure.Up = PlatformUp(world);
            return figure;
        };
        // Somebody whose coach was late comes out of it when it is there, and sets off from it then, whatever is
        // next in the simulation by that time.
        f64 setsOff = begin;
        if (const auto aboard = guest.About == Errand::Skis ? world.Aboard.end() : world.Aboard.find(guest.Id); aboard != world.Aboard.end())
        {
            if (const Coach* coach = CoachOf(seen.Coaches, aboard->second.first, guest.Id))
            {
                const Spot spot = PlatformSpot(world, guest.Id);
                const f64 gets = static_cast<f64>(coach->Run) + aboard->second.second + coach->Delay, takes = WithTheCoachTakes(world, *coach, guest.Id, spot);
                if (coach->Inbound || now < gets)
                    return std::nullopt;
                if (now < gets + takes)
                    return leaning(*WithTheCoach(world, *coach, guest.Id, spot, false, now - gets, takes));
                setsOff = std::max(begin, gets + takes);
            }
        }
        const bool late = setsOff > begin;
        switch (guest.About)
        {
            case Errand::Skis:
            {
                const Spot spot = PlatformSpot(world, guest.Id);
                // The last run to stop before it got out.
                u64 run = 0;
                for (const Coach& coach : seen.Coaches)
                    run = coach.Run <= guest.Since ? std::max(run, coach.Run) : run;
                const Coach* coach = CoachOf(seen.Coaches, run, guest.Id);
                if (!coach)
                    return leaning({ spot, Look::Carry });
                // Still inside, also while the coach is late. Then they take the time they need, and set off later.
                const f64 gets = begin + coach->Delay;
                if (coach->Inbound || coach->Delay > 0.0)
                    world.Aboard.insert_or_assign(guest.Id, std::pair{ run, begin - static_cast<f64>(run) });
                if (coach->Inbound || now < gets)
                    return std::nullopt;
                return leaning(*WithTheCoach(world, *coach, guest.Id, spot, false, now - gets,
                                             coach->Delay > 0.0 ? WithTheCoachTakes(world, *coach, guest.Id, spot) : std::max(0.85 * (until - gets), 1.0)));
            }
            case Errand::Paying:
                return PayingAtOffice(world, guest, now, seen.AtOnce);
            case Errand::Opening:
                return seen.Station ? std::optional(Figure{ *seen.Station }) : std::nullopt;
            case Errand::Coach:
            {
                const Spot spot = PlatformSpot(world, guest.Id);
                const Coach* coach = CoachOf(seen.Coaches, guest.Destination, guest.Id);
                const auto run = coach ? Arrival::RunAt(guest.Destination, seen.Calendar) : std::nullopt;
                if (!run || coach->Inbound || now < static_cast<f64>(run->At) + kBoardFrom)
                    return leaning({ spot, Look::Carry });
                const f64 leaves = static_cast<f64>(run->Leaves);
                const f64 turn = static_cast<f64>(run->At) + kBoardFrom + kBoardSpread * Unit(guest.Id, 46);
                // From the last coach of the longest row it takes less than this.
                constexpr f64 kLongestWay = 150.0;
                if (now < std::min(turn, leaves - kLongestWay))
                    return leaning({ spot, Look::Carry });
                f64 takes = WithTheCoachTakes(world, *coach, guest.Id, spot);
                // Too late to walk to its own coach: into the front one, which stands nearest.
                if (begin + takes > leaves - 2.0)
                {
                    const auto front = std::ranges::find_if(seen.Coaches, [&](const Coach& other)
                                                            { return other.Run == guest.Destination && other.Index == 0; });
                    coach = front != seen.Coaches.end() ? &*front : coach;
                    takes = WithTheCoachTakes(world, *coach, guest.Id, spot);
                }
                const f64 latest = leaves - std::max(kBoardUntil, takes + 3.0);
                // Not before it is there, nor before the coach is.
                const f64 boards = std::max({ begin, std::min(turn, latest), coach->Delay > 0.0 ? static_cast<f64>(run->At) + coach->Delay + 3.0 : 0.0 });
                if (now < boards)
                    return leaning({ spot, Look::Carry });
                // In its seat before the coach moves, however late it came.
                const auto figure = WithTheCoach(world, *coach, guest.Id, spot, true, now - boards, std::max(leaves - 2.0 - boards, 1.0));
                return figure ? std::optional(leaning(*figure)) : std::nullopt;
            }
            case Errand::Office:
            case Errand::Station:
            case Errand::Home:
                break;
            case Errand::None:
            case Errand::Count:
                return std::nullopt;
        }

        const auto way = world.Ways.find({ guest.Where, guest.Destination });
        if (way == world.Ways.end() || way->second.Points.Num() < 2)
            return std::nullopt;
        const Track& track = way->second;
        const bool brought = guest.Act == Activity::Brought;
        // By a lift the way ends where everybody can go straight to their own place: that stretch comes on top. Not on
        // the sled, whose way leads past the station to the coach stop.
        const auto besides = [&](u64 place, const glm::vec3& end)
        { return !brought && seen.Station && StationAt(world, place) ? glm::distance(glm::vec2(seen.Station->Position.x, seen.Station->Position.z), glm::vec2(end.x, end.z)) : 0.0f; };
        const f32 before = besides(guest.Where, track.Points[0]), after = besides(guest.Destination, track.Points.Last());
        const f32 length = before + track.Length() + after;
        // At the lift the skis are put on before the way is over, and taken off before it begins.
        const f64 dresses = brought || late || !seen.Station ? 0.0 : std::min(kPutsOnSkis, 0.4 * (until - begin));
        const bool putsOn = guest.About == Errand::Station && dresses > 0.0, takesOff = guest.About == Errand::Home && dresses > 0.0;
        if (putsOn && now >= until - dresses)
            return Figure{ *seen.Station, Look::PutOnSkis, 0.0f, { 0.0f, 1.0f, 0.0f }, static_cast<f32>(std::clamp((now - until + dresses) / dresses, 0.0, 1.0)) };
        if (takesOff && now < begin + dresses)
            return Figure{ *seen.Station, Look::PutOnSkis, 0.0f, { 0.0f, 1.0f, 0.0f }, static_cast<f32>(std::clamp(1.0 - (now - begin) / dresses, 0.0, 1.0)) };
        // Who was at the ticket office together, or comes there together, does not set off in one step: one after the other, and the last a
        // little faster. Otherwise all of them walk in one row, shoulder in shoulder.
        const bool byOffice = seen.AtOnce && !brought && world.Offices.contains(guest.About == Errand::Office ? guest.Destination : guest.Where);
        const f64 lingers = byOffice ? std::clamp(0.25 * (until - setsOff), 0.0, 12.0) * static_cast<f64>(Unit(guest.Id, 51)) : 0.0;
        const f64 sets = setsOff + lingers + (takesOff ? dresses : 0.0), arrives = until - (putsOn ? dresses : 0.0);
        const f32 share = static_cast<f32>(std::clamp((now - sets) / std::max(arrives - sets, 0.01), 0.0, 1.0));
        // Late, it hurries, but no more than that: the rest of the way is not seen.
        constexpr f32 kHurries = 3.0f;
        const f32 distance = late ? std::min(share * length, kHurries * static_cast<f32>(std::max(now - sets, 0.0))) : share * length;
        if (guest.Act == Activity::Brought)
        {
            const auto at = track.At(distance);
            // Set down where it then waits.
            const Spot end = PlatformSpot(world, guest.Id);
            const f32 w = Ease(1.0f - (length - distance) / std::min(kJoin, 0.45f * length));
            return Figure{ { glm::mix(at.Position, end.Position, w), YawOf(at.Forward) }, Look::Lie, distance, UpOf(at.Forward) };
        }
        const bool fromHouse = HouseAt(guest.Where) != nullptr, toHouse = HouseAt(guest.Destination) != nullptr;
        if ((fromHouse && distance < kIndoors) || (toHouse && length - distance < kIndoors))
            return std::nullopt;
        const auto endOf = [&](u64 place) -> std::optional<Spot>
        {
            if (HouseAt(place))
                return std::nullopt;
            if (place == kStopPlace)
                return PlatformSpot(world, guest.Id);
            const bool office = (place == guest.Where && guest.About == Errand::Station) || (place == guest.Destination && guest.About == Errand::Office);
            if (!office)
                return seen.Station;
            // Up to its place in the line. It moves while others are served.
            const auto stands = world.Offices.find(place);
            const auto turn = world.Turns.find(guest.Id);
            if (guest.About == Errand::Office && seen.AtOnce && stands != world.Offices.end() && turn != world.Turns.end() && turn->second.Window >= 0)
            {
                bool moves = false;
                return InLine(stands->second, turn->second, PlaceInLine(stands->second, turn->second, guest.Id, now, moves));
            }
            return OfficeSpot(world, place, guest.Id);
        };
        const auto from = endOf(guest.Where), to = endOf(guest.Destination);
        const f32 join = std::min(kJoin, 0.45f * length);
        const f32 aside = 2.0f * kAbreast * (Unit(guest.Id, 47) - 0.5f);
        // Beside the way as it runs over a few metres: its pieces each have their own direction, and whoever walks
        // two metres beside it would hop from one to the next.
        const auto leftAt = [&](f32 walked)
        {
            const glm::vec3 runs = track.At(std::min(walked + 2.5f, track.Length())).Position - track.At(std::max(walked - 2.5f, 0.0f)).Position;
            const glm::vec3 level(runs.x, 0.0f, runs.z);
            return LeftOf(glm::length(level) > 1e-3f ? glm::normalize(level) : track.At(walked).Forward);
        };
        const auto place = [&](f32 along)
        {
            // Side by side there too, not all over one point.
            const auto atEnd = [&](f32 end)
            { return track.At(end).Position + leftAt(end) * (0.6f * aside); };
            if (from && along < before)
                return glm::mix(from->Position, atEnd(0.0f), along / before);
            if (to && along > length - after)
                return glm::mix(to->Position, atEnd(track.Length()), (length - along) / after);
            const f32 walked = along - before, whole = track.Length();
            const auto at = track.At(walked);
            // Nobody walks a straight line, and no two the same one.
            const f32 strays = 0.45f * std::sin(along / (5.0f + 4.0f * Unit(guest.Id, 48)) + 6.28f * Unit(guest.Id, 49));
            // But through a door everybody goes in the middle.
            const f32 door = std::min(fromHouse ? Ease((along - kBehindDoor - 3.0f) / 6.0f) : 1.0f, toHouse ? Ease((length - along - kBehindDoor - 3.0f) / 6.0f) : 1.0f);
            const f32 straight = std::min(before > 0.0f ? Ease(walked / 5.0f) : 1.0f, after > 0.0f ? Ease((whole - walked) / 5.0f) : 1.0f);
            glm::vec3 point = at.Position + leftAt(walked) * (glm::mix(0.6f * aside, aside + strays, straight) * door);
            if (from && before <= 0.0f)
                point = glm::mix(from->Position, point, Ease(along / join));
            if (to && after <= 0.0f)
                point = glm::mix(to->Position, point, Ease((length - along) / join));
            return point;
        };
        Figure figure;
        figure.At.Position = place(distance);
        const glm::vec3 heading = place(std::min(distance + 0.3f, length)) - place(std::max(distance - 0.3f, 0.0f));
        figure.At.Yaw = glm::length(glm::vec2(heading.x, heading.z)) > 1e-4f ? YawOf(heading) : YawOf(track.At(distance - before).Forward);
        if (from)
            figure.At.Yaw = MixAngle(from->Yaw, figure.At.Yaw, Ease(distance / 1.2f));
        if (to)
            figure.At.Yaw = MixAngle(to->Yaw, figure.At.Yaw, Ease((length - distance) / 1.2f));
        figure.Pose = now > sets && now < arrives ? Look::Walk : Look::Carry;
        figure.Walked = distance;
        figure.Left = length - distance;
        if (figure.Pose == Look::Walk)
        {
            // Upright on the steps of a house.
            const f32 slope = std::min(fromHouse ? Ease((distance - kBehindDoor - 1.6f) / 1.5f) : 1.0f, toHouse ? Ease((length - distance - kBehindDoor - 1.6f) / 1.5f) : 1.0f);
            figure.Up = glm::normalize(glm::mix(glm::vec3(0.0f, 1.0f, 0.0f), UpOf(track.At(std::clamp(distance - before, 0.0f, track.Length())).Forward), slope));
        }
        return figure;
    }

    namespace
    {
        // The square of World::GroundRead a place is in, along one axis.
        [[nodiscard]] i32 GroundSquareOf(f32 metres)
        {
            return std::clamp(static_cast<i32>((metres + 5'000.0f) / World::kGroundSquare), 0, World::kGroundSquares - 1);
        }

        // Runs `body` with the ground's heights as they are drawn, under one read of the parcel, and notes where it reads.
        bool OnGround(const Scene& scene, World& world, const std::function<void(const GroundAt&)>& body)
        {
            const auto* site = Construction::Find(scene);
            if (!site)
                return false;
            const auto read = [&](const Construction::GroundHeightQuery& height)
            {
                f32 known = 0.0f;
                body([&](glm::vec2 point)
                     {
                    // The road ends at the parcel's edge: its banks reach over it.
                    point = glm::clamp(point, glm::vec2(-4'999.0f), glm::vec2(4'999.0f));
                    world.GroundRead[GroundSquareOf(point.y) * World::kGroundSquares + GroundSquareOf(point.x)] = 1;
                    known = height(point).value_or(known);
                    return known; });
            };
            return Construction::WithDrawnHeights(scene, *site, read).Accepted;
        }

        // Of the ground that was read. Most of what is built moves some far from here.
        u64 KeyOfGround(const Scene& scene, const KestrelConstructionComponent& site, const World& world)
        {
            return Construction::ReadHeightFingerprintWhere(scene, site, [&](glm::vec2 low, glm::vec2 high)
                                                            {
                for (i32 row = GroundSquareOf(low.y); row <= GroundSquareOf(high.y); ++row)
                {
                    for (i32 column = GroundSquareOf(low.x); column <= GroundSquareOf(high.x); ++column)
                    {
                        if (world.GroundRead[row * World::kGroundSquares + column])
                            return true;
                    }
                }
                return false; });
        }
    } // namespace

    void Refresh(const Scene& scene, World& world)
    {
        const auto* site = Construction::Find(scene);
        world.Valley = Arrival::Of(site);
        if (!world.Valley)
        {
            world.GroundKey = world.GroundSeen = ~0ull;
            return;
        }
        const u64 seen = Construction::ReadHeightFingerprint(scene, *site);
        const bool same = world.GroundKey != ~0ull && (seen == world.GroundSeen || KeyOfGround(scene, *site, world) == world.GroundKey);
        // What the player built by the coach stop takes places there.
        const auto clearSpots = [&]
        {
            if (world.SpotsKey == site->Revision)
                return;
            world.SpotsKey = site->Revision;
            const glm::vec2 middle(world.Platform.Position.x, world.Platform.Position.z);
            std::vector<LiftBoarding::Area> nearby;
            for (const auto& record : site->Records)
            {
                const glm::vec2 half = 0.5f * glm::vec2(record.Size.x, record.Size.z);
                if (record.Present && record.Kind == Construction::Kind::Building && glm::distance(middle, glm::vec2(record.Center.x, record.Center.z)) < kCrowd + glm::length(half) + 1.0f)
                    nearby.push_back({ { record.Center.x, record.Center.z }, { std::sin(record.TargetHeight), std::cos(record.TargetHeight) }, { -half.x, -half.y, half.x, half.y } });
            }
            for (auto& spot : world.Spots)
                spot.Free = std::ranges::none_of(nearby, [&](const LiftBoarding::Area& one)
                                                 { return !one.Contains(middle) && one.Crosses(middle, { spot.At.x, spot.At.z }, 0.8f); });
        };
        if (same)
        {
            world.GroundSeen = seen;
            return clearSpots();
        }
        world.GroundRead.Init(0, World::kGroundSquares * World::kGroundSquares);
        if (!OnGround(scene, world, [&](const GroundAt& ground)
                      { LayRoad(world, ground); }))
        {
            world.GroundKey = ~0ull;
            return clearSpots();
        }
        ++world.TimesLaid;
        world.SpotsKey = ~0ull;
        clearSpots();
        world.GroundSeen = seen;
        world.GroundKey = KeyOfGround(scene, *site, world);
        world.Built = false;
        world.Part = 0;
        world.Ways.clear();
        world.Points.clear();
        world.OfficesKey = ~0ull;
    }

    bool ShowsSnow(f32 depth, bool known, bool before)
    {
        // On the first look there is no before: the middle between both.
        const f32 needs = !known ? 0.035f : before ? 0.02f
                                                   : 0.05f;
        return depth >= needs;
    }

    void Build(Scene& scene, World& world, bool gradual)
    {
        const bool stands = std::ranges::any_of(world.Owners, [](const auto& part)
                                                { return !part.IsEmpty(); });
        if (!world.Valley || world.Drive.Points.IsEmpty())
        {
            if (stands)
                Clear(scene, world);
            return;
        }
        if (ReadCovers(scene, world))
        {
            world.Built = false;
            world.Part = 0;
        }
        if (world.Built)
            return;
        do
        {
            // The coaches and sleds stay as they are.
            const bool kept = world.Part == World::kMoversPart && !world.Movers.IsEmpty();
            if (!kept)
            {
                ClearPart(scene, world);
                if (!OnGround(scene, world, [&](const GroundAt& ground)
                              {
                    if (world.Part <= World::kPlacesPart)
                        BuildRoad(scene, world, ground);
                    else if (world.Part == World::kStopPart)
                    {
                        BuildGallery(scene, world, ground);
                        BuildStop(scene, world, ground);
                    }
                    else if (world.Part == World::kVillagePart)
                        BuildVillage(scene, world, ground);
                    else
                        BuildMovers(scene, world); }))
                    return;
            }
            world.Built = ++world.Part > World::kMoversPart;
        } while (!world.Built && !(gradual && stands));
        if (!world.Built)
            return;
        world.Part = 0;
        // The houses stand on more ground than the road: what moves there counts from now on.
        if (const auto* site = Construction::Find(scene))
            world.GroundKey = KeyOfGround(scene, *site, world);
    }

    namespace
    {
        // The ticket offices and the ground before them, when something was built.
        void LayOffices(const Scene& scene, const KestrelConstructionComponent& site, World& world)
        {
            if (world.OfficesKey == site.Revision)
                return;
            world.OfficesKey = site.Revision;
            std::map<u64, World::Office> known = std::move(world.Offices);
            world.Offices.clear();
            for (const auto& record : site.Records)
            {
                if (!record.Present || record.Kind != Construction::Kind::Building || record.Definition.ToView() != Arrival::kTicketOffice)
                    continue;
                const u64 place = Arrival::Pack(Arrival::DoorOf(record));
                World::Office office;
                if (const auto before = known.find(place); before != known.end())
                    office = std::move(before->second); // who queues there stays in its line
                office.Middle = { record.Center.x, record.Center.z };
                office.Heading = record.TargetHeight;
                office.Boards = record.Center.y - 0.5f * record.Size.y + 0.07f;
                for (i32 deep = 0; deep < World::Office::kDeep; ++deep)
                    for (i32 across = 0; across < World::Office::kAcross; ++across)
                    {
                        const glm::vec2 point = office.Middle + FromOffice(office.Heading, { 2.0f * static_cast<f32>(across) - 8.0f, 2.0f + 2.0f * static_cast<f32>(deep) });
                        office.Ground[static_cast<sizet>(deep * World::Office::kAcross + across)] =
                            Construction::ReadDrawnHeight(scene, site, glm::clamp(point, glm::vec2(-4'999.0f), glm::vec2(4'999.0f))).value_or(record.Center.y);
                    }
                world.Offices.emplace(place, std::move(office));
            }
        }

        // Who comes to a ticket office at the same time shares its two windows for the minute the simulation gives it.
        void GiveTurns(World& world)
        {
            for (auto& known : world.Offices)
            {
                const u64 place = known.first;
                for (auto& line : known.second.Lines)
                    std::erase_if(line, [&](const auto& turn)
                                  {
                        const auto has = world.Turns.find(turn.second);
                        return has == world.Turns.end() || has->second.Place != place; });
            }
            std::ranges::sort(world.Arriving, {}, [&](const auto& arriving)
                              { return std::tuple(arriving.first, world.Turns.at(arriving.second).Place, arriving.second); });
            for (sizet first = 0; first < world.Arriving.size();)
            {
                const auto [arrives, who] = world.Arriving[first];
                const u64 place = world.Turns.at(who).Place;
                // Together: at the same office in the same second.
                sizet last = first + 1;
                while (last < world.Arriving.size() && world.Arriving[last].first == arrives && world.Turns.at(world.Arriving[last].second).Place == place)
                    ++last;
                auto& office = world.Offices.at(place);
                std::array<std::vector<bool>, 2> taken;
                for (const auto& [guest, turn] : world.Turns)
                {
                    if (turn.Place != place || turn.Arrives == arrives)
                        continue;
                    auto& side = taken[static_cast<sizet>(SideOf(turn, guest))];
                    side.resize(static_cast<sizet>(kMostBeside));
                    side[static_cast<sizet>(turn.Beside)] = true;
                }
                const auto besides = [&](i32 side, i32 from, u64 guest)
                {
                    auto& places = taken[static_cast<sizet>(side)];
                    places.resize(static_cast<sizet>(kMostBeside));
                    for (i32 i = from; i < kMostBeside; ++i)
                    {
                        if (!places[static_cast<sizet>(i)] && !office.Taken[static_cast<sizet>(side)][static_cast<sizet>(i)])
                        {
                            places[static_cast<sizet>(i)] = true;
                            return i;
                        }
                    }
                    return static_cast<i32>(guest % static_cast<u64>(kMostBeside)); // more people than places: this one shares
                };
                const auto free = [&](sizet window)
                { return office.Lines[window].empty() ? arrives : std::max(arrives, world.Turns.at(office.Lines[window].back().second).To + kNextAfter); };
                const sizet count = last - first, sooner = free(1) < free(0) ? 1 : 0;
                for (const sizet turned : { sizet{ 0 }, sizet{ 1 } })
                {
                    const sizet window = (sooner + turned) % 2, wanted = (count + 1 - turned) / 2;
                    const f64 begins = free(window), room = arrives + Arrival::Tuning::kPaySeconds - kLeavesBefore - begins;
                    const sizet served = std::min(wanted, room > 0.0 ? static_cast<sizet>(room / kShortestTurn) : 0);
                    const f64 each = served > 0 ? std::min(room / static_cast<f64>(served), kLongestTurn) : 0.0;
                    // Who pays first goes furthest aside: nobody walks through somebody who stands there.
                    for (sizet i = served; i-- > 0;)
                    {
                        const u64 guest = world.Arriving[first + turned + 2 * i].second;
                        auto& turn = world.Turns.at(guest);
                        turn.Window = static_cast<i32>(window);
                        turn.From = begins + each * static_cast<f64>(i);
                        turn.To = turn.From + each - kNextAfter;
                        turn.Beside = besides(turn.Window, 0, guest);
                    }
                    for (sizet i = 0; i < served; ++i)
                    {
                        const u64 guest = world.Arriving[first + turned + 2 * i].second;
                        office.Lines[window].emplace_back(world.Turns.at(guest).From, guest);
                    }
                    for (sizet i = served; i < wanted; ++i)
                    {
                        const u64 guest = world.Arriving[first + turned + 2 * i].second;
                        auto& turn = world.Turns.at(guest);
                        turn.Beside = besides(SideOf(turn, guest), kBesideForBuyers, guest);
                    }
                }
                first = last;
            }
            world.Arriving.clear();
        }

        void LayGuestWay(const Scene& scene, const KestrelConstructionComponent& site, World& world, const Guests::Guest& guest)
        {
            const bool goes = guest.Act == Guests::Activity::Walking || guest.Act == Guests::Activity::Brought;
            if (!goes && guest.About != Guests::Errand::Paying)
                return;
            const std::pair key{ guest.Where, guest.Destination };
            if (world.Points.contains(guest.Where) && (!goes || (world.Points.contains(guest.Destination) && world.Ways.contains(key))))
                return;
            const auto ground = [&](glm::vec2 point)
            { return Construction::ReadDrawnHeight(scene, site, glm::clamp(point, glm::vec2(-4'999.0f), glm::vec2(4'999.0f))).value_or(0.0f); };
            for (const u64 place : { guest.Where, goes ? guest.Destination : guest.Where })
            {
                if (!world.Points.contains(place))
                    world.Points.emplace(place, ground(Metres(Arrival::Unpack(place))));
            }
            if (!goes || world.Ways.contains(key))
                return;
            std::array<Yard, Arrival::Places::kHouses.size() + 1> yards;
            for (sizet i = 0; i < Arrival::Places::kHouses.size(); ++i)
                yards[i] = YardOf(i);
            yards.back() = YardOf(Arrival::Places::kChurch, { 5.3f, 11.0f }, 0.0f, { 0.0f, 0.0f }, 0.0f);
            const auto besideBuildings = [&](glm::vec2 point, glm::vec2 from, glm::vec2 to)
            {
                for (const auto& record : site.Records)
                {
                    if (!record.Present || record.Kind != Construction::Kind::Building)
                        continue;
                    const glm::vec2 middle(record.Center.x, record.Center.z);
                    const glm::vec2 half = 0.5f * glm::vec2(record.Size.x, record.Size.z) + kAbreast + 0.8f;
                    const glm::vec2 worldOffset = point - middle;
                    const f32 c = std::cos(record.TargetHeight), s = std::sin(record.TargetHeight);
                    glm::vec2 localOffset(worldOffset.x * c - worldOffset.y * s, worldOffset.x * s + worldOffset.y * c);
                    const glm::vec2 inside = half - glm::abs(localOffset);
                    if (inside.x <= 0.0f || inside.y <= 0.0f || glm::distance(point, from) < 2.0f || glm::distance(point, to) < 2.0f)
                        continue;
                    if (inside.x < inside.y)
                        localOffset.x += std::copysign(inside.x, localOffset.x);
                    else
                        localOffset.y += std::copysign(inside.y, localOffset.y);
                    point = middle + glm::vec2(localOffset.x * c + localOffset.y * s, -localOffset.x * s + localOffset.y * c);
                }
                return point;
            };
            const auto clear = [&](glm::vec2 point, glm::vec2 from, glm::vec2 to)
            {
                // Not through the village's houses and its church, and not through what the player built: that comes last,
                // it may stand in the yard of a house but never in the house.
                for (const Yard& yard : yards)
                    point = yard.Out(yard.Beside(yard.In(point)));
                point = besideBuildings(point, from, to);
                // Beside the coaches' road, not on it.
                f32 least = kRoadside;
                glm::vec2 away(0.0f);
                for (i32 i = 0; i < world.Road.Points.Num() && world.Road.Along[i] < world.StopAlong - kTurnFrom; ++i)
                {
                    const glm::vec2 offset = point - glm::vec2(world.Road.Points[i].x, world.Road.Points[i].z);
                    if (const f32 distance = glm::length(offset); distance < least)
                    {
                        least = distance;
                        const glm::vec3 left = LeftOf(world.Road.At(world.Road.Along[i]).Forward);
                        away = distance > 0.2f ? offset / distance : glm::vec2(left.x, left.z);
                    }
                }
                return point + away * (kRoadside - least);
            };
            const auto from = Arrival::Unpack(guest.Where), to = Arrival::Unpack(guest.Destination);
            glm::vec2 begins = Metres(from), ends = Metres(to);
            TArray<glm::vec2> line;
            const auto append = [&](Arrival::Point a, Arrival::Point b)
            {
                TArray<Arrival::Point> points;
                Arrival::Way(*world.Valley, a, b, points);
                for (const auto point : points)
                    line.Add(Metres(point));
            };
            line.Add(begins);
            if (guest.Act == Guests::Activity::Brought)
            {
                line.Add(ends);
                if (guest.Destination != kStopPlace)
                    append(to, Arrival::Places::kStop);
                line.Add(Metres(Arrival::Places::kStop));
            }
            else
            {
                const auto* here = HouseAt(guest.Where);
                const auto* there = HouseAt(guest.Destination);
                // Straight out of the door, then round the house and not through its walls.
                const auto before = [&](const Arrival::Places::House* house)
                {
                    const auto index = static_cast<sizet>(house - Arrival::Places::kHouses.data());
                    const auto& door = world.Doors[static_cast<i32>(index)];
                    return glm::vec2(door.Threshold.x, door.Threshold.z) + glm::vec2(door.Out.x, door.Out.z) * (kHousePlans[PlanOf(index)].Yard + 0.4f);
                };
                line.Reset();
                append(from, to);
                for (i32 i = line.Num() - 1; i >= 0; --i)
                {
                    const auto within = [&](const Arrival::Places::House* house)
                    {
                        const Yard yard = house ? YardOf(static_cast<sizet>(house - Arrival::Places::kHouses.data())) : Yard{};
                        return house && yard.Has(yard.In(line[i]), 1.0f);
                    };
                    if (within(here) || within(there))
                        line.RemoveAt(i);
                }
                if (here)
                    begins = before(here);
                if (there)
                    ends = before(there);
                TArray<glm::vec2> way;
                way.Add(begins);
                if (here)
                    RoundTheYard(YardOf(static_cast<sizet>(here - Arrival::Places::kHouses.data())), begins, line.IsEmpty() ? ends : line[0], way);
                for (const glm::vec2 point : line)
                    way.Add(point);
                if (there)
                    RoundTheYard(YardOf(static_cast<sizet>(there - Arrival::Places::kHouses.data())), way.Last(), ends, way);
                way.Add(ends);
                line = std::move(way);
                // A ticket office is paid at before its windows, wherever the simulation's door is: round its corners, not through it.
                const auto toOffice = [&](const World::Office& office)
                {
                    while (line.Num() > 1 && glm::distance(line.Last(), office.Middle) < 10.0f)
                        line.RemoveAt(line.Num() - 1);
                    const auto before = [&](glm::vec2 local)
                    { return office.Middle + FromOffice(office.Heading, local); };
                    const glm::vec2 comes = ToOffice(office, line.Last());
                    const f32 side = std::copysign(kOfficeCorner.x, comes.x);
                    if (comes.y < -kOfficeCorner.y)
                        line.Add(before({ side, -kOfficeCorner.y }));
                    if (comes.y < kOfficeCorner.y)
                        line.Add(before({ side, kOfficeCorner.y }));
                    line.Add(before(kOfficeGate));
                };
                if (const auto office = world.Offices.find(guest.Destination); office != world.Offices.end())
                {
                    toOffice(office->second);
                    ends = line.Last();
                }
                if (const auto office = world.Offices.find(guest.Where); office != world.Offices.end())
                {
                    std::ranges::reverse(line);
                    toOffice(office->second);
                    std::ranges::reverse(line);
                    begins = line[0];
                }
                // To a lift: up to where people stop, round the queue and the station and not through them.
                const auto toStation = [&](const World::Station& station)
                {
                    const std::span<const LiftBoarding::Area> solids(station.Solids.GetData(), static_cast<sizet>(station.Solids.Num()));
                    const auto besideIt = [&](glm::vec2 point)
                    { return glm::distance(point, station.At) < 26.0f || std::ranges::any_of(solids, [&](const LiftBoarding::Area& area)
                                                                                             { return area.Contains(point); }); };
                    while (line.Num() > 1 && besideIt(line.Last()))
                        line.RemoveAt(line.Num() - 1);
                    (void)LiftBoarding::RoundAreas(solids, glm::vec2(line.Last()), station.Stop, line);
                    line.Add(station.Stop);
                };
                if (const auto* station = StationAt(world, guest.Destination))
                {
                    toStation(*station);
                    ends = station->Stop;
                }
                if (const auto* station = StationAt(world, guest.Where))
                {
                    std::ranges::reverse(line);
                    toStation(*station);
                    std::ranges::reverse(line);
                    begins = station->Stop;
                }
            }
            // A way that begins or ends at the stop does so where people stand, and goes round the circle.
            const glm::vec2 circle(world.Circle.x, world.Circle.z), stand(world.Platform.Position.x, world.Platform.Position.z);
            const auto roundTheStop = [&]
            {
                constexpr f32 outside = kTurnGround + 1.5f;
                i32 first = 0;
                while (first < line.Num() && glm::distance(line[first], circle) < outside)
                    ++first;
                TArray<glm::vec2> way;
                way.Add(stand);
                if (first < line.Num())
                {
                    const glm::vec2 a = stand - circle, b = line[first] - circle;
                    const f32 begin = std::atan2(a.x, a.y), whole = std::atan2(b.x, b.y) - begin, turn = whole - 2.0f * kPi * std::round(whole / (2.0f * kPi));
                    const i32 steps = static_cast<i32>(std::abs(turn) / 0.25f);
                    for (i32 i = 1; i <= steps; ++i)
                    {
                        const f32 share = static_cast<f32>(i) / static_cast<f32>(steps + 1), angle = begin + turn * share;
                        way.Add(circle + glm::vec2(std::sin(angle), std::cos(angle)) * std::max(glm::mix(glm::length(a), glm::length(b), share), outside));
                    }
                }
                for (i32 i = first; i < line.Num(); ++i)
                    way.Add(line[i]);
                line = std::move(way);
            };
            if (guest.Where == kStopPlace)
            {
                roundTheStop();
                begins = stand;
            }
            if (guest.Destination == kStopPlace || guest.Act == Guests::Activity::Brought)
            {
                std::ranges::reverse(line);
                roundTheStop();
                std::ranges::reverse(line);
                ends = stand;
            }
            TArray<glm::vec2> kept;
            for (const glm::vec2 point : line)
            {
                if (kept.IsEmpty() || glm::distance(kept.Last(), point) > 0.5f)
                    kept.Add(point);
            }
            auto rounded = Rounded(std::move(kept), 2, kWayStep);
            for (i32 i = 1; i + 1 < rounded.Num(); ++i)
                rounded[i] = clear(rounded[i], begins, ends);
            // Its points are beside every house now; between two of them it still could cut a corner.
            TArray<glm::vec2> round;
            for (const glm::vec2 point : rounded)
            {
                for (const Yard& yard : yards)
                {
                    if (round.IsEmpty())
                        continue;
                    const i32 known = round.Num();
                    RoundTheYard(yard, glm::vec2(round.Last()), point, round);
                    for (i32 i = known; i < round.Num(); ++i)
                        round[i] = besideBuildings(round[i], begins, ends);
                }
                round.Add(point);
            }
            // The same at a lift: rounded corners must not cut into its queue.
            for (const u64 place : { guest.Where, guest.Destination })
            {
                const auto* station = StationAt(world, place);
                if (!station)
                    continue;
                const std::span<const LiftBoarding::Area> solids(station->Solids.GetData(), static_cast<sizet>(station->Solids.Num()));
                TArray<glm::vec2> beside;
                for (i32 i = 0; i < round.Num(); ++i)
                {
                    const bool within = std::ranges::any_of(solids, [&](const LiftBoarding::Area& area)
                                                            { return area.Contains(round[i]); });
                    if (within && i > 0 && i + 1 < round.Num())
                        continue;
                    if (!beside.IsEmpty())
                        (void)LiftBoarding::RoundAreas(solids, glm::vec2(beside.Last()), round[i], beside);
                    beside.Add(round[i]);
                }
                // Pulled tight near the station: there and back again on one line would turn people round on the spot.
                TArray<glm::vec2> tight;
                for (i32 i = 0; i < beside.Num();)
                {
                    tight.Add(beside[i]);
                    i32 next = i + 1;
                    for (i32 further = beside.Num() - 1; further > next; --further)
                    {
                        if (glm::distance(beside[i], station->At) > 45.0f || glm::distance(beside[further], station->At) > 45.0f)
                            continue;
                        const bool open = std::ranges::none_of(solids, [&](const LiftBoarding::Area& area)
                                                               { return !area.Contains(beside[i]) && !area.Contains(beside[further]) && area.Crosses(beside[i], beside[further], 0.2f); });
                        // Nor through a house, across the coaches' road or through what the player built.
                        const auto free = [&]
                        {
                            const i32 metres = static_cast<i32>(glm::distance(beside[i], beside[further]));
                            for (i32 metre = 1; metre < metres; ++metre)
                            {
                                const glm::vec2 point = glm::mix(beside[i], beside[further], static_cast<f32>(metre) / static_cast<f32>(metres));
                                if (glm::distance(clear(point, begins, ends), point) > 0.1f)
                                    return false;
                            }
                            return true;
                        };
                        if (open && free())
                            next = further;
                        if (next == further)
                            break;
                    }
                    // In pieces, so that it follows the ground.
                    if (next < beside.Num())
                    {
                        const glm::vec2 a = beside[i], b = beside[next];
                        const i32 pieces = std::max(static_cast<i32>(std::ceil(glm::distance(a, b) / kWayStep)), 1);
                        for (i32 piece = 1; piece < pieces; ++piece)
                            tight.Add(glm::mix(a, b, static_cast<f32>(piece) / static_cast<f32>(pieces)));
                    }
                    i = next;
                }
                round = std::move(tight);
            }
            // Each point went out of one house after the other. Between two that stand close together there is no room for that:
            // round both of them, and through nothing else that stands there. Nor does a stretch between two points cut a corner.
            TArray<LiftBoarding::Area> houses;
            for (const auto& record : site.Records)
            {
                if (!record.Present || record.Kind != Construction::Kind::Building)
                    continue;
                // As wide as people walk beside each other.
                const glm::vec2 half = 0.5f * glm::vec2(record.Size.x, record.Size.z) + kAbreast + 0.45f;
                houses.Add({ { record.Center.x, record.Center.z }, { std::sin(record.TargetHeight), std::cos(record.TargetHeight) }, { -half.x, -half.y, half.x, half.y } });
            }
            constexpr f32 kDoorstep = kAbreast + 0.35f; // of a house's room, where a way ends right before it
            constexpr f32 kPast = 0.6f;                 // as near to a wall as anybody passes where there is no more room
            // The village's houses too. A point may be in the yard of one, but not in the house.
            std::array<LiftBoarding::Area, yards.size()> village;
            for (sizet i = 0; i < yards.size(); ++i)
            {
                const Yard& yard = yards[i];
                const bool same = glm::dot(yard.Left, glm::vec2(yard.Ahead.y, -yard.Ahead.x)) > 0.0f;
                village[i] = { yard.At, yard.Ahead, { same ? yard.Low.x : -yard.High.x, yard.Low.y, same ? yard.High.x : -yard.Low.x, yard.High.y } };
            }
            const auto narrower = [](LiftBoarding::Area area, f32 less)
            {
                area.Bounds += glm::vec4(less, less, -less, -less);
                return area;
            };
            const auto inHouse = [&](glm::vec2 point)
            {
                return std::ranges::any_of(houses, [&](const LiftBoarding::Area& house)
                                           { return house.Contains(point); }) ||
                       std::ranges::any_of(village, [&](const LiftBoarding::Area& house)
                                           { return narrower(house, kBesideHouse - kPast).Contains(point); });
            };
            const auto cuts = [&](glm::vec2 a, glm::vec2 b)
            {
                const auto crosses = [&](const LiftBoarding::Area& walls)
                { return !walls.Contains(a) && !walls.Contains(b) && walls.Crosses(a, b, -0.1f); };
                return std::ranges::any_of(houses, [&](const LiftBoarding::Area& house)
                                           { return crosses(Without(house, kDoorstep, a, b)); }) ||
                       std::ranges::any_of(village, [&](const LiftBoarding::Area& house)
                                           { return crosses(narrower(house, kBesideHouse - kPast)); });
            };
            bool through = false;
            for (i32 i = 1; !through && i < round.Num(); ++i)
                through = (i + 1 < round.Num() && inHouse(round[i])) || cuts(round[i - 1], round[i]);
            if (through)
            {
                TArray<glm::vec2> beside;
                for (i32 i = 0; i < round.Num(); ++i)
                {
                    if (i > 0 && i + 1 < round.Num() && inHouse(round[i]))
                        continue;
                    if (i > 0 && (inHouse(round[i - 1]) || cuts(beside.Last(), round[i])))
                    {
                        const glm::vec2 last = beside.Last(), next = round[i];
                        constexpr f32 kDetour = 25.0f;
                        // As wide as people walk and off the coaches' road; else close by the walls; else over the road as well.
                        TArray<glm::vec2> corners;
                        for (const auto& [less, road] : { std::pair{ 0.0f, true }, std::pair{ kDoorstep + 0.1f - kPast, true }, std::pair{ kDoorstep + 0.1f - kPast, false } })
                        {
                            std::vector<std::pair<f32, LiftBoarding::Area>> nearby;
                            const auto add = [&](const LiftBoarding::Area& area, f32 most)
                            {
                                if (const f32 away = FromLine(area, last, next); away < kDetour)
                                    nearby.emplace_back(away, Without(area, most, last, next));
                            };
                            for (const LiftBoarding::Area& house : houses)
                                add(narrower(house, less), kDoorstep - less);
                            for (const LiftBoarding::Area& house : village)
                                add(narrower(house, less), kBesideHouse - 0.3f - less);
                            for (const World::Station& station : world.Stations)
                            {
                                for (const LiftBoarding::Area& solid : station.Solids)
                                {
                                    // The houses by it are among them already.
                                    if (std::ranges::none_of(houses, [&](const LiftBoarding::Area& house)
                                                             { return glm::distance(house.Origin, solid.Origin) < 0.1f; }))
                                        add(solid, 0.0f);
                                }
                            }
                            // In pieces of some metres.
                            i32 from = -1;
                            for (i32 piece = 0; road && piece < world.Road.Points.Num() && world.Road.Along[piece] < world.StopAlong - kTurnFrom; ++piece)
                            {
                                if (from >= 0 && world.Road.Along[piece] - world.Road.Along[from] < 12.0f)
                                    continue;
                                if (from >= 0)
                                {
                                    const glm::vec2 start(world.Road.Points[from].x, world.Road.Points[from].z), way = glm::vec2(world.Road.Points[piece].x, world.Road.Points[piece].z) - start;
                                    if (const f32 length = glm::length(way); length > 0.1f)
                                        add({ start, way / length, { 0.3f - kRoadside, 0.0f, kRoadside - 0.3f, length } }, 0.0f);
                                }
                                from = piece;
                            }
                            // What is next to the way first: there is room for so many only.
                            std::ranges::stable_sort(nearby, {}, [](const auto& one)
                                                     { return one.first; });
                            std::vector<LiftBoarding::Area> solids;
                            for (const auto& [away, area] : nearby)
                                solids.push_back(area);
                            if (LiftBoarding::RoundAreas(solids, last, next, corners))
                                break;
                        }
                        corners.Add(round[i]);
                        // In pieces, so that it follows the ground.
                        for (const glm::vec2 corner : corners)
                        {
                            const glm::vec2 before = beside.Last();
                            const i32 pieces = std::max(static_cast<i32>(std::ceil(glm::distance(before, corner) / kWayStep)), 1);
                            for (i32 piece = 1; piece < pieces; ++piece)
                                beside.Add(glm::mix(before, corner, static_cast<f32>(piece) / static_cast<f32>(pieces)));
                            beside.Add(corner);
                        }
                        continue;
                    }
                    beside.Add(round[i]);
                }
                round = std::move(beside);
            }
            rounded = std::move(round);
            Track track = Laid(rounded, [&](glm::vec2 point)
                               { return ground(point) + RoadRise(world, ground, point, 2.5f); });
            // Up the steps and in at the door, or out and down.
            const auto door = [&](u64 place, bool out)
            {
                const auto* house = guest.Act == Guests::Activity::Brought ? nullptr : HouseAt(place);
                TArray<glm::vec3> leg;
                if (!house)
                    return leg;
                const auto& entrance = world.Doors[static_cast<i32>(house - Arrival::Places::kHouses.data())];
                const glm::vec3 foot = entrance.Threshold + entrance.Out * (entrance.Steps + 0.2f);
                leg.Add({ foot.x, ground({ foot.x, foot.z }), foot.z });
                leg.Add(entrance.Threshold);
                leg.Add(entrance.Threshold - entrance.Out * kBehindDoor);
                if (out)
                    std::ranges::reverse(leg);
                return leg;
            };
            Track whole;
            for (const glm::vec3& point : door(guest.Where, true))
                whole.Add(point);
            for (const glm::vec3& point : track.Points)
                whole.Add(point);
            for (const glm::vec3& point : door(guest.Destination, false))
                whole.Add(point);
            world.Ways.emplace(key, std::move(whole));
        }
    } // namespace

    void LayWay(const Scene& scene, World& world, const Guests::Guest& guest)
    {
        const auto* site = Construction::Find(scene);
        if (!world.Valley || !site || world.Doors.IsEmpty())
            return;
        if (world.WaysKey != site->Revision)
        {
            world.WaysKey = site->Revision;
            world.Ways.clear();
            world.Points.clear();
        }
        LayOffices(scene, *site, world);
        LayGuestWay(scene, *site, world, guest);
    }

    void GiveSpots(World& world, const KestrelGuestsComponent* guests, std::span<const LookAhead::Act> ahead, f64 now)
    {
        auto& here = world.Here; // every frame: its memory stays
        here.clear();
        for (auto& [guest, turn] : world.Turns)
            turn.Seen = false;
        const auto note = [&](const Guests::Guest& guest)
        {
            using Guests::Errand;
            // Not who sits in a coach or has left with one: such records stay for the day, with their errand.
            if (guest.Act != Guests::Activity::Waiting && guest.Act != Guests::Activity::Walking && guest.Act != Guests::Activity::Brought)
                return;
            // At a ticket office, soon there, or on the way on from it.
            const u64 pays = guest.About == Errand::Office ? guest.Destination : guest.About == Errand::Paying || guest.About == Errand::Station ? guest.Where
                                                                                                                                                 : 0;
            if (pays != 0 && world.Offices.contains(pays))
            {
                const f64 arrives = static_cast<f64>(guest.About == Errand::Office ? guest.WakeAt : guest.Since);
                if (const auto known = world.Turns.find(guest.Id); known != world.Turns.end() && known->second.Place == pays)
                    known->second.Seen = true;
                else if (guest.About != Errand::Station && arrives < now + 60.0)
                {
                    world.Turns.insert_or_assign(guest.Id, World::Turn{ .Place = pays, .Arrives = arrives, .Seen = true });
                    world.Arriving.emplace_back(arrives, guest.Id);
                }
            }
            // From the coach to the end of the way from the stop, and from the beginning of the way there into the coach.
            const bool walks = guest.Act == Guests::Activity::Walking || guest.Act == Guests::Activity::Brought;
            if (guest.About == Errand::Skis || guest.About == Errand::Coach || guest.Act == Guests::Activity::Brought ||
                (walks && (guest.Where == kStopPlace || guest.Destination == kStopPlace)))
                here.push_back(guest.Id & ~Lifts::kGuestRiderBit);
        };
        if (guests && world.Valley && !world.Spots.IsEmpty())
        {
            for (const auto& guest : guests->Present)
                note(guest);
            for (const auto& act : ahead)
                note(act.After);
        }
        if (std::erase_if(world.Turns, [](const auto& turn)
                          { return !turn.second.Seen; }) > 0 ||
            !world.Arriving.empty())
            GiveTurns(world);
        std::ranges::sort(here);
        here.erase(std::ranges::unique(here).begin(), here.end());
        std::erase_if(world.StandsOn, [&](const auto& stands)
                      { return !std::ranges::binary_search(here, stands.first) || stands.second >= world.Spots.Num() || !world.Spots[stands.second].Free; });
        if (world.StandsOn.size() == here.size())
            return;
        std::vector<bool> taken(static_cast<sizet>(world.Spots.Num()));
        for (i32 i = 0; i < world.Spots.Num(); ++i)
            taken[static_cast<sizet>(i)] = !world.Spots[i].Free;
        for (const auto& [guest, spot] : world.StandsOn)
            taken[static_cast<sizet>(spot)] = true;
        // Together, with some places left free, rather in the middle than outside. In the gaps only when all others are taken.
        const i32 close = std::clamp(static_cast<i32>(here.size()) * 3 / 2, 20, std::max(world.WideSpots, 20));
        // Who comes joins somebody who stands there alone in a pair or a three, more often than not.
        const auto joins = [&](i32 spot)
        {
            for (const i32 beside : { spot - 2, spot - 1, spot + 1, spot + 2 })
            {
                if (beside >= 0 && beside < world.Spots.Num() && taken[static_cast<sizet>(beside)] && world.Spots[beside].Group == world.Spots[spot].Group)
                    return true;
            }
            return false;
        };
        for (const u64 guest : here)
        {
            if (world.StandsOn.contains(guest))
                continue;
            const i32 among = std::min(close, world.Spots.Num());
            i32 spot = -1;
            f32 least = std::numeric_limits<f32>::max();
            for (i32 i = 0; i < among; ++i)
            {
                const f32 lot = Unit(guest, 100 + static_cast<u32>(i)) * (0.5f + static_cast<f32>(i) / static_cast<f32>(among)) * (joins(i) ? 0.05f : 1.0f);
                if (!taken[static_cast<sizet>(i)] && lot < least)
                {
                    least = lot;
                    spot = i;
                }
            }
            for (i32 i = among; i < world.Spots.Num() && spot < 0; ++i)
                spot = taken[static_cast<sizet>(i)] ? -1 : i;
            // More people than places: this one shares.
            spot = std::max(spot, spot < 0 ? static_cast<i32>(guest % static_cast<u64>(world.Spots.Num())) : 0);
            taken[static_cast<sizet>(spot)] = true;
            world.StandsOn.emplace(guest, spot);
        }
    }

    void ReadOffices(const Scene& scene, World& world)
    {
        if (const auto* site = Construction::Find(scene); site && world.Valley)
            LayOffices(scene, *site, world);
    }

    void LayWays(const Scene& scene, World& world, const KestrelGuestsComponent& guests)
    {
        const auto* site = Construction::Find(scene);
        if (!world.Valley || !site || world.Doors.IsEmpty())
            return;
        // A new building stands in somebody's way: everybody goes round it.
        if (world.WaysKey != site->Revision)
        {
            world.WaysKey = site->Revision;
            world.Ways.clear();
            world.Points.clear();
        }
        LayOffices(scene, *site, world);
        for (const auto& guest : guests.Present)
            LayGuestWay(scene, *site, world, guest);
    }

    void Draw(Scene& scene, World& world, std::span<const Coach> coaches, std::span<const Sled> sleds)
    {
        const glm::vec3 origin = scene.RebasedToAbsolute(glm::vec3(0.0f));
        for (const Mover& mover : world.Movers)
        {
            auto owner = scene.TryGetEntityWithUUID(UUID(mover.Owner));
            if (!owner || !owner->HasComponent<InstancedMeshComponent>())
                continue;
            auto& instances = owner->GetComponent<InstancedMeshComponent>().Instances;
            instances.Reset();
            for (const Coach& coach : coaches)
            {
                const sizet parts = coach.Hidden || mover.Part == RescueSled ? 0 : kCoachParts.size();
                for (sizet i = 0; i < parts; ++i)
                {
                    const auto& [part, at] = kCoachParts[i];
                    if (part != mover.Part || (part == CoachLoad && static_cast<f32>(mover.Share) >= coach.Load * static_cast<f32>(kLoadShares)))
                        continue;
                    glm::quat turned(1.0f, 0.0f, 0.0f, 0.0f);
                    if (part == CoachDoor)
                        turned = glm::angleAxis(kDoorOpens * coach.Door, glm::vec3(0.0f, 1.0f, 0.0f));
                    else if (part == CoachWheelFront || part == CoachWheelRear)
                    {
                        turned = glm::angleAxis(std::fmod(coach.Along / kWheelRadius, 2.0f * kPi), glm::vec3(1.0f, 0.0f, 0.0f));
                        if (at.x < 0.0f)
                            turned = turned * glm::angleAxis(kPi, glm::vec3(0.0f, 1.0f, 0.0f));
                    }
                    const auto frame = FrameOf(coach.At.Position - origin, coach.At.Yaw, coach.Pitch);
                    // Its own number, whichever other coaches come and go.
                    const u64 id = (coach.Run * 16 + coach.Index) * 16 + i + 1;
                    instances.Add(MakeRopeInstance(id, frame * glm::translate(glm::mat4(1.0f), at) * glm::mat4_cast(turned), glm::vec4(1.0f)));
                }
            }
            if (mover.Part != RescueSled)
                continue;
            for (const Sled& sled : sleds)
            {
                const glm::vec3 ahead = glm::normalize(glm::cross(LeftOf(Heading(sled.At.Yaw)), sled.Up));
                const glm::mat4 frame(glm::vec4(glm::cross(sled.Up, ahead), 0.0f), glm::vec4(sled.Up, 0.0f), glm::vec4(ahead, 0.0f), glm::vec4(sled.At.Position - origin, 1.0f));
                instances.Add(MakeRopeInstance(sled.Guest, frame, glm::vec4(1.0f)));
            }
        }
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.AddPackagedContent(std::string(kBench.Path));
        registry.AddPackagedContent(std::string(kBareBench.Path));
        for (const Finish& finish : { kRoadSheet, kLaneSheet, kCircleSheet, kYardSheet, kRoadBare, kLaneBare, kCircleBare, kYardBare, kStone, kBoards, kLooseSnow })
        {
            for (const Asset& picture : { finish.Color, finish.Relief, finish.Orm })
            {
                if (picture.Handle)
                    registry.AddPackagedContent(std::string(picture.Path));
            }
        }
        for (const std::span<const Model> models : { std::span<const Model>(kModels), std::span<const Model>(kBareModels), std::span<const Model>(kMovers) })
        {
            for (const Model& model : models)
                registry.AddPackagedContent(std::string(model.Path));
        }
    }
} // namespace Kestrel::ValleyVisuals
