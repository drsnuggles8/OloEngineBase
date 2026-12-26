#include "OloEnginePCH.h"
#include "OloEngine/Renderer/LODVisibleError.h"

#include "OloEngine/Math/Math.h"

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

        // 0 to 5: the axis and direction `normal` points along most.
        [[nodiscard]] u64 FacingOf(const glm::dvec3& normal)
        {
            f64 const x = normal.x < 0.0 ? -normal.x : normal.x;
            f64 const y = normal.y < 0.0 ? -normal.y : normal.y;
            f64 const z = normal.z < 0.0 ? -normal.z : normal.z;
            if (x >= y && x >= z)
            {
                return normal.x < 0.0 ? 1u : 0u;
            }
            return y >= z ? (normal.y < 0.0 ? 3u : 2u) : (normal.z < 0.0 ? 5u : 4u);
        }

        // Places along a space-filling curve through a box: near each other on it is near in space.
        class CurveOrder
        {
          public:
            // In f64: neither the size of a mesh nor its inverse overflows there.
            CurveOrder(const glm::dvec3& low, const glm::dvec3& high) : m_Low(low)
            {
                f64 const size = std::max({ high.x - low.x, high.y - low.y, high.z - low.z });
                m_Scale = size > 0.0 ? 1023.0 / size : 0.0;
            }

            // 30 bits.
            [[nodiscard]] u64 PlaceOf(const glm::dvec3& point) const
            {
                return Step(point.x - m_Low.x) | (Step(point.y - m_Low.y) << 1) | (Step(point.z - m_Low.z) << 2);
            }

          private:
            // One of 1024 steps, its bits spread to every third. 0 for an offset that is not finite, which no
            // caller passes.
            [[nodiscard]] u64 Step(f64 offset) const
            {
                f64 const steps = offset * m_Scale;
                u64 value = steps > 0.0 && steps < 1024.0 ? static_cast<u64>(steps) : 0u;
                value = (value | (value << 16)) & 0x030000ffull;
                value = (value | (value << 8)) & 0x0300f00full;
                value = (value | (value << 4)) & 0x030c30c3ull;
                return (value | (value << 2)) & 0x09249249ull;
            }

            glm::dvec3 m_Low;
            f64 m_Scale = 0.0;
        };

        // The triangles of one surface in a bounding volume hierarchy. Trees over separate ranges of
        // the triangle list share the node array, so one object holds a tree per UV island.
        //
        // The queries are written out in scalars: they are millions per model, and an unoptimised
        // build (the sanitizer jobs, which build every KESTREL model's levels) spends most of its
        // time inside small vector functions otherwise.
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
                m_Corners.Reserve(triangles);
            }

            // Builds a tree over [begin, end) and returns its root. Reorders the triangles in the range:
            // along a space-filling curve, so that one sort serves every depth and a node takes its box
            // from its children. The shape of the tree only decides which value at or below `enough`
            // NearestSquared returns; to within rounding, no caller goes by that value.
            //
            // `byFacing` keeps triangles that face the same way together, for HasCounterpart: most of
            // what lies near a point of a thin wall or a slat is its other side.
            [[nodiscard]] i32 Build(i32 begin, i32 end, bool byFacing = false)
            {
                if (begin >= end)
                {
                    return kNoTree;
                }
                if (m_Corners.Num() < end)
                {
                    m_Corners.SetNum(end);
                }
                if (end - begin > kLeafTriangles)
                {
                    SortAlongCurve(begin, end, byFacing);
                }
                const Triangle* const triangles = m_Triangles.GetData();
                TriangleCorners* const corners = m_Corners.GetData();
                for (i32 t = begin; t < end; ++t)
                {
                    corners[t] = CornersOf(triangles[t]);
                }
                return BuildNode(begin, end);
            }

            // The squared distance from `point` to the tree's surface, or some value at or below
            // `enough` once the surface is known to be that near.
            [[nodiscard]] f64 NearestSquared(i32 root, const glm::dvec3& point, f64 enough) const
            {
                f64 best = std::numeric_limits<f64>::max();
                Walk(root, point, best, [](const Node&)
                     { return true; }, [&](i32 triangle)
                     {
                         f64 weights[3]; // NOLINT(modernize-avoid-c-arrays)
                         best = std::min(best, DistanceSquared(m_Corners.GetData()[triangle], point, weights));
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
                bool const anyFacing = !(normal.x * normal.x + normal.y * normal.y + normal.z * normal.z > 0.0);
                Walk(root, point, radius, [&](const Node& node)
                     { return anyFacing || MayFace(node, normal); }, [&](i32 triangle)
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
                static constexpr f32 kMost = std::numeric_limits<f32>::max();
                f32 Low[3] = { kMost, kMost, kMost };     // NOLINT(modernize-avoid-c-arrays)
                f32 High[3] = { -kMost, -kMost, -kMost }; // NOLINT(modernize-avoid-c-arrays)
                // A box around the corners' normals, and the least length an interpolated one can have.
                f32 NormalLow[3] = { kMost, kMost, kMost };     // NOLINT(modernize-avoid-c-arrays)
                f32 NormalHigh[3] = { -kMost, -kMost, -kMost }; // NOLINT(modernize-avoid-c-arrays)
                f32 ShortestNormal = kMost;
                i32 First = 0;
                i32 Count = 0; // 0 for an inner node
                i32 Right = 0; // an inner node's second child
            };

            // NOLINTBEGIN(modernize-avoid-c-arrays): plain storage, see the class comment
            struct TriangleCorners
            {
                f64 Position[3][3];
                f64 Normal[3][3];
                f64 ShortestNormal; // the least length of a normal interpolated between the three, or 0
            };
            // NOLINTEND(modernize-avoid-c-arrays)

            [[nodiscard]] TriangleCorners CornersOf(const Triangle& triangle) const
            {
                TriangleCorners corners{};
                for (i32 k = 0; k < 3; ++k)
                {
                    const Vertex& vertex = m_Vertices[static_cast<i32>(triangle.Corners[static_cast<sizet>(k)])];
                    for (i32 axis = 0; axis < 3; ++axis)
                    {
                        corners.Position[k][axis] = vertex.Position[axis];
                        corners.Normal[k][axis] = vertex.Normal[axis];
                    }
                }
                // An interpolated normal is at least as long as its part along the mean of the three, and that
                // part is at least the smallest of the corners' own.
                const f64(&n)[3][3] = corners.Normal;
                f64 const x = n[0][0] + n[1][0] + n[2][0];
                f64 const y = n[0][1] + n[1][1] + n[2][1];
                f64 const z = n[0][2] + n[1][2] + n[2][2];
                if (!std::isfinite(x + y + z))
                {
                    for (auto& normal : corners.Normal) // not usable: position alone decides, as for no normal
                    {
                        std::ranges::fill(normal, 0.0);
                    }
                }
                else if (f64 const length = std::sqrt(x * x + y * y + z * z); length > 1.0e-9)
                {
                    f64 least = std::numeric_limits<f64>::max();
                    for (i32 k = 0; k < 3; ++k)
                    {
                        least = std::min(least, (n[k][0] * x + n[k][1] * y + n[k][2] * z) / length);
                    }
                    corners.ShortestNormal = least > 0.0 ? least : 0.0;
                }
                return corners;
            }

            void SortAlongCurve(i32 begin, i32 end, bool byFacing)
            {
                struct Key
                {
                    u64 Place;
                    Triangle Item;
                    [[nodiscard]] bool operator<(const Key& other) const
                    {
                        return Place < other.Place;
                    }
                };
                i32 const count = end - begin;
                Triangle* const triangles = m_Triangles.GetData() + begin;
                // The first corner stands for the triangle.
                const auto place = [this](const Triangle& triangle)
                { return PositionOf(m_Vertices, triangle.Corners[0]); };
                glm::dvec3 low = place(triangles[0]);
                glm::dvec3 high = low;
                for (i32 t = 1; t < count; ++t)
                {
                    glm::dvec3 const p = place(triangles[t]);
                    low = glm::min(low, p);
                    high = glm::max(high, p);
                }
                CurveOrder const curve(low, high);
                TArray<Key> keys(count);
                Key* const key = keys.GetData();
                for (i32 t = 0; t < count; ++t)
                {
                    key[t].Place = curve.PlaceOf(place(triangles[t]));
                    if (byFacing)
                    {
                        key[t].Place |= FacingOf(m_Vertices[static_cast<i32>(triangles[t].Corners[0])].Normal) << 32;
                    }
                    key[t].Item = triangles[t];
                }
                std::sort(key, key + count);
                for (i32 t = 0; t < count; ++t)
                {
                    triangles[t] = key[t].Item;
                }
            }

            // The node over [begin, end), whose triangles are in their final order.
            i32 BuildNode(i32 begin, i32 end)
            {
                i32 const id = m_Nodes.Num();
                m_Nodes.Add(Node{});
                Node node;
                node.First = begin;
                if (end - begin <= kLeafTriangles)
                {
                    node.Count = end - begin;
                    const TriangleCorners* const corners = m_Corners.GetData();
                    for (i32 t = begin; t < end; ++t)
                    {
                        node.ShortestNormal = std::min(node.ShortestNormal, static_cast<f32>(corners[t].ShortestNormal));
                        for (i32 k = 0; k < 3; ++k)
                        {
                            const f64* const p = corners[t].Position[k];
                            for (i32 axis = 0; axis < 3; ++axis)
                            {
                                auto const value = static_cast<f32>(p[axis]);
                                node.Low[axis] = value < node.Low[axis] ? value : node.Low[axis];
                                node.High[axis] = value > node.High[axis] ? value : node.High[axis];
                                auto const normal = static_cast<f32>(corners[t].Normal[k][axis]);
                                node.NormalLow[axis] = normal < node.NormalLow[axis] ? normal : node.NormalLow[axis];
                                node.NormalHigh[axis] = normal > node.NormalHigh[axis] ? normal : node.NormalHigh[axis];
                            }
                        }
                    }
                }
                else
                {
                    i32 const middle = begin + (end - begin) / 2;
                    i32 const left = BuildNode(begin, middle); // the next node
                    node.Right = BuildNode(middle, end);
                    const Node* const nodes = m_Nodes.GetData();
                    for (i32 axis = 0; axis < 3; ++axis)
                    {
                        node.Low[axis] = std::min(nodes[left].Low[axis], nodes[node.Right].Low[axis]);
                        node.High[axis] = std::max(nodes[left].High[axis], nodes[node.Right].High[axis]);
                        node.NormalLow[axis] = std::min(nodes[left].NormalLow[axis], nodes[node.Right].NormalLow[axis]);
                        node.NormalHigh[axis] = std::max(nodes[left].NormalHigh[axis], nodes[node.Right].NormalHigh[axis]);
                    }
                    node.ShortestNormal = std::min(nodes[left].ShortestNormal, nodes[node.Right].ShortestNormal);
                }
                m_Nodes[id] = node;
                return id;
            }

            // Whether a triangle below `node` can pass IsCounterpart's test of the facing: the largest dot
            // product with `normal` its normals can have, against the least it needs. The margins cover rounding, for normals of any length.
            [[nodiscard]] static bool MayFace(const Node& node, const glm::dvec3& normal)
            {
                f64 const most = normal.x * (normal.x > 0.0 ? node.NormalHigh[0] : node.NormalLow[0]) +
                                 normal.y * (normal.y > 0.0 ? node.NormalHigh[1] : node.NormalLow[1]) +
                                 normal.z * (normal.z > 0.0 ? node.NormalHigh[2] : node.NormalLow[2]);
                return !(most < 0.999 * kSameFacingCosine * node.ShortestNormal - 1.0e-3);
            }

            // How far `value` lies outside [low, high].
            [[nodiscard]] static f64 Outside(f64 low, f64 high, f64 value)
            {
                return value < low ? low - value : (value > high ? value - high : 0.0);
            }

            [[nodiscard]] static f64 BoxDistanceSquared(const Node& node, const glm::dvec3& point)
            {
                f64 const x = Outside(node.Low[0], node.High[0], point.x);
                f64 const y = Outside(node.Low[1], node.High[1], point.y);
                f64 const z = Outside(node.Low[2], node.High[2], point.z);
                return x * x + y * y + z * z;
            }

            // Visits the triangles of every leaf nearer than `limit`, nearest subtree first, until
            // `visit` returns true. `limit` is read afresh each time, so a visitor may shrink it.
            // A node `enter` refuses is skipped with all below it.
            template<typename Enter, typename Visit>
            void Walk(i32 root, const glm::dvec3& point, const f64& limit, Enter&& enter, Visit&& visit) const
            {
                if (root == kNoTree)
                {
                    return;
                }
                struct Entry
                {
                    i32 Id;
                    f64 DistanceSquared; // from `point` to the node's box
                };
                Entry stack[kMaxDepth]; // NOLINT(modernize-avoid-c-arrays): indexed millions of times
                i32 depth = 0;
                const Node* const nodes = m_Nodes.GetData();
                const auto distanceTo = [&](const Node& node)
                { return enter(node) ? BoxDistanceSquared(node, point) : std::numeric_limits<f64>::infinity(); };
                stack[depth++] = { root, distanceTo(nodes[root]) };
                while (depth > 0)
                {
                    Entry const entry = stack[--depth];
                    if (entry.DistanceSquared > limit)
                    {
                        continue;
                    }
                    const Node& node = nodes[entry.Id];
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
                    Entry nearChild{ entry.Id + 1, distanceTo(nodes[entry.Id + 1]) };
                    Entry farChild{ node.Right, distanceTo(nodes[node.Right]) };
                    if (farChild.DistanceSquared < nearChild.DistanceSquared)
                    {
                        std::swap(nearChild, farChild);
                    }
                    if (farChild.DistanceSquared <= limit)
                    {
                        stack[depth++] = farChild;
                    }
                    if (nearChild.DistanceSquared <= limit)
                    {
                        stack[depth++] = nearChild;
                    }
                }
            }

            // Squared distance from `point` to the triangle, and the barycentric weights of the nearest
            // point. A triangle whose corners lie on a line (a border edge stored as one) is that line.
            [[nodiscard]] static f64 DistanceSquared(const TriangleCorners& triangle, const glm::dvec3& point, f64 (&weights)[3])
            {
                const f64(&p)[3][3] = triangle.Position;
                f64 const abx = p[1][0] - p[0][0];
                f64 const aby = p[1][1] - p[0][1];
                f64 const abz = p[1][2] - p[0][2];
                f64 const acx = p[2][0] - p[0][0];
                f64 const acy = p[2][1] - p[0][1];
                f64 const acz = p[2][2] - p[0][2];
                f64 const apx = point.x - p[0][0];
                f64 const apy = point.y - p[0][1];
                f64 const apz = point.z - p[0][2];
                f64 const abab = abx * abx + aby * aby + abz * abz;
                f64 const abac = abx * acx + aby * acy + abz * acz;
                f64 const acac = acx * acx + acy * acy + acz * acz;
                if (f64 const determinant = abab * acac - abac * abac; determinant > 0.0)
                {
                    f64 const apab = apx * abx + apy * aby + apz * abz;
                    f64 const apac = apx * acx + apy * acy + apz * acz;
                    f64 const v = (acac * apab - abac * apac) / determinant;
                    f64 const w = (abab * apac - abac * apab) / determinant;
                    if (v >= 0.0 && w >= 0.0 && v + w <= 1.0)
                    {
                        weights[0] = 1.0 - v - w;
                        weights[1] = v;
                        weights[2] = w;
                        f64 const x = apx - abx * v - acx * w;
                        f64 const y = apy - aby * v - acy * w;
                        f64 const z = apz - abz * v - acz * w;
                        return x * x + y * y + z * z;
                    }
                }
                f64 best = std::numeric_limits<f64>::max();
                for (i32 from = 0; from < 3; ++from)
                {
                    i32 const to = from == 2 ? 0 : from + 1;
                    f64 const ex = p[to][0] - p[from][0];
                    f64 const ey = p[to][1] - p[from][1];
                    f64 const ez = p[to][2] - p[from][2];
                    f64 const rx = point.x - p[from][0];
                    f64 const ry = point.y - p[from][1];
                    f64 const rz = point.z - p[from][2];
                    f64 const length = ex * ex + ey * ey + ez * ez;
                    f64 along = length > 0.0 ? (rx * ex + ry * ey + rz * ez) / length : 0.0;
                    along = along < 0.0 ? 0.0 : (along > 1.0 ? 1.0 : along);
                    f64 const x = rx - ex * along;
                    f64 const y = ry - ey * along;
                    f64 const z = rz - ez * along;
                    if (f64 const distance = x * x + y * y + z * z; distance < best)
                    {
                        best = distance;
                        weights[0] = weights[1] = weights[2] = 0.0;
                        weights[from] = 1.0 - along;
                        weights[to] = along;
                    }
                }
                return best;
            }

            [[nodiscard]] bool IsCounterpart(i32 index, const glm::dvec3& point, const glm::dvec3& normal, f64 radiusSquared) const
            {
                const TriangleCorners& triangle = m_Corners.GetData()[index];
                f64 weights[3] = {}; // NOLINT(modernize-avoid-c-arrays)
                if (!(DistanceSquared(triangle, point, weights) <= radiusSquared))
                {
                    return false;
                }
                const f64(&n)[3][3] = triangle.Normal;
                f64 const x = weights[0] * n[0][0] + weights[1] * n[1][0] + weights[2] * n[2][0];
                f64 const y = weights[0] * n[0][1] + weights[1] * n[1][1] + weights[2] * n[2][1];
                f64 const z = weights[0] * n[0][2] + weights[1] * n[1][2] + weights[2] * n[2][2];
                f64 const length = std::sqrt(x * x + y * y + z * z);
                // No usable normal on either side: position alone decides.
                if (!(length > 1.0e-9) || !(normal.x * normal.x + normal.y * normal.y + normal.z * normal.z > 0.0))
                {
                    return true;
                }
                return x * normal.x + y * normal.y + z * normal.z >= kSameFacingCosine * length;
            }

            const TArray<Vertex>& m_Vertices;
            TArray<Triangle> m_Triangles;
            TArray<TriangleCorners> m_Corners; // of m_Triangles, for the queries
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

        // MeasureLostSurface tries the triangle the sample before found. In this order that is a neighbour
        // facing the same way, and most samples need no search.
        CurveOrder const curve(low, high);
        for (TArray<Sample>& samples : m_Samples)
        {
            struct Key
            {
                u64 Place = 0; // facing, place, index: one order, whatever the sort does with equal keys
                [[nodiscard]] bool operator<(const Key& other) const
                {
                    return Place < other.Place;
                }
            };
            i32 const count = samples.Num();
            TArray<Key> keys(count);
            for (i32 i = 0; i < count; ++i)
            {
                keys[i].Place = (FacingOf(samples[i].Normal) << 61) | (curve.PlaceOf(samples[i].Position) << 31) | static_cast<u64>(i);
            }
            std::sort(keys.GetData(), keys.GetData() + count);
            TArray<Sample> ordered;
            ordered.Reserve(count);
            for (i32 i = 0; i < count; ++i)
            {
                ordered.Add(samples[static_cast<i32>(keys[i].Place & 0x7fffffffull)]);
            }
            samples = MoveTemp(ordered);
        }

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
            i32 const root = surface.Build(0, surface.Num(), true);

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
                Sample last;
                bool found = false;
                i32 remaining = 0;
                for (i32 i = 0; i < left.Num(); ++i)
                {
                    Sample const sample = left[i];
                    // Copies of a part in one place give the same sample again.
                    if (i == 0 || !Math::BitwiseEqual(sample.Position, last.Position) || !Math::BitwiseEqual(sample.Normal, last.Normal))
                    {
                        found = surface.HasCounterpart(root, sample.Position, sample.Normal, radius * radius, hint);
                        last = sample;
                    }
                    if (found)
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
