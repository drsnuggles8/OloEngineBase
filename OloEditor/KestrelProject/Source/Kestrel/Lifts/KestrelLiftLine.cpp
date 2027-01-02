#include "OloEnginePCH.h"

#include "Kestrel/Lifts/KestrelLiftLine.h"

#include "Kestrel/Content/KestrelContent.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Math/Catenary.h"
#include "OloEngine/Math/PortableMath.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <functional>
#include <limits>
#include <numbers>
#include <string>
#include <unordered_set>

namespace Kestrel::LiftLine
{
    using namespace OloEngine;

    namespace
    {
        constexpr f64 kEpsilon = 1.0e-9;
        // The most intervals between two samples one line's engineering reads (in
        // span checks, over both of its passes) before it gives up and says so.
        constexpr u64 kSearchWork = 24'000'000;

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

        // A value as the record stores it (f32): the engineering works on these, so
        // the saved line is the line it checked.
        f64 Stored(f64 value)
        {
            return static_cast<f32>(value);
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
            bool NoTower = false; // no tower height is allowed at all
            f64 Needed = 0.0;     // the clearance asked for there, for a rope too low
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
        // is the straight chord between the supports. A rope too low anywhere ends
        // the check at the first interval that shows it (reported there); `measure`
        // reads every interval and reports the least and most clearance. `work`
        // counts the intervals read.
        //
        // `atSamples` checks the clearances at the samples only, without the
        // interval bounds. That check is weaker, but monotone in the supports'
        // heights, where the bound is not (a taller support steepens the rope and
        // so widens its sag allowance): a taller support only raises the rope at
        // every sample and the empty chord with it. Whatever passes the bound at
        // some heights passes this at those heights, so it can rule heights out,
        // never in.
        SpanCheck CheckSpan(const Geometry& geometry, const Samples& samples, const TArray<Interval>& intervals, i32 from, const Support& start,
                            i32 to, const Support& end, u64& work, bool measure = false, bool atSamples = false)
        {
            SpanCheck check;
            const f64 run = end.Distance - start.Distance;
            const auto span = Catenary::Solve(run, TopOf(end) - TopOf(start), geometry.Catenary);
            if (!span)
                return { Refusal::Clearance, false, 0.0, start.Distance, false, geometry.MinClearance };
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
                const f64 low = std::min(loadedHere, loadedNext) - (atSamples ? 0.0 : intervals[k].Crest + step * step * curvature * 0.125);
                const f64 high = std::max(emptyHere, emptyNext) + (atSamples ? 0.0 : intervals[k].Hollow);
                ++work;
                // The approaches end on a sample (Engineer), so one height holds for all of it.
                const f64 needed = NeededClearance(geometry, 0.5 * (samples[k].Distance + samples[k + 1].Distance), samples.Last().Distance);
                if (!measure && low < needed - kEpsilon)
                    return { Refusal::Clearance, false, low, 0.5 * (samples[k].Distance + samples[k + 1].Distance), false, needed };
                // What a line reports is how high it hangs once it has left its stations.
                if (low < least && needed >= geometry.MinClearance)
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
            if (measure)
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

        // The loaded rope can sag below its chord by at most
        // interval² × curvature / 8. Both crossing checks split at supports.
        f64 CarrierBottom(const Layout& line, const Geometry& type, f64 from, f64 to, f64 loadedFrom, f64 loadedTo)
        {
            const f64 step = to - from;
            return std::min(loadedFrom, loadedTo) - type.CarrierDrop - step * step * RopeCurvature(line, type, (from + to) * 0.5) * 0.125;
        }

        // The envelope over the stretch of `line` whose band overlaps `other`'s,
        // bounded over intervals no longer than kCrossingStep that also split at
        // every cell crossing of the height field and every support: within one,
        // the loaded rope sags below its chord by at most interval² × curvature / 8,
        // the empty rope is straight, and the ground (under a surface lift's
        // riders) is one bilinear patch, at most its higher end plus its midpoint
        // departure.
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

        TArray<f64> CrossingSamples(const Layout& layout, const Breaks& breaks)
        {
            const auto pieces = static_cast<u32>(std::max(1.0, std::ceil(layout.Horizontal / kCrossingStep)));
            TArray<f64> at;
            for (u32 i = 0; i <= pieces; ++i)
                at.Add(i == pieces ? layout.Horizontal : layout.Horizontal * (static_cast<f64>(i) / static_cast<f64>(pieces)));
            for (const Support& support : layout.Supports)
                at.Add(support.Distance);
            if (breaks)
                breaks(layout.Bottom, layout.Top, at);
            std::sort(at.begin(), at.end());
            return at;
        }

        Overlap OverlapOf(const CrossingLine& line, const CrossingLine& other, f64 reach, const TerrainProfile::HeightQuery& ground,
                          const Breaks& breaks)
        {
            Overlap overlap;
            const Layout& layout = *line.Line;
            const Geometry& type = *line.Type;
            const auto at = CrossingSamples(layout, breaks);
            const auto inBand = [&](f64 distance)
            { return SegmentDistance(layout.PointAt(distance), other.Line->Bottom, other.Line->Top) < reach; };
            for (i32 k = 0; k + 1 < at.Num(); ++k)
            {
                const f64 from = std::clamp(at[k], 0.0, layout.Horizontal);
                const f64 to = std::clamp(at[k + 1], 0.0, layout.Horizontal);
                if (to - from < 1.0e-9)
                    continue;
                const f64 middle = 0.5 * (from + to);
                if (!inBand(from) && !inBand(to) && !inBand(middle))
                    continue;
                const auto groundFrom = ground(layout.PointAt(from));
                const auto groundTo = ground(layout.PointAt(to));
                const auto groundMiddle = ground(layout.PointAt(middle));
                if (!groundFrom || !groundTo || !groundMiddle)
                {
                    overlap.Unreadable = true;
                    return overlap;
                }
                const f64 crest = std::max(*groundFrom, *groundTo) + std::max(0.0, *groundMiddle - 0.5 * (*groundFrom + *groundTo));
                const f64 empty = std::max(RopeHeightAt(layout, type, from, false), RopeHeightAt(layout, type, to, false));
                const f64 loadedFrom = RopeHeightAt(layout, type, from, true);
                const f64 loadedTo = RopeHeightAt(layout, type, to, true);
                f64 bottom = std::min(*groundFrom, *groundTo);
                f64 top = std::max(empty, crest + type.CarrierDrop);
                if (type.Aerial)
                {
                    bottom = CarrierBottom(layout, type, from, to, loadedFrom, loadedTo);
                    top = empty;
                }
                overlap.Any = true;
                overlap.LowestBottom = std::min(overlap.LowestBottom, bottom);
                overlap.HighestTop = std::max(overlap.HighestTop, top);
                overlap.RopeSum += 0.5 * (loadedFrom + loadedTo);
                ++overlap.Count;
            }
            return overlap;
        }
    } // namespace

    namespace
    {
        // "Rope tow" inside a sentence is a rope tow, "T-bar" stays a T-bar.
        std::string NameInASentence(const Geometry& type)
        {
            std::string name(type.Name.ToView());
            if (name.size() > 1 && std::islower(static_cast<unsigned char>(name[1])))
                name[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[0])));
            return name;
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
            return fail("the definition is not a lift type");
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
                return fail(std::format("the lift type {} has no {}", type.Id.ToView(), field.Name));
            *field.Target = *value * field.Scale;
        }
        const auto towerCost = type.GetInteger("CostPerTower");
        if (!towerCost)
            return fail(std::format("the lift type {} has no CostPerTower", type.Id.ToView()));
        geometry.CostPerTower = *towerCost;
        const auto readClear = [&](std::string_view prefix, Geometry::StationClear& dst)
        {
            const auto get = [&](std::string_view side)
            { return type.GetNumber(std::format("{}Clear{}Metres", prefix, side)); };
            if (auto d = get("Downhill"), u = get("Uphill"), l = get("Left"), r = get("Right");
                d && u && l && r && std::isfinite(*d) && std::isfinite(*u) && std::isfinite(*l) && std::isfinite(*r))
                dst = { *d, *u, *l, *r };
        };
        readClear("Bottom", geometry.BottomStation);
        readClear("Top", geometry.TopStation);
        if (geometry.MinSpan > geometry.MaxSpan)
            return fail(std::format("the lift type {}'s shortest span is longer than its longest", type.Id.ToView()));
        if (geometry.MinTowerHeight > geometry.MaxTowerHeight)
            return fail(std::format("the lift type {}'s lowest tower is taller than its tallest", type.Id.ToView()));
        // A chair may come in low to its stations, but not so low that it drags on the ground.
        const f64 lowest = geometry.Aerial ? std::min(geometry.MinClearance, geometry.CarrierDrop + kCarrierGap) : geometry.MinClearance;
        if (geometry.MinClearance >= geometry.MaxClearance || geometry.StationRopeHeight < lowest || geometry.StationRopeHeight > geometry.MaxClearance)
            return fail(std::format("the lift type {}'s station rope height lies outside its rope clearance range", type.Id.ToView()));
        return geometry;
    }

