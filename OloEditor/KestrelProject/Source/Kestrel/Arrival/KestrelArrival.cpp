#include "OloEnginePCH.h"

#include "Kestrel/Arrival/KestrelArrival.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/FirstDescent.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <queue>
#include <utility>
#include <vector>

namespace Kestrel::Arrival
{
    using namespace OloEngine;

    // ── The timetable ───────────────────────────────────────────────────────

    namespace
    {
        // The second of the day the first coach stops.
        u32 FirstStop(const CalendarConfig& config)
        {
            return std::max(config.LiftsOpenSecond, Tuning::kFirstBefore + Tuning::kRideSeconds) - Tuning::kFirstBefore;
        }
    } // namespace

    TArray<Run> RunsOf(u64 dayStart, const CalendarConfig& config)
    {
        TArray<Run> runs;
        const u32 close = config.LiftsCloseSecond;
        const auto fits = [](u64 leaves)
        { return leaves + Tuning::kRideSeconds + Tuning::kConvoySeconds <= kSecondsPerDay; };
        for (u64 at = FirstStop(config); at + Tuning::kStandSeconds + Tuning::kLastOrdinaryBefore <= close; at += Tuning::kEverySeconds)
        {
            if (fits(at + Tuning::kStandSeconds))
                runs.Add({ dayStart + at, dayStart + at + Tuning::kStandSeconds });
        }
        u64 leaves = static_cast<u64>(close) + Tuning::kEveningLeavesAfter;
        if (fits(leaves))
            runs.Add({ dayStart + close + Tuning::kEveningAfter, dayStart + leaves });
        // For those a long queue or a rescue kept: until the day is over.
        for (leaves += Tuning::kEverySeconds; fits(leaves); leaves += Tuning::kEverySeconds)
            runs.Add({ dayStart + leaves - Tuning::kStandSeconds, dayStart + leaves });
        return runs;
    }

    namespace
    {
        template<typename Test>
        std::optional<Run> FirstRun(u64 from, const CalendarConfig& config, Test&& test)
        {
            const u64 today = from - from % kSecondsPerDay;
            for (const u64 day : { today, today + kSecondsPerDay })
            {
                for (const Run& run : RunsOf(day, config))
                {
                    if (test(run))
                        return run;
                }
            }
            return std::nullopt;
        }
    } // namespace

    std::optional<Run> NextEntering(u64 from, const CalendarConfig& config)
    {
        return FirstRun(from, config, [from](const Run& run)
                        { return run.Enters() >= from; });
    }

    std::optional<Run> NextLeaving(u64 from, const CalendarConfig& config)
    {
        return FirstRun(from, config, [from](const Run& run)
                        { return run.Leaves >= from; });
    }

    std::optional<Run> RunAt(u64 at, const CalendarConfig& config)
    {
        return FirstRun(at, config, [at](const Run& run)
                        { return run.At == at; });
    }

    u32 DecidingFrom(const CalendarConfig& config)
    {
        const u32 enters = FirstStop(config) - Tuning::kRideSeconds;
        return enters - std::min(enters, Tuning::kEverySeconds);
    }

    // ── Ways on foot ────────────────────────────────────────────────────────

    namespace
    {
        // Cells of ten metres, the coach stop in the middle one. The village and every
        // station within the walk are well inside.
        constexpr i32 kReach = 135;
        constexpr i32 kSide = 2 * kReach + 1;
        constexpr i32 kStepCm = 1'000;
        constexpr u32 kNever = ~0u;
        // Nobody walks longer than this, tenths of a second: covers any village house
        // to any valley station within kWalkLimitSeconds of the coach stop.
        constexpr u32 kFarthest = 35 * 60 * 10;
        // People walk on the road where there is one: elsewhere a way counts for a fifth more.
        constexpr u32 kOffRoadShare = 12;
        constexpr u32 kRoadShare = 10;
        constexpr i32 kRoadCells = 800; // centimetres from the road's middle

        struct Step
        {
            i32 X = 0;
            i32 Z = 0;
            i32 Length = 0; // centimetres
        };

        // The sixteen directions of a step: to the neighbours, and a knight's move.
        constexpr std::array<Step, 16> kSteps = { { { 1, 0, 1'000 }, { -1, 0, 1'000 }, { 0, 1, 1'000 }, { 0, -1, 1'000 }, { 1, 1, 1'414 }, { 1, -1, 1'414 }, { -1, 1, 1'414 }, { -1, -1, 1'414 }, { 2, 1, 2'236 }, { 2, -1, 2'236 }, { -2, 1, 2'236 }, { -2, -1, 2'236 }, { 1, 2, 2'236 }, { 1, -2, 2'236 }, { -1, 2, 2'236 }, { -1, -2, 2'236 } } };

