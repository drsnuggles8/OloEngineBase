#include "OloEnginePCH.h"

#include "Kestrel/Presentation/GuestFlow.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Economy/KestrelEconomyComponent.h"
#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/OverlayPlacement.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Kestrel::GuestFlow
{
    using namespace OloEngine;

    namespace
    {
        // Ground metres per field cell, and the field's limits: 4 m draws an arrow's
        // stroke; past 2560 cells (a parcel over 10 km) the cells grow instead, because
        // this overlay redraws while guests move.
        constexpr f32 kMetresPerCell = 4.0f;
        constexpr f32 kMinCells = 512.0f;
        constexpr f32 kMaxCells = 2560.0f;

        // Plan metres. A run is drawn at its own width, but never too thin to see from
        // strategy distance.
        constexpr f32 kMinRunHalfWidth = 14.0f;
        constexpr f32 kLiftHalfWidth = 14.0f;
        constexpr f32 kArrowStroke = 3.5f;
        constexpr std::array<f32, 4> kArrowSpacing{ 0.0f, 240.0f, 120.0f, 60.0f };
        constexpr f32 kQueueRadius = 14.0f;
        constexpr f32 kQueueRadiusStep = 6.0f;

        // Legend order: Crowding first, by value.
        constexpr u8 kQueueShort = 4;
        constexpr u8 kQueueLong = 5;
        constexpr u8 kArrow = 6;

        f32 QueueMarkRadius(u32 waiting)
        {
            return kQueueRadius + kQueueRadiusStep * static_cast<f32>(QueueLevel(waiting));
        }

        glm::vec2 Metres(PisteNetwork::Point point)
        {
            return { static_cast<f32>(point.X) * 0.01f, static_cast<f32>(point.Z) * 0.01f };
        }

        struct PlanPoint
        {
            glm::vec2 At{ 0.0f };
            f32 HalfWidth = 0.0f;
        };

        // A run's centre line and widths with the samples a straight strip already covers left
        // out: the trail tool samples every five metres, and each sample costs a placement.
        TArray<PlanPoint> CentreLine(const PisteNetwork::Corridor& corridor)
        {
            constexpr f32 kLongest = 100.0f;
            constexpr f32 kTolerance = 0.5f; // metres, of the line and of its half width
            TArray<PlanPoint> points;
            const auto& samples = corridor.Samples;
            const auto pointOf = [&](i32 i)
            { return PlanPoint{ Metres(samples[i].Position), std::max(static_cast<f32>(samples[i].Width) * 0.005f, kMinRunHalfWidth) }; };
            // Whether the strip from sample `from` to sample `to` covers every one between them, as
            // wide as each is.
            const auto covers = [&](i32 from, i32 to)
            {
                const PlanPoint first = pointOf(from), last = pointOf(to);
                const glm::vec2 along = last.At - first.At;
                const f32 length = glm::length(along);
                if (!(length > 0.0f) || length >= kLongest)
                    return false;
                for (i32 i = from + 1; i < to; ++i)
                {
                    const PlanPoint point = pointOf(i);
                    const f32 t = glm::dot(point.At - first.At, along) / (length * length);
                    if (t < 0.0f || t > 1.0f || glm::length(point.At - first.At - along * t) >= kTolerance ||
                        std::abs(point.HalfWidth - std::lerp(first.HalfWidth, last.HalfWidth, t)) >= kTolerance)
                        return false;
                }
                return true;
            };
            i32 kept = 0;
            for (i32 i = 0; i < samples.Num(); ++i)
            {
                if (i > 0 && i + 1 < samples.Num() && covers(kept, i + 1))
                    continue;
                points.Add(pointOf(i));
                kept = i;
            }
            return points;
        }

        // The straight line from a lift's bottom station to its top, if the network has both.
        bool LiftLine(const PisteNetwork::Network& network, u64 lift, glm::vec2& bottom, glm::vec2& top)
        {
            const auto segment = network.GetGraph().Segments.find(lift);
            if (segment == network.GetGraph().Segments.end())
                return false;
            const auto from = network.GetNodes().find(segment->second.From);
            const auto to = network.GetNodes().find(segment->second.To);
            if (from == network.GetNodes().end() || to == network.GetNodes().end())
                return false;
            bottom = Metres(from->second.Position);
            top = Metres(to->second.Position);
            return true;
        }

        f32 DistanceTo(glm::vec2 point, glm::vec2 from, glm::vec2 to, f32& t)
        {
            const glm::vec2 along = to - from;
            const f32 lengthSquared = glm::dot(along, along);
            t = lengthSquared > 0.0f ? std::clamp(glm::dot(point - from, along) / lengthSquared, 0.0f, 1.0f) : 0.0f;
            return glm::length(point - from - along * t);
        }

        class Painter
        {
          public:
            Painter(Overlays::PlanPlacement& placement, TerrainOverlayField& field) : m_Placement(placement), m_Field(field) {}

            void Strip(const PlanPoint& from, const PlanPoint& to, u8 classIndex)
            {
                m_Measured &= m_Placement.Paint(m_Field, m_Placement.CellOf(from.At), m_Placement.CellOf(to.At), from.HalfWidth, to.HalfWidth, classIndex);
            }

            // In short pieces: a strip visits every cell of its bounding box, and a long
            // diagonal one is almost all box.
            void Line(const TArray<PlanPoint>& points, u8 classIndex)
            {
                constexpr f32 kPiece = 100.0f;
                for (i32 i = 0; i + 1 < points.Num(); ++i)
                {
                    const PlanPoint &from = points[i], &to = points[i + 1];
                    const f32 pieces = std::max(1.0f, std::ceil(glm::length(to.At - from.At) / kPiece));
                    PlanPoint last = from;
                    for (f32 piece = 1.0f; piece <= pieces; ++piece)
                    {
                        const PlanPoint next{ glm::mix(from.At, to.At, piece / pieces), std::lerp(from.HalfWidth, to.HalfWidth, piece / pieces) };
                        Strip(last, next, classIndex);
                        last = next;
                    }
                }
            }

            // Arrow heads along a line, pointing the way the guests move, evenly spaced
            // and centred on its length, so even a short line with traffic has one.
            void Arrows(const TArray<PlanPoint>& points, f32 spacing)
            {
                f32 length = 0.0f;
                for (i32 i = 0; i + 1 < points.Num(); ++i)
                    length += glm::length(points[i + 1].At - points[i].At);
                if (!(spacing > 0.0f) || !(length > 0.0f))
                    return;
                const f32 count = std::max(1.0f, std::floor(length / spacing));
                f32 next = 0.5f * length / count;
                f32 walked = 0.0f;
                for (i32 i = 0; i + 1 < points.Num(); ++i)
                {
                    const glm::vec2 span = points[i + 1].At - points[i].At;
                    const f32 spanLength = glm::length(span);
                    if (!(spanLength > 0.0f))
                        continue;
                    const glm::vec2 forward = span / spanLength;
                    for (; next < walked + spanLength; next += length / count)
                    {
                        const f32 f = (next - walked) / spanLength;
                        Arrow(points[i].At + span * f, forward, 0.75f * std::lerp(points[i].HalfWidth, points[i + 1].HalfWidth, f));
                    }
                    walked += spanLength;
                }
            }

            void Disc(glm::vec2 centre, f32 radius, u8 classIndex)
            {
                Strip({ centre, radius }, { centre, radius }, classIndex);
            }

            // False when a shape could not be measured on the terrain.
            [[nodiscard]] bool Measured() const
            {
                return m_Measured;
            }

          private:
            void Arrow(glm::vec2 centre, glm::vec2 forward, f32 reach)
            {
                const glm::vec2 across(-forward.y, forward.x);
                const PlanPoint tip{ centre + forward * reach * 0.6f, kArrowStroke };
                for (const f32 side : { -1.0f, 1.0f })
                    Strip({ centre - forward * reach * 0.6f + across * side * reach, kArrowStroke }, tip, kArrow);
            }

            Overlays::PlanPlacement& m_Placement;
            TerrainOverlayField& m_Field;
            bool m_Measured = true;
        };

        // The queue's arrivals and boardings over the last kTrendMinutes, both from the start of a
        // minute: boardings are kept per minute, and a clock tick can end inside one. It is first
        // come, first served: while its front rider is older than that, everyone who joined since
        // still stands in it, and Joined less Boarded is exactly how much the queue grew.
        void ReadTrend(const Lifts::Lift& lift, u64 now, LiftFlow& row)
        {
            const u64 from = (now - std::min<u64>(now, kTrendMinutes * 60)) / 60 * 60;
            row.TrendSeconds = static_cast<u32>(now - from);
            for (i32 i = lift.Queue.Num() - 1; i >= static_cast<i32>(lift.QueueHead) && lift.Queue[i].Since >= from; --i)
                ++row.Joined;
            for (const Lifts::MinuteCount& minute : lift.RecentMinutes)
                row.Boarded += minute.Minute * 60 >= from ? minute.Riders : 0;
        }

        // One operated lift, by the functions its Kestrel.Lifts row is published from.
        LiftFlow ReadRow(const Scene& scene, const Lifts::Lift& lift)
        {
            const Lifts::Status status = Lifts::StatusOf(scene, lift);
            LiftFlow row;
            row.Id = lift.Id;
            row.Type = ContentRef::FromId(lift.Type.ToView()).Value;
            row.Construction = lift.ConstructionObject;
            row.State = status.State;
            row.Cause = status.Cause;
            row.WindKmh = status.WindKmh;
            if (status.Cause == Lifts::StopCause::TemporaryClosure)
            {
                if (const auto record = Construction::QueryAvailability(scene, lift.ConstructionObject))
                    row.Closures = record->Closures;
            }
            row.Waiting = lift.QueueLength();
            row.Skills = lift.Queued;
            row.WaitSeconds = Lifts::QueueWaitSeconds(scene, lift, status);
            ReadTrend(lift, Clock::Now(scene), row);
            row.RatedPerHour = Lifts::RatedPerHour(scene, lift);
            row.ActualPerHour = Lifts::ActualPerHour(lift, Clock::Now(scene));
            row.MissedPercent = Lifts::QueueMissedPercent(scene, lift);
            const auto* economy = Economy::Find(scene);
            if (economy && economy->Ahead.BottleneckLift == lift.Id && (status.State != Lifts::LiftState::Stopped || status.Cause == Lifts::StopCause::AfterHours))
                row.BottleneckSeconds = economy->Ahead.BottleneckWaitSeconds;
            return row;
        }

        // A guest heading for a lift has chosen it and is not in its hands yet.
        bool IsOnItsWay(const Guests::Guest& guest)
        {
            return guest.Target != 0 && guest.Leaving == Guests::Departure::None &&
                   (guest.Act == Guests::Activity::Skiing || guest.Act == Guests::Activity::Deciding);
        }

        // As the lift panel and the feed name it: by construction number, or by type
        // and line for a lift registered without a construction record.
        std::string LiftName(const Scene& scene, const ContentDatabase* content, const LiftFlow& lift)
        {
            if (const auto name = Names::Of(scene, lift.Construction); !name.empty())
                return name;
            const auto* type = content ? content->Find(ContentRef{ lift.Type }) : nullptr;
            const auto name = type ? type->GetString("Name") : std::nullopt;
            return std::format("{} {}", name ? std::string(*name) : std::string("Lift"), lift.Id);
        }

        std::string RunName(const Scene& scene, const PisteNetwork::Network& network, u64 segment)
        {
            for (const auto& [key, piste] : network.GetPistes())
            {
                if (std::ranges::find(piste.Segments, segment) != piste.Segments.end())
                    return Names::Of(scene, piste);
            }
            return "Unnamed run";
        }

        // The longest wait first, then the longest queue: the order the notes name queues in,
        // and which mark is drawn on top.
        bool QueueBefore(const LiftFlow& a, const LiftFlow& b)
        {
            return a.WaitSeconds != b.WaitSeconds ? a.WaitSeconds > b.WaitSeconds : a.Waiting > b.Waiting;
        }

        TArray<LiftFlow> Queues(TArray<LiftFlow> lifts)
        {
            lifts.RemoveAll([](const LiftFlow& lift)
                            { return lift.Waiting == 0; });
            std::ranges::stable_sort(lifts, QueueBefore);
            return lifts;
        }

        std::string QueueLine(const LiftFlow& lift)
        {
            return GuestFlow::QueueLine(lift.Waiting, lift.WaitSeconds, Lifts::ServesQueue(lift.State));
        }

        // A demolished lift keeps its line in the network and its row.
        bool Stands(const LiftFlow& lift)
        {
            return lift.Cause != Lifts::StopCause::NotBuilt;
        }

        // What the arrows on a lift's line stand for.
        u32 LiftRate(const LiftFlow& lift)
        {
            return Lifts::ServesQueue(lift.State) ? lift.ActualPerHour : 0;
        }

        struct Drawn
        {
            const LiftFlow* Lift = nullptr;
            const RunFlow* Run = nullptr;
        };

        // What the picture of `reading` draws at a point, in the order BuildOverlay paints it: a
        // queue's mark over everything, the fullest of the runs that meet there, and a lift's line
        // where it is nearer than that run's centre line. A lift without arrows gives way to any run.
        Drawn DrawnAt(const Scene& scene, const Reading& reading, const glm::vec3& absolute)
        {
            Drawn drawn;
            const auto* network = PisteNetwork::Find(scene);
            if (!network || reading.Network != PisteNetwork::RevisionOf(scene) || !std::isfinite(absolute.x) || !std::isfinite(absolute.z))
                return drawn;
            const glm::vec2 at(absolute.x, absolute.z);
            for (const LiftFlow& lift : reading.Lifts)
            {
                glm::vec2 bottom, top;
                if (lift.Waiting > 0 && LiftLine(*network, lift.Id, bottom, top) && glm::length(at - bottom) <= QueueMarkRadius(lift.Waiting) &&
                    (!drawn.Lift || QueueBefore(lift, *drawn.Lift)))
                    drawn.Lift = &lift;
            }
            if (drawn.Lift)
                return drawn;
            constexpr f32 kFar = std::numeric_limits<f32>::max();
            f32 nearest = kFar;
            f32 t = 0.0f;
            for (const RunFlow& run : reading.Runs)
            {
                if (!run.Open && run.Skiers == 0)
                    continue;
                const TArray<PlanPoint> points = CentreLine(network->GetCorridors().at(run.Segment));
                f32 inside = kFar;
                for (i32 i = 0; i + 1 < points.Num(); ++i)
                {
                    if (const f32 distance = DistanceTo(at, points[i].At, points[i + 1].At, t);
                        distance <= std::lerp(points[i].HalfWidth, points[i + 1].HalfWidth, t))
                        inside = std::min(inside, distance);
                }
                if (!(inside < kFar))
                    continue;
                // Runs in one class look the same where they meet: the nearer one.
                const Crowding crowding = CrowdingOf(run);
                if (const Crowding shown = drawn.Run ? CrowdingOf(*drawn.Run) : crowding;
                    !drawn.Run || crowding > shown || (crowding == shown && inside < nearest))
                {
                    nearest = inside;
                    drawn.Run = &run;
                }
            }
            for (const LiftFlow& lift : reading.Lifts)
            {
                glm::vec2 bottom, top;
                if (!Stands(lift) || (drawn.Run && FlowLevel(LiftRate(lift)) == 0) || !LiftLine(*network, lift.Id, bottom, top))
                    continue;
                if (const f32 distance = DistanceTo(at, bottom, top, t); distance <= kLiftHalfWidth && distance < nearest)
                {
                    nearest = distance;
                    drawn = { &lift, nullptr };
                }
            }
            return drawn;
        }
    } // namespace

    Reading Read(const Scene& scene)
    {
        Reading reading;
        reading.Network = PisteNetwork::RevisionOf(scene);
        if (const auto* lifts = Lifts::Find(scene))
        {
            for (const Lifts::Lift& lift : lifts->Operated)
                reading.Lifts.Add(ReadRow(scene, lift));
        }
        std::unordered_map<u64, u32> liftRow;
        for (i32 i = 0; i < reading.Lifts.Num(); ++i)
            liftRow.emplace(reading.Lifts[i].Id, static_cast<u32>(i));

        std::unordered_map<u64, u32> runRow;
        if (const auto* network = PisteNetwork::Find(scene))
        {
            const auto availability = PisteNetwork::MakeAvailabilitySnapshot(scene, *network);
            const auto open = [&](PisteNetwork::ElementKind kind, u64 id)
            { return availability(kind, id).State == PisteNetwork::Availability::Open; };
            for (const auto& [id, corridor] : network->GetCorridors())
            {
                runRow.emplace(id, static_cast<u32>(reading.Runs.Num()));
                reading.Runs.Add({ id, 0, corridor.Edge.Capacity, 0,
                                   open(PisteNetwork::ElementKind::Segment, id) && open(PisteNetwork::ElementKind::Node, corridor.Edge.From) &&
                                       open(PisteNetwork::ElementKind::Node, corridor.Edge.To) });
            }
        }
        const auto* guests = Guests::Find(scene);
        if (!guests)
            return reading;
        reading.Guests = Guests::CensusOf(*guests).Present;
        // Thousandths of a guest an hour, so many slow skiers do not round to nobody.
        TArray<u64> passing;
        passing.SetNumZeroed(reading.Runs.Num());
        for (const Guests::Guest& guest : guests->Present)
        {
            if (guest.Act == Guests::Activity::Skiing)
            {
                if (const auto run = runRow.find(guest.Where); run != runRow.end())
                {
                    ++reading.Runs[static_cast<i32>(run->second)].Skiers;
                    if (guest.Day.Standing != Guests::Halt::Breather)
                    {
                        const u64 leg = std::max<u64>(guest.WakeAt - std::min(guest.Since, guest.WakeAt), 1);
                        u64 scale = 1'000ull;
                        if (guest.Day.Standing == Guests::Halt::OffLift)
                            scale = Guests::BreatherPermille(guest);
                        else if (guest.Day.Standing == Guests::Halt::AfterBreather)
                            scale = 1'000ull - Guests::BreatherPermille(guest);
                        passing[static_cast<i32>(run->second)] += 3'600ull * scale / leg;
                    }
                }
            }
            if (IsOnItsWay(guest))
            {
                if (const auto lift = liftRow.find(guest.Target); lift != liftRow.end())
                    ++reading.Lifts[static_cast<i32>(lift->second)].OnTheirWay;
            }
        }
        for (i32 i = 0; i < passing.Num(); ++i)
            reading.Runs[i].PerHour = static_cast<u32>(std::min<u64>((passing[i] + 500) / 1'000, std::numeric_limits<u32>::max()));
        return reading;
    }

    LiftFlow ReadQueue(const Scene& scene, const Lifts::Lift& lift)
    {
        return ReadRow(scene, lift);
    }

    std::optional<LiftFlow> ReadLift(const Scene& scene, u64 lift)
    {
        const auto* lifts = Lifts::Find(scene);
        const auto* found = lifts ? Lifts::FindLift(*lifts, lift) : nullptr;
        if (!found)
            return std::nullopt;
        LiftFlow row = ReadRow(scene, *found);
        if (const auto* guests = Guests::Find(scene))
            row.OnTheirWay = static_cast<u32>(std::ranges::count_if(guests->Present, [lift](const Guests::Guest& guest)
                                                                    { return guest.Target == lift && IsOnItsWay(guest); }));
        return row;
    }

    Crowding CrowdingOf(const RunFlow& run)
    {
        if (run.Capacity == 0)
            return Crowding::Quiet;
        if (run.Skiers >= run.Capacity)
            return Crowding::Full;
        const u64 percent = 100ull * run.Skiers / run.Capacity;
        return percent >= kBusyPercent ? Crowding::Busy : percent >= kSomePercent ? Crowding::Some
                                                                                  : Crowding::Quiet;
    }

    u32 FlowLevel(u32 perHour)
    {
        return perHour == 0 ? 0u : perHour < kMediumFlow ? 1u
                               : perHour < kStrongFlow   ? 2u
                                                         : 3u;
    }

    bool WaitsTooLong(const LiftFlow& lift)
    {
        return lift.WaitSeconds > Guests::Tuning::kToleratedWaitSeconds;
    }

    // Doubling from 10 waiting: 1 to 9, 10 to 19, 20 to 39, ... 320 and more.
    u32 QueueLevel(u32 waiting)
    {
        return waiting == 0 ? 0u : std::min(1u + static_cast<u32>(std::bit_width(waiting / 10)), 7u);
    }

    QueueReason ReasonOf(const LiftFlow& lift)
    {
        if (lift.Waiting == 0)
            return QueueReason::None;
        if (lift.State != Lifts::LiftState::Running)
            return QueueReason::NotServing;
        if (!WaitsTooLong(lift))
            return QueueReason::Accepted;
        // A running lift with people waiting fills every seat they can take, so a long wait
        // that is not going away means more riders than seats; missed seats make it worse. A
        // queue that joined whole in these few minutes grew to its long wait in them.
        if (lift.Joined < lift.Waiting && 100ull * lift.Joined < static_cast<u64>(kClearingPercent) * lift.Boarded)
            return QueueReason::Clearing;
        return lift.MissedPercent >= kSlowLoadingPercent ? QueueReason::Loading : QueueReason::Full;
    }

    bool QueueStaysLong(const LiftFlow& lift)
    {
        const QueueReason reason = ReasonOf(lift);
        return reason == QueueReason::Full || reason == QueueReason::Loading;
    }

    bool HeldEverythingUp(const LiftFlow& lift)
    {
        // Closing too: it takes nobody new, while the last riders are still on it.
        return lift.BottleneckSeconds != 0 && lift.State != Lifts::LiftState::Running && lift.Cause == Lifts::StopCause::AfterHours;
    }

    std::string AverageWaitLine(const LiftFlow& lift)
    {
        return std::format("guests waited {} min on average", (lift.BottleneckSeconds + 30) / 60);
    }

    std::string DescribeQueue(const LiftFlow& lift)
    {
        if (HeldEverythingUp(lift))
        {
            const std::string closing = lift.State == Lifts::LiftState::Closing ? Lifts::Describe({ lift.State, lift.Cause }, lift.Closures) + ' ' : std::string();
            return std::format("{}It held everything up today: {}.", closing, AverageWaitLine(lift));
        }
        if (lift.BottleneckSeconds != 0)
        {
            LiftFlow now = lift;
            now.BottleneckSeconds = 0;
            return std::format("{} It holds everything up today: {}.", DescribeQueue(now), AverageWaitLine(lift));
        }
        // Those who joined and have boarded since are not counted, so a queue that joined whole
        // had at least this many.
        const auto trend = [&lift]
        {
            const u32 seconds = lift.TrendSeconds % 60;
            return std::format("{}{} joined in the last {} min{}, {} boarded.", lift.Joined < lift.Waiting ? "" : "at least ", lift.Joined,
                               lift.TrendSeconds / 60, seconds == 0 ? std::string() : std::format(" {} s", seconds), lift.Boarded);
        };
        switch (ReasonOf(lift))
        {
            case QueueReason::None:
                return "Nobody is waiting.";
            case QueueReason::Accepted:
                return std::format("Guests accept a wait of up to {} min.", kToleratedWaitMinutes);
            case QueueReason::Full:
                return std::format("At its limit of {} an hour: {}", lift.RatedPerHour, trend());
            case QueueReason::Loading:
                return std::format("Less skilled riders miss {} % of its seats: {}", lift.MissedPercent, trend());
            case QueueReason::Clearing:
                return "Getting shorter: " + trend();
            case QueueReason::NotServing:
                return Lifts::Describe({ lift.State, lift.Cause, lift.WindKmh }, lift.Closures);
        }
        return {};
    }

    std::string DescribeRemedy(const LiftFlow& lift)
    {
        if (!QueueStaysLong(lift) && lift.BottleneckSeconds == 0)
            return {};
        return lift.MissedPercent >= kSlowLoadingPercent ? "A second lift here, or a type less skilled riders load more easily."
                                                         : "A second lift here, a type that carries more, or a run to another lift.";
    }

    std::string QueueLine(u32 waiting, u32 waitSeconds, bool serving)
    {
        // The view estimates a wait only for a lift that serves its queue.
        return serving ? std::format("{} waiting, {} min", waiting, (waitSeconds + 30) / 60) : std::format("{} waiting", waiting);
    }

    void DescribeOverlay(const Scene& scene, TerrainOverlayLegend& legend, TArray<FString>& notes)
    {
        using Pattern = TerrainOverlayPattern;
        legend.Title = "Guests: crowding and flow";
        legend.Classes.Add({ FString(std::format("Quiet run: under {} % full", kSomePercent)), { 0.10f, 0.55f, 0.42f }, Pattern::Solid });
        legend.Classes.Add({ FString(std::format("{} to {} % full", kSomePercent, kBusyPercent - 1)), { 0.98f, 0.78f, 0.10f }, Pattern::Vertical });
        legend.Classes.Add({ FString(std::format("Busy: {} % full or more", kBusyPercent)), { 0.95f, 0.38f, 0.02f }, Pattern::Diagonal });
        legend.Classes.Add({ "Full: guests avoid it", { 0.72f, 0.02f, 0.05f }, Pattern::CrossHatch });
        legend.Classes.Add({ FString(std::format("Lift queue: up to {} min", kToleratedWaitMinutes)), { 0.05f, 0.28f, 0.85f }, Pattern::Dots });
        legend.Classes.Add({ FString(std::format("Lift queue: over {} min", kToleratedWaitMinutes)), { 0.55f, 0.02f, 0.50f }, Pattern::Horizontal });
        legend.Classes.Add({ "Arrows: the way guests move", { 0.005f, 0.005f, 0.01f }, Pattern::Solid });

        const Reading reading = Read(scene);
        const auto content = Content::ForScene(scene);
        if (reading.Guests == 0)
            notes.Add("No guests on the mountain now.");
        const TArray<LiftFlow> queues = Queues(reading.Lifts);
        constexpr i32 kNamed = 3;
        for (i32 i = 0; i < std::min(queues.Num(), kNamed); ++i)
        {
            const LiftFlow& lift = queues[i];
            std::string note = std::format("{}: {}. {}", LiftName(scene, content.Raw(), lift), QueueLine(lift), DescribeQueue(lift));
            // The longest wait first, and what helps only for it: the notes keep to one page.
            if (const std::string remedy = i == 0 ? DescribeRemedy(lift) : std::string(); !remedy.empty())
                note += " Helps: " + remedy;
            notes.Add(FString(note));
        }
        if (reading.Guests > 0 && queues.IsEmpty())
            notes.Add("No lift has a queue.");
        notes.Add(FString(std::format("Closer arrows, more guests an hour: under {}, under {}, more. A bigger queue mark is a longer queue.", kMediumFlow, kStrongFlow)));
        notes.Add("Point at a run or lift for its numbers.");
    }

    bool BuildOverlay(const Scene& scene, const Reading& reading, TerrainOverlayField& field, u64& terrain, std::string& reason)
    {
        Overlays::ParcelTerrain parcel;
        if (!Overlays::FindParcelTerrain(scene, parcel, reason))
            return false;
        terrain = static_cast<u64>(parcel.Terrain.GetUUID());
        const f32 cells = std::clamp(std::max(parcel.Extent.x, parcel.Extent.y) / kMetresPerCell, kMinCells, kMaxCells);
        const glm::uvec2 size = Overlays::FieldSize(parcel, static_cast<u32>(cells));
        field = TerrainOverlayField::Empty(size.x, size.y);
        const auto* network = PisteNetwork::Find(scene);
        if (!network)
            return true;
        auto placement = Overlays::PlanPlacement::Create(scene, parcel, field, reason);
        if (!placement)
            return false;

        Painter paint(*placement, field);
        struct Band
        {
            TArray<PlanPoint> Points;
            Crowding Class = Crowding::Quiet;
            u32 Level = 0;
        };
        std::vector<Band> runs;
        for (const RunFlow& run : reading.Runs)
        {
            // A closed run takes nobody new; the last skiers on one still show.
            if (run.Open || run.Skiers > 0)
                runs.push_back({ CentreLine(network->GetCorridors().at(run.Segment)), CrowdingOf(run), FlowLevel(run.PerHour) });
        }
        // The fullest last, so it shows where runs meet.
        std::ranges::stable_sort(runs, {}, &Band::Class);
        for (const Band& run : runs)
            paint.Line(run.Points, static_cast<u8>(run.Class));
        for (const Band& run : runs)
            paint.Arrows(run.Points, kArrowSpacing[run.Level]);
        for (const LiftFlow& lift : reading.Lifts)
        {
            TArray<PlanPoint> line;
            line.SetNum(2);
            if (!LiftLine(*network, lift.Id, line[0].At, line[1].At))
                continue;
            line[0].HalfWidth = line[1].HalfWidth = kLiftHalfWidth;
            paint.Arrows(line, kArrowSpacing[FlowLevel(LiftRate(lift))]);
        }
        // Queues over everything, the longest wait last.
        const TArray<LiftFlow> queues = Queues(reading.Lifts);
        for (i32 i = queues.Num() - 1; i >= 0; --i)
        {
            glm::vec2 bottom, top;
            if (LiftLine(*network, queues[i].Id, bottom, top))
                paint.Disc(bottom, QueueMarkRadius(queues[i].Waiting), WaitsTooLong(queues[i]) ? kQueueLong : kQueueShort);
        }
        if (!paint.Measured())
        {
            reason = "The guests cannot be drawn: the parcel terrain's scale is too small to measure a run's width.";
            return false;
        }
        if (placement->Unplaced())
        {
            reason = Overlays::kOverhang;
            return false;
        }
        return true;
    }

    void HashOverlay(const Scene& scene, CanonicalHasher& hash)
    {
        hash.WriteU64(PisteNetwork::RevisionOf(scene));
        const Reading reading = Read(scene);
        for (const RunFlow& run : reading.Runs)
        {
            hash.WriteU64(run.Segment);
            hash.WriteBool(run.Open || run.Skiers > 0);
            hash.WriteU32(static_cast<u32>(CrowdingOf(run)));
            hash.WriteU32(FlowLevel(run.PerHour));
        }
        for (const LiftFlow& lift : reading.Lifts)
        {
            hash.WriteU64(lift.Id);
            hash.WriteU32(FlowLevel(LiftRate(lift)));
            hash.WriteU32(QueueLevel(lift.Waiting));
            hash.WriteBool(WaitsTooLong(lift));
        }
    }

    std::string DescribeAt(const Scene& scene, const Reading& picture, const glm::vec3& absolute)
    {
        const Drawn drawn = DrawnAt(scene, picture, absolute);
        if (drawn.Lift)
        {
            const auto lift = ReadLift(scene, drawn.Lift->Id);
            if (!lift || !Stands(*lift))
                return {};
            const auto content = Content::ForScene(scene);
            const std::string first = std::format("{}: {}", LiftName(scene, content.Raw(), *lift), QueueLine(*lift));
            if (!Lifts::ServesQueue(lift->State))
                return first + '\n' + Lifts::Describe({ lift->State, lift->Cause }, lift->Closures);
            return std::format("{}\n{} of {} riders an hour up, {} on their way", first, lift->ActualPerHour, lift->RatedPerHour, lift->OnTheirWay);
        }
        if (drawn.Run)
        {
            const Reading now = Read(scene);
            const auto run = std::ranges::find(now.Runs, drawn.Run->Segment, &RunFlow::Segment);
            if (run == now.Runs.end())
                return {};
            const std::string first = std::format("{}: {} {}", RunName(scene, *PisteNetwork::Find(scene), run->Segment), run->Skiers, run->Skiers == 1 ? "skier" : "skiers");
            if (run->Capacity == 0)
                return std::format("{}\n{} an hour down", first, run->PerHour);
            return std::format("{}\n{} % full, {} an hour down{}", first, 100ull * run->Skiers / run->Capacity, run->PerHour,
                               run->Open ? "" : ", closed");
        }
        return {};
    }

    u64 LiftAt(const Scene& scene, const Reading& picture, const glm::vec3& absolute)
    {
        const Drawn drawn = DrawnAt(scene, picture, absolute);
        const auto lift = drawn.Lift ? ReadLift(scene, drawn.Lift->Id) : std::nullopt;
        return lift && Stands(*lift) ? lift->Id : 0;
    }
} // namespace Kestrel::GuestFlow
