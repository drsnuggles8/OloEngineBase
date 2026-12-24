#include "OloEnginePCH.h"
#include "OloEngine/Renderer/LODVisibleError.h"

#include <glm/common.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <unordered_map>
#include <utility>

namespace OloEngine
{
    namespace
    {
        // A lost region is one whose nearest counterpart is at least this share of its side away:
        // half, the distance from the middle of a hole to its edge.
        constexpr f64 kLostDistancePerSide = 0.5;
        // How much of a square of that side the lost surface must fill. The search cubes lie on a
        // fixed grid, so a region is usually split over several.
        constexpr f64 kLostFill = 0.35;
        // Surfaces more than about 45 degrees apart are not each other's counterpart: the light on
        // one says nothing about the light on the other.
        constexpr f64 kSameFacingCosine = 0.7;
        // The smallest region worth a search, as a share of the mesh.
        constexpr f64 kSmallestRegion = 1.0e-4;

        [[nodiscard]] glm::dvec3 PositionOf(const TArray<Vertex>& vertices, u32 index)
        {
            return glm::dvec3(vertices[static_cast<i32>(index)].Position);
        }

        // 0 for a triangle without area or with a non-finite corner; both are skipped everywhere.
        [[nodiscard]] f64 TriangleArea(const TArray<Vertex>& vertices, u32 a, u32 b, u32 c)
        {
            glm::dvec3 const pa = PositionOf(vertices, a);
            f64 const area = 0.5 * glm::length(glm::cross(PositionOf(vertices, b) - pa, PositionOf(vertices, c) - pa));
            return std::isfinite(area) ? area : 0.0;
        }

        // The triangles of one surface in a bounding volume hierarchy. Trees over separate ranges of
        // the triangle list share the node array, so one object holds a tree per UV island.
        class TriangleTree
        {
          public:
            struct Triangle
            {
                std::array<u32, 3> Corners{};
            };
            static constexpr i32 kNoTree = -1;

            explicit TriangleTree(const TArray<Vertex>& vertices) : m_Vertices(vertices)
            {
            }

            void Add(u32 a, u32 b, u32 c)
            {
                m_Triangles.Add(Triangle{ { a, b, c } });
            }
            [[nodiscard]] i32 Num() const
            {
                return m_Triangles.Num();
            }
            void Reserve(i32 triangles)
            {
                m_Triangles.Reserve(triangles);
            }

            // Builds a tree over [begin, end) and returns its root. Reorders the triangles in the range.
            [[nodiscard]] i32 Build(i32 begin, i32 end)
            {
                if (begin >= end)
                {
                    return kNoTree;
                }
                i32 const id = m_Nodes.Num();
                m_Nodes.Add(Node{});
                Node node;
                glm::vec3 centreLow(std::numeric_limits<f32>::max());
                glm::vec3 centreHigh(std::numeric_limits<f32>::lowest());
                for (i32 t = begin; t < end; ++t)
                {
                    for (u32 const corner : m_Triangles[t].Corners)
                    {
                        glm::vec3 const& p = m_Vertices[static_cast<i32>(corner)].Position;
                        node.Low = glm::min(node.Low, p);
                        node.High = glm::max(node.High, p);
                    }
                    glm::vec3 const centre = CornerSum(m_Triangles[t]);
                    centreLow = glm::min(centreLow, centre);
                    centreHigh = glm::max(centreHigh, centre);
                }
                node.First = begin;
                node.Count = end - begin;
                if (node.Count > kLeafTriangles)
                {
                    glm::vec3 const spread = centreHigh - centreLow;
                    i32 axis = spread.y > spread.x ? 1 : 0;
                    axis = spread.z > spread[axis] ? 2 : axis;
                    i32 const middle = begin + node.Count / 2;
                    Triangle* const data = m_Triangles.GetData();
                    std::nth_element(data + begin, data + middle, data + end,
                                     [&](const Triangle& x, const Triangle& y)
                                     { return CornerSum(x)[axis] < CornerSum(y)[axis]; });
                    node.Count = 0; // an inner node: its left child is the next node
                    (void)Build(begin, middle);
                    node.Right = Build(middle, end);
                }
                m_Nodes[id] = node;
                return id;
            }

