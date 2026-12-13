#include "OloEnginePCH.h"

#include "Kestrel/Lifts/KestrelLiftLine.h"

#include "Kestrel/Content/KestrelContent.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Math/Catenary.h"
#include "OloEngine/Math/PortableMath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <numbers>
#include <unordered_set>

namespace Kestrel::LiftLine
{
    using namespace OloEngine;

    namespace
    {
        constexpr f64 kEpsilon = 1.0e-9;
        // The most span checks one line's search makes before it gives up and says so.
        constexpr u64 kSearchBudget = 400'000;

        using Samples = TArray<TerrainProfile::Sample>;

        f64 Percent(f64 ratio)
        {
            return ratio * 100.0;
        }

        Result Refuse(Refusal kind, std::string reason)
        {
            Result result;
            result.Kind = kind;
            result.Reason = std::move(reason);
            return result;
        }

        f64 TopOf(const Support& support)
        {
            return support.Ground + support.Height;
        }

        // The rope between two supports at distance d: loaded hangs as the
        // catenary, empty is the chord. NaN when the catenary has no solution.
        f64 SpanHeight(const Support& from, const Support& to, f64 catenary, f64 distance, bool loaded)
        {
            const f64 run = to.Distance - from.Distance;
            const f64 start = TopOf(from);
            const f64 rise = TopOf(to) - start;
            if (run <= 0.0)
                return start;
            if (!loaded)
                return start + rise * ((distance - from.Distance) / run);
            const auto span = Catenary::Solve(run, rise, catenary);
            return span ? start + Catenary::HeightAt(*span, distance - from.Distance) : std::numeric_limits<f64>::quiet_NaN();
        }

        // What a span between two supports would do, checked against the type.
        struct SpanCheck
        {
            Refusal Fail = Refusal::None;
            bool TooHigh = false;
            f64 Value = 0.0; // the worst clearance bound or the gradient
            f64 At = 0.0;
        };

        // How far the ground can stand above (Crest) or below (Hollow) the straight
        // line between two consecutive samples. The samples include every crossing
        // of the height field's cell lines (Engineer's `breaks`), so between two of
        // them the bilinear ground along the line is one quadratic, whose largest
        // departure from its chord is its departure at the midpoint: reading the
        // midpoint gives the bound exactly. Without breaks it is a measurement, not
        // a bound.
        struct Interval
        {
            f64 Crest = 0.0;
            f64 Hollow = 0.0;
        };

        // The span check bounds the rope over every interval between two samples,
        // including those next to a support: the loaded rope sits at least as high
        // as the lower end of the interval less its own sag below its chord there
        // (interval² × the catenary's largest curvature on the span / 8), the
        // ground at most as high as the higher end plus the interval's crest. So a
        // span with no sample between its supports is checked too. The empty rope
        // is the straight chord between the supports.
        SpanCheck CheckSpan(const Geometry& geometry, const Samples& samples, const TArray<Interval>& intervals, i32 from, const Support& start,
                            i32 to, const Support& end)
        {
            SpanCheck check;
            const f64 run = end.Distance - start.Distance;
            const auto span = Catenary::Solve(run, TopOf(end) - TopOf(start), geometry.Catenary);
            if (!span)
                return { Refusal::Clearance, false, 0.0, start.Distance };
            // y'' = sqrt(1 + y'²) / a, largest where the rope is steepest: at a support.
            const f64 slope = std::max(std::abs(Catenary::SlopeAt(*span, 0.0)), std::abs(Catenary::SlopeAt(*span, run)));
            const f64 curvature = std::sqrt(1.0 + slope * slope) / geometry.Catenary;
            const auto loadedClearance = [&](i32 k)
            {
                if (k == from)
                    return start.Height;
                if (k == to)
                    return end.Height;
                return TopOf(start) + Catenary::HeightAt(*span, samples[k].Distance - start.Distance) - samples[k].Height;
            };
            const auto emptyClearance = [&](i32 k)
            {
                if (k == from)
                    return start.Height;
                if (k == to)
                    return end.Height;
                const f64 x = samples[k].Distance - start.Distance;
                return TopOf(start) + (TopOf(end) - TopOf(start)) * (x / run) - samples[k].Height;
            };
            f64 least = std::numeric_limits<f64>::infinity();
            f64 leastAt = start.Distance;
            f64 most = -std::numeric_limits<f64>::infinity();
            f64 mostAt = start.Distance;
            f64 loadedHere = loadedClearance(from);
            f64 emptyHere = emptyClearance(from);
            for (i32 k = from; k < to; ++k)
            {
                const f64 loadedNext = loadedClearance(k + 1);
                const f64 emptyNext = emptyClearance(k + 1);
                const f64 step = samples[k + 1].Distance - samples[k].Distance;
                const f64 low = std::min(loadedHere, loadedNext) - intervals[k].Crest - step * step * curvature * 0.125;
                const f64 high = std::max(emptyHere, emptyNext) + intervals[k].Hollow;
                if (low < least)
                {
                    least = low;
                    leastAt = 0.5 * (samples[k].Distance + samples[k + 1].Distance);
                }
                if (high > most)
                {
                    most = high;
                    mostAt = 0.5 * (samples[k].Distance + samples[k + 1].Distance);
                }
                loadedHere = loadedNext;
                emptyHere = emptyNext;
            }
            if (least < geometry.MinClearance - kEpsilon)
                return { Refusal::Clearance, false, least, leastAt };
            if (most > geometry.MaxClearance + kEpsilon)
                return { Refusal::Clearance, true, most, mostAt };
            // Checked after the clearance, so the tower-height search can bisect on
            // the clearance alone: a taller tower can make a span steeper or flatter.
            if (geometry.Aerial)
            {
                const f64 gradient = std::abs(TopOf(end) - TopOf(start)) / run;
                if (gradient > geometry.MaxGradient + kEpsilon)
                    return { Refusal::Gradient, false, gradient, start.Distance };
            }
            return check;
        }

