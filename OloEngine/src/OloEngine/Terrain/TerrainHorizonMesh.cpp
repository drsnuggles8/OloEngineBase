#include "OloEnginePCH.h"
#include "OloEngine/Terrain/TerrainHorizonMesh.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace OloEngine
{
    namespace
    {
        struct Triangle
        {
            glm::ivec2 A; // the long side runs from A to B
            glm::ivec2 B;
            glm::ivec2 C; // the right angle

            [[nodiscard]] glm::ivec2 Middle() const
            {
                return (A + B) / 2;
            }
            [[nodiscard]] bool CanSplit() const
            {
                return std::abs(A.x - C.x) + std::abs(A.y - C.y) > 1;
            }
        };

        // The two triangles of the whole tile. Both, and every half of them, wind
        // the way TerrainChunk::BuildGeometry does.
        [[nodiscard]] std::array<Triangle, 2> Roots(i32 last)
        {
            return { Triangle{ { 0, 0 }, { last, last }, { last, 0 } }, Triangle{ { last, last }, { 0, 0 }, { 0, last } } };
        }

        class Field
        {
          public:
            Field(const TerrainData& data, f32 heightScale)
                : m_Heights(data.GetHeightData()), m_Side(static_cast<i32>(data.GetResolution())), m_Scale(heightScale)
            {
            }

            [[nodiscard]] f32 At(glm::ivec2 p) const
            {
                return m_Heights[p.y * m_Side + p.x] * m_Scale;
            }
            [[nodiscard]] i32 Index(glm::ivec2 p) const
            {
                return p.y * m_Side + p.x;
            }
            [[nodiscard]] i32 Last() const
            {
                return m_Side - 1;
            }

          private:
            const TArray<f32>& m_Heights;
            i32 m_Side;
            f32 m_Scale;
        };

        // For each post, how wrong the mesh would be if every triangle whose long
        // side it halves stayed whole, everything below that triangle included.
        // Found bottom up: a triangle's number spells the path to it from the root.
        [[nodiscard]] TArray<f32> SplitErrors(const Field& field, i32 borderStep)
        {
            const i32 last = field.Last();
            TArray<f32> errors;
            errors.Init(0.0f, static_cast<sizet>(last + 1) * (last + 1));
            const i64 smallest = i64{ last } * last;
            const i64 count = 2 * smallest - 2;
            for (i64 number = count - 1; number >= 0; --number)
            {
                i64 path = number + 2;
                const auto roots = Roots(last);
                Triangle t = (path & 1) != 0 ? roots[1] : roots[0];
                while ((path >>= 1) > 1)
                {
                    const glm::ivec2 middle = t.Middle();
                    t = (path & 1) != 0 ? Triangle{ t.C, t.A, middle } : Triangle{ t.B, t.C, middle };
                }
                const glm::ivec2 middle = t.Middle();
                const f32 above = field.At(middle) - 0.5f * (field.At(t.A) + field.At(t.B));
                f32 error = above > 0.0f ? above : -above * TerrainHorizonMesh::kHollowWeight;
                const bool border = middle.x == 0 || middle.y == 0 || middle.x == last || middle.y == last;
                if (border && (middle.x + middle.y) % borderStep == 0)
                    error = std::numeric_limits<f32>::max();
                f32& worst = errors[field.Index(middle)];
                worst = std::max(worst, error);
                if (number < count - smallest)
                {
                    worst = std::max({ worst, errors[field.Index((t.A + t.C) / 2)], errors[field.Index((t.B + t.C) / 2)] });
                }
            }
            return errors;
        }

        template<typename Emit>
        void VisitTriangles(const Field& field, const TArray<f32>& errors, f32 allowed, Emit&& emit)
        {
            TArray<Triangle> open;
            for (const auto& root : Roots(field.Last()))
                open.Add(root);
            while (!open.IsEmpty())
            {
                const Triangle t = open.Last();
                open.Pop(EAllowShrinking::No);
                const glm::ivec2 middle = t.Middle();
                if (t.CanSplit() && errors[field.Index(middle)] > allowed)
                {
                    open.Add(Triangle{ t.C, t.A, middle });
                    open.Add(Triangle{ t.B, t.C, middle });
                }
                else
                {
                    emit(t);
                }
            }
        }

        // Which edge meets the playable square: posts with this x (or z), or none.
        struct Rim
        {
            bool AlongZ = false;
            i32 Fixed = -1;

            [[nodiscard]] bool Holds(glm::ivec2 p) const
            {
                return Fixed >= 0 && (AlongZ ? p.x : p.y) == Fixed;
            }
            [[nodiscard]] i32 Along(glm::ivec2 p) const
            {
                return AlongZ ? p.y : p.x;
            }
        };
    } // namespace

    f32 TerrainHorizonMesh::AllowedErrorMetres(glm::ivec2 tile, f32 extent)
    {
        const i32 ring = std::max(std::abs(tile.x), std::abs(tile.y));
        // A camera can stand at the rim, but the first ring's far half is half a tile away.
        const f32 distance = std::max(static_cast<f32>(ring - 1), 0.5f) * extent;
        return std::max(kMinimumErrorMetres, kErrorPerMetre * distance);
    }

    TerrainHorizonMesh TerrainHorizonMesh::Build(const TerrainData& data, glm::vec2 extent, f32 heightScale, glm::ivec2 tile,
                                                 std::span<const f32> rimMetres, f32 allowedErrorMetres)
    {
        OLO_PROFILE_FUNCTION();

        TerrainHorizonMesh mesh;
        const u32 posts = data.GetResolution();
        if (posts <= kBorderSegments || (posts - 1) % kBorderSegments != 0 || !std::has_single_bit(posts - 1) ||
            data.GetHeightData().Num() != static_cast<i32>(posts * posts))
            return mesh;

        const Field field(data, heightScale);
        const i32 last = field.Last();
        const i32 borderStep = last / static_cast<i32>(kBorderSegments);
        Rim rim;
        i32 rimSteps = 1;
        if ((tile.x == 0) != (tile.y == 0) && rimMetres.size() > posts &&
            (rimMetres.size() - 1) % static_cast<sizet>(last) == 0)
        {
            rim.AlongZ = tile.x != 0;
            rim.Fixed = (rim.AlongZ ? tile.x : tile.y) < 0 ? last : 0;
            rimSteps = static_cast<i32>((rimMetres.size() - 1) / static_cast<sizet>(last));
        }

        const TArray<f32> errors = SplitErrors(field, borderStep);
        TArray<i32> known;
        known.Init(-1, static_cast<sizet>(posts) * posts);
        const f32 invLast = 1.0f / static_cast<f32>(last);

        const auto heightOf = [&](glm::ivec2 p)
        {
            const bool sideEdge = p.x == 0 || p.x == last;
            const bool border = sideEdge || p.y == 0 || p.y == last;
            const i32 along = sideEdge ? p.y : p.x;
            if (!border || rim.Holds(p) || along % borderStep == 0)
                return field.At(p);
            // The neighbour may not have this vertex: stay on the line it draws.
            const i32 low = along / borderStep * borderStep;
            const f32 t = static_cast<f32>(along - low) / static_cast<f32>(borderStep);
            const auto post = [&](i32 a)
            { return field.At(sideEdge ? glm::ivec2(p.x, a) : glm::ivec2(a, p.y)); };
            return glm::mix(post(low), post(low + borderStep), t);
        };
        const auto vertex = [&](glm::ivec2 p)
        {
            i32& index = known[field.Index(p)];
            if (index < 0)
            {
                index = static_cast<i32>(mesh.Vertices.Num());
                const glm::vec2 uv = glm::vec2(p) * invLast;
                mesh.Vertices.Emplace(glm::vec3(uv.x * extent.x, heightOf(p), uv.y * extent.y), uv,
                                      data.GetNormalAt(uv.x, uv.y, extent.x, extent.y, heightScale));
            }
            return static_cast<u32>(index);
        };
        const auto add = [](TArray<u32>& to, u32 a, u32 b, u32 c)
        {
            to.Add(a);
            to.Add(b);
            to.Add(c);
        };

        VisitTriangles(field, errors, allowedErrorMetres, [&](const Triangle& t)
                       {
            const std::array<glm::ivec2, 3> corners{ t.A, t.B, t.C };
            for (u32 side = 0; side < 3; ++side)
            {
                const glm::ivec2 from = corners[side];
                const glm::ivec2 to = corners[(side + 1) % 3];
                if (rimSteps == 1 || !rim.Holds(from) || !rim.Holds(to))
                    continue;
                // A fan from the opposite corner over every post of the rim between the two.
                const u32 apex = vertex(corners[(side + 2) % 3]);
                const i32 first = rim.Along(from) * rimSteps;
                const i32 end = rim.Along(to) * rimSteps;
                const i32 direction = end > first ? 1 : -1;
                u32 previous = vertex(from);
                for (i32 post = first + direction; post != end; post += direction)
                {
                    const f32 along = static_cast<f32>(post) / static_cast<f32>(rimMetres.size() - 1);
                    const f32 across = static_cast<f32>(rim.Fixed) * invLast;
                    const glm::vec2 uv = rim.AlongZ ? glm::vec2(across, along) : glm::vec2(along, across);
                    const u32 next = static_cast<u32>(mesh.Vertices.Num());
                    mesh.Vertices.Emplace(glm::vec3(uv.x * extent.x, rimMetres[static_cast<sizet>(post)], uv.y * extent.y), uv,
                                          data.GetNormalAt(uv.x, uv.y, extent.x, extent.y, heightScale));
                    add(mesh.Indices, previous, next, apex);
                    previous = next;
                }
                add(mesh.Indices, previous, vertex(to), apex);
                return;
            }
            add(mesh.Indices, vertex(t.A), vertex(t.B), vertex(t.C)); });

        // A coarser level splits a subset of the triangles, so its vertices exist.
        f32 allowed = allowedErrorMetres;
        for (u32& count : mesh.ShadowIndexCounts)
        {
            allowed *= kShadowErrorFactor;
            const auto before = mesh.ShadowIndices.Num();
            VisitTriangles(field, errors, allowed, [&](const Triangle& t)
                           { add(mesh.ShadowIndices, vertex(t.A), vertex(t.B), vertex(t.C)); });
            count = static_cast<u32>(mesh.ShadowIndices.Num() - before);
        }
        return mesh;
    }
} // namespace OloEngine
