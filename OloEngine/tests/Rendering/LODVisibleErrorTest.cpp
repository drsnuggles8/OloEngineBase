#include "OloEnginePCH.h"

// OLO_TEST_LAYER: cullinglod
// What a level of detail is charged for a change that shows, on shapes whose answer is known (#2196).
// The levels are written by hand, so each test holds one kind of loss and nothing the simplifier decides.

#include <gtest/gtest.h>

#include <algorithm>

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Renderer/LODVisibleError.h"
#include "OloEngine/Renderer/Vertex.h"

using namespace OloEngine; // NOLINT(google-build-using-namespace) — test file, brevity preferred

namespace
{
    // Flat pieces in the plane z = 0, all facing +z. Every piece takes its own texture coordinates and
    // its own vertices, so it is its own UV island.
    struct FlatMesh
    {
        TArray<Vertex> Vertices;

        u32 Point(f32 x, f32 y, const glm::vec3& normal = { 0.0f, 0.0f, 1.0f })
        {
            Vertices.Add(Vertex({ x, y, 0.0f }, normal, { x, y }));
            return static_cast<u32>(Vertices.Num() - 1);
        }
        static void Quad(TArray<u32>& part, u32 a, u32 b, u32 c, u32 d)
        {
            for (u32 const index : { a, b, c, a, c, d })
            {
                part.Add(index);
            }
        }
        void Rectangle(TArray<u32>& part, f32 x0, f32 y0, f32 x1, f32 y1)
        {
            u32 const a = Point(x0, y0);
            u32 const b = Point(x1, y0);
            u32 const c = Point(x1, y1);
            u32 const d = Point(x0, y1);
            Quad(part, a, b, c, d);
        }
    };

    [[nodiscard]] LODVisibleError::Result MeasureLevel(const FlatMesh& mesh, const TArray<u32>& source, const TArray<u32>& level)
    {
        LODVisibleError const measure(mesh.Vertices, TArray<TArray<u32>>{ source });
        return measure.Measure(TArray<TArray<u32>>{ level }, 0.0);
    }
} // namespace

TEST(LODVisibleError, ABorderThatMovesByAMillimetreAlongALongPanelIsAMillimetreWide)
{
    // A panel of 5 x 1 m whose lower border sags by 1 mm in the middle; the level straightens it.
    // As the side of a square of the changed area this cost 5 cm, and detailed models kept LOD 0
    // to hundreds of metres.
    FlatMesh mesh;
    u32 const left = mesh.Point(0.0f, 0.0f);
    u32 const sag = mesh.Point(2.5f, -0.001f);
    u32 const right = mesh.Point(5.0f, 0.0f);
    u32 const topRight = mesh.Point(5.0f, 1.0f);
    u32 const topLeft = mesh.Point(0.0f, 1.0f);
    TArray<u32> const source = { left, sag, topLeft, sag, topRight, topLeft, sag, right, topRight };
    TArray<u32> const level = { left, right, topRight, left, topRight, topLeft };

    LODVisibleError::Result const result = MeasureLevel(mesh, source, level);
    EXPECT_NEAR(result.ColourWidth, 0.001, 1.0e-5);
    EXPECT_LT(result.LostSurface, 0.005);
}

TEST(LODVisibleError, TheEndCutOffALongIslandCountsWithItsOwnSize)
{
    // A stripe of 5 m x 2 cm that ends in a square of 30 cm, one island. The level keeps the stripe
    // and drops the square. Spread along the island's length, the loss would be under 2 cm.
    FlatMesh mesh;
    u32 const a = mesh.Point(0.0f, 0.14f);
    u32 const b = mesh.Point(5.0f, 0.14f);
    u32 const c = mesh.Point(5.0f, 0.16f);
    u32 const d = mesh.Point(0.0f, 0.16f);
    u32 const e = mesh.Point(5.0f, 0.0f);
    u32 const f = mesh.Point(5.3f, 0.0f);
    u32 const g = mesh.Point(5.3f, 0.3f);
    u32 const h = mesh.Point(5.0f, 0.3f);
    TArray<u32> source;
    FlatMesh::Quad(source, a, b, c, d);
    TArray<u32> const level = source;
    for (u32 const index : { b, e, f, b, f, c, c, f, g, c, g, h })
    {
        source.Add(index);
    }

    LODVisibleError::Result const result = MeasureLevel(mesh, source, level);
    EXPECT_GE(result.ColourWidth, 0.25);
    EXPECT_LE(result.ColourWidth, 0.35);
}

TEST(LODVisibleError, AStripeThatIsGoneCountsWithItsWidth)
{
    // A trim line of 4 m x 2 cm on a body panel, painted over by the panel: 2 cm of wrong colour, not
    // the 28 cm of a square of its area.
    FlatMesh mesh;
    TArray<u32> source;
    mesh.Rectangle(source, 0.0f, 0.0f, 4.0f, 1.0f);
    TArray<u32> const level = source;
    mesh.Rectangle(source, 0.0f, 0.49f, 4.0f, 0.51f);

    LODVisibleError::Result const result = MeasureLevel(mesh, source, level);
    EXPECT_GE(result.ColourWidth, 0.018);
    EXPECT_LE(result.ColourWidth, 0.03);
    EXPECT_LT(result.LostSurface, 0.04) << "the panel lies where the stripe was, so no surface is missing";
}