    f64 NeededClearance(const Geometry& geometry, f64 distance, f64 horizontal)
    {
        const f64 fromStation = std::min(distance, horizontal - distance);
        if (geometry.StationRopeHeight >= geometry.MinClearance || fromStation >= geometry.MinSpan)
            return geometry.MinClearance;
        return std::min(geometry.MinClearance, geometry.CarrierDrop + kCarrierGap);
    }

    Result Engineer(const Geometry& geometry, std::span<const glm::vec2> points, f64 margin, const TerrainProfile::HeightQuery& ground,
                    const Blocked& blocked, const Breaks& breaks)
    {
        const std::string name = NameInASentence(geometry);
        if (points.size() < 2 || !std::isfinite(margin) || margin < 0.0 || margin > kMaxClearanceMargin)
            return Refuse(Refusal::Shape, "A lift needs a bottom and a top station. Click both.");
        const glm::dvec2 bottom(points.front());
        const glm::dvec2 top(points.back());
        const f64 horizontal = glm::length(top - bottom);
        if (!std::isfinite(horizontal) || horizontal > kMaxLineMetres)
            return Refuse(Refusal::Shape, std::format("A lift is at most {:.0f} km long. Put the top station nearer.", kMaxLineMetres / 1000.0));
        if (Stored(horizontal) < geometry.MinSpan - kEpsilon)
            return Refuse(Refusal::Shape, std::format("A {} is at least {:.0f} m long. Put the top station farther away.", name, geometry.MinSpan));
        const glm::dvec2 direction = (top - bottom) / horizontal;

        // The pinned towers: on the line, in order from the bottom station.
        TArray<f64> pinned;
        for (sizet i = 1; i + 1 < points.size(); ++i)
        {
            const glm::dvec2 offset = glm::dvec2(points[i]) - bottom;
            const f64 along = glm::dot(offset, direction);
            const f64 lateral = std::abs(Cross(direction, offset));
            if (lateral > kPinnedLateralTolerance || along <= 0.0 || along >= horizontal)
                return Refuse(Refusal::Shape, "This tower is beside the line. Take it back with Backspace and Shift-click on the line.");
            if (!pinned.IsEmpty() && along <= pinned.Last())
                return Refuse(Refusal::Shape, "The towers you placed are out of order. Take the last one back with Backspace.");
            pinned.Add(along);
        }

        // The ground every kProfileStep metres, at every crossing of the height
        // field's cell lines and at every pinned tower.
        TArray<f64> extra = pinned;
        if (breaks)
            breaks(bottom, top, extra);
        // Where a low station's approach ends and the line's whole clearance begins.
        if (geometry.StationRopeHeight < geometry.MinClearance)
        {
            for (const f64 end : { geometry.MinSpan, horizontal - geometry.MinSpan })
            {
                if (end > 0.0 && end < horizontal)
                    extra.Add(end);
            }
        }
        const std::array<glm::dvec2, 2> ends{ bottom, top };
        const auto profile = TerrainProfile::SampleLine(ends, kProfileStep, ground, 1u << 20, std::span(extra.GetData(), static_cast<sizet>(extra.Num())));
        if (!profile)
            return Refuse(Refusal::Shape, "The ground under this line cannot be measured. Move the line.");
        if (!profile->IsComplete())
            return Refuse(Refusal::Land, std::format("The line leaves the resort's land {:.0f} m from the bottom station. Keep it inside the border.", *profile->MissingAt));
        const Samples& samples = profile->Samples;
        const i32 last = samples.Num() - 1;
        const f64 rise = samples[last].Height - samples[0].Height;
        if (rise < 0.0)
            return Refuse(Refusal::Gradient, "The top station lies lower than the bottom one. Click the lower place first.");
        const f64 length = std::sqrt(horizontal * horizontal + rise * rise);
        if (std::llround(length) > static_cast<long long>(kMaxLineMetres))
            return Refuse(Refusal::Shape, std::format("A lift is at most {:.0f} km long. Put the top station nearer.", kMaxLineMetres / 1000.0));

        // The gradient: the ground under a surface lift's riders, or an aerial
        // lift's line from station to station (each span is checked below).
        const std::span sampleSpan(samples.GetData(), static_cast<sizet>(samples.Num()));
        if (!geometry.Aerial)
        {
            const auto steepest = TerrainProfile::SteepestGradient(sampleSpan, kGradientBaseline);
            if (steepest.Gradient > geometry.MaxGradient + kEpsilon)
                return Refuse(Refusal::Gradient, std::format("The ground is {:.0f} % steep {:.0f} m from the bottom station and a {} takes {:.0f} %. Choose a gentler line or another lift.",
                                                             Percent(steepest.Gradient), steepest.Distance, name, Percent(geometry.MaxGradient)));
        }
        else if (rise / horizontal > geometry.MaxGradient + kEpsilon)
            return Refuse(Refusal::Gradient, std::format("The line climbs {:.0f} % and a {} takes {:.0f} %. Choose a gentler line or another lift.",
                                                         Percent(rise / horizontal), name, Percent(geometry.MaxGradient)));

        // The ground's bend between each two samples, from its midpoint.
        TArray<Interval> intervals;
        intervals.Init(Interval{}, std::max(0, last));
        for (i32 k = 0; k < last; ++k)
        {
            const auto middle = ground(0.5 * (samples[k].Position + samples[k + 1].Position));
            if (!middle || !std::isfinite(*middle))
                return Refuse(Refusal::Land, std::format("The line leaves the resort's land {:.0f} m from the bottom station. Keep it inside the border.", samples[k].Distance));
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

        // Each pinned tower stands on its own sample, at least a shortest span from
        // the stations and from each other, as the player asked: never moved onto
        // another sample.
        TArray<i32> pinnedSamples;
        f64 previous = 0.0;
        for (const f64 along : pinned)
        {
            if (along - previous < geometry.MinSpan - kEpsilon)
                return Refuse(Refusal::Shape, std::format("The towers you place stand at least {:.0f} m from each other and from the stations. Take the last one back with Backspace.", geometry.MinSpan));
            previous = along;
        }
        if (!pinned.IsEmpty() && horizontal - pinned.Last() < geometry.MinSpan - kEpsilon)
            return Refuse(Refusal::Shape, std::format("The towers you place stand at least {:.0f} m from each other and from the stations. Take the last one back with Backspace.", geometry.MinSpan));
        for (const f64 along : pinned)
        {
            // The sample at the pin's own distance; the nearest one within a
            // micrometre only if the profile merged it with a cell crossing there.
            i32 sample = -1;
            f64 closest = 1.0e-6;
            for (i32 k = 1; k < last; ++k)
            {
                const f64 apart = std::abs(samples[k].Distance - along);
                if (apart < closest)
                {
                    closest = apart;
                    sample = k;
                }
            }
            if (sample < 0)
                return Refuse(Refusal::Shape, "This tower cannot stand where you put it. Take it back with Backspace.");
            if (!standable[sample])
                return Refuse(Refusal::Span, std::format("A tower cannot stand {:.0f} m from the bottom station: the ground is {:.0f} % steep there, or "
                                                         "another lift runs over it. Take it back with Backspace, or move the line.",
                                                         samples[sample].Distance, Percent(slopeAt(sample))));
            pinnedSamples.Add(sample);
        }

        // Tower heights from the lowest (raised by the player's margin) up, in
        // fixed steps, never above the type's tallest tower or its highest rope.
        // A line that needs no tower is not refused for a margin it cannot use.
        const f64 lowest = geometry.MinTowerHeight + margin;
        const f64 tallest = std::min(geometry.MaxTowerHeight, geometry.MaxClearance);
        // As stored (f32), each height must still lie between the lowest and the
        // tallest: the search's heights start at `base` and run `steps` steps up,
        // every one of them inside the limits once rounded.
        f64 base = lowest;
        auto steps = tallest >= lowest ? static_cast<i32>(std::floor((tallest - lowest) / kTowerHeightStep + kEpsilon)) : -1;
        const auto storedAt = [&](i32 step)
        { return Stored(base + kTowerHeightStep * static_cast<f64>(step)); };
        i32 skipped = 0;
        while (skipped <= steps && storedAt(skipped) < lowest - kEpsilon)
            ++skipped;
        base = lowest + kTowerHeightStep * static_cast<f64>(skipped);
        steps -= skipped;
        while (steps >= 0 && storedAt(steps) > tallest + kEpsilon)
            --steps;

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
            u64& Work;
            TArray<Support> Path;
            TArray<i32> PathSamples; // the sample each support of Path stands on
            std::unordered_set<u64> DeadEnds;
            // What the spans from the current start failed on. A start's height
            // matters only to a span that failed on clearance or gradient: a dead
            // end with none (every span passed and led nowhere, or there was no
            // place to stand) holds at any height, and a taller start can fix only
            // a rope too low or a gradient.
            struct Notes
            {
                bool Free = true;
                bool CouldHelp = false;
            };
            Notes* Current = nullptr;
            std::unordered_set<u64> HeightFree;
            bool LastCouldHelp = true;
            bool Exhausted = false;
            // The dead end farthest along the line, and why: what the refusal names.
            f64 DeepestAt = -1.0;
            bool DeepestEvaluated = false;
            SpanCheck DeepestCheck;
            f64 DeepestFrom = 0.0;
            f64 DeepestLimit = 0.0;

            SpanCheck Check(i32 from, const Support& start, i32 to, const Support& end, bool atSamples = false)
            {
                const SpanCheck check = CheckSpan(Type, Ground, Bends, from, start, to, end, Work, false, atSamples);
                if (Work > kSearchWork)
                    Exhausted = true;
                if (Current && (check.Fail == Refusal::Clearance || check.Fail == Refusal::Gradient))
                {
                    Current->Free = false;
                    if (check.Fail == Refusal::Gradient || !check.TooHigh)
                        Current->CouldHelp = true;
                }
                return check;
            }

            // The next support at sample j: a station, or the lowest tower that
            // keeps the clearance (bisection), climbing for an aerial gradient.
            std::optional<Support> End(i32 from, const Support& start, i32 j, bool fixed, bool pinnedHere, SpanCheck& failure)
            {
                Support end{ Stored(Ground[j].Distance), Stored(Ground[j].Height), Stored(Type.StationRopeHeight), fixed && pinnedHere };
                if (j == Last)
                {
                    failure = Check(from, start, j, end);
                    return failure.Fail == Refusal::None ? std::optional(end) : std::nullopt;
                }
                if (Steps < 0)
                {
                    failure = { Refusal::Clearance, false, 0.0, Ground[j].Distance, true };
                    return std::nullopt;
                }
                const auto withHeight = [&](i32 step, bool atSamples)
                {
                    end.Height = Stored(Lowest + kTowerHeightStep * static_cast<f64>(step));
                    return Check(from, start, j, end, atSamples);
                };
                // The samples-only check is monotone in the tower's height: no
                // height clears if the tallest does not, and below the lowest that
                // clears it none does (bisection).
                SpanCheck check = withHeight(Steps, true);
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
                    const SpanCheck probe = withHeight(middle, true);
                    if (probe.Fail == Refusal::Clearance && !probe.TooHigh)
                        low = middle + 1;
                    else
                        high = middle;
                }
                // From there up, the full check: a rope still too low (its bound is
                // not monotone) or too steep may pass a step up; one that hangs too
                // high only hangs higher.
                for (i32 step = low; step <= Steps; ++step)
                {
                    check = withHeight(step, false);
                    if (check.Fail == Refusal::None || (check.Fail == Refusal::Clearance && check.TooHigh))
                        break;
                }
                failure = check;
                return check.Fail == Refusal::None ? std::optional(end) : std::nullopt;
            }

            bool From(i32 current, const Support& start, i32 nextPin)
            {
                LastCouldHelp = true;
                if (current == Last)
                    return true;
                if (Exhausted)
                    return false;
                const u64 place = (static_cast<u64>(current) << 32) | (static_cast<u64>(nextPin) << 16);
                if (HeightFree.contains(place))
                {
                    LastCouldHelp = false;
                    return false;
                }
                const u64 key = place | static_cast<u64>(std::llround(start.Height / kTowerHeightStep) & 0xFFFF);
                if (DeadEnds.contains(key))
                    return false;
                Notes notes;
                Current = &notes;
                const bool toPin = nextPin < Pins.Num();
                const i32 limit = toPin ? Pins[nextPin] : Last;
                const f64 limitDistance = Stored(Ground[limit].Distance);
                i32 farthest = current;
                while (farthest < limit && Stored(Ground[farthest + 1].Distance) - start.Distance <= Type.MaxSpan + kEpsilon)
                    ++farthest;
                bool evaluated = false;
                SpanCheck nearest;
                for (i32 j = farthest; j > current && !Exhausted; --j)
                {
                    if (Stored(Ground[j].Distance) - start.Distance < Type.MinSpan - kEpsilon)
                        break;
                    const bool fixed = j == limit;
                    if (!fixed && (limitDistance - Stored(Ground[j].Distance) < Type.MinSpan - kEpsilon || !Standable[j]))
                        continue;
                    evaluated = true;
                    SpanCheck failure;
                    const auto end = End(current, start, j, fixed, toPin, failure);
                    if (!end)
                    {
                        // A place where no tower may stand at all says less than a
                        // span that was checked and failed: it does not replace one.
                        if (!failure.NoTower || nearest.Fail == Refusal::None)
                            nearest = failure;
                        continue;
                    }
                    // The lowest workable tower first; if the line cannot go on from it,
                    // each taller workable one in turn (a taller tower can carry the next
                    // span), unless the line beyond failed on nothing a taller tower here
                    // changes. A taller tower only rises further above the ground, so one
                    // that hangs too high ends the climb; one too steep may pass a step up.
                    // (The reachability pass has already refused a line no height clears,
                    // the case where climbing every place would cost the most.)
                    const bool station = j == Last;
                    const i32 first = station ? 0 : static_cast<i32>(std::llround((end->Height - Lowest) / kTowerHeightStep));
                    const i32 tallest = station ? 0 : Steps;
                    for (i32 step = first; step <= tallest && !Exhausted; ++step)
                    {
                        Support tower = *end;
                        if (step != first)
                        {
                            tower.Height = Stored(Lowest + kTowerHeightStep * static_cast<f64>(step));
                            const SpanCheck taller = Check(current, start, j, tower);
                            if (taller.Fail == Refusal::Clearance && taller.TooHigh)
                                break;
                            if (taller.Fail != Refusal::None)
                                continue;
                        }
                        Path.Add(tower);
                        PathSamples.Add(j);
                        if (From(j, tower, nextPin + (fixed && toPin ? 1 : 0)))
                            return true;
                        Current = &notes;
                        Path.Pop();
                        PathSamples.Pop();
                        // The line beyond failed in a way no taller tower here fixes.
                        if (!LastCouldHelp)
                            break;
                    }
                }
                if (start.Distance > DeepestAt)
                {
                    DeepestAt = start.Distance;
                    DeepestEvaluated = evaluated;
                    DeepestCheck = nearest;
                    DeepestFrom = start.Distance;
                    DeepestLimit = limitDistance;
                }
                if (notes.Free)
                    HeightFree.insert(place);
                else
                    DeadEnds.insert(key);
                LastCouldHelp = notes.CouldHelp;
                return false;
            }
        };