        f64 SegmentDistance(glm::dvec2 point, glm::dvec2 a, glm::dvec2 b)
        {
            const glm::dvec2 ab = b - a;
            const f64 length2 = glm::dot(ab, ab);
            const f64 t = length2 > 0.0 ? std::clamp(glm::dot(point - a, ab) / length2, 0.0, 1.0) : 0.0;
            return glm::length(point - (a + ab * t));
        }

        f64 Cross(glm::dvec2 a, glm::dvec2 b)
        {
            return a.x * b.y - a.y * b.x;
        }

        // Whether the open segments ab and cd cross: each one's ends lie strictly on
        // opposite sides of the other. Touching or collinear segments do not cross;
        // their distance is then measured from the ends.
        bool SegmentsIntersect(glm::dvec2 a, glm::dvec2 b, glm::dvec2 c, glm::dvec2 d)
        {
            const auto opposite = [](f64 p, f64 q)
            { return (p > 0.0 && q < 0.0) || (p < 0.0 && q > 0.0); };
            return opposite(Cross(b - a, c - a), Cross(b - a, d - a)) && opposite(Cross(d - c, a - c), Cross(d - c, b - c));
        }

        f64 SegmentsDistance(glm::dvec2 a, glm::dvec2 b, glm::dvec2 c, glm::dvec2 d)
        {
            if (SegmentsIntersect(a, b, c, d))
                return 0.0;
            return std::min({ SegmentDistance(a, c, d), SegmentDistance(b, c, d), SegmentDistance(c, a, b), SegmentDistance(d, a, b) });
        }

        // The steepest the loaded rope runs in the span holding `distance`, as a
        // curvature bound: y'' = sqrt(1 + y'²) / a, largest at a support.
        f64 RopeCurvature(const Layout& line, const Geometry& type, f64 distance)
        {
            for (i32 i = 1; i < line.Supports.Num(); ++i)
            {
                if (distance > line.Supports[i].Distance && i + 1 < line.Supports.Num())
                    continue;
                const Support& from = line.Supports[i - 1];
                const Support& to = line.Supports[i];
                const auto span = Catenary::Solve(to.Distance - from.Distance, TopOf(to) - TopOf(from), type.Catenary);
                if (!span)
                    return std::numeric_limits<f64>::infinity();
                const f64 slope = std::max(std::abs(Catenary::SlopeAt(*span, 0.0)), std::abs(Catenary::SlopeAt(*span, span->Horizontal)));
                return std::sqrt(1.0 + slope * slope) / type.Catenary;
            }
            return 0.0;
        }

        // The envelope over the stretch of `line` whose band overlaps `other`'s,
        // bounded between samples kCrossingStep apart: the loaded rope sags below
        // its chord there by at most step² × curvature / 8; a surface lift's
        // riders follow the ground, which can rise above the straight line between
        // two samples by its midpoint departure (one quadratic between close
        // samples of a bilinear field); the empty rope is straight there (no
        // tower or station lies in the band: those are refused first).
        struct Overlap
        {
            bool Any = false;
            bool Unreadable = false;
            f64 LowestBottom = std::numeric_limits<f64>::infinity();
            f64 HighestTop = -std::numeric_limits<f64>::infinity();
            f64 RopeSum = 0.0;
            u32 Count = 0;
        };