        // Tenths of a second: 4 km an hour, and a minute more for every ten metres climbed.
        constexpr u32 WalkTenths(i32 length, i32 rise)
        {
            return static_cast<u32>(length * 9 / 100 + std::max(rise, 0) * 6 / 10);
        }
        // People walk up and down no more than 30 %.
        constexpr bool Walkable(i32 length, i32 rise)
        {
            return (rise < 0 ? -rise : rise) * 10 <= length * 3;
        }

        constexpr i32 CellAt(i32 x, i32 z)
        {
            return z * kSide + x;
        }
        constexpr Point CenterOf(i32 cell)
        {
            return { Places::kStop.X + (cell % kSide - kReach) * kStepCm, Places::kStop.Z + (cell / kSide - kReach) * kStepCm };
        }
        // The column or row of an offset from the stop, rounded to the nearest.
        constexpr i32 IndexOf(i32 offset)
        {
            const i32 shifted = offset + kReach * kStepCm + kStepCm / 2;
            return shifted < 0 ? -1 : shifted / kStepCm;
        }

        i32 Apart(Point a, Point b)
        {
            const f64 x = static_cast<f64>(a.X) - b.X;
            const f64 z = static_cast<f64>(a.Z) - b.Z;
            return static_cast<i32>(std::lround(std::sqrt(x * x + z * z)));
        }

        f64 SquaredToSegment(Point p, Point a, Point b)
        {
            const f64 dx = static_cast<f64>(b.X) - a.X, dz = static_cast<f64>(b.Z) - a.Z;
            const f64 px = static_cast<f64>(p.X) - a.X, pz = static_cast<f64>(p.Z) - a.Z;
            const f64 length = dx * dx + dz * dz;
            const f64 t = length > 0.0 ? std::clamp((px * dx + pz * dz) / length, 0.0, 1.0) : 0.0;
            const f64 x = px - t * dx, z = pz - t * dz;
            return x * x + z * z;
        }

        // Every way from one place, and the time along it in both directions.
        struct Field
        {
            TArray<u32> Out;    // tenths of a second from the root
            TArray<u32> Back;   // along the same way to the root
            TArray<i32> Before; // the cell before it on the way from the root
        };
    } // namespace

    struct Valley
    {
        bool Readable = false;
        bool Refused = false; // not readable when it was asked for: asked again
        TArray<i32> Heights;  // centimetres; kNoGround off the parcel
        TArray<u8> Road;

        // A function of the ground and the place alone: which world asked first does not matter.
        mutable std::mutex Mutex;
        mutable std::map<u64, std::shared_ptr<const Field>> Fields;
    };

    namespace
    {
        constexpr i32 kNoGround = std::numeric_limits<i32>::min();
        constexpr sizet kMostFields = 64;

        std::shared_ptr<const Field> Explore(const Valley& valley, Point root)
        {
            auto field = std::make_shared<Field>();
            constexpr i32 cells = kSide * kSide;
            field->Out.Init(kNever, cells);
            field->Back.Init(kNever, cells);
            field->Before.Init(-1, cells);
            const i32 x = IndexOf(root.X - Places::kStop.X), z = IndexOf(root.Z - Places::kStop.Z);
            if (x < 0 || z < 0 || x >= kSide || z >= kSide || valley.Heights[CellAt(x, z)] == kNoGround)
                return field;
            TArray<u32> spent;
            spent.Init(kNever, cells);
            using Entry = std::pair<u32, i32>; // cost, cell: ties in cell order
            std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
            const i32 start = CellAt(x, z);
            spent[start] = field->Out[start] = field->Back[start] = 0;
            open.emplace(0, start);
            while (!open.empty())
            {
                const auto [cost, cell] = open.top();
                open.pop();
                if (cost != spent[cell])
                    continue;
                const i32 cx = cell % kSide, cz = cell / kSide;
                for (const Step& step : kSteps)
                {
                    const i32 nx = cx + step.X, nz = cz + step.Z;
                    if (nx < 0 || nz < 0 || nx >= kSide || nz >= kSide)
                        continue;
                    const i32 next = CellAt(nx, nz);
                    if (valley.Heights[next] == kNoGround)
                        continue;
                    const i32 rise = valley.Heights[next] - valley.Heights[cell];
                    if (!Walkable(step.Length, rise))
                        continue;
                    const u32 there = WalkTenths(step.Length, rise);
                    if (field->Out[cell] + there > kFarthest)
                        continue;
                    const u32 total = cost + there * (valley.Road[cell] && valley.Road[next] ? kRoadShare : kOffRoadShare);
                    if (total >= spent[next])
                        continue;
                    spent[next] = total;
                    field->Out[next] = field->Out[cell] + there;
                    field->Back[next] = field->Back[cell] + WalkTenths(step.Length, -rise);
                    field->Before[next] = cell;
                    open.emplace(total, next);
                }
            }
            return field;
        }