        // Why the line cannot be engineered, from the dead end farthest along it.
        struct Deepest
        {
            f64 At = -1.0;
            bool Evaluated = false;
            SpanCheck Check;
            f64 From = 0.0;
            f64 Limit = 0.0;
        };
        const auto explain = [&](const Deepest& deepest, bool exhausted)
        {
            if (exhausted)
                return Refuse(Refusal::Span, std::format("No place was found for the towers of this {}. Make the line shorter, or place a tower "
                                                         "yourself with Shift-click.",
                                                         name));
            if (deepest.Limit - deepest.From < geometry.MinSpan - kEpsilon)
                return Refuse(Refusal::Shape, std::format("The towers you place stand at least {:.0f} m from each other and from the stations. Take the last one back with Backspace.", geometry.MinSpan));
            if (!deepest.Evaluated)
                return Refuse(Refusal::Span, std::format("No tower can stand between {:.0f} m and {:.0f} m from the bottom station: the ground is too "
                                                         "steep, or another lift runs there. A {} reaches {:.0f} m from tower to tower. Move the line.",
                                                         deepest.From + geometry.MinSpan, std::min(deepest.From + geometry.MaxSpan, deepest.Limit), name,
                                                         geometry.MaxSpan));
            const SpanCheck& nearest = deepest.Check;
            if (nearest.NoTower)
            {
                if (margin > 0.0 && geometry.MinTowerHeight <= tallest)
                    return Refuse(Refusal::Clearance, std::format("The towers of a {} are at most {:.1f} m tall and cannot be raised by {:.1f} m. Lower them with [.", name,
                                                                  tallest, margin));
                if (tallest < lowest)
                    return Refuse(Refusal::Clearance, std::format("The towers of a {} are at most {:.1f} m tall and would need {:.1f} m. Put the top station "
                                                                  "nearer, so that it needs none.",
                                                                  name, tallest, lowest));
                return Refuse(Refusal::Clearance, std::format("No tower of a {} between {:.7g} m and {:.7g} m tall can stand here. Put the top station "
                                                              "nearer, so that it needs none.",
                                                              name, lowest, tallest));
            }
            if (nearest.Fail == Refusal::Gradient)
                return Refuse(Refusal::Gradient, std::format("The rope would climb {:.0f} % from {:.0f} m on and a {} takes {:.0f} %. Choose a gentler line or another lift.",
                                                             Percent(nearest.Value), nearest.At, name, Percent(geometry.MaxGradient)));
            if (nearest.TooHigh)
                return Refuse(Refusal::Clearance, std::format("The rope would hang {:.1f} m above the ground {:.0f} m from the bottom station and a {} "
                                                              "allows {:.1f} m. Lower the towers with [, or move the line.",
                                                              nearest.Value, nearest.At, name, geometry.MaxClearance));
            // The ground levelled for the top station reaches out under the rope that climbs to it (#2157).
            if (horizontal < 2.0 * geometry.MinSpan)
                return Refuse(Refusal::Clearance, std::format("The rope comes too close to the ground {:.0f} m from the bottom station: "
                                                              "{:.1f} m, and a {} needs {:.1f} m. Make the line at least {:.0f} m long, so that a tower can hold the rope up.",
                                                              nearest.At, nearest.Value, name, nearest.Needed, 2.0 * geometry.MinSpan));
            return Refuse(Refusal::Clearance, std::format("The rope comes too close to the ground {:.0f} m from the bottom station: "
                                                          "{:.1f} m, and a {} needs {:.1f} m. Move the line, or place a tower there with Shift-click.",
                                                          nearest.At, nearest.Value, name, nearest.Needed));
        };