        constexpr f64 kCrossingStep = 0.5;

        Overlap OverlapOf(const CrossingLine& line, const CrossingLine& other, f64 reach, const TerrainProfile::HeightQuery& ground)
        {
            Overlap overlap;
            const Layout& layout = *line.Line;
            const Geometry& type = *line.Type;
            const auto pieces = static_cast<u32>(std::max(1.0, std::ceil(layout.Horizontal / kCrossingStep)));
            const auto at = [&](u32 i)
            { return i == pieces ? layout.Horizontal : layout.Horizontal * (static_cast<f64>(i) / static_cast<f64>(pieces)); };
            const f64 step = layout.Horizontal / static_cast<f64>(pieces);
            for (u32 i = 0; i <= pieces; ++i)
            {
                const f64 distance = at(i);
                if (SegmentDistance(layout.PointAt(distance), other.Line->Bottom, other.Line->Top) >= reach)
                    continue;
                // This sample and the half steps either side of it.
                const f64 before = std::max(0.0, distance - 0.5 * step);
                const f64 after = std::min(layout.Horizontal, distance + 0.5 * step);
                const auto here = ground(layout.PointAt(distance));
                const auto lowSide = ground(layout.PointAt(before));
                const auto highSide = ground(layout.PointAt(after));
                const auto farLow = ground(layout.PointAt(std::max(0.0, distance - step)));
                const auto farHigh = ground(layout.PointAt(std::min(layout.Horizontal, distance + step)));
                if (!here || !lowSide || !highSide || !farLow || !farHigh)
                {
                    overlap.Unreadable = true;
                    return overlap;
                }
                // The ground's highest over the half steps either side: the higher
                // end of each plus its midpoint departure.
                const f64 crestLow = std::max(*here, *farLow) + std::max(0.0, *lowSide - 0.5 * (*here + *farLow));
                const f64 crestHigh = std::max(*here, *farHigh) + std::max(0.0, *highSide - 0.5 * (*here + *farHigh));
                const f64 groundTop = std::max(crestLow, crestHigh);
                const f64 empty = RopeHeightAt(layout, type, distance, false);
                const f64 loaded = RopeHeightAt(layout, type, distance, true);
                f64 bottom = 0.0;
                f64 topBound = 0.0;
                if (type.Aerial)
                {
                    bottom = loaded - type.CarrierDrop - step * step * RopeCurvature(layout, type, distance) * 0.125;
                    topBound = empty;
                }
                else
                {
                    bottom = *here;
                    topBound = std::max(empty, groundTop + type.CarrierDrop);
                }
                overlap.Any = true;
                overlap.LowestBottom = std::min(overlap.LowestBottom, bottom);
                overlap.HighestTop = std::max(overlap.HighestTop, topBound);
                overlap.RopeSum += loaded;
                ++overlap.Count;
            }
            return overlap;
        }
    } // namespace

    std::string_view RefusalName(Refusal refusal)
    {
        switch (refusal)
        {
            case Refusal::None:
                return "none";
            case Refusal::Shape:
                return "shape";
            case Refusal::Land:
                return "land";
            case Refusal::Gradient:
                return "gradient";
            case Refusal::Span:
                return "span";
            case Refusal::Clearance:
                return "clearance";
            case Refusal::Crossing:
                return "crossing";
            case Refusal::Cost:
                return "cost";
        }
        return "unknown";
    }

    glm::dvec2 Layout::Direction() const
    {
        return Horizontal > 0.0 ? (Top - Bottom) / Horizontal : glm::dvec2(0.0, 1.0);
    }

    glm::dvec2 Layout::PointAt(f64 distance) const
    {
        if (distance >= Horizontal)
            return Top;
        return Bottom + Direction() * distance;
    }

    // Presentation only (a model's facing): never part of a rule, so the C
    // library's atan2 is fine here.
    f64 Layout::Heading() const
    {
        const glm::dvec2 direction = Direction();
        return std::atan2(direction.x, direction.y);
    }

