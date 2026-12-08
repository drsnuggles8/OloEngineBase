#include "OloEnginePCH.h"

#include "Kestrel/Network/KestrelPisteNetwork.h"

#include "Kestrel/Content/KestrelContent.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <algorithm>
#include <array>
#include <cmath>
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

        bool Overlap(const Corridor& a, i32 i, const Corridor& b, i32 j)
        {
            const auto endpoint = [](const Corridor& corridor, i32 index) -> Id
            {
                if (index == 0)
                    return corridor.Edge.From;
                if (index == corridor.Samples.Num() - 1)
                    return corridor.Edge.To;
                return 0;
            };

            const auto aStrip = MakeStrip(a.Samples[i], a.Samples[i + 1]);
            const auto bStrip = MakeStrip(b.Samples[j], b.Samples[j + 1]);

            // Local ribbon overlap is expected at a joined endpoint or a
            // polyline corner. Folding back along the same ray is an overlap,
            // even when the join is declared.
            for (const i32 aEnd : { i, i + 1 })
            {
                for (const i32 bEnd : { j, j + 1 })
                {
                    const Id junction = endpoint(a, aEnd);
                    const bool consecutive = a.Edge.Key == b.Edge.Key && aEnd == bEnd;
                    if (!consecutive && (junction == 0 || junction != endpoint(b, bEnd)))
                        continue;
                    const auto aRay = Ground(a.Samples[2 * i + 1 - aEnd].Position) - Ground(a.Samples[aEnd].Position);
                    const auto bRay = Ground(b.Samples[2 * j + 1 - bEnd].Position) - Ground(b.Samples[bEnd].Position);
                    const f64 cross = aRay.x * bRay.y - aRay.y * bRay.x;
                    if (std::abs(cross) > 0.5 || glm::dot(aRay, bRay) <= 0.0)
                    {
                        const f64 apron = static_cast<f64>(a.Samples[aEnd].Width) + b.Samples[bEnd].Width;
                        return OverlapsPastJoin(aStrip, bStrip, aEnd == i, apron / glm::length(aRay)) ||
                               OverlapsPastJoin(bStrip, aStrip, bEnd == j, apron / glm::length(bRay));
                    }
                }
            }

            return Intersect(aStrip, bStrip);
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
        if (!std::isfinite(cm) || cm < std::numeric_limits<i32>::min() || cm > std::numeric_limits<i32>::max())
            return std::nullopt;
        return static_cast<i32>(cm);
    }

    void Network::ValidateGeometry(const Corridor& corridor, u32 minimumWidthCm, std::optional<f64> maxGradient,
                                   TArray<GeometryIssue>& issues) const
    {
        const auto& edge = corridor.Edge;
        const auto& samples = corridor.Samples;
        const i32 last = samples.Num() - 1;
        for (i32 i = 0; i <= last; ++i)
        {
            if (samples[i].Width < minimumWidthCm)
                issues.Add({ GeometryReason::BelowMinimumWidth, edge.Key, 0, static_cast<u32>(i) });
            if (i == last)
                continue;
            const auto delta = Ground(samples[i + 1].Position) - Ground(samples[i].Position);
            const f64 rise = std::abs(static_cast<f64>(samples[i + 1].Height) - samples[i].Height);
            if (maxGradient && 100.0 * rise > *maxGradient * glm::length(delta))
                issues.Add({ GeometryReason::AboveMaximumGradient, edge.Key, 0, static_cast<u32>(i) });

            for (i32 j = i + 1; j < last; ++j)
            {
                if (Overlap(corridor, i, corridor, j))
                    issues.Add({ GeometryReason::UnjoinedIntersection, edge.Key, edge.Key, static_cast<u32>(i) });
            }
        }

        for (const auto& [id, other] : m_Corridors)
        {
            if (edge.Key == id)
                continue;
            const i32 otherLast = other.Samples.Num() - 1;
            bool found = false;
            for (i32 i = 0; i < last && !found; ++i)
            {
                for (i32 j = 0; j < otherLast; ++j)
                {
                    if (Overlap(corridor, i, other, j))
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
            return m_Nodes.at(node).Kind == NodeKind::Junction &&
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
        const auto grade = rule ? rule->GetNumber("MaxGradientPercent") : std::nullopt;
        for (const Id segment : named->second.Segments)
            ValidateGeometry(m_Corridors.at(segment), width, grade, issues);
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
        const auto grade = rule ? rule->GetNumber("MaxGradientPercent") : std::nullopt;
        ValidateGeometry({ corridor.Edge, TArray<Sample>(corridor.Samples.data(), static_cast<i32>(corridor.SampleCount)) },
                         width, grade, issues);
        return issues;
    }
} // namespace Kestrel::PisteNetwork