            // The squared distance from `point` to the tree's surface, or some value at or below
            // `enough` once the surface is known to be that near.
            [[nodiscard]] f64 NearestSquared(i32 root, const glm::dvec3& point, f64 enough) const
            {
                f64 best = std::numeric_limits<f64>::max();
                Walk(root, point, best, [&](i32 triangle)
                     {
                         glm::dvec3 weights;
                         best = std::min(best, DistanceSquared(m_Triangles[triangle], point, weights));
                         return best <= enough; });
                return best;
            }

            // Whether the surface has a point within sqrt(radiusSquared) of `point` that faces along
            // `normal` (a zero normal accepts any). `hint` is a triangle to try first and receives the
            // one found: consecutive queries lie side by side.
            [[nodiscard]] bool HasCounterpart(i32 root, const glm::dvec3& point, const glm::dvec3& normal,
                                              f64 radiusSquared, i32& hint) const
            {
                if (hint >= 0 && IsCounterpart(hint, point, normal, radiusSquared))
                {
                    return true;
                }
                bool found = false;
                f64 radius = radiusSquared;
                Walk(root, point, radius, [&](i32 triangle)
                     {
                         found = IsCounterpart(triangle, point, normal, radiusSquared);
                         if (found)
                         {
                             hint = triangle;
                         }
                         return found; });
                return found;
            }

          private:
            static constexpr i32 kLeafTriangles = 4;
            // A median split halves the range, so the depth is log2 of a 32-bit count at most.
            static constexpr i32 kMaxDepth = 64;

            struct Node
            {
                glm::vec3 Low{ std::numeric_limits<f32>::max() };
                glm::vec3 High{ std::numeric_limits<f32>::lowest() };
                i32 First = 0;
                i32 Count = 0; // 0 for an inner node
                i32 Right = 0; // an inner node's second child
            };

            [[nodiscard]] glm::vec3 CornerSum(const Triangle& triangle) const
            {
                return m_Vertices[static_cast<i32>(triangle.Corners[0])].Position +
                       m_Vertices[static_cast<i32>(triangle.Corners[1])].Position +
                       m_Vertices[static_cast<i32>(triangle.Corners[2])].Position;
            }

            [[nodiscard]] static f64 BoxDistanceSquared(const Node& node, const glm::dvec3& point)
            {
                glm::dvec3 const outside =
                    glm::max(glm::max(glm::dvec3(node.Low) - point, point - glm::dvec3(node.High)), glm::dvec3(0.0));
                return glm::dot(outside, outside);
            }

            // Visits the triangles of every leaf nearer than `limit`, nearest subtree first, until
            // `visit` returns true. `limit` is read afresh each time, so a visitor may shrink it.
            template<typename Visit>
            void Walk(i32 root, const glm::dvec3& point, const f64& limit, Visit&& visit) const
            {
                if (root == kNoTree)
                {
                    return;
                }
                std::array<i32, kMaxDepth> stack{};
                i32 depth = 0;
                stack[static_cast<sizet>(depth++)] = root;
                while (depth > 0)
                {
                    i32 const id = stack[static_cast<sizet>(--depth)];
                    const Node& node = m_Nodes[id];
                    if (BoxDistanceSquared(node, point) > limit)
                    {
                        continue;
                    }
                    if (node.Count > 0)
                    {
                        for (i32 t = node.First; t < node.First + node.Count; ++t)
                        {
                            if (visit(t))
                            {
                                return;
                            }
                        }
                        continue;
                    }
                    i32 nearChild = id + 1;
                    i32 farChild = node.Right;
                    if (BoxDistanceSquared(m_Nodes[farChild], point) < BoxDistanceSquared(m_Nodes[nearChild], point))
                    {
                        std::swap(nearChild, farChild);
                    }
                    stack[static_cast<sizet>(depth++)] = farChild;
                    stack[static_cast<sizet>(depth++)] = nearChild;
                }
            }

