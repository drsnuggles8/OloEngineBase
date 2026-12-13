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

namespace Kestrel::LiftLine
{
    using namespace OloEngine;

    namespace
    {
        constexpr f64 kEpsilon = 1.0e-9;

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
            f64 Value = 0.0; // the worst clearance or the gradient
            f64 At = 0.0;
        };

        // What the ground can do between two samples that the samples do not show:
        // per sample, the extra clearance the loaded rope needs (Low) and the extra
        // height the empty rope may be above the ground (High) for the bends either
        // side of it (Allowances).
        struct Allowance
        {
            f64 Low = 0.0;
            f64 High = 0.0;
        };

        // The ground along a line is read every kProfileStep metres and taken as
        // linear between samples. A height field bends between its own cells, so
        // one bend can fall between two samples: a crest there stands above the
        // straight line between them by at most (slope before − slope after) ×
        // step / 4, a hollow lies below it by the reverse. The slopes either side of
        // the bend are those of the neighbouring intervals. The loaded rope itself
        // sags below its chord between samples by at most step² / (8 × catenary).
        // With these added, the clearance holds between samples too, unless the
        // ground bends more than once within one step.
        TArray<Allowance> Allowances(const Samples& samples, f64 catenary)
        {
            const i32 count = samples.Num();
            TArray<Allowance> result;
            result.Init(Allowance{}, count);
            if (count < 2)
                return result;
            const auto slope = [&](i32 i)
            {
                i = std::clamp(i, 0, count - 2);
                const f64 run = samples[i + 1].Distance - samples[i].Distance;
                return run > 0.0 ? (samples[i + 1].Height - samples[i].Height) / run : 0.0;
            };
            for (i32 i = 0; i + 1 < count; ++i)
            {
                const f64 step = samples[i + 1].Distance - samples[i].Distance;
                const f64 bend = slope(i - 1) - slope(i + 1);
                const f64 crest = std::max(0.0, bend) * step * 0.25 + step * step / (8.0 * catenary);
                const f64 hollow = std::max(0.0, -bend) * step * 0.25;
                for (const i32 k : { i, i + 1 })
                {
                    result[k].Low = std::max(result[k].Low, crest);
                    result[k].High = std::max(result[k].High, hollow);
                }
            }
            return result;
        }