        // First, whether any layout can keep the rope between the clearances. A
        // taller tower only raises the rope (two catenaries of one parameter
        // through a common support cross nowhere else, so raising the other end
        // lifts the whole span; the empty chord rises with it). The check here reads
        // the samples only, which is monotone in the heights where the interval
        // bound is not, and is passed by every span the bound passes. So a span that
        // keeps the loaded rope clear with its towers at their tallest, and the
        // empty rope low enough with them at their lowest, is the most any layout
        // can ask of it: if no chain of such spans reaches the top station, no
        // tower heights do, and the line is refused without the full search, which
        // on such a line would climb every place through every height.
        u64 work = 0;
        Deepest reachDeepest;
        bool reachExhausted = false;
        {
            Geometry lowOnly = geometry;
            lowOnly.MaxClearance = std::numeric_limits<f64>::infinity();
            lowOnly.MaxGradient = std::numeric_limits<f64>::infinity();
            Geometry highOnly = lowOnly;
            highOnly.MinClearance = -std::numeric_limits<f64>::infinity();
            highOnly.MaxClearance = geometry.MaxClearance;
            const f64 tallestTower = base + kTowerHeightStep * static_cast<f64>(std::max(steps, 0));
            std::unordered_set<u64> dead;
            const auto supportAt = [&](i32 i, f64 tower)
            {
                const bool atStation = i == 0 || i == last;
                return Support{ Stored(samples[i].Distance), Stored(samples[i].Height), Stored(atStation ? geometry.StationRopeHeight : tower), false };
            };
            std::function<bool(i32, i32)> reach = [&](i32 current, i32 nextPin)
            {
                if (current == last)
                    return true;
                const u64 key = (static_cast<u64>(current) << 32) | static_cast<u64>(nextPin);
                if (reachExhausted || dead.contains(key))
                    return false;
                const Support start = supportAt(current, tallestTower);
                const bool toPin = nextPin < pinnedSamples.Num();
                const i32 limit = toPin ? pinnedSamples[nextPin] : last;
                const f64 limitDistance = Stored(samples[limit].Distance);
                i32 farthest = current;
                while (farthest < limit && Stored(samples[farthest + 1].Distance) - start.Distance <= geometry.MaxSpan + kEpsilon)
                    ++farthest;
                bool evaluated = false;
                SpanCheck nearest;
                for (i32 j = farthest; j > current && !reachExhausted; --j)
                {
                    if (Stored(samples[j].Distance) - start.Distance < geometry.MinSpan - kEpsilon)
                        break;
                    const bool fixed = j == limit;
                    if (!fixed && (limitDistance - Stored(samples[j].Distance) < geometry.MinSpan - kEpsilon || !standable[j]))
                        continue;
                    evaluated = true;
                    if (j != last && steps < 0)
                    {
                        if (nearest.Fail == Refusal::None)
                            nearest = { Refusal::Clearance, false, 0.0, samples[j].Distance, true };
                        continue;
                    }
                    // The samples-only check: monotone in the towers' heights.
                    SpanCheck check = CheckSpan(lowOnly, samples, intervals, current, start, j, supportAt(j, tallestTower), work, false, true);
                    if (check.Fail == Refusal::None)
                        check = CheckSpan(highOnly, samples, intervals, current, supportAt(current, base), j, supportAt(j, base), work, false, true);
                    reachExhausted = work > kSearchWork;
                    if (check.Fail != Refusal::None)
                    {
                        nearest = check;
                        continue;
                    }
                    if (reach(j, nextPin + (fixed && toPin ? 1 : 0)))
                        return true;
                }
                if (start.Distance > reachDeepest.At)
                    reachDeepest = { start.Distance, evaluated, nearest, start.Distance, limitDistance };
                dead.insert(key);
                return false;
            };
            if (!reach(0, 0))
                return explain(reachDeepest, reachExhausted);
        }

