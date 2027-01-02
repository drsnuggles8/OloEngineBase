#include "OloEnginePCH.h"

#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Network/KestrelPisteGrade.h"

#include "Kestrel/Content/KestrelContent.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <vector>
#include <limits>

namespace Kestrel::PisteNetwork
{
    using namespace OloEngine;

    namespace
    {
        glm::dvec2 Ground(Point point)
        {
            return { point.X, point.Z };
        }

        using Strip = std::array<glm::dvec2, 4>;

        Strip MakeStrip(const Sample& from, const Sample& to)
        {
            const auto first = Ground(from.Position);
            const auto last = Ground(to.Position);
            const auto direction = glm::normalize(last - first);
            const glm::dvec2 across(-direction.y, direction.x);
            const auto firstOffset = across * (from.Width / 2.0);
            const auto lastOffset = across * (to.Width / 2.0);
            return { first + firstOffset, last + lastOffset, last - lastOffset, first - firstOffset };
        }

        bool Separated(const Strip& from, const Strip& other)
        {
            for (sizet index = 0; index < from.size(); ++index)
            {
                const auto edge = from[(index + 1) % from.size()] - from[index];
                const glm::dvec2 normal(-edge.y, edge.x);
                const auto project = [&](const auto& point)
                { return glm::dot(normal, point - from[index]); };
                const auto a = std::ranges::minmax_element(from, {}, project);
                const auto b = std::ranges::minmax_element(other, {}, project);
                if (project(*a.max) <= project(*b.min) || project(*b.max) <= project(*a.min))
                    return true;
            }
            return false;
        }

        bool Intersect(const Strip& a, const Strip& b)
        {
            return !Separated(a, b) && !Separated(b, a);
        }

        // Test a ribbon beyond the join apron. Two ribbons tapering away from
        // a shared node can overlap locally, but cannot double-count a long
        // shared section. The apron scales with the two widths at the join.
        bool OverlapsPastJoin(const Strip& from, const Strip& other, bool joinAtStart, f64 fraction)
        {
            if (fraction >= 1.0)
                return false;
            if (fraction <= 0.0)
                return Intersect(from, other);
            Strip trimmed = from;
            if (joinAtStart)
            {
                trimmed[0] = glm::mix(from[0], from[1], fraction);
                trimmed[3] = glm::mix(from[3], from[2], fraction);
            }
            else
            {
                trimmed[1] = glm::mix(from[1], from[0], fraction);
                trimmed[2] = glm::mix(from[2], from[3], fraction);
            }
            return Intersect(trimmed, other);
        }

        TArray<f64> SampleDistances(const Corridor& corridor)
        {
            TArray<f64> distances;
            distances.Reserve(corridor.Samples.Num());
            distances.Add(0.0);
            const i32 count = corridor.Samples.Num();
            for (i32 i = 1; i < count; ++i)
            {
                const auto delta = Ground(corridor.Samples[i].Position) - Ground(corridor.Samples[i - 1].Position);
                distances.Add(distances.Last() + glm::length(delta));
            }
            return distances;
        }

        bool Diverges(glm::dvec2 a, glm::dvec2 b)
        {
            const f64 cross = a.x * b.y - a.y * b.x;
            return std::abs(cross) > 0.5 || glm::dot(a, b) <= 0.0;
        }

        // What lies between two intervals of one profile that touch.
        struct Turn
        {
            enum class Kind : u8
            {
                None, // straight subdivisions
                One,  // one bend: a corner, or a curve cut into short pieces
                More
            };
            Kind What = Kind::None;
            i32 Middle = 0; // the sample the bend is measured from
        };

        // An overlap can belong to one bend only if the profile turns one way between the two intervals,
        // by less than half a turn altogether.
        Turn FindTurn(const Corridor& corridor, i32 first, i32 last)
        {
            const auto delta = [&](i32 i)
            { return Ground(corridor.Samples[i + 1].Position) - Ground(corridor.Samples[i].Position); };
            const auto side = [](glm::dvec2 a, glm::dvec2 b)
            {
                const f64 cross = a.x * b.y - a.y * b.x;
                return static_cast<i32>(cross > 0.5) - static_cast<i32>(cross < -0.5);
            };
            const glm::dvec2 start = delta(first);
            Turn turn;
            i32 way = 0;
            TArray<i32> corners;
            for (i32 i = first + 1; i <= last; ++i)
            {
                const auto incoming = delta(i - 1), outgoing = delta(i);
                if (!Diverges(incoming, outgoing))
                    continue;
                const i32 now = side(incoming, outgoing);
                if (!corners.IsEmpty() && (now != way || side(start, outgoing) != way))
                    return { Turn::Kind::More, 0 };
                way = now;
                corners.Add(i);
            }
            if (corners.IsEmpty())
                return turn;
            return { Turn::Kind::One, corners[corners.Num() / 2] };
        }