TEST(LODVisibleError, ManySmallPartsThatGoTogetherLeaveOneLargeHole)
{
    // A roof of 20 x 20 shingles of 10 cm. One shingle that goes is a hole of 10 cm. A block of 10 x 10
    // that goes is a hole of a metre, although no single part of it is wider than 10 cm.
    FlatMesh mesh;
    TArray<u32> source;
    TArray<u32> withoutOne;
    TArray<u32> withoutBlock;
    for (i32 row = 0; row < 20; ++row)
    {
        for (i32 column = 0; column < 20; ++column)
        {
            TArray<u32> shingle;
            f32 const x = static_cast<f32>(column) * 0.1f;
            f32 const y = static_cast<f32>(row) * 0.1f;
            mesh.Rectangle(shingle, x, y, x + 0.1f, y + 0.1f);
            source.Append(shingle);
            if (row != 5 || column != 5)
            {
                withoutOne.Append(shingle);
            }
            if (row < 5 || row >= 15 || column < 5 || column >= 15)
            {
                withoutBlock.Append(shingle);
            }
        }
    }

    LODVisibleError::Result const one = MeasureLevel(mesh, source, withoutOne);
    EXPECT_LE(std::max(one.ColourWidth, one.LostSurface), 0.12);
    EXPECT_GE(one.ColourWidth, 0.09);

    LODVisibleError::Result const block = MeasureLevel(mesh, source, withoutBlock);
    EXPECT_LE(block.ColourWidth, 0.12) << "each shingle alone is still only 10 cm";
    EXPECT_GE(block.LostSurface, 0.35) << "together they are a hole of a metre";
    EXPECT_LE(block.LostSurface, 1.2);
}

TEST(LODVisibleError, ShadingThatTurnsCountsAlthoughTheSurfaceStaysInPlace)
{
    // A flat 2 x 2 m plate whose middle square metre carries normals leaning 60 degrees (a rounded edge
    // modelled in its normals). A level that drops those vertices has the same positions and lights
    // the middle differently.
    FlatMesh mesh;
    constexpr i32 kCells = 20;
    glm::vec3 const leaning(0.866f, 0.0f, 0.5f);
    glm::vec3 const up(0.0f, 0.0f, 1.0f);
    TArray<u32> grid;
    for (i32 row = 0; row <= kCells; ++row)
    {
        for (i32 column = 0; column <= kCells; ++column)
        {
            bool const middle = row >= 5 && row <= 15 && column >= 5 && column <= 15;
            grid.Add(mesh.Point(static_cast<f32>(column) * 0.1f, static_cast<f32>(row) * 0.1f, middle ? leaning : up));
        }
    }
    auto at = [&](i32 row, i32 column)
    { return grid[row * (kCells + 1) + column]; };
    TArray<u32> source;
    for (i32 row = 0; row < kCells; ++row)
    {
        for (i32 column = 0; column < kCells; ++column)
        {
            FlatMesh::Quad(source, at(row, column), at(row, column + 1), at(row + 1, column + 1), at(row + 1, column));
        }
    }
    TArray<u32> level;
    FlatMesh::Quad(level, at(0, 0), at(0, kCells), at(kCells, kCells), at(kCells, 0));

    LODVisibleError::Result const result = MeasureLevel(mesh, source, level);
    EXPECT_NEAR(result.ColourWidth, 0.0, 1.0e-5);
    EXPECT_GE(result.LostSurface, 0.7);
}

TEST(LODVisibleError, ATextureThatSlidesInsideAnIslandIsNotMeasured)
{
    // The limit pixel-error-mesh-lod-details.md section 7 names: a flat plate whose middle vertex samples the
    // texture 20 cm off. The level drops that vertex, so the texture, a normal map's relief with it, slides by
    // 20 cm there. The border, the surface and the vertex normals all stay, and both measures see nothing.
    FlatMesh mesh;
    u32 const a = mesh.Point(0.0f, 0.0f);
    u32 const b = mesh.Point(1.0f, 0.0f);
    u32 const c = mesh.Point(1.0f, 1.0f);
    u32 const d = mesh.Point(0.0f, 1.0f);
    u32 const middle = mesh.Point(0.5f, 0.5f);
    mesh.Vertices[static_cast<i32>(middle)].TexCoord.x += 0.2f;
    TArray<u32> const source = { a, b, middle, b, c, middle, c, d, middle, d, a, middle };
    TArray<u32> const level = { a, b, c, a, c, d };

    LODVisibleError::Result const result = MeasureLevel(mesh, source, level);
    EXPECT_NEAR(result.ColourWidth, 0.0, 1.0e-5);
    EXPECT_NEAR(result.LostSurface, 0.0, 1.0e-5);
}

TEST(LODVisibleError, TheSameMeshShowsNoChangeAndAMissingPartItsWholeSize)
{
    FlatMesh mesh;
    TArray<u32> plate;
    mesh.Rectangle(plate, 0.0f, 0.0f, 1.0f, 1.0f);
    TArray<u32> door;
    mesh.Rectangle(door, 1.0f, 0.0f, 2.0f, 1.0f);
    TArray<TArray<u32>> const source = { plate, door };
    LODVisibleError const measure(mesh.Vertices, source);

    LODVisibleError::Result const same = measure.Measure(source, 0.0);
    EXPECT_NEAR(same.ColourWidth, 0.0, 1.0e-9);
    EXPECT_NEAR(same.LostSurface, 0.0, 1.0e-9);

    // The neighbouring plate is another part (another material), so it does not stand in for the door.
    LODVisibleError::Result const gone = measure.Measure(TArray<TArray<u32>>{ plate, TArray<u32>{} }, 0.0);
    EXPECT_GE(gone.ColourWidth, 0.95);
}