        Search search{ geometry, samples, intervals, standable, pinnedSamples, last, base, steps, work };
        const Support first{ 0.0, Stored(samples[0].Height), Stored(geometry.StationRopeHeight), false };
        search.Path.Add(first);
        search.PathSamples.Add(0);
        if (!search.From(0, first, 0))
            return explain({ search.DeepestAt, search.DeepestEvaluated, search.DeepestCheck, search.DeepestFrom, search.DeepestLimit }, search.Exhausted);

        // The search worked on the supports as the record stores them (f32); the
        // stored line is checked once more, span lengths included, so what is
        // saved is what keeps its clearance.
        const TArray<i32>& supportSample = search.PathSamples;
        for (i32 i = 1; i < search.Path.Num(); ++i)
        {
            const f64 run = search.Path[i].Distance - search.Path[i - 1].Distance;
            if (run < geometry.MinSpan - kEpsilon || run > geometry.MaxSpan + kEpsilon)
                return Refuse(Refusal::Span, std::format("From tower to tower it would be {:.2f} m and a {} takes {:.0f} to {:.0f} m. Move the top station a little.", run, name, geometry.MinSpan,
                                                         geometry.MaxSpan));
            const SpanCheck stored =
                CheckSpan(geometry, samples, intervals, supportSample[i - 1], search.Path[i - 1], supportSample[i], search.Path[i], work);
            if (stored.Fail != Refusal::None)
                return explain({ stored.At, true, stored, search.Path[i - 1].Distance, horizontal }, false);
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
        for (i32 i = 1; i < line.Supports.Num(); ++i)
        {
            const i32 from = supportSample[i - 1];
            const i32 to = supportSample[i];
            const SpanCheck least = CheckSpan(geometry, samples, intervals, from, line.Supports[i - 1], to, line.Supports[i], work, true);
            if (least.Value < line.LeastClearance)
            {
                line.LeastClearance = least.Value;
                line.LeastClearanceAt = least.At;
            }
            if (const auto rope = Catenary::Solve(line.Supports[i].Distance - line.Supports[i - 1].Distance, TopOf(line.Supports[i]) - TopOf(line.Supports[i - 1]),
                                                  geometry.Catenary))
                line.RopeLength += Catenary::Length(*rope);
        }
        if (!std::isfinite(line.LeastClearance))
            line.LeastClearance = geometry.StationRopeHeight;
        Result result;
        result.Line = std::move(line);
        return result;
    }