        struct Bounds
        {
            glm::dvec2 Min;
            glm::dvec2 Max;
        };

        Bounds CorridorBounds(const Corridor& corridor)
        {
            constexpr f64 extreme = std::numeric_limits<f64>::max();
            Bounds bounds{ glm::dvec2(extreme), glm::dvec2(-extreme) };
            for (const Sample& sample : corridor.Samples)
            {
                const auto point = Ground(sample.Position);
                const glm::dvec2 radius(sample.Width / 2.0);
                bounds.Min = glm::min(bounds.Min, point - radius);
                bounds.Max = glm::max(bounds.Max, point + radius);
            }
            return bounds;
        }

        bool BoundsOverlap(const Bounds& a, const Bounds& b)
        {
            return a.Min.x < b.Max.x && b.Min.x < a.Max.x && a.Min.y < b.Max.y && b.Min.y < a.Max.y;
        }

        f64 ApronFraction(const TArray<f64>& distances, i32 interval, bool fromStart, f64 apron)
        {
            const f64 start = distances[interval];
            const f64 end = distances[interval + 1];
            const f64 beforeInterval = fromStart ? start : distances.Last() - end;
            return (apron - beforeInterval) / (end - start);
        }

        bool Overlap(const Corridor& a, i32 i, const TArray<f64>& aDistances,
                     const Corridor& b, i32 j, const TArray<f64>& bDistances)
        {
            const auto aStrip = MakeStrip(a.Samples[i], a.Samples[i + 1]);
            const auto bStrip = MakeStrip(b.Samples[j], b.Samples[j + 1]);
            if (!Intersect(aStrip, bStrip))
                return false;

            if (a.Edge.Key == b.Edge.Key)
            {
                const auto turn = FindTurn(a, i, j);
                if (turn.What == Turn::Kind::More)
                    return true;
                // Two pieces of one straight line meet edge to edge. Their strips can still share
                // a rounding error.
                if (turn.What == Turn::Kind::None)
                    return false;

                const i32 bend = turn.Middle;
                const auto join = Ground(a.Samples[bend].Position);
                const auto aRay = Ground(a.Samples[bend - 1].Position) - join;
                const auto bRay = Ground(a.Samples[bend + 1].Position) - join;
                const f64 apron = 2.0 * a.Samples[bend].Width;
                const f64 aApron = apron - (aDistances[bend] - aDistances[i + 1]);
                const f64 bApron = apron - (aDistances[j] - aDistances[bend]);
                return !Diverges(aRay, bRay) ||
                       OverlapsPastJoin(aStrip, bStrip, false, aApron / (aDistances[i + 1] - aDistances[i])) ||
                       OverlapsPastJoin(bStrip, aStrip, true, bApron / (aDistances[j + 1] - aDistances[j]));
            }

            // Distance is measured from the registered node along the whole
            // profile, so the join rule covers all intervals within the apron.
            const i32 aLast = a.Samples.Num() - 1;
            const i32 bLast = b.Samples.Num() - 1;
            for (const bool aStart : { true, false })
            {
                const Id aNode = aStart ? a.Edge.From : a.Edge.To;
                const i32 aEnd = aStart ? 0 : aLast;
                const auto aRay = Ground(a.Samples[aStart ? 1 : aLast - 1].Position) - Ground(a.Samples[aEnd].Position);
                for (const bool bStart : { true, false })
                {
                    if (aNode != (bStart ? b.Edge.From : b.Edge.To))
                        continue;
                    const i32 bEnd = bStart ? 0 : bLast;
                    const auto bRay = Ground(b.Samples[bStart ? 1 : bLast - 1].Position) - Ground(b.Samples[bEnd].Position);
                    const f64 apron = static_cast<f64>(a.Samples[aEnd].Width) + b.Samples[bEnd].Width;
                    if (Diverges(aRay, bRay) &&
                        !OverlapsPastJoin(aStrip, bStrip, aStart, ApronFraction(aDistances, i, aStart, apron)) &&
                        !OverlapsPastJoin(bStrip, aStrip, bStart, ApronFraction(bDistances, j, bStart, apron)))
                        return false;
                }
            }

            return true;
        }