            // Squared distance from `point` to the triangle, and the barycentric weights of the nearest
            // point. A triangle whose corners lie on a line (a border edge stored as one) is that line.
            [[nodiscard]] f64 DistanceSquared(const Triangle& triangle, const glm::dvec3& point, glm::dvec3& weights) const
            {
                std::array<glm::dvec3, 3> const corner = { PositionOf(m_Vertices, triangle.Corners[0]),
                                                           PositionOf(m_Vertices, triangle.Corners[1]),
                                                           PositionOf(m_Vertices, triangle.Corners[2]) };
                glm::dvec3 const ab = corner[1] - corner[0];
                glm::dvec3 const ac = corner[2] - corner[0];
                glm::dvec3 const ap = point - corner[0];
                f64 const abab = glm::dot(ab, ab);
                f64 const abac = glm::dot(ab, ac);
                f64 const acac = glm::dot(ac, ac);
                if (f64 const determinant = abab * acac - abac * abac; determinant > 0.0)
                {
                    f64 const apab = glm::dot(ap, ab);
                    f64 const apac = glm::dot(ap, ac);
                    f64 const v = (acac * apab - abac * apac) / determinant;
                    f64 const w = (abab * apac - abac * apab) / determinant;
                    if (v >= 0.0 && w >= 0.0 && v + w <= 1.0)
                    {
                        weights = glm::dvec3(1.0 - v - w, v, w);
                        glm::dvec3 const offset = ap - ab * v - ac * w;
                        return glm::dot(offset, offset);
                    }
                }
                f64 best = std::numeric_limits<f64>::max();
                for (i32 from = 0; from < 3; ++from)
                {
                    i32 const to = (from + 1) % 3;
                    glm::dvec3 const edge = corner[static_cast<sizet>(to)] - corner[static_cast<sizet>(from)];
                    glm::dvec3 const relative = point - corner[static_cast<sizet>(from)];
                    f64 const length = glm::dot(edge, edge);
                    f64 const along = length > 0.0 ? std::clamp(glm::dot(relative, edge) / length, 0.0, 1.0) : 0.0;
                    glm::dvec3 const offset = relative - edge * along;
                    if (f64 const distance = glm::dot(offset, offset); distance < best)
                    {
                        best = distance;
                        weights = glm::dvec3(0.0);
                        weights[from] = 1.0 - along;
                        weights[to] = along;
                    }
                }
                return best;
            }

            [[nodiscard]] bool IsCounterpart(i32 index, const glm::dvec3& point, const glm::dvec3& normal, f64 radiusSquared) const
            {
                const Triangle& triangle = m_Triangles[index];
                glm::dvec3 weights(0.0);
                if (!(DistanceSquared(triangle, point, weights) <= radiusSquared))
                {
                    return false;
                }
                glm::dvec3 shading(0.0);
                for (i32 k = 0; k < 3; ++k)
                {
                    shading += weights[k] * glm::dvec3(m_Vertices[static_cast<i32>(triangle.Corners[static_cast<sizet>(k)])].Normal);
                }
                f64 const length = glm::length(shading);
                // No usable normal on either side: position alone decides.
                if (!(length > 1.0e-9) || !(glm::dot(normal, normal) > 0.0))
                {
                    return true;
                }
                return glm::dot(shading, normal) >= kSameFacingCosine * length;
            }

            const TArray<Vertex>& m_Vertices;
            TArray<Triangle> m_Triangles;
            TArray<Node> m_Nodes;
        };