    std::optional<Geometry> GeometryOf(const ContentDefinition& type, std::string* reason)
    {
        const auto fail = [&](std::string why) -> std::optional<Geometry>
        {
            if (reason)
                *reason = std::move(why);
            return std::nullopt;
        };
        if (type.Type.ToView() != Content::kLiftType)
            return fail("The definition is not a lift type.");
        Geometry geometry;
        geometry.Aerial = type.GetString("Kind") == std::optional<std::string_view>("Aerial");
        geometry.Name = FString(type.GetString("Name").value_or(type.Id.ToView()));
        struct Field
        {
            std::string_view Name;
            f64* Target;
            f64 Scale;
        };
        const std::array<Field, 14> fields{ {
            { "MaxGradientPercent", &geometry.MaxGradient, 0.01 },
            { "MinSpanMetres", &geometry.MinSpan, 1.0 },
            { "MaxSpanMetres", &geometry.MaxSpan, 1.0 },
            { "StationRopeHeightMetres", &geometry.StationRopeHeight, 1.0 },
            { "MinTowerHeightMetres", &geometry.MinTowerHeight, 1.0 },
            { "MaxTowerHeightMetres", &geometry.MaxTowerHeight, 1.0 },
            { "MinRopeClearanceMetres", &geometry.MinClearance, 1.0 },
            { "MaxRopeClearanceMetres", &geometry.MaxClearance, 1.0 },
            { "CatenaryMetres", &geometry.Catenary, 1.0 },
            { "CarrierDropMetres", &geometry.CarrierDrop, 1.0 },
            { "SwingDegrees", &geometry.SwingRadians, std::numbers::pi / 180.0 },
            { "CrossingClearanceMetres", &geometry.CrossingClearance, 1.0 },
            { "MaxTowerSlopePercent", &geometry.MaxTowerSlope, 0.01 },
            { "CorridorHalfWidthMetres", &geometry.CorridorHalfWidth, 1.0 },
        } };
        for (const Field& field : fields)
        {
            const auto value = type.GetNumber(field.Name);
            if (!value || !std::isfinite(*value))
                return fail(std::format("The lift type {} has no {}.", type.Id.ToView(), field.Name));
            *field.Target = *value * field.Scale;
        }
        const auto towerCost = type.GetInteger("CostPerTower");
        if (!towerCost)
            return fail(std::format("The lift type {} has no CostPerTower.", type.Id.ToView()));
        geometry.CostPerTower = *towerCost;
        if (geometry.MinSpan > geometry.MaxSpan)
            return fail(std::format("The lift type {}'s shortest span is longer than its longest.", type.Id.ToView()));
        if (geometry.MinTowerHeight > geometry.MaxTowerHeight)
            return fail(std::format("The lift type {}'s lowest tower is taller than its tallest.", type.Id.ToView()));
        if (geometry.MinClearance >= geometry.MaxClearance || geometry.StationRopeHeight < geometry.MinClearance ||
            geometry.StationRopeHeight > geometry.MaxClearance)
            return fail(std::format("The lift type {}'s station rope height lies outside its rope clearance range.", type.Id.ToView()));
        return geometry;
    }