        SpanCheck CheckSpan(const Geometry& geometry, const Samples& samples, const TArray<Allowance>& allowances, i32 from, const Support& start,
                            i32 to, const Support& end)
        {
            SpanCheck check;
            const f64 run = end.Distance - start.Distance;
            const auto span = Catenary::Solve(run, TopOf(end) - TopOf(start), geometry.Catenary);
            if (!span)
                return { Refusal::Clearance, false, 0.0, start.Distance };
            const f64 need = geometry.MinClearance;
            f64 least = std::numeric_limits<f64>::infinity();
            f64 leastAt = start.Distance;
            f64 most = -std::numeric_limits<f64>::infinity();
            f64 mostAt = start.Distance;
            for (i32 k = from + 1; k < to; ++k)
            {
                const auto& sample = samples[k];
                const f64 x = sample.Distance - start.Distance;
                const f64 loaded = TopOf(start) + Catenary::HeightAt(*span, x) - sample.Height;
                const f64 empty = TopOf(start) + (TopOf(end) - TopOf(start)) * (x / run) - sample.Height;
                // Against the ground as it may bend before the next sample.
                if (loaded - allowances[k].Low < least)
                {
                    least = loaded - allowances[k].Low;
                    leastAt = sample.Distance;
                }
                if (empty + allowances[k].High > most)
                {
                    most = empty + allowances[k].High;
                    mostAt = sample.Distance;
                }
            }
            if (least < need - kEpsilon)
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

        // The envelope over the stretch of `line` whose band overlaps `other`'s.
        struct Overlap
        {
            bool Any = false;
            bool Unreadable = false;
            f64 LowestBottom = std::numeric_limits<f64>::infinity();
            f64 HighestTop = -std::numeric_limits<f64>::infinity();
            f64 RopeSum = 0.0;
            u32 Count = 0;
        };

        Overlap OverlapOf(const CrossingLine& line, const CrossingLine& other, f64 reach, const TerrainProfile::HeightQuery& ground)
        {
            Overlap overlap;
            const Layout& layout = *line.Line;
            const auto pieces = static_cast<u32>(std::max(1.0, std::ceil(layout.Horizontal / kProfileStep)));
            for (u32 i = 0; i <= pieces; ++i)
            {
                const f64 distance = layout.Horizontal * (static_cast<f64>(i) / static_cast<f64>(pieces));
                const glm::dvec2 point = layout.PointAt(distance);
                if (SegmentDistance(point, other.Line->Bottom, other.Line->Top) >= reach)
                    continue;
                const auto height = ground(point);
                if (!height)
                {
                    overlap.Unreadable = true;
                    return overlap;
                }
                const Envelope envelope = EnvelopeAt(layout, *line.Type, distance, *height);
                overlap.Any = true;
                overlap.LowestBottom = std::min(overlap.LowestBottom, envelope.Bottom);
                overlap.HighestTop = std::max(overlap.HighestTop, envelope.Top);
                overlap.RopeSum += RopeHeightAt(layout, *line.Type, distance, true);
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
                    const Blocked& blocked)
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

        const std::array<glm::dvec2, 2> ends{ bottom, top };
        const auto profile = TerrainProfile::SampleLine(ends, kProfileStep, ground);
        if (!profile)
            return Refuse(Refusal::Shape, "The lift line could not be measured.");
        if (!profile->IsComplete())
            return Refuse(Refusal::Land, std::format("The line leaves the buildable ground {:.0f} m from the bottom station.", *profile->MissingAt));
        const Samples& samples = profile->Samples;
        const i32 last = samples.Num() - 1;
        const f64 rise = samples[last].Height - samples[0].Height;
        if (rise < 0.0)
            return Refuse(Refusal::Gradient, "The top station must not be lower than the bottom station: a lift carries its riders uphill.");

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

        // Where a tower may stand: ground no steeper than the type allows over
        // two samples either side, and not under another lift.
        const auto slopeAt = [&](i32 i)
        {
            const i32 a = std::max(0, i - 2);
            const i32 b = std::min(last, i + 2);
            const f64 run = samples[b].Distance - samples[a].Distance;
            return run > 0.0 ? std::abs(samples[b].Height - samples[a].Height) / run : 0.0;
        };
        TArray<bool> standable;
        standable.Init(false, samples.Num());
        for (i32 i = 1; i < last; ++i)
            standable[i] = slopeAt(i) <= geometry.MaxTowerSlope + kEpsilon && !(blocked && blocked(samples[i].Position));

        // Each pinned tower stands on the sample nearest to it.
        TArray<i32> pinnedSamples;
        for (const f64 along : pinned)
        {
            const auto index = static_cast<i32>(std::llround(along / horizontal * static_cast<f64>(last)));
            const i32 sample = std::clamp(index, 1, last - 1);
            if (!pinnedSamples.IsEmpty() && sample <= pinnedSamples.Last())
                return Refuse(Refusal::Shape, std::format("Pinned towers stand at least {:.0f} m apart.", geometry.MinSpan));
            if (!standable[sample])
                return Refuse(Refusal::Span, std::format("A tower cannot stand {:.0f} m along the line: the ground is {:.0f} % steep there, or "
                                                         "another lift runs over it.",
                                                         samples[sample].Distance, Percent(slopeAt(sample))));
            pinnedSamples.Add(sample);
        }

        // Tower heights from the lowest (raised by the player's margin) up, in
        // fixed steps, never above the type's tallest tower or its highest rope.
        const f64 lowest = geometry.MinTowerHeight + margin;
        const f64 tallest = std::min(geometry.MaxTowerHeight, geometry.MaxClearance);
        const auto steps = tallest >= lowest ? static_cast<i32>(std::floor((tallest - lowest) / kTowerHeightStep + kEpsilon)) : -1;
        if (steps < 0)
            return Refuse(Refusal::Clearance, std::format("A {}'s towers stand at most {:.1f} m tall: they cannot be raised {:.1f} m.", name, tallest,
                                                          margin));

        const TArray<Allowance> allowances = Allowances(samples, geometry.Catenary);
        Layout line;
        line.Bottom = bottom;
        line.Top = top;
        line.Horizontal = horizontal;
        line.Rise = rise;
        line.Length = std::sqrt(horizontal * horizontal + rise * rise);
        line.Supports.Add({ 0.0, samples[0].Height, geometry.StationRopeHeight, false });

        i32 current = 0;
        i32 nextPinned = 0;
        while (current != last)
        {
            const Support start = line.Supports.Last();
            const bool toPin = nextPinned < pinnedSamples.Num();
            const i32 limit = toPin ? pinnedSamples[nextPinned] : last;
            const f64 limitDistance = samples[limit].Distance;
            if (limitDistance - start.Distance < geometry.MinSpan - kEpsilon)
                return Refuse(Refusal::Shape, std::format("Pinned towers and stations stand at least {:.0f} m apart.", geometry.MinSpan));

            i32 farthest = current;
            while (farthest < limit && samples[farthest + 1].Distance - start.Distance <= geometry.MaxSpan + kEpsilon)
                ++farthest;

            bool found = false;
            bool evaluated = false;
            SpanCheck nearest;
            Support chosen;
            for (i32 j = farthest; j > current; --j)
            {
                const f64 run = samples[j].Distance - start.Distance;
                if (run < geometry.MinSpan - kEpsilon)
                    break;
                const bool fixed = j == limit;
                if (!fixed && (limitDistance - samples[j].Distance < geometry.MinSpan - kEpsilon || !standable[j]))
                    continue;
                evaluated = true;
                Support end{ samples[j].Distance, samples[j].Height, geometry.StationRopeHeight, fixed && toPin };
                if (j == last)
                {
                    const SpanCheck check = CheckSpan(geometry, samples, allowances, current, start, j, end);
                    if (check.Fail == Refusal::None)
                    {
                        chosen = end;
                        found = true;
                        break;
                    }
                    nearest = check;
                    continue;
                }
                // The lowest tower that keeps the loaded rope's clearance: a taller
                // tower raises the whole span, so the search is a bisection.
                const auto withHeight = [&](i32 step)
                {
                    end.Height = lowest + kTowerHeightStep * static_cast<f64>(step);
                    return CheckSpan(geometry, samples, allowances, current, start, j, end);
                };
                i32 low = 0;
                i32 high = steps;
                SpanCheck check = withHeight(high);
                if (check.Fail == Refusal::Clearance && !check.TooHigh)
                {
                    nearest = check;
                    continue;
                }
                while (low < high)
                {
                    const i32 middle = (low + high) / 2;
                    const SpanCheck probe = withHeight(middle);
                    if (probe.Fail == Refusal::Clearance && !probe.TooHigh)
                        low = middle + 1;
                    else
                        high = middle;
                }
                // The lowest height that keeps the clearance; a taller one may still
                // be needed for an aerial span's gradient (the empty rope only rises
                // further above the ground with height, so that failure is final).
                for (i32 step = low; step <= steps; ++step)
                {
                    check = withHeight(step);
                    if (check.Fail != Refusal::Gradient)
                        break;
                }
                if (check.Fail == Refusal::None)
                {
                    chosen = end;
                    found = true;
                    break;
                }
                nearest = check;
            }
            if (!found)
            {
                if (!evaluated)
                    return Refuse(Refusal::Span, std::format("No tower can stand between {:.0f} m and {:.0f} m along the line: the ground is too "
                                                             "steep or another lift runs there, and a {} spans at most {:.0f} m.",
                                                             start.Distance + geometry.MinSpan,
                                                             std::min(start.Distance + geometry.MaxSpan, limitDistance), name, geometry.MaxSpan));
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
            line.Supports.Add(chosen);
            for (i32 k = current + 1; k <= last; ++k)
            {
                if (samples[k].Distance >= chosen.Distance - kEpsilon)
                {
                    current = k;
                    break;
                }
            }
            if (toPin && current == limit)
                ++nextPinned;
        }

        // The finished line's least clearance and its rope length.
        line.LeastClearance = std::numeric_limits<f64>::infinity();
        i32 span = 0;
        for (i32 k = 1; k < last; ++k)
        {
            while (span + 2 < line.Supports.Num() && samples[k].Distance > line.Supports[span + 1].Distance)
                ++span;
            const Support& from = line.Supports[span];
            const Support& to = line.Supports[span + 1];
            if (samples[k].Distance <= from.Distance + kEpsilon || samples[k].Distance >= to.Distance - kEpsilon)
                continue;
            const f64 clearance = SpanHeight(from, to, geometry.Catenary, samples[k].Distance, true) - samples[k].Height;
            if (clearance < line.LeastClearance)
            {
                line.LeastClearance = clearance;
                line.LeastClearanceAt = samples[k].Distance;
            }
        }
        if (!std::isfinite(line.LeastClearance))
            line.LeastClearance = geometry.StationRopeHeight;
        for (i32 i = 1; i < line.Supports.Num(); ++i)
        {
            const Support& from = line.Supports[i - 1];
            const Support& to = line.Supports[i];
            if (const auto rope = Catenary::Solve(to.Distance - from.Distance, TopOf(to) - TopOf(from), geometry.Catenary))
                line.RopeLength += Catenary::Length(*rope);
        }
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
        if (!overA.Any || !overB.Any)
            return std::nullopt;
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
