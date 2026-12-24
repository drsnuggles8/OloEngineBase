#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"

#include <glm/glm.hpp>

#include <span>

namespace OloEngine
{
    class MeshSource;
    struct Vertex;

    // Rigid draws have no animation palette. Distinct from the 1..31
    // vertex shifts of merged HLODs. See StrandCoverage.glsl.
    inline constexpr u32 BakedStrandTag = 0x524F5045u;

    [[nodiscard]] Vertex BakeStrandVertex(const InstanceData& chord, glm::vec3 anchor, const Vertex& corner);

    // A closed cable through the samples of one vertical plane. Local +Z follows
    // the outgoing run. Distances are measured on the very chords we draw.
    class RopePath
    {
      public:
        struct Point
        {
            glm::dvec3 Position;
            f64 Arc;
        };

        // Empty on invalid input. returnRise is how much higher than the outgoing
        // run the return passes each sample: none given, nowhere. The wheels at both
        // ends lie level, so it is 0 at the first and last sample.
        [[nodiscard]] static RopePath Build(std::span<const glm::dvec3> centre, f64 gauge, std::span<const f64> returnRise = {});
        [[nodiscard]] f64 Length() const
        {
            return m_Points.IsEmpty() ? 0.0 : m_Points.Last().Arc;
        }
        [[nodiscard]] f64 Outgoing() const
        {
            return m_Outgoing;
        }
        // Where the return leaves the far wheel and where it reaches the near one.
        // Raised in between, it is longer than the outgoing run.
        [[nodiscard]] f64 ReturnFrom() const
        {
            return m_ReturnFrom;
        }
        [[nodiscard]] f64 ReturnTo() const
        {
            return m_ReturnTo;
        }
        [[nodiscard]] const TArray<Point>& Points() const
        {
            return m_Points;
        }

        // A hanging frame (vertical Y, yaw follows the rope) at signed arc
        // distance. Sway is a roll around the contact point in radians.
        [[nodiscard]] glm::mat4 Grip(f64 arc, f32 sway = 0.0f) const;
        // Unit cubes, centred on their origin, with +Z along each chord.
        [[nodiscard]] TArray<InstanceData> Strands(f32 thickness, glm::vec4 color) const;
        // Bake one untextured mesh relative to anchor. Submit it as a
        // single linked rigid instance with the matching physical width.
        [[nodiscard]] Ref<MeshSource> BakeStrands(const MeshSource& cube, glm::vec3 anchor, f32 thickness) const;

      private:
        TArray<Point> m_Points;
        f64 m_Outgoing = 0.0;
        f64 m_ReturnFrom = 0.0;
        f64 m_ReturnTo = 0.0;
    };

    // Choose a whole population once. Preserve exact speed and spacing on
    // both straight runs. Absorb the fractional pitch on the two turnarounds.
    class CarrierInstances
    {
      public:
        CarrierInstances(const RopePath& path, f64 pitch);
        [[nodiscard]] i32 Count() const
        {
            return m_Count;
        }
        // id in [0, Count()). Travel may cross any number of loading cycles.
        [[nodiscard]] f64 Arc(i32 id, f64 travel) const;

      private:
        i32 m_Count = 0;
        f64 m_Pitch = 0.0;
        f64 m_Run = 0.0;    // outgoing
        f64 m_Return = 0.0; // coming back
        f64 m_Turn = 0.0;   // round one wheel
    };

    // Publish the current placement. The stable ID selects the previous
    // pose from the committed GPU Scene record.
    [[nodiscard]] InstanceData MakeRopeInstance(u64 id, const glm::mat4& transform, glm::vec4 color);
    // Bake chords (RopePath::Strands) into one mesh relative to anchor, for
    // a part of a path that moves on its own.
    [[nodiscard]] Ref<MeshSource> BakeStrandMesh(const MeshSource& cube, std::span<const InstanceData> chords, glm::vec3 anchor);
    // The one instance a baked strand mesh is drawn with.
    [[nodiscard]] InstanceData MakeStrandInstance(const glm::mat4& transform, f32 thickness, glm::vec4 color);
} // namespace OloEngine