        const ContentDefinition* FindRule(const ContentDatabase& database, std::string_view id)
        {
            const auto* rule = database.Find(id);
            return rule && std::string_view(rule->Type) == Content::kPisteRule ? rule : nullptr;
        }

        u32 MinimumWidth(const ContentDefinition* rule, u32 requested)
        {
            const auto defined = rule ? rule->GetInteger("MinimumWidthCm").value_or(0) : 0;
            return std::max(requested, static_cast<u32>(defined));
        }
    } // namespace

    std::string_view Describe(GeometryReason reason)
    {
        switch (reason)
        {
            case GeometryReason::BelowMinimumWidth:
                return "The corridor is narrower than the selected minimum width.";
            case GeometryReason::AboveMaximumGradient:
                return "The terrain exceeds the assessed rating's allowed gradient.";
            case GeometryReason::UnjoinedIntersection:
                return "The corridor overlaps itself or another corridor away from an intentional join.";
            case GeometryReason::DanglingEnd:
                return "The corridor ends at a junction with no continuation in the required direction.";
            case GeometryReason::MissingRatingRule:
                return "The named piste or assessed rating rule is missing.";
            case GeometryReason::InvalidMinimumWidth:
                return "Choose a positive minimum width for this validation.";
            case GeometryReason::InvalidCorridor:
                return "The corridor must have registered endpoints and a valid terrain profile.";
        }
        return {};
    }

    std::optional<i32> SampleHeight(const TerrainData& terrain, Point position, Point origin, Point extent, f32 heightScaleMetres)
    {
        if (extent.X <= 0 || extent.Z <= 0 || terrain.GetResolution() < 2 || !std::isfinite(heightScaleMetres))
            return std::nullopt;
        const auto relative = Ground(position) - Ground(origin);
        if (relative.x < 0 || relative.y < 0 || relative.x > extent.X || relative.y > extent.Z)
            return std::nullopt;
        const auto x = static_cast<f32>(relative.x / extent.X);
        const auto z = static_cast<f32>(relative.y / extent.Z);
        const f64 cm = std::round(static_cast<f64>(terrain.GetHeightAt(x, z)) * heightScaleMetres * 100.0);
        if (!terrain.HasCurrentCPUHeights() || !std::isfinite(cm) || cm < std::numeric_limits<i32>::min() || cm > std::numeric_limits<i32>::max())
            return std::nullopt;
        return static_cast<i32>(cm);
    }

    namespace
    {
        // The place where the line is too steep for the rule, if there is one. A piste is measured over all of its
        // sections: a steep stretch does not end where another piste joins.
        void ValidateGrade(std::span<const Corridor* const> line, const ContentDefinition& rule, TArray<GeometryIssue>& issues)
        {
            std::vector<GradePoint> run;
            std::vector<GeometryIssue> places;
            for (const Corridor* corridor : line)
            {
                for (i32 i = 0; i < corridor->Samples.Num(); ++i)
                {
                    const Sample& sample = corridor->Samples[i];
                    const glm::dvec2 at = glm::dvec2(sample.Position.X, sample.Position.Z) / 100.0;
                    const f64 along = run.empty() ? 0.0 : run.back().Along + (i ? glm::length(at - run.back().At) : 0.0);
                    run.push_back({ along, sample.Height / 100.0, 0, at });
                    places.push_back({ GeometryReason::AboveMaximumGradient, corridor->Edge.Key, 0, static_cast<u32>(i) });
                }
            }
            if (const GradeReading reading = ReadGrade(rule, run); !reading.Fits)
                issues.Add(places[static_cast<sizet>(reading.At)]);
        }
    } // namespace