        // The edges only one triangle uses, as (low index << 32 | high index).
        [[nodiscard]] TArray<u64> BorderEdges(const TArray<Vertex>& vertices, const TArray<TArray<u32>>& parts)
        {
            TArray<u64> edges;
            for (const TArray<u32>& part : parts)
            {
                for (i32 t = 0; t + 2 < part.Num(); t += 3)
                {
                    if (!(TriangleArea(vertices, part[t], part[t + 1], part[t + 2]) > 0.0))
                    {
                        continue;
                    }
                    for (i32 k = 0; k < 3; ++k)
                    {
                        auto const [low, high] = std::minmax(part[t + k], part[t + (k + 1) % 3]);
                        edges.Add((static_cast<u64>(low) << 32) | high);
                    }
                }
            }
            std::sort(edges.GetData(), edges.GetData() + edges.Num());
            i32 kept = 0;
            for (i32 i = 0; i < edges.Num();)
            {
                i32 next = i + 1;
                while (next < edges.Num() && edges[next] == edges[i])
                {
                    ++next;
                }
                if (next == i + 1)
                {
                    edges[kept++] = edges[i];
                }
                i = next;
            }
            edges.SetNum(kept, EAllowShrinking::No);
            return edges;
        }

        // Puts items [0, count) in order of `keyOf` (0 .. keyCount - 1): returns the start of each
        // key's run in `order`, with one more entry for the end.
        template<typename KeyOf>
        [[nodiscard]] TArray<i32> GroupByKey(i32 count, i32 keyCount, KeyOf&& keyOf, TArray<i32>& order)
        {
            TArray<i32> start(keyCount + 1, 0);
            for (i32 i = 0; i < count; ++i)
            {
                ++start[keyOf(i) + 1];
            }
            for (i32 key = 0; key < keyCount; ++key)
            {
                start[key + 1] += start[key];
            }
            TArray<i32> cursor = start;
            order.SetNum(count);
            for (i32 i = 0; i < count; ++i)
            {
                order[cursor[keyOf(i)]++] = i;
            }
            return start;
        }
    } // namespace

