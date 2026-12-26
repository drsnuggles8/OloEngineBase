#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Vertex.h"

#include <glm/vec3.hpp>

namespace OloEngine
{
    /// How wide a change a simplified level of detail shows against LOD 0, measured on the two
    /// surfaces themselves (#2196).
    ///
    /// meshoptimizer's error is a mean deviation of the vertices one step moves. It does not see:
    ///
    ///  - a region of the TEXTURE disappear: an atlas model paints its windshield as a UV island on a
    ///    flat body, and collapsing it along its seam costs almost no geometry (#1927);
    ///  - small parts that go TOGETHER: each shingle of a roof is pruned at its own small error, and
    ///    the roof has a hole of metres;
    ///  - SHADING turn: a few large triangles interpolate normals that no vertex of LOD 0 had there.
    ///
    /// Both results are lengths in the mesh's own units: the size on screen, which is what the
    /// selector's pixel threshold reads. pixel-error-mesh-lod.md rule 23.
    ///
    /// A part is one submesh's index list into `vertices`. A level's parts index the same vertices and
    /// come in the same order, which is how MeshOptimization::BuildAutoLODChain holds its levels. The
    /// indices must be welded where the surface is continuous (position and UV): an edge only one
    /// triangle uses is the border of a UV island.
    class LODVisibleError
    {
      public:
        struct Result
        {
            /// The widest band along the border of a UV island that the level paints with a neighbour's
            /// texture. An island that is gone counts with its own width.
            f64 ColourWidth = 0.0;
            /// The side of the largest region of LOD 0 that has no counterpart: no surface of the same
            /// part, facing the same way, within half that side. 0 when none is as large
            /// as twice max(floor, ColourWidth). The surface at a hole's rim does find a counterpart, so a hole is
            /// reported at about half its width.
            f64 LostSurface = 0.0;
        };

        /// Keeps a reference to `vertices`, which must outlive this object.
        LODVisibleError(const TArray<Vertex>& vertices, const TArray<TArray<u32>>& sourceParts);

        /// `floor`: an error the caller charges anyway. Regions under twice its size are not searched for.
        [[nodiscard]] Result Measure(const TArray<TArray<u32>>& levelParts, f64 floor) const;

      private:
        /// One point of LOD 0 per triangle, standing for the triangle's area.
        struct Sample
        {
            glm::dvec3 Position{ 0.0 };
            glm::dvec3 Normal{ 0.0 }; // unit length, or zero when the vertices carry none
            f64 Area = 0.0;
        };

        [[nodiscard]] f64 MeasureColourWidth(const TArray<TArray<u32>>& levelParts) const;
        [[nodiscard]] f64 MeasureLostSurface(const TArray<TArray<u32>>& levelParts, f64 floor) const;

        const TArray<Vertex>& m_Vertices;
        TArray<TArray<u32>> m_SourceParts;
        TArray<TArray<Sample>> m_Samples; // per part
        glm::dvec3 m_Origin{ 0.0 };       // the low corner of LOD 0's box
        f64 m_Extent = 0.0;               // its longest side

        // UV islands: triangles joined through shared vertices.
        i32 m_IslandCount = 0;
        TArray<i32> m_IslandOfVertex;             // -1 for a vertex no triangle uses
        TArray<f64> m_IslandWidth;                // how wide it is, 0 for an island without a border
        TArray<TArray<u32>> m_IslandBorderPoints; // the vertices on its border
    };
} // namespace OloEngine