        std::shared_ptr<const Field> FieldFrom(const Valley& valley, Point root)
        {
            const u64 key = Pack(root);
            std::scoped_lock lock(valley.Mutex);
            if (const auto known = valley.Fields.find(key); known != valley.Fields.end())
                return known->second;
            if (valley.Fields.size() >= kMostFields)
                valley.Fields.clear();
            return valley.Fields.emplace(key, Explore(valley, root)).first->second;
        }

        // The reached cell nearest to a place, or -1. A station can stand on ground too steep
        // to walk up, a step or two from where people do.
        i32 NearestReached(const Field& field, Point place)
        {
            const i32 x = IndexOf(place.X - Places::kStop.X), z = IndexOf(place.Z - Places::kStop.Z);
            i32 best = -1;
            i32 least = std::numeric_limits<i32>::max();
            for (i32 dz = -2; dz <= 2; ++dz)
            {
                for (i32 dx = -2; dx <= 2; ++dx)
                {
                    const i32 cx = x + dx, cz = z + dz;
                    if (cx < 0 || cz < 0 || cx >= kSide || cz >= kSide || field.Out[CellAt(cx, cz)] == kNever)
                        continue;
                    if (const i32 away = Apart(CenterOf(CellAt(cx, cz)), place); away < least)
                    {
                        least = away;
                        best = CellAt(cx, cz);
                    }
                }
            }
            return best;
        }

        bool IsHouse(Point place)
        {
            return std::ranges::any_of(Places::kHouses, [&](const Places::House& house)
                                       { return house.At == place; });
        }

        // Which end of a way its field starts at: the stop, whose field every world has;
        // else the end that is not a house of the village, so sixteen houses share one.
        bool StartsAtFrom(Point from, Point to)
        {
            if (from == Places::kStop || to == Places::kStop)
                return from == Places::kStop;
            return IsHouse(to);
        }
    } // namespace