    LODVisibleError::LODVisibleError(const TArray<Vertex>& vertices, const TArray<TArray<u32>>& sourceParts)
        : m_Vertices(vertices), m_SourceParts(sourceParts)
    {
        OLO_PROFILE_FUNCTION();

        i32 const vertexCount = vertices.Num();

        // ---- LOD 0's box and samples ----------------------------------------------------------
        glm::dvec3 low(std::numeric_limits<f64>::max());
        glm::dvec3 high(std::numeric_limits<f64>::lowest());
        m_Samples.SetNum(sourceParts.Num());
        for (i32 p = 0; p < sourceParts.Num(); ++p)
        {
            const TArray<u32>& part = sourceParts[p];
            m_Samples[p].Reserve(part.Num() / 3);
            for (i32 t = 0; t + 2 < part.Num(); t += 3)
            {
                Sample sample;
                sample.Area = TriangleArea(vertices, part[t], part[t + 1], part[t + 2]);
                if (!(sample.Area > 0.0))
                {
                    continue;
                }
                for (i32 k = 0; k < 3; ++k)
                {
                    glm::dvec3 const position = PositionOf(vertices, part[t + k]);
                    low = glm::min(low, position);
                    high = glm::max(high, position);
                    sample.Position += position / 3.0;
                    sample.Normal += glm::dvec3(vertices[static_cast<i32>(part[t + k])].Normal);
                }
                f64 const length = glm::length(sample.Normal);
                sample.Normal = (std::isfinite(length) && length > 1.0e-9) ? sample.Normal / length : glm::dvec3(0.0);
                m_Samples[p].Add(sample);
            }
        }
        if (low.x > high.x)
        {
            return; // no triangle with an area: nothing to lose
        }
        m_Origin = low;
        glm::dvec3 const size = high - low;
        m_Extent = std::max({ size.x, size.y, size.z });

        // ---- UV islands -----------------------------------------------------------------------
        TArray<i32> parent(vertexCount);
        for (i32 v = 0; v < vertexCount; ++v)
        {
            parent[v] = v;
        }
        auto find = [&parent](i32 v)
        {
            while (parent[v] != v)
            {
                parent[v] = parent[parent[v]];
                v = parent[v];
            }
            return v;
        };
        TArray<u8> used(vertexCount, u8{ 0 });
        for (const TArray<u32>& part : sourceParts)
        {
            for (i32 t = 0; t + 2 < part.Num(); t += 3)
            {
                i32 const root = find(static_cast<i32>(part[t]));
                used[static_cast<i32>(part[t])] = 1;
                for (i32 k = 1; k < 3; ++k)
                {
                    used[static_cast<i32>(part[t + k])] = 1;
                    if (i32 const other = find(static_cast<i32>(part[t + k])); other != root)
                    {
                        parent[other] = root;
                    }
                }
            }
        }
        m_IslandOfVertex.Init(-1, vertexCount);
        TArray<i32> islandOfRoot(vertexCount, -1);
        for (i32 v = 0; v < vertexCount; ++v)
        {
            if (used[v] != 0)
            {
                i32& island = islandOfRoot[find(v)];
                if (island < 0)
                {
                    island = m_IslandCount++;
                }
                m_IslandOfVertex[v] = island;
            }
        }

        // ---- Their borders --------------------------------------------------------------------
        TArray<u64> const edges = BorderEdges(vertices, sourceParts);
        TArray<i32> order;
        TArray<i32> const start = GroupByKey(edges.Num(), m_IslandCount, [&](i32 e)
                                             { return m_IslandOfVertex[static_cast<i32>(edges[e] >> 32)]; }, order);
        TriangleTree borders(vertices);
        borders.Reserve(edges.Num());
        m_IslandBorderPoints.SetNum(m_IslandCount);
        TArray<i32> borderRoot(m_IslandCount, TriangleTree::kNoTree);
        for (i32 island = 0; island < m_IslandCount; ++island)
        {
            TArray<u32>& points = m_IslandBorderPoints[island];
            points.Reserve(2 * (start[island + 1] - start[island]));
            for (i32 i = start[island]; i < start[island + 1]; ++i)
            {
                u64 const edge = edges[order[i]];
                auto const a = static_cast<u32>(edge >> 32);
                auto const b = static_cast<u32>(edge & 0xffffffffu);
                borders.Add(a, b, b);
                points.Add(a);
                points.Add(b);
            }
            std::sort(points.GetData(), points.GetData() + points.Num());
            points.SetNum(static_cast<i32>(std::unique(points.GetData(), points.GetData() + points.Num()) - points.GetData()), EAllowShrinking::No);
            borderRoot[island] = borders.Build(start[island], start[island + 1]);
        }

        // ---- Their widths ---------------------------------------------------------------------
        //
        // Twice the largest distance a point of the island has from its border; three times, for a
        // triangle's centre (a strip of two triangles has no inner vertex, and its centres lie a third
        // of the width in). A rolled-up island (a pipe) is far wider flat than seen: its surface cannot
        // hold a disc of that width, so its area bounds it.
        TArray<f64> depth(m_IslandCount, 0.0);
        TArray<f64> area(m_IslandCount, 0.0);
        for (const TArray<u32>& part : sourceParts)
        {
            for (i32 t = 0; t + 2 < part.Num(); t += 3)
            {
                i32 const island = m_IslandOfVertex[static_cast<i32>(part[t])];
                f64 const triangleArea = TriangleArea(vertices, part[t], part[t + 1], part[t + 2]);
                if (!(triangleArea > 0.0))
                {
                    continue;
                }
                area[island] += triangleArea;
                if (borderRoot[island] == TriangleTree::kNoTree)
                {
                    continue;
                }
                auto deepen = [&](const glm::dvec3& point, f64 perDistance)
                {
                    f64 const known = depth[island] / perDistance;
                    f64 const distance = std::sqrt(borders.NearestSquared(borderRoot[island], point, known * known));
                    depth[island] = std::max(depth[island], distance * perDistance);
                };
                glm::dvec3 centre(0.0);
                for (i32 k = 0; k < 3; ++k)
                {
                    glm::dvec3 const corner = PositionOf(vertices, part[t + k]);
                    centre += corner / 3.0;
                    deepen(corner, 2.0);
                }
                deepen(centre, 3.0);
            }
        }
        m_IslandWidth.Init(0.0, m_IslandCount);
        for (i32 island = 0; island < m_IslandCount; ++island)
        {
            if (depth[island] > 0.0)
            {
                m_IslandWidth[island] = std::min(depth[island], 4.0 * std::numbers::inv_pi * area[island] / depth[island]);
            }
        }
    }