    std::optional<std::string> CheckGround(const Layout& line, const Geometry& geometry, f64 from, f64 to,
                                           const TerrainProfile::HeightQuery& ground, const Breaks& breaks)
    {
        const std::string_view name = geometry.Name.ToView();
        TArray<f64> extra;
        for (const Support& support : line.Supports)
            extra.Add(std::clamp(support.Distance, 0.0, line.Horizontal));
        if (breaks)
            breaks(line.Bottom, line.Top, extra);
        const std::array<glm::dvec2, 2> ends{ line.Bottom, line.Top };
        const auto profile = TerrainProfile::SampleLine(ends, kProfileStep, ground, 1u << 20, std::span(extra.GetData(), static_cast<sizet>(extra.Num())));
        if (!profile || !profile->IsComplete())
            return std::format("the ground under the {} could not be read", name);
        const Samples& samples = profile->Samples;
        const i32 last = samples.Num() - 1;
        if (!geometry.Aerial)
        {
            const auto steepest = TerrainProfile::SteepestGradient(std::span(samples.GetData(), static_cast<sizet>(samples.Num())), kGradientBaseline);
            if (steepest.Gradient > geometry.MaxGradient + kEpsilon)
                return std::format("the {}'s track would be {:.0f} % steep, and {:.0f} % is the most", name, Percent(steepest.Gradient),
                                   Percent(geometry.MaxGradient));
        }
        TArray<Interval> intervals;
        intervals.Init(Interval{}, std::max(0, last));
        for (i32 k = 0; k < last; ++k)
        {
            const auto middle = ground(0.5 * (samples[k].Position + samples[k + 1].Position));
            if (!middle)
                return std::format("the ground under the {} could not be read", name);
            const f64 departure = *middle - 0.5 * (samples[k].Height + samples[k + 1].Height);
            intervals[k] = { std::max(0.0, departure), std::max(0.0, -departure) };
        }
        u64 work = 0;
        i32 start = 0;
        for (i32 i = 1; i < line.Supports.Num(); ++i)
        {
            const Support& lower = line.Supports[i - 1];
            const Support& upper = line.Supports[i];
            i32 end = start;
            while (end < last && samples[end].Distance < upper.Distance - 1.0e-3)
                ++end;
            if (upper.Distance >= from && lower.Distance <= to && end > start)
            {
                const SpanCheck check = CheckSpan(geometry, samples, intervals, start, lower, end, upper, work);
                if (check.Fail == Refusal::Clearance)
                    return std::format("the {}'s rope would pass {:.1f} m above the ground {:.0f} m along its line", name, check.Value, check.At);
            }
            start = end;
        }
        return std::nullopt;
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

    namespace
    {
        // Metres round what a pointer means; and a few pixels of a strategy view, as a share of the distance.
        constexpr f64 kStationReach = 4.0;
        constexpr f64 kTowerReach = 1.5;
        constexpr f64 kRopeReach = 2.5;
        constexpr f64 kPointerReach = 0.006;

        // How far along the ray a stretch is first within reach of it: where the two come closest, or at an end of
        // the stretch. A rope that starts beside the eye and leaves the ray slowly is still under the pointer farther
        // on.
        std::optional<f64> Approach(const glm::dvec3& origin, const glm::dvec3& direction, const glm::dvec3& a, const glm::dvec3& b, f64 reach)
        {
            std::optional<f64> nearest;
            const auto take = [&](const glm::dvec3& point)
            {
                const f64 distance = glm::dot(point - origin, direction);
                if (distance > 0.0 && (!nearest || distance < *nearest) &&
                    glm::length(origin + direction * distance - point) <= std::max(reach, distance * kPointerReach))
                    nearest = distance;
            };
            take(a);
            take(b);
            const glm::dvec3 stretch = b - a;
            const glm::dvec3 start = origin - a;
            const f64 length = glm::dot(stretch, stretch);
            const f64 along = glm::dot(direction, stretch);
            const f64 across = length - along * along; // squared length across the ray
            if (across > 1e-9 * std::max(length, 1.0))
                take(a + stretch * std::clamp((glm::dot(start, stretch) - glm::dot(start, direction) * along) / across, 0.0, 1.0));
            return nearest;
        }

        // A box that stands on the ground and turns with the line: half as wide as `half`, `low` to `high` in height.
        std::optional<f64> EnterStation(const glm::dvec3& origin, const glm::dvec3& direction, const glm::dvec2& centre, const glm::dvec2& forward, f64 half, f64 low, f64 high)
        {
            const glm::dvec2 across(forward.y, -forward.x);
            const glm::dvec2 from(origin.x - centre.x, origin.z - centre.y);
            const glm::dvec2 way(direction.x, direction.z);
            const glm::dvec3 start(glm::dot(from, across), origin.y - 0.5 * (low + high), glm::dot(from, forward));
            const glm::dvec3 step(glm::dot(way, across), direction.y, glm::dot(way, forward));
            const glm::dvec3 reach(half, 0.5 * (high - low), half);
            f64 enter = 0.0;
            f64 leave = std::numeric_limits<f64>::max();
            for (i32 axis = 0; axis < 3; ++axis)
            {
                if (std::abs(step[axis]) < 1e-12)
                {
                    if (std::abs(start[axis]) > reach[axis])
                        return std::nullopt;
                    continue;
                }
                const f64 one = (-reach[axis] - start[axis]) / step[axis];
                const f64 other = (reach[axis] - start[axis]) / step[axis];
                enter = std::max(enter, std::min(one, other));
                leave = std::min(leave, std::max(one, other));
            }
            return enter <= leave ? std::optional(enter) : std::nullopt;
        }
    } // namespace

    std::optional<f64> HitBy(const Layout& line, Part part, const glm::dvec3& origin, const glm::dvec3& direction, f64 farthest)
    {
        const auto place = [&](const Support& support, f64 height)
        {
            const glm::dvec2 at = line.PointAt(support.Distance);
            return glm::dvec3(at.x, support.Ground + height, at.y);
        };
        std::optional<f64> nearest;
        const auto keep = [&](std::optional<f64> hit)
        {
            if (hit && *hit < farthest)
            {
                nearest = hit;
                farthest = *hit;
            }
        };
        for (i32 i = 0; i < line.Supports.Num(); ++i)
        {
            const Support& support = line.Supports[i];
            if (part == Part::Rope)
            {
                if (i > 0)
                    keep(Approach(origin, direction, place(line.Supports[i - 1], line.Supports[i - 1].Height), place(support, support.Height), kRopeReach));
            }
            else if (i == 0 || i + 1 == line.Supports.Num())
                keep(EnterStation(origin, direction, line.PointAt(support.Distance), line.Direction(), kStationReach, support.Ground - 1.0,
                                  support.Ground + support.Height + 1.5));
            else
            {
                // As thick as a pointer means it: a click on its foot meets it before the ground there. Half a rope's
                // reach from afar, or it would cover the house beside it.
                const glm::dvec3 middle = place(support, 0.5 * support.Height);
                keep(EnterStation(origin, direction, line.PointAt(support.Distance), line.Direction(),
                                  std::max(kTowerReach, 0.5 * glm::distance(origin, middle) * kPointerReach), support.Ground - 1.0, support.Ground + support.Height));
            }
        }
        return nearest;
    }

    f64 DistanceToLine(const Layout& line, glm::dvec2 point)
    {
        return SegmentDistance(point, line.Bottom, line.Top);
    }

    f64 SweptHalfWidth(const Geometry& geometry, f64 corridorHalfWidth)
    {
        return std::max(corridorHalfWidth, geometry.CorridorHalfWidth) + geometry.CarrierDrop * PortableMath::Sin(geometry.SwingRadians);
    }

    namespace
    {
        std::array<glm::dvec2, 4> StationClearQuad(const Layout& line, const Geometry::StationClear& clear, bool top)
        {
            const glm::dvec2 station = top ? line.Top : line.Bottom;
            const glm::dvec2 up = line.Direction();
            const glm::dvec2 right(-up.y, up.x);
            const glm::dvec2 low = station - up * clear.Downhill;
            const glm::dvec2 high = station + up * clear.Uphill;
            return { low - right * clear.Left, low + right * clear.Right, high + right * clear.Right, high - right * clear.Left };
        }

        bool QuadsOverlap(const std::array<glm::dvec2, 4>& a, const std::array<glm::dvec2, 4>& b)
        {
            const auto separatedOn = [&](const std::array<glm::dvec2, 4>& poly)
            {
                for (sizet i = 0; i < 4; ++i)
                {
                    const glm::dvec2 edge = poly[(i + 1) % 4] - poly[i];
                    const glm::dvec2 axis(-edge.y, edge.x);
                    if (glm::dot(axis, axis) < 1e-12)
                        continue;
                    f64 minA = std::numeric_limits<f64>::infinity(), maxA = -minA;
                    f64 minB = minA, maxB = -minA;
                    for (const glm::dvec2 p : a)
                    {
                        const f64 v = glm::dot(p, axis);
                        minA = std::min(minA, v);
                        maxA = std::max(maxA, v);
                    }
                    for (const glm::dvec2 p : b)
                    {
                        const f64 v = glm::dot(p, axis);
                        minB = std::min(minB, v);
                        maxB = std::max(maxB, v);
                    }
                    // A centimetre, so that the distance a refusal names passes in the command's single precision.
                    const f64 slack = 0.01 * glm::length(axis);
                    if (maxA <= minB + slack || maxB <= minA + slack)
                        return true;
                }
                return false;
            };
            return !separatedOn(a) && !separatedOn(b);
        }
    } // namespace

    f64 LeastSideBySide(const Geometry& type, f64 halfWidth, const CrossingLine& other, bool right)
    {
        const Layout& b = *other.Line;
        const glm::dvec2 up = b.Direction();
        const glm::dvec2 aside = (right ? 1.0 : -1.0) * glm::dvec2(-up.y, up.x);
        const f64 reach = SweptHalfWidth(type, halfWidth) + SweptHalfWidth(*other.Type, other.HalfWidth) + kSideBySideMargin;
        const std::array<std::pair<bool, const Geometry::StationClear*>, 2> mine{ { { false, &type.BottomStation }, { true, &type.TopStation } } };
        const std::array<std::pair<bool, const Geometry::StationClear*>, 2> theirs{ { { false, &other.Type->BottomStation }, { true, &other.Type->TopStation } } };
        const auto clear = [&](f64 metres)
        {
            Layout moved;
            moved.Bottom = b.Bottom + aside * metres;
            moved.Top = b.Top + aside * metres;
            moved.Horizontal = b.Horizontal;
            return std::ranges::none_of(mine, [&](const auto& own)
                                        { return own.second->HasArea() && std::ranges::any_of(theirs, [&](const auto& its)
                                                                                              { return its.second->HasArea() && QuadsOverlap(StationClearQuad(moved, *own.second, own.first), StationClearQuad(b, *its.second, its.first)); }); });
        };
        // To the decimetre, like the distance a refusal names.
        for (f64 metres = std::ceil(reach * 10.0 - 1e-6) / 10.0; metres <= 60.0; metres += 0.1)
        {
            if (clear(metres))
                return metres;
        }
        return 0.0;
    }

    std::optional<std::string> CheckCrossing(const CrossingLine& line, const CrossingLine& other, std::string_view otherName,
                                             const TerrainProfile::HeightQuery& ground, const Breaks& breaks)
    {
        const Layout& a = *line.Line;
        const Layout& b = *other.Line;
        const f64 bandA = SweptHalfWidth(*line.Type, line.HalfWidth);
        const f64 bandB = SweptHalfWidth(*other.Type, other.HalfWidth);
        const f64 reach = bandA + bandB + kSideBySideMargin;
        // Rounded up: what the player is told is enough.
        const auto shown = [](f64 metres)
        { return std::ceil(metres * 10.0 - 1e-6) / 10.0; };

        // Check that station people/queue/crew zones do not overlap each other.
        const std::array<std::pair<bool, const Geometry::StationClear*>, 2> stationsA{ { { false, &line.Type->BottomStation }, { true, &line.Type->TopStation } } };
        const std::array<std::pair<bool, const Geometry::StationClear*>, 2> stationsB{ { { false, &other.Type->BottomStation }, { true, &other.Type->TopStation } } };
        const glm::dvec2 upA = a.Direction();
        const glm::dvec2 upB = b.Direction();
        const glm::dvec2 rightB(-upB.y, upB.x);
        for (const auto& [topA, clearA] : stationsA)
        {
            if (!clearA->HasArea())
                continue;
            const auto quadA = StationClearQuad(a, *clearA, topA);
            for (const auto& [topB, clearB] : stationsB)
            {
                if (!clearB->HasArea())
                    continue;
                const auto quadB = StationClearQuad(b, *clearB, topB);
                if (QuadsOverlap(quadA, quadB))
                {
                    // Roughly along each other a move aside settles it, at an angle none does.
                    if (std::abs(glm::dot(upA, upB)) < 0.94)
                        return std::format("The stations of this lift and {} are too close for their queues and crews. Move this one farther away.", otherName);
                    const glm::dvec2 posA = topA ? a.Top : a.Bottom;
                    const glm::dvec2 posB = topB ? b.Top : b.Bottom;
                    const bool onRightOfB = glm::dot(posA - posB, rightB) >= 0.0;
                    // Whether all four pairs of stations and the lines are clear with this line so much farther aside: the
                    // player who moves it by what is asked must not be refused again for another pair.
                    const glm::dvec2 aside = onRightOfB ? rightB : -rightB;
                    const auto clear = [&](f64 metres)
                    {
                        Layout moved = a;
                        moved.Bottom += aside * metres;
                        moved.Top += aside * metres;
                        if (SegmentsDistance(moved.Bottom, moved.Top, b.Bottom, b.Top) < reach - 0.01)
                            return false;
                        return std::ranges::none_of(stationsA, [&](const auto& mine)
                                                    { return mine.second->HasArea() && std::ranges::any_of(stationsB, [&](const auto& theirs)
                                                                                                           { return theirs.second->HasArea() && QuadsOverlap(StationClearQuad(moved, *mine.second, mine.first), StationClearQuad(b, *theirs.second, theirs.first)); }); });
                    };
                    constexpr f64 kLook = 60.0, kStep = 0.5;
                    f64 blocked = kLook;
                    while (blocked > 0.0 && clear(blocked))
                        blocked -= kStep;
                    if (blocked >= kLook)
                        return std::format("The stations of this lift and {} are too close for their queues and crews. Move this one farther away.", otherName);
                    f64 enough = blocked + kStep;
                    for (blocked = std::max(blocked, 0.0); enough - blocked > 0.001;)
                        (clear(0.5 * (blocked + enough)) ? enough : blocked) = 0.5 * (blocked + enough);
                    if (std::abs(glm::dot(upA, upB)) < 0.99999)
                        return std::format("The stations of this lift and {} are too close for their queues and crews. Move this one at least {:.1f} m farther aside.", otherName, shown(enough));
                    return std::format("The stations of this lift and {} are too close for their queues and crews: keep at least {:.1f} m between the two lines. Move it aside.", otherName,
                                       shown(std::abs(glm::dot(posA - posB, rightB)) + enough));
                }
            }
        }

        if (SegmentsDistance(a.Bottom, a.Top, b.Bottom, b.Top) >= reach - 0.01)
            return std::nullopt;
        if (!line.Type->Aerial && !other.Type->Aerial)
        {
            if (SegmentsIntersect(a.Bottom, a.Top, b.Bottom, b.Top))
                return std::format("The line would cross {}. The riders of both stand on the snow, so keep at least {:.1f} m between the two lines.", otherName, shown(reach));
            return std::format("The line is too close to {}: keep at least {:.1f} m between the two lines. Move it farther aside.", otherName, shown(reach));
        }
        for (const glm::dvec2 station : { a.Bottom, a.Top })
        {
            if (SegmentDistance(station, b.Bottom, b.Top) < reach)
                return std::format("A station would stand too close to {}: keep at least {:.1f} m between the two lines. Move it aside.", otherName, shown(reach));
        }
        for (const glm::dvec2 station : { b.Bottom, b.Top })
        {
            if (SegmentDistance(station, a.Bottom, a.Top) < reach)
                return std::format("The line would pass too close to a station of {}: keep at least {:.1f} m between the two lines. Move the line.", otherName, shown(reach));
        }
        for (i32 i = 1; i + 1 < a.Supports.Num(); ++i)
        {
            if (SegmentDistance(a.PointAt(a.Supports[i].Distance), b.Bottom, b.Top) < bandB + kSideBySideMargin)
                return std::format("A tower would stand too close to {}: keep at least {:.1f} m from its line. Move the line, or place the towers yourself with Shift-click.", otherName, shown(bandB + kSideBySideMargin));
        }
        for (i32 i = 1; i + 1 < b.Supports.Num(); ++i)
        {
            if (SegmentDistance(b.PointAt(b.Supports[i].Distance), a.Bottom, a.Top) < bandA + kSideBySideMargin)
                return std::format("The line would pass too close to a tower of {}: keep at least {:.1f} m from it. Move the line.", otherName, shown(bandA + kSideBySideMargin));
        }

        // A surface lift's riders stand on the ground: without the height field's
        // cell lines the ground between two readings is not bounded, so the
        // crossing is not allowed.
        if ((!line.Type->Aerial || !other.Type->Aerial) && !breaks)
            return std::format("How close the line comes to {} cannot be measured. Keep at least {:.1f} m between the two lines.", otherName, shown(reach));
        const f64 crossingReach = bandA + bandB;
        const Overlap overA = OverlapOf(line, other, crossingReach, ground, breaks);
        const Overlap overB = OverlapOf(other, line, crossingReach, ground, breaks);
        if (overA.Unreadable || overB.Unreadable)
            return std::format("How close the line comes to {} cannot be measured. Keep at least {:.1f} m between the two lines.", otherName, shown(reach));
        // The bands come within reach, but no interval of one lies in the other's:
        // the gap cannot be checked, so the crossing is not allowed.
        if (!overA.Any || !overB.Any)
            return std::format("The line passes {} too closely: keep at least {:.1f} m between the two lines. Move it farther away.", otherName, shown(reach));
        // The line whose loaded rope runs higher where they meet is the upper one.
        const bool lineAbove = overA.RopeSum / overA.Count >= overB.RopeSum / overB.Count;
        const Overlap& upper = lineAbove ? overA : overB;
        const Overlap& lower = lineAbove ? overB : overA;
        const bool upperAerial = lineAbove ? line.Type->Aerial : other.Type->Aerial;
        const f64 gap = upper.LowestBottom - lower.HighestTop;
        const f64 need = std::max(line.Type->CrossingClearance, other.Type->CrossingClearance);
        if (!upperAerial || gap < need)
            return std::format("The line crosses {} with {:.1f} m between them and needs {:.1f} m. Raise the towers with ], or cross "
                               "somewhere else.",
                               otherName, gap, need);
        return std::nullopt;
    }

    bool TrailSpan::Overlaps(glm::dvec2 a, glm::dvec2 b, f64 radius) const
    {
        const glm::dvec2 start(From.Position), end(To.Position);
        // The larger width only rejects faraway candidates. Inside the
        // strip, use the two sloping edges and both round end caps.
        if (SegmentsDistance(start, end, a, b) >= std::max(From.HalfWidth, To.HalfWidth) + radius)
            return false;
        if (OloEngine::CorridorMask::DistanceToEdge(a, From, To) < 0.0 ||
            OloEngine::CorridorMask::DistanceToEdge(b, From, To) < 0.0)
            return true;
        if (!(radius > 0.0))
            return false; // tower centre
        const auto axis = end - start;
        const auto normal = glm::normalize(glm::dvec2(-axis.y, axis.x));
        const auto cap = [&](glm::dvec2 centre, glm::dvec2 outward, f64 width)
        {
            // Clip the capsule axis to the cap's outward half-plane.
            // From inside that plane the closest point is on the diameter.
            if (SegmentsDistance(a, b, centre - width * normal, centre + width * normal) < radius)
                return true;
            const f64 da = glm::dot(a - centre, outward);
            const f64 db = glm::dot(b - centre, outward);
            if (da <= 0.0 && db <= 0.0)
                return false;
            const auto clipped = (da < 0.0 || db < 0.0) ? a + (b - a) * (da / (da - db)) : a;
            return SegmentDistance(centre, da < 0.0 ? clipped : a, db < 0.0 ? clipped : b) < radius + width;
        };
        if (cap(start, -axis, From.HalfWidth) || cap(end, axis, To.HalfWidth))
            return true;
        for (f64 side : { -1.0, 1.0 })
            if (SegmentsDistance(a, b, start + side * From.HalfWidth * normal, end + side * To.HalfWidth * normal) < radius)
                return true;
        return false;
    }

    std::optional<TrailConflict> CheckCrossing(const CrossingLine& lift, const TrailSpan& trail,
                                               const Breaks& breaks, const BandCeiling& ceiling)
    {
        using Kind = TrailConflict::Kind;
        const auto& line = *lift.Line;
        const auto& type = *lift.Type;
        const f64 band = SweptHalfWidth(type, lift.HalfWidth);
        if (!trail.Overlaps(line.Bottom, line.Top, band))
            return {};
        using Join = TrailSpan::Join;
        if (trail.Station != Join::Bottom && trail.Overlaps(line.Bottom, line.Bottom, band))
            return TrailConflict{ Kind::Station, line.Bottom };
        if (trail.Station != Join::Top && trail.Overlaps(line.Top, line.Top, band))
            return TrailConflict{ Kind::Station, line.Top };
        for (i32 i = 1; i + 1 < line.Supports.Num(); ++i)
        {
            const auto tower = line.PointAt(line.Supports[i].Distance);
            if (trail.Overlaps(tower, tower, 0.0))
                return TrailConflict{ Kind::Tower, tower };
        }

        // EXP-05: allow the default 24 m piste to leave a joined station.
        // Clip the cable at the edge of this area, including its swept radius.
        // Wider trails must clear every remaining part of the line.
        const f64 approach = 12.0 + band;
        const f64 begin = trail.Station == Join::Bottom ? approach : 0.0;
        const f64 end = line.Horizontal - (trail.Station == Join::Top ? approach : 0.0);
        if (end <= begin || !trail.Overlaps(line.PointAt(begin), line.PointAt(end), band))
            return {};
        // Where on the lift's line this part of the trail comes nearest.
        const auto nearest = [&]
        {
            const glm::dvec2 middle = 0.5 * (glm::dvec2(trail.From.Position) + glm::dvec2(trail.To.Position));
            return line.PointAt(std::clamp(glm::dot(middle - line.Bottom, line.Direction()), begin, end));
        };
        if (!type.Aerial)
            return TrailConflict{ Kind::Track, nearest() };
        if (!breaks || !ceiling)
            return TrailConflict{ Kind::Unmeasured, nearest() };

        const auto at = CrossingSamples(line, breaks);
        f64 first = end, last = begin;
        f64 bottom = std::numeric_limits<f64>::infinity();
        for (i32 i = 0; i + 1 < at.Num(); ++i)
        {
            const f64 from = std::max(begin, at[i]);
            const f64 to = std::min(end, at[i + 1]);
            if (to <= from || !trail.Overlaps(line.PointAt(from), line.PointAt(to), band))
                continue;
            first = std::min(first, from);
            last = std::max(last, to);
            const f64 low = CarrierBottom(line, type, from, to, RopeHeightAt(line, type, from, true), RopeHeightAt(line, type, to, true));
            bottom = std::min(bottom, low);
        }
        if (last <= first || !std::isfinite(bottom))
            return TrailConflict{ Kind::Unmeasured, nearest() };
        const auto crest = ceiling(line.PointAt(first), line.PointAt(last), band, trail);
        if (!crest || !std::isfinite(*crest))
            return TrailConflict{ Kind::Unmeasured, nearest() };
        constexpr f64 skierHeight = 2.0; // EXP-05, metres above the ski surface.
        const f64 gap = bottom - (*crest + skierHeight);
        if (gap < type.CrossingClearance)
            return TrailConflict{ Kind::LowRope, line.PointAt(0.5 * (first + last)), gap, type.CrossingClearance };
        return {};
    }

    std::string Describe(const TrailConflict& conflict, const Geometry& type)
    {
        const std::string name = NameInASentence(type);
        switch (conflict.What)
        {
            case TrailConflict::Kind::Station:
                return std::format("A station of the {} is in the way. Go round it, or click on it to start or end the piste there.", name);
            case TrailConflict::Kind::Tower:
                return std::format("A tower of the {} is in the way. Go round it, or make the piste narrower.", name);
            case TrailConflict::Kind::Track:
                return std::format("Nobody can ski across the track of the {}. Go round its top or its bottom station.", name);
            case TrailConflict::Kind::LowRope:
                if (conflict.Gap < 0.05)
                    return std::format("The {} is too low here to ski under. Pass below it farther up or down.", name);
                return std::format("The {} passes only {:.1f} m above the skiers here and needs {:.1f} m. Pass below it farther up or down.", name,
                                   conflict.Gap, conflict.Needed);
            case TrailConflict::Kind::Unmeasured:
                break;
        }
        return std::format("How high the {} is here cannot be measured. Pass below it farther up or down.", name);
    }
} // namespace Kestrel::LiftLine