    void Network::ValidateGeometry(const Corridor& corridor, u32 minimumWidthCm, TArray<GeometryIssue>& issues) const
    {
        const auto& edge = corridor.Edge;
        const auto& samples = corridor.Samples;
        const i32 last = samples.Num() - 1;
        const auto distances = SampleDistances(corridor);
        for (i32 i = 0; i <= last; ++i)
        {
            if (samples[i].Width < minimumWidthCm)
                issues.Add({ GeometryReason::BelowMinimumWidth, edge.Key, 0, static_cast<u32>(i) });
            if (i == last)
                continue;

            for (i32 j = i + 1; j < last; ++j)
            {
                if (Overlap(corridor, i, distances, corridor, j, distances))
                    issues.Add({ GeometryReason::UnjoinedIntersection, edge.Key, edge.Key, static_cast<u32>(i) });
            }
        }

        const auto bounds = CorridorBounds(corridor);
        for (const auto& [id, other] : m_Corridors)
        {
            if (edge.Key == id || !BoundsOverlap(bounds, CorridorBounds(other)))
                continue;
            const i32 otherLast = other.Samples.Num() - 1;
            const auto otherDistances = SampleDistances(other);
            bool found = false;
            for (i32 i = 0; i < last && !found; ++i)
            {
                for (i32 j = 0; j < otherLast; ++j)
                {
                    if (Overlap(corridor, i, distances, other, j, otherDistances))
                    {
                        issues.Add({ GeometryReason::UnjoinedIntersection, edge.Key, id, static_cast<u32>(i) });
                        found = true;
                        break;
                    }
                }
            }
        }

        const auto dangling = [&](Id node, const std::set<Id>& adjacent)
        {
            return (m_Nodes.at(node).Kind == NodeKind::Junction || m_Nodes.at(node).Kind == NodeKind::Inserted) &&
                   std::ranges::none_of(adjacent, [&](Id id)
                                        { return id != edge.Key; });
        };
        if (dangling(edge.From, m_Graph.Nodes.at(edge.From).Incoming))
            issues.Add({ GeometryReason::DanglingEnd, edge.Key, edge.From, 0 });
        if (dangling(edge.To, m_Graph.Nodes.at(edge.To).Outgoing))
            issues.Add({ GeometryReason::DanglingEnd, edge.Key, edge.To, static_cast<u32>(last) });
    }

    TArray<GeometryIssue> Network::ValidatePiste(Id piste, u32 minimumWidthCm, const ContentDatabase& rules) const
    {
        const auto named = m_Pistes.find(piste);
        if (named == m_Pistes.end())
            return { { GeometryReason::MissingRatingRule } };
        const auto* rule = FindRule(rules, std::string_view(named->second.Assessed));
        const u32 width = MinimumWidth(rule, minimumWidthCm);
        TArray<GeometryIssue> issues;
        if (!rule)
            issues.Add({ GeometryReason::MissingRatingRule });
        if (width == 0)
            issues.Add({ GeometryReason::InvalidMinimumWidth });
        std::vector<const Corridor*> line;
        for (const Id segment : named->second.Segments)
        {
            line.push_back(&m_Corridors.at(segment));
            ValidateGeometry(*line.back(), width, issues);
        }
        if (rule)
            ValidateGrade(line, *rule, issues);
        return issues;
    }

    TArray<GeometryIssue> Network::PreviewCorridor(const CorridorEdit& corridor, u32 minimumWidthCm, std::string_view assessedRule,
                                                   const ContentDatabase& rules) const
    {
        if (!Check(corridor).empty())
            return { { GeometryReason::InvalidCorridor, corridor.Edge.Key } };
        const auto* rule = FindRule(rules, assessedRule);
        const u32 width = MinimumWidth(rule, minimumWidthCm);
        TArray<GeometryIssue> issues;
        if (!rule)
            issues.Add({ GeometryReason::MissingRatingRule, corridor.Edge.Key });
        if (width == 0)
            issues.Add({ GeometryReason::InvalidMinimumWidth, corridor.Edge.Key });
        const Corridor drawn{ corridor.Edge, TArray<Sample>(corridor.Samples.data(), static_cast<i32>(corridor.SampleCount)) };
        ValidateGeometry(drawn, width, issues);
        const Corridor* const line = &drawn;
        if (rule)
            ValidateGrade({ &line, 1 }, *rule, issues);
        return issues;
    }
} // namespace Kestrel::PisteNetwork