    LODVisibleError::Result LODVisibleError::Measure(const TArray<TArray<u32>>& levelParts, f64 floor) const
    {
        OLO_PROFILE_FUNCTION();
        OLO_CORE_ASSERT(levelParts.Num() == m_SourceParts.Num(), "LODVisibleError: a level has one part per source part");

        Result result;
        if (!(m_Extent > 0.0))
        {
            return result;
        }
        result.ColourWidth = MeasureColourWidth(levelParts);
        result.LostSurface = MeasureLostSurface(levelParts, std::max(std::isfinite(floor) ? floor : 0.0, result.ColourWidth));
        return result;
    }

    // Every vertex on an island's border in LOD 0, against what is left of that island: a border that
    // moved by a millimetre leaves its old vertices a millimetre away, however long it is and whatever
    // its island's area; an end that was cut off leaves them the length of the cut away. An area
    // cannot tell the two apart. Never more than the island's width: a stripe that loses half its
    // length changes no more than the stripe's width on screen.
    f64 LODVisibleError::MeasureColourWidth(const TArray<TArray<u32>>& levelParts) const
    {
        struct IslandTriangle
        {
            std::array<u32, 3> Corners{};
            i32 Island = 0;
        };
        TArray<IslandTriangle> triangles;
        TArray<u8> kept(m_Vertices.Num(), u8{ 0 });
        for (const TArray<u32>& part : levelParts)
        {
            for (i32 t = 0; t + 2 < part.Num(); t += 3)
            {
                if (!(TriangleArea(m_Vertices, part[t], part[t + 1], part[t + 2]) > 0.0))
                {
                    continue;
                }
                triangles.Add(IslandTriangle{ { part[t], part[t + 1], part[t + 2] }, m_IslandOfVertex[static_cast<i32>(part[t])] });
                for (i32 k = 0; k < 3; ++k)
                {
                    kept[static_cast<i32>(part[t + k])] = 1;
                }
            }
        }
        TArray<i32> order;
        TArray<i32> const start = GroupByKey(triangles.Num(), m_IslandCount, [&](i32 t)
                                             { return triangles[t].Island; }, order);

        f64 widest = 0.0;
        for (i32 island = 0; island < m_IslandCount; ++island)
        {
            f64 const width = m_IslandWidth[island];
            if (width <= widest)
            {
                continue; // cannot raise the maximum
            }
            if (start[island] == start[island + 1])
            {
                widest = width; // gone
                continue;
            }
            TriangleTree surface(m_Vertices);
            surface.Reserve(start[island + 1] - start[island]);
            for (i32 i = start[island]; i < start[island + 1]; ++i)
            {
                std::array<u32, 3> const& corners = triangles[order[i]].Corners;
                surface.Add(corners[0], corners[1], corners[2]);
            }
            i32 const root = surface.Build(0, surface.Num());
            for (u32 const point : m_IslandBorderPoints[island])
            {
                if (kept[static_cast<i32>(point)] != 0)
                {
                    continue;
                }
                f64 const distance = std::sqrt(surface.NearestSquared(root, PositionOf(m_Vertices, point), widest * widest));
                widest = std::max(widest, std::min(distance, width));
                if (widest >= width)
                {
                    break;
                }
            }
        }
        return widest;
    }