    Result Engineer(const Geometry& geometry, std::span<const glm::vec2> points, f64 margin, const TerrainProfile::HeightQuery& ground,
                    const Blocked& blocked, const Breaks& breaks)
    {
        const std::string_view name = geometry.Name.ToView();
        if (points.size() < 2 || !std::isfinite(margin) || margin < 0.0 || margin > kMaxClearanceMargin)
            return Refuse(Refusal::Shape, "A lift line runs from a bottom station to a top station.");
        const glm::dvec2 bottom(points.front());
        const glm::dvec2 top(points.back());
        const f64 horizontal = glm::length(top - bottom);
        if (!std::isfinite(horizontal) || horizontal > kMaxLineMetres)
            return Refuse(Refusal::Shape, std::format("A lift line is at most {:.0f} km long.", kMaxLineMetres / 1000.0));
        if (horizontal < geometry.MinSpan)
            return Refuse(Refusal::Shape, std::format("A {} line is at least {:.0f} m long.", name, geometry.MinSpan));
        const glm::dvec2 direction = (top - bottom) / horizontal;

        // The pinned towers: on the line, in order from the bottom station.
        TArray<f64> pinned;
        for (sizet i = 1; i + 1 < points.size(); ++i)
        {
            const glm::dvec2 offset = glm::dvec2(points[i]) - bottom;
            const f64 along = glm::dot(offset, direction);
            const f64 lateral = std::abs(Cross(direction, offset));
            if (lateral > kPinnedLateralTolerance || along <= 0.0 || along >= horizontal)
                return Refuse(Refusal::Shape, "A pinned tower must stand on the line between the two stations.");
            if (!pinned.IsEmpty() && along <= pinned.Last())
                return Refuse(Refusal::Shape, "Pinned towers are listed in order from the bottom station to the top.");
            pinned.Add(along);
        }

        // The ground every kProfileStep metres, at every crossing of the height
        // field's cell lines and at every pinned tower.
        TArray<f64> extra = pinned;
        if (breaks)
            breaks(bottom, top, extra);
        const std::array<glm::dvec2, 2> ends{ bottom, top };
        const auto profile = TerrainProfile::SampleLine(ends, kProfileStep, ground, 1u << 20, std::span(extra.GetData(), static_cast<sizet>(extra.Num())));
        if (!profile)
            return Refuse(Refusal::Shape, "The lift line could not be measured.");
        if (!profile->IsComplete())
            return Refuse(Refusal::Land, std::format("The line leaves the buildable ground {:.0f} m from the bottom station.", *profile->MissingAt));
        const Samples& samples = profile->Samples;
        const i32 last = samples.Num() - 1;
        const f64 rise = samples[last].Height - samples[0].Height;
        if (rise < 0.0)
            return Refuse(Refusal::Gradient, "The top station must not be lower than the bottom station: a lift carries its riders uphill.");
        const f64 length = std::sqrt(horizontal * horizontal + rise * rise);
        if (std::llround(length) > static_cast<long long>(kMaxLineMetres))
            return Refuse(Refusal::Shape, std::format("A lift line is at most {:.0f} km long on the ground.", kMaxLineMetres / 1000.0));

        // The gradient: the ground under a surface lift's riders, or an aerial
        // lift's line from station to station (each span is checked below).
        const std::span sampleSpan(samples.GetData(), static_cast<sizet>(samples.Num()));
        if (!geometry.Aerial)
        {
            const auto steepest = TerrainProfile::SteepestGradient(sampleSpan, kGradientBaseline);
            if (steepest.Gradient > geometry.MaxGradient + kEpsilon)
                return Refuse(Refusal::Gradient, std::format("The ground is {:.0f} % steep {:.0f} m from the bottom station; a {} takes at most {:.0f} %.",
                                                             Percent(steepest.Gradient), steepest.Distance, name, Percent(geometry.MaxGradient)));
        }
        else if (rise / horizontal > geometry.MaxGradient + kEpsilon)
            return Refuse(Refusal::Gradient, std::format("The line climbs {:.0f} % from station to station; a {} takes at most {:.0f} %.",
                                                         Percent(rise / horizontal), name, Percent(geometry.MaxGradient)));

        // The ground's bend between each two samples, from its midpoint.
        TArray<Interval> intervals;
        intervals.Init(Interval{}, std::max(0, last));
        for (i32 k = 0; k < last; ++k)
        {
            const auto middle = ground(0.5 * (samples[k].Position + samples[k + 1].Position));
            if (!middle || !std::isfinite(*middle))
                return Refuse(Refusal::Land, std::format("The line leaves the buildable ground {:.0f} m from the bottom station.", samples[k].Distance));
            const f64 departure = *middle - 0.5 * (samples[k].Height + samples[k + 1].Height);
            intervals[k] = { std::max(0.0, departure), std::max(0.0, -departure) };
        }

        // Where a tower may stand: ground no steeper than the type allows over
        // 5 m either side, and not under another lift.
        const auto slopeAt = [&](i32 i)
        {
            i32 a = i;
            while (a > 0 && samples[i].Distance - samples[a].Distance < 5.0)
                --a;
            i32 b = i;
            while (b < last && samples[b].Distance - samples[i].Distance < 5.0)
                ++b;
            const f64 run = samples[b].Distance - samples[a].Distance;
            return run > 0.0 ? std::abs(samples[b].Height - samples[a].Height) / run : 0.0;
        };
        TArray<bool> standable;
        standable.Init(false, samples.Num());
        for (i32 i = 1; i < last; ++i)
            standable[i] = slopeAt(i) <= geometry.MaxTowerSlope + kEpsilon && !(blocked && blocked(samples[i].Position));

        // Each pinned tower stands on its own sample.
        TArray<i32> pinnedSamples;
        for (const f64 along : pinned)
        {
            i32 sample = 1;
            for (i32 k = 1; k < last; ++k)
            {
                if (std::abs(samples[k].Distance - along) < std::abs(samples[sample].Distance - along))
                    sample = k;
            }
            if (last < 2 || (!pinnedSamples.IsEmpty() && sample <= pinnedSamples.Last()))
                return Refuse(Refusal::Shape, std::format("Pinned towers stand at least {:.0f} m apart.", geometry.MinSpan));
            if (!standable[sample])
                return Refuse(Refusal::Span, std::format("A tower cannot stand {:.0f} m along the line: the ground is {:.0f} % steep there, or "
                                                         "another lift runs over it.",
                                                         samples[sample].Distance, Percent(slopeAt(sample))));
            pinnedSamples.Add(sample);
        }

        // Tower heights from the lowest (raised by the player's margin) up, in
        // fixed steps, never above the type's tallest tower or its highest rope.
        // A line that needs no tower is not refused for a margin it cannot use.
        const f64 lowest = geometry.MinTowerHeight + margin;
        const f64 tallest = std::min(geometry.MaxTowerHeight, geometry.MaxClearance);
        const auto steps = tallest >= lowest ? static_cast<i32>(std::floor((tallest - lowest) / kTowerHeightStep + kEpsilon)) : -1;

        // A depth-first search over the supports: from each support the farthest
        // workable next one first (the greedy layout is the first path tried),
        // then nearer ones, remembering the supports from which no way on exists.
        struct Search
        {
            const Geometry& Type;
            const Samples& Ground;
            const TArray<Interval>& Bends;
            const TArray<bool>& Standable;
            const TArray<i32>& Pins;
            i32 Last;
            f64 Lowest;
            i32 Steps;
            TArray<Support> Path;
            std::unordered_set<u64> DeadEnds;
            u64 Checks = 0;
            bool Exhausted = false;
            // The dead end farthest along the line, and why: what the refusal names.
            f64 DeepestAt = -1.0;
            bool DeepestEvaluated = false;
            SpanCheck DeepestCheck;
            f64 DeepestFrom = 0.0;
            f64 DeepestLimit = 0.0;

            SpanCheck Check(i32 from, const Support& start, i32 to, const Support& end)
            {
                ++Checks;
                if (Checks > kSearchBudget)
                    Exhausted = true;
                return CheckSpan(Type, Ground, Bends, from, start, to, end);
            }

            // The next support at sample j: a station, or the lowest tower that
            // keeps the clearance (bisection), climbing for an aerial gradient.
            std::optional<Support> End(i32 from, const Support& start, i32 j, bool fixed, bool pinnedHere, SpanCheck& failure)
            {
                Support end{ Ground[j].Distance, Ground[j].Height, Type.StationRopeHeight, fixed && pinnedHere };
                if (j == Last)
                {
                    failure = Check(from, start, j, end);
                    return failure.Fail == Refusal::None ? std::optional(end) : std::nullopt;
                }
                if (Steps < 0)
                {
                    failure = { Refusal::Clearance, false, 0.0, Ground[j].Distance };
                    return std::nullopt;
                }
                const auto withHeight = [&](i32 step)
                {
                    end.Height = Lowest + kTowerHeightStep * static_cast<f64>(step);
                    return Check(from, start, j, end);
                };
                SpanCheck check = withHeight(Steps);
                if (check.Fail == Refusal::Clearance && !check.TooHigh)
                {
                    failure = check;
                    return std::nullopt;
                }
                i32 low = 0;
                i32 high = Steps;
                while (low < high)
                {
                    const i32 middle = (low + high) / 2;
                    const SpanCheck probe = withHeight(middle);
                    if (probe.Fail == Refusal::Clearance && !probe.TooHigh)
                        low = middle + 1;
                    else
                        high = middle;
                }
                for (i32 step = low; step <= Steps; ++step)
                {
                    check = withHeight(step);
                    if (check.Fail != Refusal::Gradient)
                        break;
                }
                failure = check;
                return check.Fail == Refusal::None ? std::optional(end) : std::nullopt;
            }

            bool From(i32 current, const Support& start, i32 nextPin)
            {
                if (current == Last)
                    return true;
                if (Exhausted)
                    return false;
                const u64 key = (static_cast<u64>(current) << 32) | (static_cast<u64>(nextPin) << 16) |
                                static_cast<u64>(std::llround(start.Height / kTowerHeightStep) & 0xFFFF);
                if (DeadEnds.contains(key))
                    return false;
                const bool toPin = nextPin < Pins.Num();
                const i32 limit = toPin ? Pins[nextPin] : Last;
                const f64 limitDistance = Ground[limit].Distance;
                i32 farthest = current;
                while (farthest < limit && Ground[farthest + 1].Distance - start.Distance <= Type.MaxSpan + kEpsilon)
                    ++farthest;
                bool evaluated = false;
                SpanCheck nearest;
                for (i32 j = farthest; j > current && !Exhausted; --j)
                {
                    if (Ground[j].Distance - start.Distance < Type.MinSpan - kEpsilon)
                        break;
                    const bool fixed = j == limit;
                    if (!fixed && (limitDistance - Ground[j].Distance < Type.MinSpan - kEpsilon || !Standable[j]))
                        continue;
                    evaluated = true;
                    SpanCheck failure;
                    const auto end = End(current, start, j, fixed, toPin, failure);
                    if (!end)
                    {
                        nearest = failure;
                        continue;
                    }
                    Path.Add(*end);
                    if (From(j, *end, nextPin + (fixed && toPin ? 1 : 0)))
                        return true;
                    Path.Pop();
                }
                if (start.Distance > DeepestAt)
                {
                    DeepestAt = start.Distance;
                    DeepestEvaluated = evaluated;
                    DeepestCheck = nearest;
                    DeepestFrom = start.Distance;
                    DeepestLimit = limitDistance;
                }
                DeadEnds.insert(key);
                return false;
            }
        };

        Search search{ geometry, samples, intervals, standable, pinnedSamples, last, lowest, steps };
        const Support first{ 0.0, samples[0].Height, geometry.StationRopeHeight, false };
        search.Path.Add(first);
        if (!search.From(0, first, 0))
        {
            if (search.Exhausted)
                return Refuse(Refusal::Span, std::format("The engineering found no layout for this {} within its search budget: shorten the line or "
                                                         "pin towers.",
                                                         name));
            if (steps < 0)
                return Refuse(Refusal::Clearance, std::format("A {}'s towers stand at most {:.1f} m tall: they cannot be raised {:.1f} m.", name,
                                                              tallest, margin));
            if (search.DeepestLimit - search.DeepestFrom < geometry.MinSpan - kEpsilon)
                return Refuse(Refusal::Shape, std::format("Pinned towers and stations stand at least {:.0f} m apart.", geometry.MinSpan));
            if (!search.DeepestEvaluated)
                return Refuse(Refusal::Span, std::format("No tower can stand between {:.0f} m and {:.0f} m along the line: the ground is too "
                                                         "steep or another lift runs there, and a {} spans at most {:.0f} m.",
                                                         search.DeepestFrom + geometry.MinSpan,
                                                         std::min(search.DeepestFrom + geometry.MaxSpan, search.DeepestLimit), name, geometry.MaxSpan));
            const SpanCheck& nearest = search.DeepestCheck;
            if (nearest.Fail == Refusal::Gradient)
                return Refuse(Refusal::Gradient, std::format("The rope would climb {:.0f} % from {:.0f} m along the line; a {} takes at most {:.0f} %.",
                                                             Percent(nearest.Value), nearest.At, name, Percent(geometry.MaxGradient)));
            if (nearest.TooHigh)
                return Refuse(Refusal::Clearance, std::format("The rope would hang {:.1f} m above the ground {:.0f} m along the line; a {} "
                                                              "allows at most {:.1f} m.",
                                                              nearest.Value, nearest.At, name, geometry.MaxClearance));
            return Refuse(Refusal::Clearance, std::format("No tower keeps the rope clear of the ground {:.0f} m along the line: it would pass "
                                                          "{:.1f} m above it, and a {} needs {:.1f} m.",
                                                          nearest.At, nearest.Value, name, geometry.MinClearance));
        }

        Layout line;
        line.Bottom = bottom;
        line.Top = top;
        line.Horizontal = horizontal;
        line.Rise = rise;
        line.Length = length;
        line.Supports = std::move(search.Path);

        // The finished line's least clearance, as the span check bounds it, and
        // its rope length.
        line.LeastClearance = std::numeric_limits<f64>::infinity();
        i32 from = 0;
        for (i32 i = 1; i < line.Supports.Num(); ++i)
        {
            i32 to = from;
            while (to < last && samples[to].Distance < line.Supports[i].Distance - kEpsilon)
                ++to;
            // A passing span reports no value: asking for an unreachable clearance
            // makes the check report its least bound.
            Geometry measuring = geometry;
            measuring.MinClearance = std::numeric_limits<f64>::infinity();
            const SpanCheck least = CheckSpan(measuring, samples, intervals, from, line.Supports[i - 1], to, line.Supports[i]);
            if (least.Value < line.LeastClearance)
            {
                line.LeastClearance = least.Value;
                line.LeastClearanceAt = least.At;
            }
            if (const auto rope = Catenary::Solve(line.Supports[i].Distance - line.Supports[i - 1].Distance, TopOf(line.Supports[i]) - TopOf(line.Supports[i - 1]),
                                                  geometry.Catenary))
                line.RopeLength += Catenary::Length(*rope);
            from = to;
        }
        if (!std::isfinite(line.LeastClearance))
            line.LeastClearance = geometry.StationRopeHeight;
        Result result;
        result.Line = std::move(line);
        return result;
    }