    std::shared_ptr<const Valley> ReadValley(const HeightAt& height)
    {
        auto valley = std::make_shared<Valley>();
        constexpr i32 cells = kSide * kSide;
        valley->Heights.Init(kNoGround, cells);
        valley->Road.Init(0, cells);
        for (i32 cell = 0; cell < cells; ++cell)
        {
            const Point at = CenterOf(cell);
            const auto ground = height({ static_cast<f32>(at.X) * 0.01f, static_cast<f32>(at.Z) * 0.01f });
            if (ground && std::isfinite(*ground) && std::abs(*ground) < 10'000.0f)
                valley->Heights[cell] = static_cast<i32>(std::lround(static_cast<f64>(*ground) * 100.0));
        }
        for (sizet i = 1; i < Places::kRoad.size(); ++i)
        {
            const Point a = Places::kRoad[i - 1], b = Places::kRoad[i];
            const auto index = [](i32 value, i32 stop, i32 margin)
            { return std::clamp(IndexOf(value + margin - stop), 0, kSide - 1); };
            const i32 x0 = index(std::min(a.X, b.X), Places::kStop.X, -kRoadCells), x1 = index(std::max(a.X, b.X), Places::kStop.X, kRoadCells);
            const i32 z0 = index(std::min(a.Z, b.Z), Places::kStop.Z, -kRoadCells), z1 = index(std::max(a.Z, b.Z), Places::kStop.Z, kRoadCells);
            for (i32 z = z0; z <= z1; ++z)
            {
                for (i32 x = x0; x <= x1; ++x)
                {
                    if (SquaredToSegment(CenterOf(CellAt(x, z)), a, b) <= static_cast<f64>(kRoadCells) * kRoadCells)
                        valley->Road[CellAt(x, z)] = 1;
                }
            }
        }
        if (valley->Heights[CellAt(kReach, kReach)] == kNoGround)
            return nullptr;
        valley->Readable = true;
        return valley;
    }

    namespace
    {
        // `again`: somebody asks once more if it cannot be read now.
        void Read(const Scene& scene, KestrelConstructionComponent& site, bool again)
        {
            if ((site.Walks && !site.Walks->Refused) || site.Parcel != FirstDescent::kParcel || !site.TerrainFingerprint)
                return;
            std::shared_ptr<const Valley> read;
            const auto verdict = Construction::WithAuthoredHeights(scene, site, [&](const Construction::GroundHeightQuery& height)
                                                                   { read = ReadValley(height); });
            // Said once.
            if (!read && (again || site.Walks))
                return;
            if (!read)
            {
                OLO_ERROR("[Kestrel.Arrival] The valley's ground cannot be read ({}): no guests can walk to a lift.",
                          verdict.Accepted ? "there is none at the coach stop" : verdict.Reason);
                // Without ground at the stop it stays without guests. A read that was refused can go well later.
                auto none = std::make_shared<Valley>();
                none->Refused = !verdict.Accepted;
                read = std::move(none);
            }
            site.Walks = std::move(read);
        }
    } // namespace

    void Prepare(const Scene& scene, KestrelConstructionComponent& site)
    {
        Read(scene, site, false);
    }

    void PrepareIfReadable(Scene& scene)
    {
        if (auto* site = const_cast<KestrelConstructionComponent*>(Construction::Find(std::as_const(scene))))
            Read(scene, *site, true);
    }

    void Prepare(Scene& scene)
    {
        if (auto* site = const_cast<KestrelConstructionComponent*>(Construction::Find(std::as_const(scene))))
            Prepare(scene, *site);
    }

    const Valley* Of(const KestrelConstructionComponent* site)
    {
        return site && site->Walks && site->Walks->Readable ? site->Walks.get() : nullptr;
    }

    const Valley* Of(const Scene& scene)
    {
        return Of(Construction::Find(scene));
    }

    std::optional<u32> WalkSeconds(const Valley& valley, Point from, Point to)
    {
        const bool forward = StartsAtFrom(from, to);
        const Point other = forward ? to : from;
        const auto field = FieldFrom(valley, forward ? from : to);
        const i32 cell = NearestReached(*field, other);
        if (cell < 0)
            return std::nullopt;
        const u32 tenths = (forward ? field->Out : field->Back)[cell] + WalkTenths(Apart(CenterOf(cell), other), 0);
        return std::max(1u, (tenths + 9) / 10);
    }

    void Way(const Valley& valley, Point from, Point to, TArray<Point>& out)
    {
        out.Reset();
        const bool forward = StartsAtFrom(from, to);
        const Point root = forward ? from : to;
        const Point other = forward ? to : from;
        const auto field = FieldFrom(valley, root);
        i32 cell = NearestReached(*field, other);
        if (cell < 0)
            return;
        // From the far end back to the root; cells beside an end would only make a kink.
        out.Add(other);
        for (; cell >= 0; cell = field->Before[cell])
        {
            const Point at = CenterOf(cell);
            if (Apart(at, other) >= kStepCm && Apart(at, root) >= kStepCm)
                out.Add(at);
        }
        out.Add(root);
        if (forward)
            std::reverse(out.GetData(), out.GetData() + out.Num());
    }

    bool OnFoot(const Valley& valley, const PisteNetwork::Network& network, const PisteNetwork::Node& node)
    {
        if (node.Kind != PisteNetwork::NodeKind::Access && !FirstDescent::IsValleyStation(network, node))
            return false;
        const auto seconds = WalkSeconds(valley, Places::kStop, node.Position);
        return seconds && *seconds <= Tuning::kWalkLimitSeconds;
    }

    std::optional<Point> OfficeOnTheWay(const Scene& scene, const Valley& valley, Point from, Point station)
    {
        const auto* site = Construction::Find(scene);
        const auto straight = WalkSeconds(valley, from, station);
        if (!site || !straight)
            return std::nullopt;
        std::optional<Point> best;
        u32 least = *straight + Tuning::kDetourSeconds;
        for (const auto& record : site->Records)
        {
            if (!record.Present || record.Kind != Construction::Kind::Building || record.Definition.ToView() != kTicketOffice)
                continue;
            const auto gate = Construction::QueryAvailability(scene, record.Id);
            if (!gate || !gate->AcceptsOrdinaryGuests())
                continue;
            // One door: on the side of the coach stop at default heading, or on the rotated front (+Z) face when turned.
            const f64 x = record.Center.x * 100.0, z = record.Center.z * 100.0;
            Point door;
            if (!OloEngine::Math::BitwiseEqual(record.TargetHeight, 0.0f))
            {
                const f64 reach = 50.0 * record.Size.z + 150.0;
                const f64 h = static_cast<f64>(record.TargetHeight);
                door = { static_cast<i32>(std::lround(x + std::sin(h) * reach)), static_cast<i32>(std::lround(z + std::cos(h) * reach)) };
            }
            else
            {
                const f64 dx = Places::kStop.X - x, dz = Places::kStop.Z - z;
                const f64 away = std::sqrt(dx * dx + dz * dz);
                const f64 reach = 50.0 * std::max(record.Size.x, record.Size.z) + 150.0;
                const f64 share = away > reach ? reach / away : 0.0;
                door = { static_cast<i32>(std::lround(x + dx * share)), static_cast<i32>(std::lround(z + dz * share)) };
            }
            const auto there = WalkSeconds(valley, from, door);
            const auto on = there && *there <= least ? WalkSeconds(valley, door, station) : std::nullopt;
            if (on && *there + *on <= least && (!best || *there + *on < least))
            {
                least = *there + *on;
                best = door;
            }
        }
        return best;
    }

    u32 SledSeconds(Point from, Point station)
    {
        // Half a minute at least: to lay the guest on it and to help it up again.
        return 30 + static_cast<u32>(Apart(from, station)) / Tuning::kSledSpeed;
    }

    void ForEachOpening(const std::function<void(std::span<const glm::vec2> line, f32 halfWidth)>& visit)
    {
        const auto metres = [](Point point)
        { return glm::vec2(static_cast<f32>(point.X), static_cast<f32>(point.Z)) * 0.01f; };
        // A corridor needs two points: a disc is one a metre long.
        const auto disc = [&](Point point, f32 radius)
        {
            const std::array line{ metres(point) - glm::vec2(0.5f, 0.0f), metres(point) + glm::vec2(0.5f, 0.0f) };
            visit(line, radius);
        };
        std::array<glm::vec2, Places::kRoad.size()> road{};
        for (sizet i = 0; i < road.size(); ++i)
            road[i] = metres(Places::kRoad[i]);
        visit(road, kRoadReach + 2.5f);
        disc(Places::kStop, kStopReach + 4.0f);
        // The village stands in a meadow of its own: open along its road, round its houses, and from
        // each of them towards the place a new game begins at, as far as a tree could hide it from there.
        constexpr f32 kInSight = 60.0f;
        const auto first = std::ranges::find_if(Places::kRoad, [](Point point)
                                                { return point.X < Places::kHouses[0].At.X + 4'000; });
        const std::span<const glm::vec2> street(road.begin() + (first - Places::kRoad.begin()), road.end());
        visit(street, 16.0f);
        const auto seen = [&](Point point, f32 radius)
        {
            const glm::vec2 at = metres(point), start(FirstDescent::kOverlook.x, FirstDescent::kOverlook.z);
            visit(std::array{ at, at + kInSight * glm::normalize(start - at) }, radius);
        };
        for (const auto& house : Places::kHouses)
            seen(house.At, kHouseReach + 9.0f);
        seen(Places::kChurch.At, kChurchReach + 14.0f);
    }

    bool Blocks(glm::vec2 center, glm::vec2 size)
    {
        const f32 half = 0.5f * glm::length(size); // its corners too
        const Point at{ static_cast<i32>(std::lround(center.x * 100.0f)), static_cast<i32>(std::lround(center.y * 100.0f)) };
        const auto within = [&](f64 squared, f32 reach)
        { return squared < static_cast<f64>((half + reach) * 100.0f) * ((half + reach) * 100.0f); };
        if (within(SquaredToSegment(at, Places::kStop, Places::kStop), kStopReach))
            return true;
        for (const auto& house : Places::kHouses)
        {
            if (within(SquaredToSegment(at, house.At, house.At), kHouseReach))
                return true;
        }
        if (within(SquaredToSegment(at, Places::kChurch.At, Places::kChurch.At), kChurchReach))
            return true;
        for (sizet i = 1; i < Places::kRoad.size(); ++i)
        {
            if (within(SquaredToSegment(at, Places::kRoad[i - 1], Places::kRoad[i]), kRoadReach))
                return true;
        }
        return false;
    }
} // namespace Kestrel::Arrival