    // Looks for ever larger regions. At each size the samples without a counterpart within half that
    // size are left over; when they fill enough of one cube of that size, a region that large is
    // missing. A sample that found its counterpart has it at every larger size too.
    //
    // The first size is twice `floor`: a counterpart no farther than `floor` is what a level charged
    // `floor` promises. Starting lower charges the ordinary spread of a coarser surface a second time,
    // on single samples, and then rounding decides the error (100 times the same mesh stored 40 % less).
    //
    // Counterparts are looked for within the sample's own part. Two parts have two materials, so a
    // roof whose shingles went shows the boards under it, not itself. Within a part nothing is known
    // about colour (ColourWidth charges each island with its own width); a cluster of small islands of
    // ONE material that its neighbours grow over is not a loss, and that is the common case.
    f64 LODVisibleError::MeasureLostSurface(const TArray<TArray<u32>>& levelParts, f64 floor) const
    {
        f64 largest = 0.0;
        for (i32 p = 0; p < m_Samples.Num(); ++p)
        {
            const TArray<u32>& part = levelParts[p];
            if (part.Num() == m_SourceParts[p].Num())
            {
                continue; // a step only removes triangles, so this part is LOD 0's
            }
            TriangleTree surface(m_Vertices);
            surface.Reserve(part.Num() / 3);
            for (i32 t = 0; t + 2 < part.Num(); t += 3)
            {
                if (TriangleArea(m_Vertices, part[t], part[t + 1], part[t + 2]) > 0.0)
                {
                    surface.Add(part[t], part[t + 1], part[t + 2]);
                }
            }
            i32 const root = surface.Build(0, surface.Num());

            TArray<Sample> left = m_Samples[p];
            f64 leftArea = 0.0;
            for (const Sample& sample : left)
            {
                leftArea += sample.Area;
            }
            std::unordered_map<u64, f64> areaInCube;
            for (f64 side = std::max({ floor / kLostDistancePerSide, largest * std::numbers::sqrt2, m_Extent * kSmallestRegion });
                 side <= m_Extent && leftArea >= kLostFill * side * side; side *= std::numbers::sqrt2)
            {
                f64 const radius = side * kLostDistancePerSide;
                areaInCube.clear();
                leftArea = 0.0;
                bool filled = false;
                i32 hint = -1;
                i32 remaining = 0;
                for (i32 i = 0; i < left.Num(); ++i)
                {
                    Sample const sample = left[i];
                    if (surface.HasCounterpart(root, sample.Position, sample.Normal, radius * radius, hint))
                    {
                        continue;
                    }
                    left[remaining++] = sample;
                    leftArea += sample.Area;
                    // side is at least kSmallestRegion of the extent, so a coordinate needs 14 bits.
                    glm::dvec3 const cube = glm::floor((sample.Position - m_Origin) / side);
                    u64 const key = (static_cast<u64>(cube.x) << 40) | (static_cast<u64>(cube.y) << 20) | static_cast<u64>(cube.z);
                    f64& area = areaInCube[key];
                    // One sample never fills a cube: where the triangles are larger than the cube, a
                    // single centre says how far the surface moved there and not how large the region is.
                    area += std::min(sample.Area, 0.5 * kLostFill * side * side);
                    filled = filled || area >= kLostFill * side * side;
                }
                left.SetNum(remaining, EAllowShrinking::No);
                if (filled)
                {
                    largest = side;
                }
            }
        }
        return largest;
    }
} // namespace OloEngine