    f64 RopeHeightAt(const Layout& line, const Geometry& geometry, f64 distance, bool loaded)
    {
        const auto& supports = line.Supports;
        if (supports.IsEmpty())
            return 0.0;
        if (distance <= supports[0].Distance || supports.Num() == 1)
            return TopOf(supports[0]);
        for (i32 i = 1; i < supports.Num(); ++i)
        {
            if (distance <= supports[i].Distance)
                return SpanHeight(supports[i - 1], supports[i], geometry.Catenary, distance, loaded);
        }
        return TopOf(supports.Last());
    }

    Envelope EnvelopeAt(const Layout& line, const Geometry& geometry, f64 distance, f64 ground)
    {
        const f64 empty = RopeHeightAt(line, geometry, distance, false);
        if (!geometry.Aerial)
            return { ground, std::max(empty, ground + geometry.CarrierDrop) };
        return { RopeHeightAt(line, geometry, distance, true) - geometry.CarrierDrop, empty };
    }

    f64 DistanceToLine(const Layout& line, glm::dvec2 point)
    {
        return SegmentDistance(point, line.Bottom, line.Top);
    }

    f64 SweptHalfWidth(const Geometry& geometry, f64 corridorHalfWidth)
    {
        return std::max(corridorHalfWidth, geometry.CorridorHalfWidth) + geometry.CarrierDrop * PortableMath::Sin(geometry.SwingRadians);
    }

