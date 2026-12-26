#include "OloEnginePCH.h"

#include "OloEngine/Renderer/Instancing/RopeRenderer.h"
#include "OloEngine/Renderer/DDGI/DDGICommon.h"
#include "OloEngine/Renderer/MeshSource.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace OloEngine
{
    namespace
    {
        f64 Wrap(f64 x, f64 period)
        {
            const f64 r = std::fmod(x, period);
            return r < 0.0 ? r + period : r;
        }

        constexpr glm::dvec3 kUp(0, 1, 0);
    } // namespace

    RopePath RopePath::Build(std::span<const glm::dvec3> centre, f64 gauge, std::span<const f64> returnRise)
    {
        if (centre.size() < 2 || !std::isfinite(gauge) || gauge < 1e-4)
            return {};
        if (!returnRise.empty())
        {
            const bool finite = std::ranges::all_of(returnRise, [](f64 rise)
                                                    { return std::isfinite(rise); });
            if (returnRise.size() != centre.size() || !finite || std::abs(returnRise.front()) > 1e-9 || std::abs(returnRise.back()) > 1e-9)
                return {};
        }
        glm::dvec3 forward = centre.back() - centre.front();
        forward.y = 0.0;
        if (!(glm::length(forward) > 1e-6))
            return {};
        forward = glm::normalize(forward);
        const glm::dvec3 right = glm::cross(kUp, forward);
        const f64 radius = gauge * 0.5;
        RopePath path;
        auto& points = path.m_Points;
        const auto append = [&](const glm::dvec3& position)
        {
            const f64 arc = points.IsEmpty() ? 0.0 : points.Last().Arc + glm::distance(position, points.Last().Position);
            points.Add({ position, arc });
        };
        for (const auto& p : centre)
        {
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
                (!points.IsEmpty() && glm::dot(p - points.Last().Position, forward) <= 1e-7))
                return {};
            append(p + radius * right);
        }
        path.m_Outgoing = points.Last().Arc;
        const auto turn = [&](const glm::dvec3& hub, bool upper)
        {
            constexpr i32 kFacets = 24;
            const f64 sign = upper ? 1.0 : -1.0;
            for (i32 i = 1; i < kFacets; ++i)
            {
                const f64 angle = static_cast<f64>(i) / kFacets * std::numbers::pi;
                append(hub + (sign * radius) * (std::cos(angle) * right + std::sin(angle) * forward));
            }
        };
        turn(centre.back(), true);
        for (sizet i = centre.size(); i-- > 0;)
        {
            append(centre[i] - radius * right + kUp * (returnRise.empty() ? 0.0 : returnRise[i]));
            if (i + 1 == centre.size())
                path.m_ReturnFrom = points.Last().Arc;
        }
        path.m_ReturnTo = points.Last().Arc;
        turn(centre.front(), false);
        append(centre.front() + radius * right);
        return std::isfinite(path.Length()) ? std::move(path) : RopePath{};
    }

    glm::mat4 RopePath::Grip(f64 arc, f32 sway) const
    {
        if (m_Points.IsEmpty() || !std::isfinite(arc) || !std::isfinite(sway))
            return glm::mat4(1.0f);
        const f64 s = Wrap(arc, Length());
        const Point* end = m_Points.GetData() + m_Points.Num();
        const Point* b = std::upper_bound(m_Points.GetData(), end - 1, s,
                                          [](f64 x, const Point& p)
                                          { return x < p.Arc; });
        const Point& a = *(b - 1);
        const f64 t = (s - a.Arc) / (b->Arc - a.Arc);
        const auto direction = [](const Point& from, const Point& to)
        {
            glm::dvec3 tangent = to.Position - from.Position;
            tangent.y = 0.0;
            return glm::normalize(tangent);
        };
        // Bisect adjacent chords for a continuous heading over the wheels.
        const auto tangent = [&](const Point* p)
        {
            const glm::dvec3 uphill = direction(m_Points[0], m_Points[1]);
            if (p->Arc <= m_Outgoing || p == end - 1)
                return uphill;
            if (p->Arc >= m_ReturnFrom && p->Arc <= m_ReturnTo)
                return -uphill;
            return glm::normalize(direction(*(p - 1), *p) + direction(*p, *(p + 1)));
        };
        const glm::dvec3 forward = glm::normalize(glm::mix(tangent(&a), tangent(b), t));
        const glm::mat4 frame(glm::vec4(glm::cross(kUp, forward), 0), glm::vec4(kUp, 0),
                              glm::vec4(forward, 0), glm::vec4(glm::mix(a.Position, b->Position, t), 1));
        return glm::rotate(frame, sway, glm::vec3(0, 0, 1));
    }

    TArray<InstanceData> RopePath::Strands(f32 thickness, glm::vec4 color) const
    {
        TArray<InstanceData> result;
        if (!std::isfinite(thickness) || thickness <= 0.0f)
            return result;
        result.Reserve(m_Points.Num());
        for (i32 i = 1; i < m_Points.Num(); ++i)
        {
            const auto& a = m_Points[i - 1].Position;
            const auto& b = m_Points[i].Position;
            const glm::dvec3 side = glm::normalize(glm::cross(kUp, b - a));
            const glm::dvec3 normal = glm::cross(glm::normalize(b - a), side);
            const glm::mat4 model(glm::vec4(side, 0) * thickness, glm::vec4(normal, 0) * thickness,
                                  glm::vec4(b - a, 0), glm::vec4((a + b) * 0.5, 1));
            result.Add(MakeRopeInstance(static_cast<u64>(i), model, color));
        }
        return result;
    }

    Vertex BakeStrandVertex(const InstanceData& chord, glm::vec3 anchor, const Vertex& corner)
    {
        // Every duplicate of a corner must expand in the same direction,
        // independent of which face normal it carries.
        auto local = chord.Transform;
        local[3] -= glm::vec4(anchor, 0);
        const glm::vec3 radial = glm::mat3(local) * glm::vec3(corner.Position.x, corner.Position.y, 0);
        return { glm::vec3(local * glm::vec4(corner.Position, 1)),
                 glm::normalize(glm::mat3(chord.Normal) * corner.Normal), DDGI::OctEncode(radial) };
    }

    Ref<MeshSource> RopePath::BakeStrands(const MeshSource& cube, glm::vec3 anchor, f32 thickness) const
    {
        const auto chords = Strands(thickness, glm::vec4(1));
        return BakeStrandMesh(cube, { chords.GetData(), static_cast<sizet>(chords.Num()) }, anchor);
    }

    Ref<MeshSource> BakeStrandMesh(const MeshSource& cube, std::span<const InstanceData> chords, glm::vec3 anchor)
    {
        if (chords.empty())
            return {};
        const auto count = static_cast<i32>(chords.size());
        TArray<Vertex> vertices;
        TArray<u32> indices;
        vertices.Reserve(count * cube.GetVertices().Num());
        indices.Reserve(count * cube.GetIndices().Num());
        for (const auto& chord : chords)
        {
            const auto base = static_cast<u32>(vertices.Num());
            for (const auto& vertex : cube.GetVertices())
                vertices.Add(BakeStrandVertex(chord, anchor, vertex));
            for (const u32 index : cube.GetIndices())
                indices.Add(base + index);
        }
        Submesh whole;
        whole.m_IndexCount = static_cast<u32>(indices.Num());
        whole.m_VertexCount = static_cast<u32>(vertices.Num());
        auto mesh = Ref<MeshSource>::Create(std::move(vertices), std::move(indices));
        mesh->AddSubmesh(whole);
        mesh->Build();
        return mesh;
    }

    InstanceData MakeStrandInstance(const glm::mat4& transform, f32 thickness, glm::vec4 color)
    {
        auto instance = MakeRopeInstance(1, transform, color);
        instance.CrowdPose.z = BakedStrandTag;
        instance.Custom = thickness;
        return instance;
    }

    CarrierInstances::CarrierInstances(const RopePath& path, f64 pitch)
    {
        if (!std::isfinite(pitch) || pitch <= 0.0 || path.Length() <= 0.0)
            return;
        const f64 count = std::ceil(path.Length() / pitch);
        if (count > static_cast<f64>(std::numeric_limits<i32>::max()))
            return;
        m_Count = static_cast<i32>(count);
        m_Pitch = pitch;
        m_Run = path.Outgoing();
        m_Return = path.ReturnTo() - path.ReturnFrom();
        m_Turn = 0.5 * (path.Length() - m_Run - m_Return);
    }

    f64 CarrierInstances::Arc(i32 id, f64 travel) const
    {
        if (id < 0 || id >= m_Count || !std::isfinite(travel))
            return 0.0;
        // A lap of the drive is longer than the rope: each wheel takes half of the rest.
        const f64 lap = m_Count * m_Pitch;
        const f64 wheel = 0.5 * (lap - m_Run - m_Return);
        f64 distance = Wrap(travel + id * m_Pitch, lap);
        if (distance <= m_Run)
            return distance;
        distance -= m_Run;
        if (distance <= wheel)
            return m_Run + distance * m_Turn / wheel;
        distance -= wheel;
        const f64 back = m_Run + m_Turn;
        return distance <= m_Return ? back + distance : back + m_Return + (distance - m_Return) * m_Turn / wheel;
    }

    InstanceData MakeRopeInstance(u64 id, const glm::mat4& transform, glm::vec4 color)
    {
        InstanceData member;
        member.StableID = id;
        member.Transform = transform;
        member.Normal = glm::transpose(glm::inverse(transform));
        member.Color = color;
        return member;
    }
} // namespace OloEngine