    std::optional<std::string> CheckCrossing(const CrossingLine& line, const CrossingLine& other, std::string_view otherName,
                                             const TerrainProfile::HeightQuery& ground)
    {
        const Layout& a = *line.Line;
        const Layout& b = *other.Line;
        const f64 bandA = SweptHalfWidth(*line.Type, line.HalfWidth);
        const f64 bandB = SweptHalfWidth(*other.Type, other.HalfWidth);
        const f64 reach = bandA + bandB;
        if (SegmentsDistance(a.Bottom, a.Top, b.Bottom, b.Top) >= reach)
            return std::nullopt;
        if (!line.Type->Aerial && !other.Type->Aerial)
            return std::format("The line would cross {}: two surface lifts cannot cross, their riders share the ground.", otherName);
        for (const glm::dvec2 station : { a.Bottom, a.Top })
        {
            if (SegmentDistance(station, b.Bottom, b.Top) < reach)
                return std::format("A station of this line would stand under {}.", otherName);
        }
        for (const glm::dvec2 station : { b.Bottom, b.Top })
        {
            if (SegmentDistance(station, a.Bottom, a.Top) < reach)
                return std::format("The line would pass over a station of {}.", otherName);
        }
        for (i32 i = 1; i + 1 < a.Supports.Num(); ++i)
        {
            if (SegmentDistance(a.PointAt(a.Supports[i].Distance), b.Bottom, b.Top) < bandB)
                return std::format("A tower of this line would stand under {}.", otherName);
        }
        for (i32 i = 1; i + 1 < b.Supports.Num(); ++i)
        {
            if (SegmentDistance(b.PointAt(b.Supports[i].Distance), a.Bottom, a.Top) < bandA)
                return std::format("The line would pass over a tower of {}.", otherName);
        }

        const Overlap overA = OverlapOf(line, other, reach, ground);
        const Overlap overB = OverlapOf(other, line, reach, ground);
        if (overA.Unreadable || overB.Unreadable)
            return std::format("The ground where the line meets {} cannot be read.", otherName);
        // The bands come within reach, but no sample of one lies in the other's:
        // the gap cannot be checked, so the crossing is not allowed.
        if (!overA.Any || !overB.Any)
            return std::format("The line would pass {} too narrowly for the clearance check to measure it.", otherName);
        // The line whose loaded rope runs higher where they meet is the upper one.
        const bool lineAbove = overA.RopeSum / overA.Count >= overB.RopeSum / overB.Count;
        const Overlap& upper = lineAbove ? overA : overB;
        const Overlap& lower = lineAbove ? overB : overA;
        const bool upperAerial = lineAbove ? line.Type->Aerial : other.Type->Aerial;
        const f64 gap = upper.LowestBottom - lower.HighestTop;
        const f64 need = std::max(line.Type->CrossingClearance, other.Type->CrossingClearance);
        if (!upperAerial || gap < need)
            return std::format("The line would cross {} with {:.1f} m between the upper line's carriers and the lower line; a crossing needs "
                               "{:.1f} m. Raise the upper line's clearance or cross elsewhere.",
                               otherName, gap, need);
        return std::nullopt;
    }
} // namespace Kestrel::LiftLine
