#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <tuple>
#include <vector>

#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/IndexBuffer.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Animation/Skeleton.h"
#include "OloEngine/Animation/MorphTargets/MorphTarget.h"
#include "OloEngine/Animation/MorphTargets/MorphTargetSet.h"

using namespace OloEngine; // NOLINT(google-build-using-namespace) — test file, brevity preferred

// =============================================================================
// Helper: create a simple quad mesh (2 triangles, 4 vertices)
// =============================================================================

static Ref<MeshSource> MakeQuadMesh()
{
    TArray<Vertex> vertices;
    vertices.Add(Vertex({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f }));
    vertices.Add(Vertex({ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f }));
    vertices.Add(Vertex({ 1.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f }));
    vertices.Add(Vertex({ 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f }));

    TArray<u32> indices;
    indices.Add(0);
    indices.Add(1);
    indices.Add(2);
    indices.Add(0);
    indices.Add(2);
    indices.Add(3);

    return Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
}

// =============================================================================
// Helper: create a grid mesh with many triangles for meaningful simplification
// =============================================================================

static Ref<MeshSource> MakeGridMesh(u32 gridSize)
{
    auto verticesPerSide = gridSize + 1;
    TArray<Vertex> vertices;
    vertices.Reserve(static_cast<i32>(verticesPerSide * verticesPerSide));

    for (u32 z = 0; z < verticesPerSide; ++z)
    {
        for (u32 x = 0; x < verticesPerSide; ++x)
        {
            auto fx = static_cast<f32>(x) / static_cast<f32>(gridSize);
            auto fz = static_cast<f32>(z) / static_cast<f32>(gridSize);
            vertices.Add(Vertex(
                { fx, 0.0f, fz },
                { 0.0f, 1.0f, 0.0f },
                { fx, fz }));
        }
    }

    TArray<u32> indices;
    indices.Reserve(static_cast<i32>(gridSize * gridSize * 6));

    for (u32 z = 0; z < gridSize; ++z)
    {
        for (u32 x = 0; x < gridSize; ++x)
        {
            auto i0 = z * verticesPerSide + x;
            auto i1 = i0 + 1;
            auto i2 = i0 + verticesPerSide;
            auto i3 = i2 + 1;

            indices.Add(i0);
            indices.Add(i1);
            indices.Add(i2);
            indices.Add(i1);
            indices.Add(i3);
            indices.Add(i2);
        }
    }

    return Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
}

// =============================================================================
// Helper: create a wavy grid with varying normals and UVs.
// Sharp UV seams at the center make attribute-aware simplification preferable.
// =============================================================================

static Ref<MeshSource> MakeWavyGridMesh(u32 gridSize)
{
    auto verticesPerSide = gridSize + 1;
    TArray<Vertex> vertices;
    vertices.Reserve(static_cast<i32>(verticesPerSide * verticesPerSide));

    for (u32 z = 0; z < verticesPerSide; ++z)
    {
        for (u32 x = 0; x < verticesPerSide; ++x)
        {
            auto fx = static_cast<f32>(x) / static_cast<f32>(gridSize);
            auto fz = static_cast<f32>(z) / static_cast<f32>(gridSize);
            // Sine-wave displacement creates varying normals
            auto fy = 0.3f * std::sin(fx * 6.0f) * std::cos(fz * 6.0f);

            // Analytical normal from the height-field partial derivatives
            auto dydx = 0.3f * 6.0f * std::cos(fx * 6.0f) * std::cos(fz * 6.0f);
            auto dydz = -0.3f * 6.0f * std::sin(fx * 6.0f) * std::sin(fz * 6.0f);
            glm::vec3 n = glm::normalize(glm::vec3(-dydx, 1.0f, -dydz));

            // UV with a sharp seam at x == 0.5
            auto u = (fx < 0.5f) ? (fx * 2.0f) : ((fx - 0.5f) * 2.0f);
            vertices.Add(Vertex({ fx, fy, fz }, n, { u, fz }));
        }
    }

    TArray<u32> indices;
    indices.Reserve(static_cast<i32>(gridSize * gridSize * 6));

    for (u32 z = 0; z < gridSize; ++z)
    {
        for (u32 x = 0; x < gridSize; ++x)
        {
            auto i0 = z * verticesPerSide + x;
            auto i1 = i0 + 1;
            auto i2 = i0 + verticesPerSide;
            auto i3 = i2 + 1;

            indices.Add(i0);
            indices.Add(i1);
            indices.Add(i2);
            indices.Add(i1);
            indices.Add(i3);
            indices.Add(i2);
        }
    }

    return Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
}

// =============================================================================
// Helper: a closed, curved, UNWELDED icosphere — the true analogue of the Stanford
// dragon (a closed organic surface imported without normals). Assimp's aiProcess_GenNormals
// synthesises FLAT per-face normals, splitting every shared vertex, and
// aiProcess_JoinIdenticalVertices cannot re-merge them (normals differ per face). meshopt
// derives adjacency from shared INDICES, so this is a disconnected triangle soup to the
// simplifier — every internal edge is a spurious one-sided border. On a CLOSED surface there
// is no real boundary to relieve those spurious borders, so nothing collapses. (Issue #653 /
// found via #651.)
// =============================================================================
static Ref<MeshSource> MakeUnweldedIcosphere(u32 subdivisions)
{
    const f32 t = (1.0f + std::sqrt(5.0f)) / 2.0f;
    std::vector<glm::vec3> pos = { { -1, t, 0 }, { 1, t, 0 }, { -1, -t, 0 }, { 1, -t, 0 }, { 0, -1, t }, { 0, 1, t }, { 0, -1, -t }, { 0, 1, -t }, { t, 0, -1 }, { t, 0, 1 }, { -t, 0, -1 }, { -t, 0, 1 } };
    for (auto& p : pos)
    {
        p = glm::normalize(p);
    }
    std::vector<u32> idx = { 0, 11, 5, 0, 5, 1, 0, 1, 7, 0, 7, 10, 0, 10, 11, 1, 5, 9, 5, 11,
                             4, 11, 10, 2, 10, 7, 6, 7, 1, 8, 3, 9, 4, 3, 4, 2, 3, 2, 6, 3,
                             6, 8, 3, 8, 9, 4, 9, 5, 2, 4, 11, 6, 2, 10, 8, 6, 7, 9, 8, 1 };
    for (u32 s = 0; s < subdivisions; ++s)
    {
        std::vector<u32> next;
        for (sizet i = 0; i + 2 < idx.size(); i += 3)
        {
            const u32 a = idx[i], b = idx[i + 1], c = idx[i + 2];
            const auto mid = [&](u32 x, u32 y) -> u32
            {
                pos.push_back(glm::normalize((pos[x] + pos[y]) * 0.5f));
                return static_cast<u32>(pos.size() - 1);
            };
            const u32 ab = mid(a, b), bc = mid(b, c), ca = mid(c, a);
            for (u32 v : { a, ab, ca, b, bc, ab, c, ca, bc, ab, bc, ca })
            {
                next.push_back(v);
            }
        }
        idx = std::move(next);
    }

    // Emit UNWELDED: one fresh vertex trio per triangle, with the flat face normal.
    TArray<Vertex> vertices;
    TArray<u32> indices;
    for (sizet i = 0; i + 2 < idx.size(); i += 3)
    {
        const glm::vec3 a = pos[idx[i]], b = pos[idx[i + 1]], c = pos[idx[i + 2]];
        const glm::vec3 n = glm::normalize(glm::cross(b - a, c - a));
        const auto base = static_cast<u32>(vertices.Num());
        vertices.Add(Vertex(a, n, { 0.0f, 0.0f }));
        vertices.Add(Vertex(b, n, { 0.0f, 0.0f }));
        vertices.Add(Vertex(c, n, { 0.0f, 0.0f }));
        indices.Add(base);
        indices.Add(base + 1);
        indices.Add(base + 2);
    }
    return Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
}

// =============================================================================
// Helper: extract canonical triangle multiset from a mesh
// Each triangle is a sorted triple of positions for order-independent comparison
// =============================================================================

using Vec3Tuple = std::tuple<float, float, float>;
using CanonicalTriangle = std::array<Vec3Tuple, 3>;

static std::vector<CanonicalTriangle> ExtractCanonicalTriangles(const MeshSource& mesh)
{
    const auto& verts = mesh.GetVertices();
    const auto& idxs = mesh.GetIndices();
    std::vector<CanonicalTriangle> triangles;
    triangles.reserve(static_cast<size_t>(idxs.Num()) / 3);

    for (i32 i = 0; i + 2 < idxs.Num(); i += 3)
    {
        CanonicalTriangle tri = { { { verts[idxs[i]].Position.x, verts[idxs[i]].Position.y, verts[idxs[i]].Position.z },
                                    { verts[idxs[i + 1]].Position.x, verts[idxs[i + 1]].Position.y, verts[idxs[i + 1]].Position.z },
                                    { verts[idxs[i + 2]].Position.x, verts[idxs[i + 2]].Position.y, verts[idxs[i + 2]].Position.z } } };
        std::ranges::sort(tri);
        triangles.push_back(tri);
    }

    std::ranges::sort(triangles);
    return triangles;
}

// =============================================================================
// OptimizeMesh Tests
// =============================================================================

TEST(MeshOptimization, OptimizeMeshPreservesVertexCount)
{
    auto mesh = MakeQuadMesh();
    auto originalVertCount = mesh->GetVertices().Num();
    auto originalIdxCount = mesh->GetIndices().Num();

    MeshOptimization::OptimizeMesh(*mesh);

    EXPECT_EQ(mesh->GetVertices().Num(), originalVertCount);
    EXPECT_EQ(mesh->GetIndices().Num(), originalIdxCount);
}

TEST(MeshOptimization, OptimizeMeshPreservesTriangleContent)
{
    auto mesh = MakeGridMesh(4);
    auto originalIdxCount = mesh->GetIndices().Num();

    auto trianglesBefore = ExtractCanonicalTriangles(*mesh);

    MeshOptimization::OptimizeMesh(*mesh);

    // Index count must remain the same (same triangles, different order)
    EXPECT_EQ(mesh->GetIndices().Num(), originalIdxCount);

    // All indices must still be valid
    auto vertCount = static_cast<u32>(mesh->GetVertices().Num());
    for (i32 i = 0; i < mesh->GetIndices().Num(); ++i)
    {
        EXPECT_LT(mesh->GetIndices()[i], vertCount) << "Invalid index at position " << i;
    }

    // The exact same set of triangles (by position) must be present
    auto trianglesAfter = ExtractCanonicalTriangles(*mesh);
    EXPECT_EQ(trianglesBefore, trianglesAfter) << "Optimization altered the triangle set";
}

TEST(MeshOptimization, OptimizeMeshHandlesEmptyMesh)
{
    auto mesh = Ref<MeshSource>::Create();
    // Should not crash
    MeshOptimization::OptimizeMesh(*mesh);
    EXPECT_TRUE(mesh->GetVertices().IsEmpty());
    EXPECT_TRUE(mesh->GetIndices().IsEmpty());
}

// A stream that is not a whole number of triangles, or that addresses past the vertex
// array, used to reach meshopt_* and trip its assert (issue #1440: a line face from the
// importer shifted the index stream). OptimizeMesh refuses it and leaves it untouched.
TEST(MeshOptimization, OptimizeMeshLeavesAPartialTriangleStreamUntouched)
{
    auto mesh = MakeQuadMesh();
    mesh->GetIndices().Add(0); // six indices + one
    TArray<u32> const before = mesh->GetIndices();

    EXPECT_FALSE(MeshOptimization::OptimizeMesh(*mesh));

    ASSERT_EQ(mesh->GetIndices().Num(), before.Num());
    for (i32 i = 0; i < before.Num(); ++i)
    {
        EXPECT_EQ(mesh->GetIndices()[i], before[i]) << "index " << i << " was rewritten";
    }
}

// Each submesh range goes to meshoptimizer on its own, so a stream whose total is a
// multiple of three can still split into ranges that are not (issue #1440 review).
TEST(MeshOptimization, OptimizeMeshRefusesASubmeshThatIsNotWholeTriangles)
{
    auto mesh = MakeQuadMesh();
    Submesh first;
    first.m_BaseIndex = 0;
    first.m_IndexCount = 4;
    Submesh second;
    second.m_BaseIndex = 4;
    second.m_IndexCount = 2;
    mesh->AddSubmesh(first);
    mesh->AddSubmesh(second);
    TArray<u32> const before = mesh->GetIndices();

    EXPECT_FALSE(MeshOptimization::OptimizeMesh(*mesh));

    ASSERT_EQ(mesh->GetIndices().Num(), before.Num());
    for (i32 i = 0; i < before.Num(); ++i)
    {
        EXPECT_EQ(mesh->GetIndices()[i], before[i]) << "index " << i << " was rewritten";
    }
}

TEST(MeshOptimization, OptimizeMeshReportsSuccessOnAWellFormedMesh)
{
    auto mesh = MakeGridMesh(4);
    EXPECT_TRUE(MeshOptimization::OptimizeMesh(*mesh));
}

TEST(MeshOptimization, OptimizeMeshLeavesAnOutOfRangeIndexUntouched)
{
    auto mesh = MakeQuadMesh();
    const auto vertexCount = static_cast<u32>(mesh->GetVertices().Num());
    mesh->GetIndices()[5] = vertexCount; // one past the end
    TArray<u32> const before = mesh->GetIndices();

    EXPECT_FALSE(MeshOptimization::OptimizeMesh(*mesh));

    ASSERT_EQ(mesh->GetIndices().Num(), before.Num());
    for (i32 i = 0; i < before.Num(); ++i)
    {
        EXPECT_EQ(mesh->GetIndices()[i], before[i]) << "index " << i << " was rewritten";
    }
    EXPECT_EQ(mesh->GetVertices().Num(), static_cast<i32>(vertexCount));
}

TEST(MeshOptimization, OptimizeMeshRemapsBoneInfluences)
{
    auto mesh = MakeQuadMesh();

    // Add bone influences — resize first so assignments are in-bounds
    auto& bones = mesh->GetBoneInfluences();
    bones.SetNum(mesh->GetVertices().Num());
    for (i32 i = 0; i < mesh->GetVertices().Num(); ++i)
    {
        BoneInfluence bi;
        bi.m_BoneIDs[0] = static_cast<u32>(i); // Unique per vertex
        bi.m_Weights[0] = 1.0f;
        bones[i] = bi;
    }

    MeshOptimization::OptimizeMesh(*mesh);

    // Bone influences must still have the same count
    EXPECT_EQ(bones.Num(), mesh->GetVertices().Num());
}

// =============================================================================
// GenerateLODMesh Tests
// =============================================================================

TEST(MeshOptimization, GenerateLODReducesTriangles)
{
    auto mesh = MakeGridMesh(16); // 16x16 grid = 512 triangles
    auto originalTriCount = mesh->GetIndices().Num() / 3;

    auto lod = MeshOptimization::GenerateLODMesh(*mesh, 0.25f);

    ASSERT_NE(lod, nullptr);
    auto lodTriCount = lod->GetIndices().Num() / 3;

    // LOD should have fewer triangles than original
    EXPECT_LT(lodTriCount, originalTriCount);
    EXPECT_GT(lodTriCount, 0);
}

TEST(MeshOptimization, GenerateLODReturnsNullForEmptyMesh)
{
    auto mesh = Ref<MeshSource>::Create();
    auto lod = MeshOptimization::GenerateLODMesh(*mesh, 0.5f);
    EXPECT_EQ(lod, nullptr);
}

TEST(MeshOptimization, GenerateLODPreservesVertexValidity)
{
    auto mesh = MakeGridMesh(8);

    auto lod = MeshOptimization::GenerateLODMesh(*mesh, 0.5f);
    ASSERT_NE(lod, nullptr);

    auto vertCount = static_cast<u32>(lod->GetVertices().Num());
    for (i32 i = 0; i < lod->GetIndices().Num(); ++i)
    {
        EXPECT_LT(lod->GetIndices()[i], vertCount) << "Invalid LOD index at position " << i;
    }
}

TEST(MeshOptimization, GenerateLODWithVeryLowRatioProducesMinimalMesh)
{
    auto mesh = MakeGridMesh(8);

    auto lod = MeshOptimization::GenerateLODMesh(*mesh, 0.01f, 1.0f);
    ASSERT_NE(lod, nullptr);

    // Should produce at least 1 triangle
    EXPECT_GE(lod->GetIndices().Num(), 3);
}

// Issue #653: LOD generation must simplify an UNWELDED mesh, not just a welded one.
//
// meshoptimizer sees an index-unwelded mesh (co-located vertices with distinct
// indices — what Assimp produces for any normal-less source, see MakeUnweldedGridMesh)
// as a disconnected triangle soup and collapses nothing. Every existing LOD test uses a
// welded grid, so this whole class of real-world assets (Stanford scans, raw PLY/OBJ
// without normals) silently produced NO usable LOD — the classic sibling of the #651
// virtual-geometry DAG failure. The fix position-welds the index buffer before
// simplifying (a no-op on an already-welded mesh, so the welded tests are unaffected).
// The reproduction had to be a CLOSED curved surface (an unwelded icosphere — the dragon's
// shape), and finding that out was the whole point of writing the test first. An unwelded
// *open* grid simplifies fine, because collapses are cheap at its real boundary; it is only a
// closed surface — where every "border" is spurious and there is no real boundary to relieve
// it — that collapses to zero. The bug is real (measured: 5120 -> 5120, zero reduction).
TEST(MeshOptimization, GenerateLODSimplifiesAnUnweldedClosedSurface)
{
    auto mesh = MakeUnweldedIcosphere(4); // 20,480 loose triangles, ~61k split vertices
    const auto originalTriCount = mesh->GetIndices().Num() / 3;

    auto lod = MeshOptimization::GenerateLODMesh(*mesh, 0.25f, 1.0f);
    ASSERT_NE(lod, nullptr);
    const auto lodTriCount = lod->GetIndices().Num() / 3;

    RecordProperty("unwelded_original_tris", std::to_string(originalTriCount));
    RecordProperty("unwelded_lod_tris", std::to_string(lodTriCount));

    EXPECT_LT(lodTriCount, originalTriCount * 3 / 4)
        << "GenerateLODMesh did not reduce an unwelded closed surface (" << originalTriCount
        << " -> " << lodTriCount << "). meshopt sees the co-located-but-distinct-index vertices "
                                    "as a disconnected triangle soup; GenerateLODMesh must position-weld the index buffer "
                                    "before simplifying (issue #653).";
    EXPECT_GT(lodTriCount, 0u);

    const auto vertCount = static_cast<u32>(lod->GetVertices().Num());
    for (i32 i = 0; i < lod->GetIndices().Num(); ++i)
    {
        EXPECT_LT(lod->GetIndices()[i], vertCount) << "invalid LOD index at " << i;
    }
}

TEST(MeshOptimization, GenerateLODWithAttributesSimplifiesAnUnweldedClosedSurface)
{
    auto mesh = MakeUnweldedIcosphere(4);
    const auto originalTriCount = mesh->GetIndices().Num() / 3;

    auto lod = MeshOptimization::GenerateLODMeshWithAttributes(*mesh, 0.25f, 1.0f);
    ASSERT_NE(lod, nullptr);
    const auto lodTriCount = lod->GetIndices().Num() / 3;

    EXPECT_LT(lodTriCount, originalTriCount * 3 / 4)
        << "attribute-aware LOD did not reduce an unwelded closed surface (" << originalTriCount
        << " -> " << lodTriCount << ") — same unweld cause as issue #653.";
    EXPECT_GT(lodTriCount, 0u);
}

// =============================================================================
// Shadow Index Buffer Tests
// =============================================================================

TEST(MeshOptimization, GenerateShadowIndicesProducesSameCount)
{
    auto mesh = MakeGridMesh(4);
    auto originalIdxCount = mesh->GetIndices().Num();

    MeshOptimization::GenerateShadowIndices(*mesh);

    EXPECT_TRUE(mesh->HasShadowIndices());
    EXPECT_EQ(mesh->GetShadowIndices().Num(), originalIdxCount);
}

TEST(MeshOptimization, GenerateShadowIndicesValidIndices)
{
    auto mesh = MakeGridMesh(4);
    MeshOptimization::GenerateShadowIndices(*mesh);

    auto vertCount = static_cast<u32>(mesh->GetVertices().Num());
    for (i32 i = 0; i < mesh->GetShadowIndices().Num(); ++i)
    {
        EXPECT_LT(mesh->GetShadowIndices()[i], vertCount) << "Invalid shadow index at position " << i;
    }
}

TEST(MeshOptimization, GenerateShadowIndicesHandlesEmptyMesh)
{
    auto mesh = Ref<MeshSource>::Create();
    MeshOptimization::GenerateShadowIndices(*mesh);
    EXPECT_FALSE(mesh->HasShadowIndices());
}

TEST(MeshOptimization, OptimizeMeshGeneratesShadowIndices)
{
    auto mesh = MakeGridMesh(4);
    MeshOptimization::OptimizeMesh(*mesh);

    // OptimizeMesh should have generated shadow indices as part of its pipeline
    EXPECT_TRUE(mesh->HasShadowIndices());
    EXPECT_EQ(mesh->GetShadowIndices().Num(), mesh->GetIndices().Num());
}

// =============================================================================
// Attribute-Aware LOD Tests
// =============================================================================

TEST(MeshOptimization, GenerateLODWithAttributesReducesTriangles)
{
    auto mesh = MakeGridMesh(16);
    auto originalTriCount = mesh->GetIndices().Num() / 3;

    auto lod = MeshOptimization::GenerateLODMeshWithAttributes(*mesh, 0.25f);

    ASSERT_NE(lod, nullptr);
    auto lodTriCount = lod->GetIndices().Num() / 3;
    EXPECT_LT(lodTriCount, originalTriCount);
    EXPECT_GT(lodTriCount, 0);
}

TEST(MeshOptimization, GenerateLODWithAttributesHandlesEmptyMesh)
{
    auto mesh = Ref<MeshSource>::Create();
    auto lod = MeshOptimization::GenerateLODMeshWithAttributes(*mesh, 0.5f);
    EXPECT_EQ(lod, nullptr);
}

// =============================================================================
// Mesh Analysis Tests
// =============================================================================

TEST(MeshOptimization, AnalyzeMeshReturnsValidStats)
{
    auto mesh = MakeGridMesh(8);
    MeshOptimization::OptimizeMesh(*mesh);

    auto analysis = MeshOptimization::AnalyzeMesh(*mesh);

    EXPECT_EQ(analysis.VertexCount, static_cast<u32>(mesh->GetVertices().Num()));
    EXPECT_EQ(analysis.TriangleCount, static_cast<u32>(mesh->GetIndices().Num()) / 3);
    EXPECT_GT(analysis.ACMR, 0.0f);
    EXPECT_GT(analysis.ATVR, 0.0f);
    EXPECT_GE(analysis.Overdraw, 1.0f); // Can't be less than 1
    EXPECT_GE(analysis.OverfetchRatio, 1.0f);
}

TEST(MeshOptimization, AnalyzeMeshHandlesEmptyMesh)
{
    auto mesh = Ref<MeshSource>::Create();
    auto analysis = MeshOptimization::AnalyzeMesh(*mesh);

    EXPECT_EQ(analysis.VertexCount, 0u);
    EXPECT_EQ(analysis.TriangleCount, 0u);
}

TEST(MeshOptimization, OptimizedMeshHasBetterCacheStats)
{
    auto mesh = MakeGridMesh(8);
    auto preAnalysis = MeshOptimization::AnalyzeMesh(*mesh);

    MeshOptimization::OptimizeMesh(*mesh);
    auto postAnalysis = MeshOptimization::AnalyzeMesh(*mesh);

    // After optimization, ACMR and ATVR should be equal or better
    EXPECT_LE(postAnalysis.ACMR, preAnalysis.ACMR + 0.01f); // Allow tiny tolerance
    EXPECT_LE(postAnalysis.ATVR, preAnalysis.ATVR + 0.01f);
}

// =============================================================================
// Meshlet Generation Tests
// =============================================================================

TEST(MeshOptimization, GenerateMeshletsProducesOutput)
{
    auto mesh = MakeGridMesh(8);
    MeshOptimization::OptimizeMesh(*mesh);

    auto meshlets = MeshOptimization::GenerateMeshlets(*mesh);

    EXPECT_FALSE(meshlets.Meshlets.IsEmpty());
    EXPECT_FALSE(meshlets.MeshletVertices.IsEmpty());
    EXPECT_FALSE(meshlets.MeshletTriangles.IsEmpty());
    EXPECT_EQ(static_cast<sizet>(meshlets.Bounds.Num()), static_cast<sizet>(meshlets.Meshlets.Num()));
}

TEST(MeshOptimization, GenerateMeshletsRespectsLimits)
{
    auto mesh = MakeGridMesh(16);
    MeshOptimization::OptimizeMesh(*mesh);

    constexpr u32 maxVerts = 64;
    constexpr u32 maxTris = 124;
    auto meshlets = MeshOptimization::GenerateMeshlets(*mesh, maxVerts, maxTris);

    for (const auto& m : meshlets.Meshlets)
    {
        EXPECT_LE(m.VertexCount, maxVerts);
        EXPECT_LE(m.TriangleCount, maxTris);
    }
}

TEST(MeshOptimization, GenerateMeshletsHandlesEmptyMesh)
{
    auto mesh = Ref<MeshSource>::Create();
    auto meshlets = MeshOptimization::GenerateMeshlets(*mesh);

    EXPECT_TRUE(meshlets.Meshlets.IsEmpty());
}

TEST(MeshOptimization, MeshletBoundsHavePositiveRadius)
{
    auto mesh = MakeGridMesh(8);
    MeshOptimization::OptimizeMesh(*mesh);

    auto meshlets = MeshOptimization::GenerateMeshlets(*mesh);

    for (const auto& b : meshlets.Bounds)
    {
        EXPECT_GT(b.Radius, 0.0f);
    }
}

// =============================================================================
// Spatial Sort Tests
// =============================================================================

TEST(MeshOptimization, SpatialSortPreservesGeometry)
{
    auto mesh = MakeGridMesh(4);
    auto originalIdxCount = mesh->GetIndices().Num();
    auto originalVertCount = mesh->GetVertices().Num();

    MeshOptimization::SpatialSortTriangles(*mesh);

    EXPECT_EQ(mesh->GetIndices().Num(), originalIdxCount);
    EXPECT_EQ(mesh->GetVertices().Num(), originalVertCount);

    auto vertCount = static_cast<u32>(mesh->GetVertices().Num());
    for (i32 i = 0; i < mesh->GetIndices().Num(); ++i)
    {
        EXPECT_LT(mesh->GetIndices()[i], vertCount);
    }
}

TEST(MeshOptimization, SpatialSortHandlesEmptyMesh)
{
    auto mesh = Ref<MeshSource>::Create();
    MeshOptimization::SpatialSortTriangles(*mesh);
    EXPECT_TRUE(mesh->GetIndices().IsEmpty());
}

// =============================================================================
// Buffer Encoding Tests
// =============================================================================

TEST(MeshOptimization, EncodeDecodeVertexBufferRoundTrip)
{
    auto mesh = MakeGridMesh(4);
    const auto& verts = mesh->GetVertices();
    auto vertCount = static_cast<sizet>(verts.Num());

    auto encoded = MeshOptimization::EncodeVertexBuffer(verts.GetData(), vertCount, sizeof(Vertex));

    EXPECT_FALSE(encoded.Data.IsEmpty());
    EXPECT_LT(static_cast<sizet>(encoded.Data.Num()), encoded.OriginalSize); // Should compress

    std::vector<Vertex> decoded(vertCount);
    bool ok = MeshOptimization::DecodeVertexBuffer(decoded.data(), vertCount, sizeof(Vertex), encoded);
    EXPECT_TRUE(ok);

    // Verify round-trip fidelity
    for (sizet i = 0; i < vertCount; ++i)
    {
        EXPECT_FLOAT_EQ(decoded[i].Position.x, verts[static_cast<i32>(i)].Position.x);
        EXPECT_FLOAT_EQ(decoded[i].Position.y, verts[static_cast<i32>(i)].Position.y);
        EXPECT_FLOAT_EQ(decoded[i].Position.z, verts[static_cast<i32>(i)].Position.z);
        EXPECT_FLOAT_EQ(decoded[i].Normal.x, verts[static_cast<i32>(i)].Normal.x);
        EXPECT_FLOAT_EQ(decoded[i].Normal.y, verts[static_cast<i32>(i)].Normal.y);
        EXPECT_FLOAT_EQ(decoded[i].Normal.z, verts[static_cast<i32>(i)].Normal.z);
        EXPECT_FLOAT_EQ(decoded[i].TexCoord.x, verts[static_cast<i32>(i)].TexCoord.x);
        EXPECT_FLOAT_EQ(decoded[i].TexCoord.y, verts[static_cast<i32>(i)].TexCoord.y);
    }
}

TEST(MeshOptimization, EncodeDecodeIndexBufferRoundTrip)
{
    auto mesh = MakeGridMesh(4);
    const auto& indices = mesh->GetIndices();
    auto indexCount = static_cast<sizet>(indices.Num());
    auto vertCount = static_cast<sizet>(mesh->GetVertices().Num());

    auto encoded = MeshOptimization::EncodeIndexBuffer(indices.GetData(), indexCount, vertCount);

    EXPECT_FALSE(encoded.Data.IsEmpty());
    EXPECT_LT(static_cast<sizet>(encoded.Data.Num()), encoded.OriginalSize); // Should compress

    std::vector<u32> decoded(indexCount);
    bool ok = MeshOptimization::DecodeIndexBuffer(decoded.data(), indexCount, encoded);
    EXPECT_TRUE(ok);

    // Verify round-trip fidelity: codec may rotate vertices within a triangle
    // but preserves triangle content and winding order
    ASSERT_EQ(indexCount % 3, 0u);
    for (sizet i = 0; i < indexCount; i += 3)
    {
        std::array<u32, 3> orig = { indices[static_cast<i32>(i)], indices[static_cast<i32>(i + 1)], indices[static_cast<i32>(i + 2)] };
        std::array<u32, 3> dec = { decoded[i], decoded[i + 1], decoded[i + 2] };
        std::ranges::sort(orig);
        std::ranges::sort(dec);
        EXPECT_EQ(orig, dec) << "Triangle mismatch at index " << i;
    }
}

// UsdMeshImporter's left-handed fan of one quad. The codec rotates the second
// triangle, so the raw buffer is refused by the asset pack (#1223) unless the
// importer canonicalizes it before marking it pre-optimized.
TEST(MeshOptimization, CanonicalizeIndexRotationMakesALeftHandedFanSurviveTheIndexCodec)
{
    const TArray<u32> raw = { 0, 2, 1, 0, 3, 2 };
    constexpr sizet kVertexCount = 4;
    const auto roundTrip = [](const TArray<u32>& indices)
    {
        const auto count = static_cast<sizet>(indices.Num());
        const auto encoded = MeshOptimization::EncodeIndexBuffer(indices.GetData(), count, kVertexCount);
        TArray<u32> decoded(static_cast<i32>(count));
        EXPECT_TRUE(MeshOptimization::DecodeIndexBuffer(decoded.GetData(), count, encoded));
        return decoded;
    };
    ASSERT_NE(roundTrip(raw), raw) << "the fixture no longer exercises a corner rotation";

    TArray<u32> canonical = raw;
    ASSERT_TRUE(MeshOptimization::CanonicalizeIndexRotation(canonical, kVertexCount));
    EXPECT_EQ(roundTrip(canonical), canonical);

    // Same triangles, same order, same winding: only the first corner may move.
    ASSERT_EQ(canonical.Num(), raw.Num());
    for (i32 t = 0; t < raw.Num(); t += 3)
    {
        const bool sameCycle = [&]
        {
            for (i32 r = 0; r < 3; ++r)
            {
                if (canonical[t] == raw[t + r] && canonical[t + 1] == raw[t + (r + 1) % 3] &&
                    canonical[t + 2] == raw[t + (r + 2) % 3])
                {
                    return true;
                }
            }
            return false;
        }();
        EXPECT_TRUE(sameCycle) << "triangle " << t / 3 << " changed corners or winding";
    }
}

TEST(MeshOptimization, EncodeVertexBufferCompresses)
{
    auto mesh = MakeGridMesh(16); // Larger mesh for meaningful compression
    const auto& verts = mesh->GetVertices();
    auto vertCount = static_cast<sizet>(verts.Num());

    auto encoded = MeshOptimization::EncodeVertexBuffer(verts.GetData(), vertCount, sizeof(Vertex));

    // Encoded should be meaningfully smaller than raw data
    f32 ratio = static_cast<f32>(static_cast<sizet>(encoded.Data.Num())) / static_cast<f32>(encoded.OriginalSize);
    EXPECT_LT(ratio, 0.95f); // At least 5% reduction
}

TEST(MeshOptimization, ShadowIndicesAreSpatialSorted)
{
    // A grid mesh has spatial structure that spatial sort can exploit.
    // Verify shadow indices are generated and contain valid data.
    auto mesh = MakeGridMesh(8);
    MeshOptimization::OptimizeMesh(*mesh);

    EXPECT_TRUE(mesh->HasShadowIndices());
    const auto& shadowIndices = mesh->GetShadowIndices();
    auto vertexCount = static_cast<u32>(mesh->GetVertices().Num());

    for (i32 i = 0; i < shadowIndices.Num(); ++i)
    {
        EXPECT_LT(shadowIndices[i], vertexCount) << "Invalid shadow index at " << i;
    }
}

TEST(MeshOptimization, AttributeAwareLODProducesValidOutput)
{
    // Verify attribute-aware LOD produces valid output
    // that preserves more attribute quality than basic simplification
    auto mesh = MakeWavyGridMesh(16);
    const auto& srcIndices = mesh->GetIndices();
    auto srcTriCount = srcIndices.Num() / 3;

    auto basicLOD = MeshOptimization::GenerateLODMesh(*mesh, 0.25f);
    auto attrLOD = MeshOptimization::GenerateLODMeshWithAttributes(*mesh, 0.25f);

    ASSERT_NE(basicLOD, nullptr);
    ASSERT_NE(attrLOD, nullptr);

    // Both should reduce triangle count
    EXPECT_LT(basicLOD->GetIndices().Num() / 3, srcTriCount);
    EXPECT_LT(attrLOD->GetIndices().Num() / 3, srcTriCount);

    // Both should produce valid indices
    auto attrVertCount = static_cast<u32>(attrLOD->GetVertices().Num());
    for (i32 i = 0; i < attrLOD->GetIndices().Num(); ++i)
    {
        EXPECT_LT(attrLOD->GetIndices()[i], attrVertCount);
    }

    // Compute average per-triangle UV span as an attribute-quality metric.
    // Lower span = triangles don't straddle UV seams = better quality.
    auto computeAvgTriUVSpan = [](const MeshSource& lod) -> f64
    {
        const auto& verts = lod.GetVertices();
        const auto& idxs = lod.GetIndices();
        auto triCount = idxs.Num() / 3;
        if (triCount == 0)
        {
            return 0.0;
        }

        f64 totalSpan = 0.0;
        for (i32 t = 0; t < triCount; ++t)
        {
            const auto& uv0 = verts[static_cast<i32>(idxs[t * 3 + 0])].TexCoord;
            const auto& uv1 = verts[static_cast<i32>(idxs[t * 3 + 1])].TexCoord;
            const auto& uv2 = verts[static_cast<i32>(idxs[t * 3 + 2])].TexCoord;
            auto maxU = std::max({ uv0.x, uv1.x, uv2.x });
            auto minU = std::min({ uv0.x, uv1.x, uv2.x });
            auto maxV = std::max({ uv0.y, uv1.y, uv2.y });
            auto minV = std::min({ uv0.y, uv1.y, uv2.y });
            totalSpan += static_cast<f64>(maxU - minU + maxV - minV);
        }
        return totalSpan / static_cast<f64>(triCount);
    };

    auto basicUVSpan = computeAvgTriUVSpan(*basicLOD);
    auto attrUVSpan = computeAvgTriUVSpan(*attrLOD);

    // Attribute-aware LOD should produce equal or smaller UV span per triangle
    // (it penalises collapsing edges that cross UV seams)
    EXPECT_LE(attrUVSpan, basicUVSpan + 1e-4);
}

// =============================================================================
// Degenerate-triangle census (issue #629)
//
// A UV-DEGENERATE triangle has zero area in texture space but real area in 3D.
// Its UV gradient is zero along at least one axis, so a tangent frame built from
// screen-space UV derivatives collapses to the zero vector and `normalize` returns
// NaN — which is exactly how Sponza's potted vines grew a white lacework through
// the G-Buffer (see docs/bug-investigations/nanite-foliage-white-fringe-*.md).
// Sponza ships 314 of them and the cluster-DAG simplifier creates more.
//
// The shader guards the collapse; these tests pin the IMPORT-side census that makes
// such an asset visible instead of silently expensive. Nothing is dropped: the
// triangles carry real 3D area (two whole Sponza submeshes are 100% UV-degenerate),
// so removing them would punch holes in the mesh.
// =============================================================================

// Three corners sharing one texcoord — the case the investigation found in Sponza
// (80 of the 314) and the one the shader probe reproduces.
TEST(MeshOptimization, DetectsTriangleWhoseCornersShareOneTexcoord)
{
    TArray<Vertex> vertices;
    vertices.Add(Vertex({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 0.5f }));
    vertices.Add(Vertex({ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 0.5f }));
    vertices.Add(Vertex({ 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 0.5f }));

    TArray<u32> indices;
    indices.Add(0);
    indices.Add(1);
    indices.Add(2);

    auto mesh = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    const auto stats = MeshOptimization::AnalyzeDegenerateTriangles(*mesh);

    EXPECT_EQ(stats.TriangleCount, 1u);
    EXPECT_EQ(stats.ZeroUvAreaCount, 1u);
    EXPECT_EQ(stats.ZeroAreaCount, 0u); // it has REAL 3D area — that is why it cannot be dropped
    EXPECT_GT(stats.ZeroUvArea3DSum, 0.0);
    EXPECT_TRUE(stats.HasDegenerates());
}

// The majority case in Sponza (234 of the 314): three DISTINCT texcoords that are
// collinear in UV space (here, constant v). The UV area is still zero, so the
// tangent still collapses — a "do the corners share a UV?" check would miss these.
TEST(MeshOptimization, DetectsTriangleWhoseTexcoordsAreCollinearInUvSpace)
{
    TArray<Vertex> vertices;
    vertices.Add(Vertex({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.10f, 0.78f }));
    vertices.Add(Vertex({ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.40f, 0.78f }));
    vertices.Add(Vertex({ 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.70f, 0.78f }));

    TArray<u32> indices;
    indices.Add(0);
    indices.Add(1);
    indices.Add(2);

    auto mesh = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    const auto stats = MeshOptimization::AnalyzeDegenerateTriangles(*mesh);

    EXPECT_EQ(stats.ZeroUvAreaCount, 1u);
    EXPECT_EQ(stats.ZeroAreaCount, 0u);
}

// A zero-3D-area triangle is a different animal: it is dead geometry (Assimp's
// aiProcess_FindDegenerates normally removes it) and must not be counted as a
// UV-degenerate — nothing shades it, so it costs no fragments.
TEST(MeshOptimization, ZeroAreaTriangleIsCountedSeparatelyFromUvDegenerates)
{
    TArray<Vertex> vertices;
    vertices.Add(Vertex({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f }));
    vertices.Add(Vertex({ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f }));
    vertices.Add(Vertex({ 2.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f })); // collinear in 3D

    TArray<u32> indices;
    indices.Add(0);
    indices.Add(1);
    indices.Add(2);

    auto mesh = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    const auto stats = MeshOptimization::AnalyzeDegenerateTriangles(*mesh);

    EXPECT_EQ(stats.TriangleCount, 1u);
    EXPECT_EQ(stats.ZeroAreaCount, 1u);
    EXPECT_EQ(stats.ZeroUvAreaCount, 0u);
    EXPECT_DOUBLE_EQ(stats.ZeroUvArea3DSum, 0.0);
}

// A healthy textured mesh must not be reported — the census is a warning channel,
// and a false positive on every quad would train everyone to ignore it.
TEST(MeshOptimization, HealthyMeshReportsNoDegenerates)
{
    auto mesh = MakeQuadMesh(); // two triangles, full 0..1 UV square
    const auto stats = MeshOptimization::AnalyzeDegenerateTriangles(*mesh);

    EXPECT_EQ(stats.TriangleCount, 2u);
    EXPECT_EQ(stats.ZeroUvAreaCount, 0u);
    EXPECT_EQ(stats.ZeroAreaCount, 0u);
    EXPECT_FALSE(stats.HasDegenerates());
}

// Mixed mesh: the census must count per triangle, not give up at the first one.
TEST(MeshOptimization, CountsDegeneratesAlongsideHealthyTrianglesInTheSameMesh)
{
    TArray<Vertex> vertices;
    // Healthy quad (2 tris)
    vertices.Add(Vertex({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f }));
    vertices.Add(Vertex({ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f }));
    vertices.Add(Vertex({ 1.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f }));
    vertices.Add(Vertex({ 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f }));
    // UV-degenerate triangle (real 3D area, one shared texcoord)
    vertices.Add(Vertex({ 2.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.25f, 0.25f }));
    vertices.Add(Vertex({ 3.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.25f, 0.25f }));
    vertices.Add(Vertex({ 2.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.25f, 0.25f }));

    TArray<u32> indices;
    for (u32 i : { 0u, 1u, 2u, 0u, 2u, 3u, 4u, 5u, 6u })
    {
        indices.Add(i);
    }

    auto mesh = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    const auto stats = MeshOptimization::AnalyzeDegenerateTriangles(*mesh);

    EXPECT_EQ(stats.TriangleCount, 3u);
    EXPECT_EQ(stats.ZeroUvAreaCount, 1u);
    EXPECT_EQ(stats.ZeroAreaCount, 0u);
    EXPECT_NEAR(stats.ZeroUvArea3DSum, 0.5, 1e-6); // the 1x1 right triangle
}

// The census is pure analysis: OptimizeMesh reports it but must not delete anything.
// This is the "do not silently delete real geometry" contract.
TEST(MeshOptimization, OptimizeMeshKeepsUvDegenerateTriangles)
{
    TArray<Vertex> vertices;
    vertices.Add(Vertex({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.25f, 0.25f }));
    vertices.Add(Vertex({ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.25f, 0.25f }));
    vertices.Add(Vertex({ 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.25f, 0.25f }));
    vertices.Add(Vertex({ 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f }));
    vertices.Add(Vertex({ 1.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f }));
    vertices.Add(Vertex({ 0.0f, 1.0f, 1.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f }));

    TArray<u32> indices;
    for (u32 i = 0; i < 6; ++i)
    {
        indices.Add(i);
    }

    auto mesh = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    Submesh sub;
    sub.m_BaseVertex = 0;
    sub.m_BaseIndex = 0;
    sub.m_VertexCount = 6;
    sub.m_IndexCount = 6;
    mesh->AddSubmesh(sub);

    const u32 before = MeshOptimization::AnalyzeDegenerateTriangles(*mesh).ZeroUvAreaCount;
    ASSERT_EQ(before, 1u);

    MeshOptimization::OptimizeMesh(*mesh);

    EXPECT_EQ(mesh->GetIndices().Num(), 6); // no triangle removed
    EXPECT_EQ(MeshOptimization::AnalyzeDegenerateTriangles(*mesh).ZeroUvAreaCount, 1u);
}

// =============================================================================
// BuildAutoLODChain Tests (issue #711)
//
// The CPU half of automatic LOD generation. These assert the properties the
// pixel-error selector depends on and that nothing else would report: the chain
// really halves, its errors really accumulate, and — the one most likely to be
// silently wrong — the error is a RATIO, so it does not change when the same
// model is authored at a different scale.
// =============================================================================

// True when a chain level removed (nearly) the triangles a halving of its parent
// asks for. BuildAutoLODChain targets `(parent + 1) / 2` triangles per level, but
// clamps that to MinTriangleCount, and the simplifier may also stop short on
// topology grounds. A level that fell well short of a halving collapsed only a
// handful of edges, and WHICH handful is a tie-break between near-equal quadric
// candidates, so its step error is chaotic under any perturbation (f32 rounding
// of scaled positions, a different meshoptimizer build) rather than a property of
// the weighting. Tests that assert on error consistency between chains treat such
// levels differently from the well-conditioned ones; see the call sites.
static bool LevelReachedHalvingTarget(u32 parentTriangles, u32 levelTriangles)
{
    const u32 halvingTarget = (parentTriangles + 1) / 2;
    const u32 asked = parentTriangles - halvingTarget;
    const u32 removed = parentTriangles - std::min(levelTriangles, parentTriangles);
    return static_cast<f32>(removed) >= 0.9f * static_cast<f32>(asked);
}

// Returns the same wavy grid scaled uniformly in model space. Normals stay unit
// length and UVs are untouched, so the only difference is world size.
static Ref<MeshSource> MakeScaledWavyGridMesh(u32 gridSize, f32 scale)
{
    auto source = MakeWavyGridMesh(gridSize);
    auto& vertices = source->GetVertices();
    for (i32 i = 0; i < vertices.Num(); ++i)
    {
        vertices[i].Position *= scale;
    }
    return source;
}

// A model built from many closed pieces: a 20 x 20 lattice of separate cubes from 1 to 8 cm,
// flat shaded (24 vertices, 12 triangles each). The sizes vary as a real kit's do; identical
// pieces would all fall under the same pruning bound at once. This is what KESTREL's generated buildings and
// towers are made of (#1930): logs, stones, shutters, lattice members.
static Ref<MeshSource> MakeKitBuiltMesh()
{
    TArray<Vertex> vertices;
    TArray<u32> indices;
    const glm::vec3 axes[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    for (int gz = 0; gz < 20; ++gz)
    {
        for (int gx = 0; gx < 20; ++gx)
        {
            const glm::vec3 centre(static_cast<f32>(gx) * 0.1f, 0.0f, static_cast<f32>(gz) * 0.1f);
            const f32 half = 0.005f + 0.035f * static_cast<f32>((gx * 7 + gz * 13) % 20) / 19.0f;
            for (int axis = 0; axis < 3; ++axis)
            {
                for (const f32 side : { -1.0f, 1.0f })
                {
                    const glm::vec3 n = axes[axis] * side;
                    const glm::vec3 u = axes[(axis + 1) % 3];
                    const glm::vec3 v = axes[(axis + 2) % 3] * side;
                    const u32 base = static_cast<u32>(vertices.Num());
                    for (const auto& [a, b] : { std::pair{ -1.0f, -1.0f }, std::pair{ 1.0f, -1.0f }, std::pair{ 1.0f, 1.0f }, std::pair{ -1.0f, 1.0f } })
                        vertices.Add(Vertex(centre + half * (n + a * u + b * v), n, { (a + 1) * 0.5f, (b + 1) * 0.5f }));
                    for (const u32 k : { 0u, 1u, 2u, 0u, 2u, 3u })
                        indices.Add(base + k);
                }
            }
        }
    }
    const auto vertexCount = static_cast<u32>(vertices.Num());
    const auto indexCount = static_cast<u32>(indices.Num());
    auto mesh = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    Submesh sub;
    sub.m_VertexCount = vertexCount;
    sub.m_IndexCount = indexCount;
    mesh->AddSubmesh(sub);
    return mesh;
}

TEST(MeshOptimization, AutoLODChainPruneIslandsLetsAKitBuiltModelHalve)
{
    // Edge collapse alone cannot take a closed cube below a tetrahedron, so a model of
    // many small closed pieces stops after a level or two. With PruneIslands a step may
    // remove whole pieces, smallest first, and the chain keeps halving with rising error.
    auto mesh = MakeKitBuiltMesh();
    MeshOptimization::AutoLODSettings plain;
    MeshOptimization::AutoLODSettings pruning;
    pruning.PruneIslands = true;
    const auto without = MeshOptimization::BuildAutoLODChain(*mesh, plain);
    const auto with = MeshOptimization::BuildAutoLODChain(*mesh, pruning);

    ASSERT_GE(with.Num(), 4) << "pruning must let the 4800-triangle lattice halve at least three times";
    EXPECT_GT(with.Num(), without.Num()) << "the negative control: without pruning the chain is shorter";
    EXPECT_LT(with.Last().TriangleCount, without.Last().TriangleCount);
    for (i32 i = 1; i < with.Num(); ++i)
    {
        EXPECT_LT(with[i].TriangleCount, with[i - 1].TriangleCount) << "level " << i;
        EXPECT_GT(with[i].Error, with[i - 1].Error) << "level " << i << ": a pruned piece's size counts as error";
    }
}

TEST(MeshOptimization, AutoLODChainProducesMultipleLevels)
{
    auto mesh = MakeWavyGridMesh(64); // 8192 triangles
    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh);

    ASSERT_GE(static_cast<sizet>(chain.Num()), 4u) << "a dense wavy grid must support several halvings";
    EXPECT_FALSE(chain[0].Source) << "entry 0 is the source mesh itself";
    EXPECT_EQ(chain[0].TriangleCount, static_cast<u32>(mesh->GetIndices().Num() / 3));
    EXPECT_FLOAT_EQ(chain[0].Error, 0.0f);

    for (sizet i = 1; i < static_cast<sizet>(chain.Num()); ++i)
    {
        ASSERT_TRUE(chain[i].Source) << "level " << i;
        EXPECT_GT(chain[i].TriangleCount, 0u) << "level " << i;
        EXPECT_EQ(chain[i].Source->GetIndices().Num() / 3, static_cast<i32>(chain[i].TriangleCount))
            << "level " << i << " triangle count must match the emitted geometry";
    }
}

TEST(MeshOptimization, AutoLODChainRoughlyHalvesTrianglesPerLevel)
{
    auto mesh = MakeWavyGridMesh(64);
    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh);
    ASSERT_GE(static_cast<sizet>(chain.Num()), 3u);

    for (sizet i = 1; i < static_cast<sizet>(chain.Num()); ++i)
    {
        const u32 previous = chain[i - 1].TriangleCount;
        const u32 current = chain[i].TriangleCount;
        EXPECT_LT(current, previous) << "level " << i << " must be strictly coarser than its parent";
        // The simplifier can stop short of the target on topology grounds; it can
        // never overshoot it, so only the upper bound is a hard contract. The lower
        // bound is generous for the same reason.
        EXPECT_LE(current, previous / 2 + 1) << "level " << i << " must reach the halving target";
    }
}

TEST(MeshOptimization, AutoLODChainErrorsStrictlyIncrease)
{
    auto mesh = MakeWavyGridMesh(64);
    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh);
    ASSERT_GE(static_cast<sizet>(chain.Num()), 3u);

    for (sizet i = 1; i < static_cast<sizet>(chain.Num()); ++i)
    {
        EXPECT_GT(chain[i].Error, chain[i - 1].Error)
            << "level " << i << " error must exceed its parent, or the selector can never prefer the finer one";
        EXPECT_TRUE(std::isfinite(chain[i].Error)) << "level " << i;
    }

    // Accumulated error is a fraction of the model extent; a chain that ends past
    // 1.0 has levels that no longer resemble the source at all.
    EXPECT_LT(chain.Last().Error, 1.0f);
}

// The consistency property the design turns on. Error is relative to the model
// extent AND the normal weight is scaled by the NORMALIZED average vertex
// distance, so authoring the same model in centimetres rather than metres must
// not change a single level. Using a raw (unnormalized) vertex distance for the
// normal weight — the easy mistake — scales the weight with the model and
// produces a visibly different chain here.
TEST(MeshOptimization, AutoLODChainIsInvariantToModelScale)
{
    auto small = MakeScaledWavyGridMesh(48, 1.0f);
    auto large = MakeScaledWavyGridMesh(48, 100.0f);

    const auto smallChain = MeshOptimization::BuildAutoLODChain(*small);
    const auto largeChain = MeshOptimization::BuildAutoLODChain(*large);

    ASSERT_GE(static_cast<sizet>(smallChain.Num()), 3u);
    ASSERT_EQ(static_cast<sizet>(smallChain.Num()), static_cast<sizet>(largeChain.Num())) << "a 100x scale change must not change the chain length";

    // Tolerances, and which half of this test actually discriminates.
    //
    // The ERROR assertion is the one with teeth. A normal weight built on a RAW
    // model-space vertex distance instead of the normalized one scales by 100 here,
    // and that moves the accumulated error by 41-72% at the deeper levels — far
    // outside the band below. (See NormalWeightMustBeNormalizedByModelExtent, which
    // measures that gap rather than assuming it.)
    //
    // The TRIANGLE-COUNT assertion is only a sanity check, and deliberately loose:
    // with `target_error = FLT_MAX` the simplifier collapses until it hits the
    // triangle target, so the counts are near-invariant under ANY weighting. It
    // catches a chain that ended early or ran away, nothing subtler.
    //
    // Neither is asserted bit-exactly, because the two runs genuinely are not: f32
    // positions 100x apart round differently, that flips the occasional quadric tie,
    // and a one-triangle difference at level 1 propagates down a nine-level chain.
    // Measured drift is ~0.1% on counts and a few percent on error.
    //
    // The exception is a level that did NOT reach its halving target (see
    // LevelReachedHalvingTarget). Here that is the terminal level: LOD 7 is 36
    // triangles, a halving asks for 18, MinTriangleCount clamps the target to 32,
    // and the simplifier removes four triangles. Four collapses chosen by tie-break
    // among near-equal candidates, each a large fraction of the step, is chaotic:
    // the same meshoptimizer source built by GCC 14.3 -O3 on the Linux CI box
    // (vcpkg port) breaks the ties differently from the MSVC/clang builds, and
    // the terminal level's error drifted 15% between the two scales there while
    // levels 0-7 stayed within a few percent. That drift is not the property this
    // test guards, so a stalled level gets a loose band that only rules out a
    // chain that ended early or ran away. The real property (the normal weight is
    // normalized by the model extent) stays pinned by the 10% band on every level
    // that did halve, and by NormalWeightMustBeNormalizedByModelExtent, which
    // measures the unnormalized gap at the deepest such level.
    constexpr f32 kTriangleTolerance = 0.02f;    // 2%
    constexpr f32 kErrorTolerance = 0.10f;       // 10%, levels that reached their halving target
    constexpr f32 kStalledErrorTolerance = 0.5f; // 50%, levels that did not (tie-break dominated)

    u32 halvedLevels = 0;
    for (sizet i = 0; i < static_cast<sizet>(smallChain.Num()); ++i)
    {
        const auto smallTris = static_cast<f32>(smallChain[i].TriangleCount);
        const auto largeTris = static_cast<f32>(largeChain[i].TriangleCount);
        EXPECT_NEAR(largeTris, smallTris, std::max(smallTris * kTriangleTolerance, 1.0f)) << "level " << i;

        const bool halved = i == 0 || (LevelReachedHalvingTarget(smallChain[i - 1].TriangleCount, smallChain[i].TriangleCount) && LevelReachedHalvingTarget(largeChain[i - 1].TriangleCount, largeChain[i].TriangleCount));
        halvedLevels += halved ? 1u : 0u;
        const f32 tolerance = halved ? kErrorTolerance : kStalledErrorTolerance;
        EXPECT_NEAR(largeChain[i].StepErrorSum, smallChain[i].StepErrorSum,
                    std::max(smallChain[i].StepErrorSum * tolerance, 1e-6f))
            << "level " << i << " error must be scale-invariant"
            << (halved ? "" : " (level fell short of its halving target; loose band, see LevelReachedHalvingTarget)");
        // The stored error also covers the farthest any one border vertex moved (LODVisibleError).
        // That is a maximum, so at level 1 a single tie broken the other way moves it by 40 %.
        EXPECT_NEAR(largeChain[i].Error, smallChain[i].Error,
                    std::max(smallChain[i].Error * kStalledErrorTolerance, 1e-6f))
            << "level " << i << " stored error must be scale-invariant";
    }
    // Without this the loose band could quietly become the only one in use.
    EXPECT_GE(halvedLevels, 3u) << "too few levels reached their halving target for the strict band to pin anything";
}

// Gives the tolerances above their teeth. The normal weight handed to meshopt is
// `NormalImportance * (averageVertexDistance / modelExtent)`; dropping the division
// is the natural mistake, and on a 100x model it multiplies the weight by 100. This
// simulates that by scaling NormalImportance instead.
//
// Two assertions, because neither alone is enough:
//
//   * the CHOSEN GEOMETRY must differ. This is the one that proves the quadric
//     weighting itself changed. It cannot be read off the triangle counts: with
//     `target_error = FLT_MAX` the simplifier collapses until it hits the triangle
//     target, so the counts come out the same (measured: within one triangle at
//     every level) no matter what the weights are. Weights decide WHICH edges
//     collapse, not how many.
//   * the STEP ERROR SUM must land outside the 10% band the scale-invariance test
//     tolerates, since that is the number selection actually consumes. Measured gap
//     on this mesh: 41-72% at the deeper levels, back when the stored error was
//     divided by (1 + normalWeight). Part of an error gap can come from how the
//     error is reported rather than from the simplification (meshoptimizer now
//     clamps the attribute term), which is exactly why the geometry assertion
//     above is here too.
TEST(MeshOptimization, NormalWeightMustBeNormalizedByModelExtent)
{
    auto mesh = MakeScaledWavyGridMesh(48, 1.0f);

    const auto baseline = MeshOptimization::BuildAutoLODChain(*mesh);
    ASSERT_GE(static_cast<sizet>(baseline.Num()), 3u);

    MeshOptimization::AutoLODSettings unnormalized;
    unnormalized.NormalImportance *= 100.0f; // what the missing division would produce
    const auto skewed = MeshOptimization::BuildAutoLODChain(*mesh, unnormalized);
    ASSERT_GE(static_cast<sizet>(skewed.Num()), 3u);

    const sizet common = std::min(static_cast<sizet>(baseline.Num()), static_cast<sizet>(skewed.Num()));

    bool geometryDiffers = false;
    for (sizet i = 1; i < common && !geometryDiffers; ++i)
    {
        ASSERT_TRUE(baseline[i].Source);
        ASSERT_TRUE(skewed[i].Source);
        const auto& a = baseline[i].Source->GetIndices();
        const auto& b = skewed[i].Source->GetIndices();
        geometryDiffers = (a.Num() != b.Num()) || !std::equal(a.GetData(), a.GetData() + a.Num(), b.GetData());
    }
    EXPECT_TRUE(geometryDiffers)
        << "a 100x normal weight produced byte-identical index buffers at every level — the weight "
           "is not reaching the simplifier's quadric at all";

    // Measure at the deepest level that reached its halving target, because that is
    // the deepest level the scale-invariance test holds to its 10% band; a stalled
    // terminal level is tie-break dominated and gets a loose band there (see
    // LevelReachedHalvingTarget), so a gap measured on it would prove nothing.
    sizet deepest = common - 1;
    while (deepest > 1 && !LevelReachedHalvingTarget(baseline[deepest - 1].TriangleCount, baseline[deepest].TriangleCount))
    {
        --deepest;
    }
    const f32 baseError = baseline[deepest].StepErrorSum;
    ASSERT_GT(baseError, 0.0f);
    const f32 relativeGap = std::abs(skewed[deepest].StepErrorSum - baseError) / baseError;
    EXPECT_GT(relativeGap, 0.10f)
        << "a 100x normal weight moved the accumulated error by only " << (relativeGap * 100.0f)
        << "% at level " << deepest
        << " — inside the band AutoLODChainIsInvariantToModelScale accepts, so that test could not "
           "tell a normalized weight from an unnormalized one";
}

TEST(MeshOptimization, AutoLODChainHonoursMaxLevels)
{
    auto mesh = MakeWavyGridMesh(64);

    MeshOptimization::AutoLODSettings settings;
    settings.MaxLevels = 3;
    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh, settings);

    // EXACTLY three, not "at most": AutoLODChainProducesMultipleLevels already pins
    // that this same mesh reaches four or more levels uncapped, so anything shorter
    // means generation stopped for an unrelated reason and the cap was never the
    // binding limit this test claims to exercise.
    EXPECT_EQ(static_cast<sizet>(chain.Num()), 3u);
}

TEST(MeshOptimization, AutoLODChainStopsAtTheTriangleFloor)
{
    auto mesh = MakeWavyGridMesh(64);

    MeshOptimization::AutoLODSettings settings;
    settings.MinTriangleCount = 1024;
    settings.MaxLevels = 32;
    settings.MaxStepError = 1.0f; // take the floor out of the error condition's way
    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh, settings);

    ASSERT_GE(static_cast<sizet>(chain.Num()), 2u);
    // The floor bounds where the chain STOPS, not each level: the last level is
    // allowed to land below it, but no level may be generated from a parent that
    // was already at or under the floor.
    EXPECT_GT(chain[static_cast<sizet>(chain.Num()) - 2].TriangleCount, settings.MinTriangleCount)
        << "the chain kept simplifying a level that was already at the floor";
}

TEST(MeshOptimization, AutoLODChainStopsWhenTheStepErrorGetsTooLarge)
{
    auto mesh = MakeWavyGridMesh(64);

    MeshOptimization::AutoLODSettings tight;
    tight.MaxStepError = 1e-5f;
    const auto tightChain = MeshOptimization::BuildAutoLODChain(*mesh, tight);

    MeshOptimization::AutoLODSettings loose;
    loose.MaxStepError = 0.5f;
    const auto looseChain = MeshOptimization::BuildAutoLODChain(*mesh, loose);

    EXPECT_LT(static_cast<sizet>(tightChain.Num()), static_cast<sizet>(looseChain.Num()))
        << "a near-zero error budget must cut the chain shorter than the default one";
}

TEST(MeshOptimization, AutoLODChainRejectsUnsimplifiableInput)
{
    // A quad has 2 triangles — below any useful floor, so nothing is generated.
    auto quad = MakeQuadMesh();
    const auto quadChain = MeshOptimization::BuildAutoLODChain(*quad);
    ASSERT_EQ(static_cast<sizet>(quadChain.Num()), 1u);
    EXPECT_EQ(quadChain[0].TriangleCount, 2u);

    // An empty source yields no chain at all.
    TArray<Vertex> noVertices;
    TArray<u32> noIndices;
    auto empty = Ref<MeshSource>::Create(MoveTemp(noVertices), MoveTemp(noIndices));
    EXPECT_TRUE(MeshOptimization::BuildAutoLODChain(*empty).IsEmpty());
}

TEST(MeshOptimization, AutoLODChainSanitizesNonFiniteSettings)
{
    auto mesh = MakeWavyGridMesh(32);

    MeshOptimization::AutoLODSettings broken;
    broken.MaxStepError = std::numeric_limits<f32>::quiet_NaN();
    broken.NormalImportance = -1.0f;
    broken.TexCoordWeight = std::numeric_limits<f32>::infinity();

    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh, broken);
    ASSERT_GE(static_cast<sizet>(chain.Num()), 2u) << "bad settings must fall back to the defaults, not disable generation";
    for (const auto& entry : chain)
    {
        EXPECT_TRUE(std::isfinite(entry.Error));
        EXPECT_GE(entry.Error, 0.0f);
    }
}

// Each generated level carries only the vertices its own indices reference. On a
// deep chain the alternative — copying the full source vertex buffer into every
// level — multiplies a mesh's vertex memory by the level count.
TEST(MeshOptimization, AutoLODChainCompactsEachLevelsVertexBuffer)
{
    auto mesh = MakeWavyGridMesh(64);
    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh);
    ASSERT_GE(static_cast<sizet>(chain.Num()), 3u);

    const i32 sourceVertexCount = mesh->GetVertices().Num();
    for (sizet i = 1; i < static_cast<sizet>(chain.Num()); ++i)
    {
        EXPECT_LT(chain[i].Source->GetVertices().Num(), sourceVertexCount)
            << "level " << i << " still carries the full source vertex buffer";
        // Every index must address the compacted array.
        const auto& indices = chain[i].Source->GetIndices();
        const i32 vertexCount = chain[i].Source->GetVertices().Num();
        for (i32 k = 0; k < indices.Num(); ++k)
        {
            ASSERT_LT(static_cast<i32>(indices[k]), vertexCount) << "level " << i << " index " << k;
        }
    }
}

TEST(MeshOptimization, MeasureModelExtentMatchesTheBoundingBox)
{
    auto mesh = MakeScaledWavyGridMesh(16, 3.0f);
    // The grid spans [0,1] in x and z before scaling, and less than that in y,
    // so the largest side is the scaled 1.0.
    EXPECT_NEAR(MeshOptimization::MeasureModelExtent(*mesh), 3.0f, 1e-3f);

    TArray<Vertex> noVertices;
    TArray<u32> noIndices;
    auto empty = Ref<MeshSource>::Create(MoveTemp(noVertices), MoveTemp(noIndices));
    EXPECT_FLOAT_EQ(MeshOptimization::MeasureModelExtent(*empty), 0.0f);
}

// =============================================================================
// Multi-submesh sources (issue #1927)
//
// A multi-material building imports as ONE MeshSource with one submesh per
// material. Before #1927 every generator returned LOD 0 for it. These pin the
// three properties that make per-submesh simplification correct, each with the
// implementation slip that breaks it named on the assertion:
//   - every index stays in its own submesh (a whole-mesh weld breaks it);
//   - the border between submeshes keeps the same vertices on both sides (an
//     unlocked border breaks it, and that is a crack);
//   - a level's error is in WHOLE-mesh units (raw per-submesh errors break it).
// =============================================================================

// A wavy grid cut into two submeshes the way an importer hands over a two-material
// object: each submesh owns its vertices, the ones on the cut are duplicated at the
// same position, and submesh 1's UVs are offset by +10 in u, so any vertex can be
// told apart by the submesh it came from. `inSecond(cellX, cellZ)` picks the cells
// of submesh 1.
template<typename InSecond>
static Ref<MeshSource> MakeTwoSubmeshWavyGrid(u32 gridSize, InSecond inSecond)
{
    u32 const verticesPerSide = gridSize + 1;
    TArray<Vertex> vertices;
    TArray<u32> indices;
    TArray<Submesh> submeshes;

    for (u32 s = 0; s < 2; ++s)
    {
        std::vector<u32> local(static_cast<sizet>(verticesPerSide) * verticesPerSide, ~0u);
        auto const baseVertex = static_cast<u32>(vertices.Num());
        auto const baseIndex = static_cast<u32>(indices.Num());

        auto vertexAt = [&](u32 x, u32 z) -> u32
        {
            u32& slot = local[static_cast<sizet>(z) * verticesPerSide + x];
            if (slot == ~0u)
            {
                // Same surface as MakeWavyGridMesh.
                auto const fx = static_cast<f32>(x) / static_cast<f32>(gridSize);
                auto const fz = static_cast<f32>(z) / static_cast<f32>(gridSize);
                auto const fy = 0.3f * std::sin(fx * 6.0f) * std::cos(fz * 6.0f);
                auto const dydx = 0.3f * 6.0f * std::cos(fx * 6.0f) * std::cos(fz * 6.0f);
                auto const dydz = -0.3f * 6.0f * std::sin(fx * 6.0f) * std::sin(fz * 6.0f);
                glm::vec3 const n = glm::normalize(glm::vec3(-dydx, 1.0f, -dydz));
                slot = static_cast<u32>(vertices.Num());
                vertices.Add(Vertex({ fx, fy, fz }, n, { fx + 10.0f * static_cast<f32>(s), fz }));
            }
            return slot;
        };

        for (u32 z = 0; z < gridSize; ++z)
        {
            for (u32 x = 0; x < gridSize; ++x)
            {
                if (inSecond(x, z) != (s == 1))
                {
                    continue;
                }
                u32 const i0 = vertexAt(x, z);
                u32 const i1 = vertexAt(x + 1, z);
                u32 const i2 = vertexAt(x, z + 1);
                u32 const i3 = vertexAt(x + 1, z + 1);
                for (u32 const i : { i0, i1, i2, i1, i3, i2 })
                {
                    indices.Add(i);
                }
            }
        }

        Submesh sub;
        sub.m_BaseVertex = baseVertex;
        sub.m_VertexCount = static_cast<u32>(vertices.Num()) - baseVertex;
        sub.m_BaseIndex = baseIndex;
        sub.m_IndexCount = static_cast<u32>(indices.Num()) - baseIndex;
        sub.m_MaterialIndex = s;
        submeshes.Add(sub);
    }

    auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    for (const Submesh& sub : submeshes)
    {
        source->AddSubmesh(sub);
    }
    return source;
}

static Ref<MeshSource> MakeHalvesWavyGrid(u32 gridSize)
{
    return MakeTwoSubmeshWavyGrid(gridSize, [gridSize](u32 x, u32)
                                  { return x >= gridSize / 2; });
}

// Asserts one generated level has the source's two submeshes, in order, with
// their materials, tiling its index buffer, and that every index of submesh s
// addresses a vertex of submesh s (told apart by the +10 u offset).
static void ExpectEveryIndexInItsSubmesh(const MeshSource& level, const std::string& what)
{
    const auto& submeshes = level.GetSubmeshes();
    ASSERT_EQ(submeshes.Num(), 2) << what << ": the level must keep one submesh per material";

    u32 expectedBase = 0;
    for (i32 s = 0; s < 2; ++s)
    {
        const Submesh& sub = submeshes[s];
        EXPECT_EQ(sub.m_MaterialIndex, static_cast<u32>(s)) << what << " submesh " << s;
        EXPECT_EQ(sub.m_BaseIndex, expectedBase) << what << " submesh " << s;
        EXPECT_GT(sub.m_IndexCount, 0u) << what << " submesh " << s << " lost all its triangles";
        EXPECT_EQ(sub.m_IndexCount % 3, 0u) << what << " submesh " << s;
        expectedBase += sub.m_IndexCount;

        for (u32 k = sub.m_BaseIndex; k < sub.m_BaseIndex + sub.m_IndexCount; ++k)
        {
            u32 const v = level.GetIndices()[static_cast<i32>(k)];
            ASSERT_LT(v, static_cast<u32>(level.GetVertices().Num())) << what;
            EXPECT_GE(v, sub.m_BaseVertex) << what << " submesh " << s << " index " << k;
            EXPECT_LT(v, sub.m_BaseVertex + sub.m_VertexCount) << what << " submesh " << s << " index " << k;
            bool const vertexFromSecond = level.GetVertices()[static_cast<i32>(v)].TexCoord.x >= 5.0f;
            ASSERT_EQ(vertexFromSecond, s == 1)
                << what << ": submesh " << s << " index " << k << " addresses a vertex of the OTHER submesh, "
                << "which carries that submesh's UVs and normal: a whole-mesh weld does this";
        }
    }
    EXPECT_EQ(expectedBase, static_cast<u32>(level.GetIndices().Num())) << what << ": submeshes must tile the index buffer";
}

TEST(MeshOptimization, AutoLODChainOnTwoSubmeshesKeepsEveryIndexInItsSubmesh)
{
    auto mesh = MakeHalvesWavyGrid(64);
    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh);

    ASSERT_GE(chain.Num(), 4) << "a two-submesh mesh must get a real chain, not LOD 0 alone";
    for (i32 i = 1; i < chain.Num(); ++i)
    {
        ASSERT_TRUE(chain[i].Source) << "level " << i;
        ExpectEveryIndexInItsSubmesh(*chain[i].Source, "level " + std::to_string(i));
        EXPECT_LT(chain[i].TriangleCount, chain[i - 1].TriangleCount) << "level " << i << " must be coarser";
        EXPECT_GT(chain[i].Error, chain[i - 1].Error) << "level " << i << " error must increase";
        EXPECT_TRUE(std::isfinite(chain[i].Error)) << "level " << i;
    }
    EXPECT_LT(chain.Last().Error, 1.0f);
}

TEST(MeshOptimization, AutoLODChainOnTwoSubmeshesKeepsTheSharedBorderIntact)
{
    constexpr u32 kGrid = 64;
    auto mesh = MakeHalvesWavyGrid(kGrid);
    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh);
    ASSERT_GE(chain.Num(), 4);

    // The cut is the column x = 0.5. A crack is a border vertex one side keeps and
    // the other drops: then the two border polylines differ and a gap opens.
    auto borderZs = [](const MeshSource& level, i32 s)
    {
        const Submesh& sub = level.GetSubmeshes()[s];
        std::vector<f32> zs;
        for (u32 k = sub.m_BaseIndex; k < sub.m_BaseIndex + sub.m_IndexCount; ++k)
        {
            const glm::vec3& p = level.GetVertices()[static_cast<i32>(level.GetIndices()[static_cast<i32>(k)])].Position;
            if (std::abs(p.x - 0.5f) < 1e-6f)
            {
                zs.push_back(p.z);
            }
        }
        std::ranges::sort(zs);
        zs.erase(std::ranges::unique(zs).begin(), zs.end());
        return zs;
    };

    for (i32 i = 1; i < chain.Num(); ++i)
    {
        ASSERT_TRUE(chain[i].Source);
        ASSERT_EQ(chain[i].Source->GetSubmeshes().Num(), 2);
        const std::vector<f32> left = borderZs(*chain[i].Source, 0);
        const std::vector<f32> right = borderZs(*chain[i].Source, 1);
        // Both sides hold copies of the SAME source positions, so equal means equal
        // to the bit; the tolerance only keeps the comparison off float ==.
        ASSERT_EQ(left.size(), right.size()) << "level " << i << ": the two submeshes disagree on the border vertices, "
                                                                 "which is a crack between them";
        for (sizet k = 0; k < left.size(); ++k)
        {
            EXPECT_NEAR(left[k], right[k], 1e-6f) << "level " << i << " border vertex " << k;
        }
        EXPECT_EQ(left.size(), static_cast<sizet>(kGrid + 1))
            << "level " << i << ": a border vertex was simplified away; the vertices where submeshes meet "
                                "must be locked";
    }
}

// The same surface, once as one submesh and once with a small corner patch as a
// second submesh, must report errors of the same size: both are in units of the
// whole mesh's extent. meshoptimizer measures the patch against the PATCH's
// extent, 1/8 of the mesh here, so storing its raw error would inflate the level
// error about eightfold and stop the chain on a deviation the mesh never shows.
TEST(MeshOptimization, AutoLODChainOnTwoSubmeshesSharesOneErrorBudget)
{
    constexpr u32 kGrid = 64;
    auto whole = MakeWavyGridMesh(kGrid);
    auto split = MakeTwoSubmeshWavyGrid(kGrid, [](u32 x, u32 z)
                                        { return x < 8 && z < 8; });

    const auto wholeChain = MeshOptimization::BuildAutoLODChain(*whole);
    const auto splitChain = MeshOptimization::BuildAutoLODChain(*split);
    ASSERT_GE(wholeChain.Num(), 3);
    ASSERT_GE(splitChain.Num(), 3);

    // Levels 1 and 2 only. From level 3 the 8x8 patch, locked along its two cut
    // edges, has few free vertices left, and its real deviation (not a unit
    // mismatch) legitimately makes it the level's worst part.
    const i32 levels = std::min(wholeChain.Num(), splitChain.Num());
    for (i32 i = 1; i < std::min(levels, 3); ++i)
    {
        f32 const ratio = splitChain[i].Error / wholeChain[i].Error;
        std::cout << "[ budget ] level " << i << ": one submesh " << wholeChain[i].Error << ", two submeshes "
                  << splitChain[i].Error << " (x" << ratio << ")\n";
        EXPECT_LT(ratio, 1.5f) << "level " << i << ": the two-submesh error is " << ratio
                               << "x the one-submesh error for the same surface; a per-submesh error was stored "
                                  "without converting it to the whole mesh's extent";
        EXPECT_GT(ratio, 0.67f) << "level " << i;
    }
}

TEST(MeshOptimization, GenerateLODMeshOnTwoSubmeshesKeepsEveryIndexInItsSubmesh)
{
    auto mesh = MakeHalvesWavyGrid(32);
    auto const sourceTriangles = static_cast<u32>(mesh->GetIndices().Num() / 3);

    auto plain = MeshOptimization::GenerateLODMesh(*mesh, 0.25f, 1.0f);
    ASSERT_TRUE(plain) << "GenerateLODMesh must simplify a two-submesh mesh, not refuse it";
    ExpectEveryIndexInItsSubmesh(*plain, "GenerateLODMesh");
    EXPECT_LT(static_cast<u32>(plain->GetIndices().Num() / 3), sourceTriangles);

    auto attributed = MeshOptimization::GenerateLODMeshWithAttributes(*mesh, 0.25f, 1.0f);
    ASSERT_TRUE(attributed) << "GenerateLODMeshWithAttributes must simplify a two-submesh mesh, not refuse it";
    ExpectEveryIndexInItsSubmesh(*attributed, "GenerateLODMeshWithAttributes");
    EXPECT_LT(static_cast<u32>(attributed->GetIndices().Num() / 3), sourceTriangles);
}

// A large part that cannot step next to a small one that can. The large part is
// two coincident grids (front and back faces of one sheet, as a wall's two
// materials would be): every vertex is shared, so every vertex is locked. Once it
// is frozen, each further "level" would differ from its parent by a few of the
// small part's triangles, a full copy of the mesh for no saving. Every emitted
// level must cut at least a quarter.
TEST(MeshOptimization, AutoLODChainOnTwoSubmeshesEmitsOnlyLevelsWorthTheirMemory)
{
    auto sheet = MakeWavyGridMesh(32); // 2048 triangles
    auto small = MakeWavyGridMesh(8);  // 128 triangles that halve readily

    TArray<Vertex> vertices;
    TArray<u32> indices;
    TArray<Submesh> submeshes;
    auto appendPart = [&](const MeshSource& part, glm::vec3 offset, bool flip, u32 material)
    {
        Submesh sub;
        sub.m_BaseVertex = static_cast<u32>(vertices.Num());
        sub.m_VertexCount = static_cast<u32>(part.GetVertices().Num());
        sub.m_BaseIndex = static_cast<u32>(indices.Num());
        sub.m_IndexCount = static_cast<u32>(part.GetIndices().Num());
        sub.m_MaterialIndex = material;
        for (const Vertex& v : part.GetVertices())
        {
            Vertex moved = v;
            moved.Position += offset;
            vertices.Add(moved);
        }
        const TArray<u32>& src = part.GetIndices();
        for (i32 t = 0; t + 2 < src.Num(); t += 3)
        {
            indices.Add(sub.m_BaseVertex + src[t]);
            indices.Add(sub.m_BaseVertex + src[flip ? t + 2 : t + 1]);
            indices.Add(sub.m_BaseVertex + src[flip ? t + 1 : t + 2]);
        }
        submeshes.Add(sub);
    };
    appendPart(*sheet, glm::vec3(0.0f), false, 0);
    appendPart(*sheet, glm::vec3(0.0f), true, 1);
    appendPart(*small, glm::vec3(2.0f, 0.0f, 0.0f), false, 2);

    auto mesh = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    for (const Submesh& sub : submeshes)
    {
        mesh->AddSubmesh(sub);
    }

    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh);
    ASSERT_GE(chain.Num(), 1);
    for (i32 i = 1; i < chain.Num(); ++i)
    {
        EXPECT_LE(chain[i].TriangleCount * 4, chain[i - 1].TriangleCount * 3)
            << "level " << i << " has " << chain[i].TriangleCount << " triangles against its parent's "
            << chain[i - 1].TriangleCount << ": a near-copy that costs a whole mesh of memory";
    }
}

// A small closed part asked for a ratio far below its own size can collapse to
// nothing. It keeps its full detail; the rest of the mesh still simplifies.
TEST(MeshOptimization, GenerateLODMeshKeepsASubmeshThatWouldVanish)
{
    auto mesh = MakeHalvesWavyGrid(32);
    TArray<Vertex> vertices = mesh->GetVertices();
    TArray<u32> indices = mesh->GetIndices();
    TArray<Submesh> submeshes = mesh->GetSubmeshes();

    // A closed tetrahedron, its own third submesh, far from the grid.
    auto const base = static_cast<u32>(vertices.Num());
    auto const baseIndex = static_cast<u32>(indices.Num());
    for (glm::vec3 const p : { glm::vec3(5.0f, 0.0f, 0.0f), glm::vec3(5.1f, 0.0f, 0.0f), glm::vec3(5.0f, 0.1f, 0.0f),
                               glm::vec3(5.0f, 0.0f, 0.1f) })
    {
        vertices.Add(Vertex(p, { 0.0f, 1.0f, 0.0f }, { 20.0f, 0.0f }));
    }
    for (u32 const i : { 0u, 2u, 1u, 0u, 1u, 3u, 0u, 3u, 2u, 1u, 2u, 3u })
    {
        indices.Add(base + i);
    }
    Submesh knob;
    knob.m_BaseVertex = base;
    knob.m_VertexCount = 4;
    knob.m_BaseIndex = baseIndex;
    knob.m_IndexCount = 12;
    knob.m_MaterialIndex = 2;
    submeshes.Add(knob);

    auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    for (const Submesh& sub : submeshes)
    {
        source->AddSubmesh(sub);
    }

    for (const bool withAttributes : { false, true })
    {
        auto lod = withAttributes ? MeshOptimization::GenerateLODMeshWithAttributes(*source, 0.01f, 1.0f)
                                  : MeshOptimization::GenerateLODMesh(*source, 0.01f, 1.0f);
        ASSERT_TRUE(lod) << "a part that simplified to nothing must not drop the whole level (withAttributes="
                         << withAttributes << ")";
        ASSERT_EQ(lod->GetSubmeshes().Num(), 3);
        for (i32 s = 0; s < 3; ++s)
        {
            EXPECT_GT(lod->GetSubmeshes()[s].m_IndexCount, 0u) << "submesh " << s << " vanished";
            EXPECT_EQ(lod->GetSubmeshes()[s].m_MaterialIndex, static_cast<u32>(s));
        }
    }
}

// A texture atlas puts the parts of a model in separate cells of one texture,
// so a UV seam runs wherever two cells meet on the surface. Here one submesh:
// the right half of a grid sits in a cell 10 units to the right, and the seam
// column is duplicated with each side's UVs. Every simplified triangle must
// take all three UVs from one cell. A position-only weld gave seam triangles a
// corner from the other cell, and a Kenney model sampled the wrong atlas cells
// from LOD 1 on (found by the #1927 live check).
TEST(MeshOptimization, LODGenerationKeepsBothSidesOfAUVSeam)
{
    auto halves = MakeHalvesWavyGrid(32);
    TArray<Vertex> vertices = halves->GetVertices();
    TArray<u32> indices = halves->GetIndices();
    auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    Submesh whole;
    whole.m_VertexCount = static_cast<u32>(source->GetVertices().Num());
    whole.m_IndexCount = static_cast<u32>(source->GetIndices().Num());
    source->AddSubmesh(whole);

    auto expectOneCellPerTriangle = [](const MeshSource& level, const std::string& what)
    {
        const auto& v = level.GetVertices();
        const auto& idx = level.GetIndices();
        sizet mixed = 0;
        for (i32 t = 0; t + 2 < idx.Num(); t += 3)
        {
            bool const a = v[static_cast<i32>(idx[t])].TexCoord.x >= 5.0f;
            bool const b = v[static_cast<i32>(idx[t + 1])].TexCoord.x >= 5.0f;
            bool const c = v[static_cast<i32>(idx[t + 2])].TexCoord.x >= 5.0f;
            mixed += (a != b || b != c) ? 1u : 0u;
        }
        EXPECT_EQ(mixed, 0u) << what << ": " << mixed << " of " << idx.Num() / 3
                             << " triangles take UVs from both atlas cells";
    };

    const auto chain = MeshOptimization::BuildAutoLODChain(*source);
    ASSERT_GE(chain.Num(), 3) << "the seamed grid must still simplify";
    for (i32 i = 1; i < chain.Num(); ++i)
    {
        ASSERT_TRUE(chain[i].Source);
        expectOneCellPerTriangle(*chain[i].Source, "chain level " + std::to_string(i));
    }
    auto lod = MeshOptimization::GenerateLODMesh(*source, 0.25f, 0.05f);
    ASSERT_TRUE(lod);
    expectOneCellPerTriangle(*lod, "GenerateLODMesh");
    auto lodAttr = MeshOptimization::GenerateLODMeshWithAttributes(*source, 0.25f, 0.05f);
    ASSERT_TRUE(lodAttr);
    expectOneCellPerTriangle(*lodAttr, "GenerateLODMeshWithAttributes");
}

// What charges a texture that slides inside an island: the simplifier's own step error, through its
// texture coordinate weight. LODVisibleError does not see it (its ATextureThatSlidesInsideAnIslandIsNotMeasured).
// The same flat plate twice, once with coordinates that wander by 5 % of its side between the vertices.
TEST(MeshOptimization, AutoLODChainChargesATextureThatSlidesInsideAnIsland)
{
    const auto stepErrorAt = [](f32 wander, i32 level) -> f32
    {
        auto source = MakeGridMesh(32);
        for (Vertex& vertex : source->GetVertices())
        {
            vertex.TexCoord.x += wander * std::sin(4.0f * glm::pi<f32>() * vertex.Position.x) * std::sin(glm::pi<f32>() * vertex.Position.z);
        }
        const auto chain = MeshOptimization::BuildAutoLODChain(*source);
        return chain.Num() > level ? chain[level].StepErrorSum : -1.0f;
    };
    f32 const straight = stepErrorAt(0.0f, 4);
    f32 const wandering = stepErrorAt(0.05f, 4);
    ASSERT_GE(straight, 0.0f);
    EXPECT_GT(wandering, 1.0e-4f);
    EXPECT_GT(wandering, 5.0f * straight);
}

// The weld merges only vertices whose every per-vertex stream matches. Here
// the two halves of a grid share their seam column's positions AND UVs, but
// are skinned to different bones: welded on position and UV alone, each seam
// pair kept one bone, and the other half's triangles at the seam were skinned
// by the wrong bone. The lightmap UV stream must reach every level, each kept
// vertex carrying its own UV2.
TEST(MeshOptimization, LODGenerationKeepsSkinningSeamsAndLightmapUVs)
{
    auto halves = MakeHalvesWavyGrid(32);
    TArray<Vertex> vertices = halves->GetVertices();
    TArray<u32> indices = halves->GetIndices();
    TArray<BoneInfluence> bones(vertices.Num());
    TArray<glm::vec2> lightmapUVs(vertices.Num());
    for (i32 v = 0; v < vertices.Num(); ++v)
    {
        bool const rightHalf = vertices[v].TexCoord.x >= 5.0f;
        if (rightHalf)
        {
            vertices[v].TexCoord.x -= 10.0f; // one UV cell: the seam pairs now match on position and UV
        }
        bones[v] = BoneInfluence(glm::ivec4(rightHalf ? 2 : 1, 0, 0, 0), glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
        lightmapUVs[v] = glm::vec2(vertices[v].Position.x, vertices[v].Position.z) * 0.01f;
    }
    auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    source->GetBoneInfluences() = MoveTemp(bones);
    source->SetLightmapUVs(MoveTemp(lightmapUVs));
    Submesh whole;
    whole.m_VertexCount = static_cast<u32>(source->GetVertices().Num());
    whole.m_IndexCount = static_cast<u32>(source->GetIndices().Num());
    source->AddSubmesh(whole);

    auto expectLevel = [](const MeshSource& level, const std::string& what)
    {
        const auto& v = level.GetVertices();
        const auto& idx = level.GetIndices();
        const auto& levelBones = level.GetBoneInfluences();
        ASSERT_EQ(levelBones.Num(), v.Num()) << what;
        sizet mixed = 0;
        for (i32 t = 0; t + 2 < idx.Num(); t += 3)
        {
            u32 const a = levelBones[static_cast<i32>(idx[t])].m_BoneIDs[0];
            u32 const b = levelBones[static_cast<i32>(idx[t + 1])].m_BoneIDs[0];
            u32 const c = levelBones[static_cast<i32>(idx[t + 2])].m_BoneIDs[0];
            mixed += (a != b || b != c) ? 1u : 0u;
        }
        EXPECT_EQ(mixed, 0u) << what << ": " << mixed << " of " << idx.Num() / 3
                             << " triangles are skinned to both halves' bones";

        ASSERT_TRUE(level.HasLightmapUVs()) << what << ": the level dropped the lightmap UVs";
        for (i32 i = 0; i < v.Num(); ++i)
        {
            glm::vec2 const expected = glm::vec2(v[i].Position.x, v[i].Position.z) * 0.01f;
            EXPECT_LT(glm::length(level.GetLightmapUVs()[i] - expected), 1.0e-6f) << what << " vertex " << i;
        }
    };

    const auto chain = MeshOptimization::BuildAutoLODChain(*source);
    ASSERT_GE(chain.Num(), 3) << "the skinned grid must still simplify";
    for (i32 i = 1; i < chain.Num(); ++i)
    {
        ASSERT_TRUE(chain[i].Source);
        expectLevel(*chain[i].Source, "chain level " + std::to_string(i));
    }
    auto lod = MeshOptimization::GenerateLODMesh(*source, 0.25f, 0.05f);
    ASSERT_TRUE(lod);
    expectLevel(*lod, "GenerateLODMesh");
}

// A lightmap chart seam on its own: the two halves share seam positions, UVs and
// (no) skinning, and differ only in their lightmap UV, each half in its own chart
// 10 units apart. Welded without the lightmap UV in the key, seam triangles took
// a corner from the other chart and sampled the wrong part of the lightmap.
TEST(MeshOptimization, LODGenerationKeepsALightmapChartSeam)
{
    auto halves = MakeHalvesWavyGrid(32);
    TArray<Vertex> vertices = halves->GetVertices();
    TArray<u32> indices = halves->GetIndices();
    TArray<glm::vec2> lightmapUVs(vertices.Num());
    for (i32 v = 0; v < vertices.Num(); ++v)
    {
        bool const rightHalf = vertices[v].TexCoord.x >= 5.0f;
        if (rightHalf)
        {
            vertices[v].TexCoord.x -= 10.0f; // one texture cell for both halves
        }
        lightmapUVs[v] = glm::vec2(vertices[v].Position.x, vertices[v].Position.z) * 0.01f +
                         glm::vec2(rightHalf ? 10.0f : 0.0f, 0.0f);
    }
    auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    source->SetLightmapUVs(MoveTemp(lightmapUVs));
    Submesh whole;
    whole.m_VertexCount = static_cast<u32>(source->GetVertices().Num());
    whole.m_IndexCount = static_cast<u32>(source->GetIndices().Num());
    source->AddSubmesh(whole);

    const auto chain = MeshOptimization::BuildAutoLODChain(*source);
    ASSERT_GE(chain.Num(), 3) << "the grid must still simplify";
    for (i32 i = 1; i < chain.Num(); ++i)
    {
        const MeshSource& level = *chain[i].Source;
        ASSERT_TRUE(level.HasLightmapUVs()) << "level " << i;
        const auto& uv2 = level.GetLightmapUVs();
        const auto& idx = level.GetIndices();
        sizet mixed = 0;
        for (i32 t = 0; t + 2 < idx.Num(); t += 3)
        {
            bool const a = uv2[static_cast<i32>(idx[t])].x >= 5.0f;
            bool const b = uv2[static_cast<i32>(idx[t + 1])].x >= 5.0f;
            bool const c = uv2[static_cast<i32>(idx[t + 2])].x >= 5.0f;
            mixed += (a != b || b != c) ? 1u : 0u;
        }
        EXPECT_EQ(mixed, 0u) << "level " << i << ": " << mixed << " of " << idx.Num() / 3
                             << " triangles take lightmap UVs from both charts";
    }
}

TEST(MeshOptimization, LODGenerationRefusesASubmeshRangeOutsideTheIndexBuffer)
{
    auto mesh = MakeHalvesWavyGrid(8);
    mesh->GetSubmeshes()[1].m_IndexCount += 3; // one triangle past the end

    EXPECT_FALSE(MeshOptimization::GenerateLODMesh(*mesh, 0.5f));
    EXPECT_FALSE(MeshOptimization::GenerateLODMeshWithAttributes(*mesh, 0.5f));
    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh);
    EXPECT_EQ(chain.Num(), 1) << "an unsimplifiable submesh table leaves LOD 0 alone";
}

// =============================================================================
// CreateSphere's pole rows (issue #1191)
// =============================================================================
//
// Ring 0 evaluates sin(pi * 0 * R) == 0 for every sector, so all of its vertices
// are the same point; the last ring collapses the same way. Emitting a full quad
// per sector there gave one real triangle plus one with no area, at both poles.

// The skybox cube is drawn by position alone, but a mesh the census sees with
// all-zero UVs is twelve UV-degenerate triangles, and every sky bake logged them
// as a warning -- twice on any scene with a procedural sky (#1533). Its faces
// carry the unit square, so the census has nothing to say.
TEST(MeshPrimitivesSkybox, TheSkyboxCubeIsCleanForTheDegenerateTriangleCensus)
{
    auto cube = MeshPrimitives::CreateSkyboxCube();
    ASSERT_TRUE(cube);
    const auto stats = MeshOptimization::AnalyzeDegenerateTriangles(*cube->GetMeshSource());
    EXPECT_EQ(stats.TriangleCount, 12u);
    EXPECT_EQ(stats.ZeroAreaCount, 0u);
    EXPECT_EQ(stats.ZeroUvAreaCount, 0u) << "a sky bake would warn about the skybox cube again";
    EXPECT_FALSE(stats.HasDegenerates());
}

TEST(MeshPrimitivesSphere, PoleRowsEmitNoDegenerateTriangles)
{
    auto sphere = MeshPrimitives::CreateSphere(1.0f, 16);
    ASSERT_TRUE(sphere);
    const auto& source = *sphere->GetMeshSource();

    const auto stats = MeshOptimization::AnalyzeDegenerateTriangles(source);
    EXPECT_EQ(stats.ZeroAreaCount, 0u) << "a sphere should not ship triangles with no area";

    // The census's zero-area test alone would not have caught the far pole:
    // (rings - 1) * (1.0f / (rings - 1)) is not exactly 1.0f, so those triangles
    // are slivers of ~1e-7 rather than exact zeros. Measure the smallest area
    // directly so BOTH poles are pinned by this test.
    const auto& vertices = source.GetVertices();
    const auto& indices = source.GetIndices();
    ASSERT_GT(indices.Num(), 0);
    ASSERT_EQ(indices.Num() % 3, 0);

    f32 smallestArea = std::numeric_limits<f32>::max();
    for (i32 i = 0; i + 2 < indices.Num(); i += 3)
    {
        const glm::vec3& a = vertices[static_cast<i32>(indices[i])].Position;
        const glm::vec3& b = vertices[static_cast<i32>(indices[i + 1])].Position;
        const glm::vec3& c = vertices[static_cast<i32>(indices[i + 2])].Position;
        smallestArea = std::min(smallestArea, 0.5f * glm::length(glm::cross(b - a, c - a)));
    }
    // A real band triangle on a unit sphere at segments = 16 is ~1e-2; the pole
    // slivers were ~1e-7. Anything in between means a pole row came back.
    EXPECT_GT(smallestArea, 1e-4f) << "smallest triangle area " << smallestArea << " — a pole row is degenerate";
}

TEST(MeshPrimitivesSphere, PoleRowsCostOneTriangleEachNotTwo)
{
    constexpr u32 kSegments = 16;
    const u32 rings = kSegments;
    const u32 sectors = kSegments * 2;

    auto sphere = MeshPrimitives::CreateSphere(1.0f, kSegments);
    ASSERT_TRUE(sphere);

    // Every band contributes two triangles per sector except the two pole bands,
    // which contribute one — that is the whole of the fix, stated as a count so a
    // regression cannot quietly restore the degenerate half.
    const u32 bands = rings - 1;
    const u32 sectorSpans = sectors - 1;
    const u32 expectedTriangles = (bands * 2u - 2u) * sectorSpans;
    EXPECT_EQ(static_cast<u32>(sphere->GetMeshSource()->GetIndices().Num()), expectedTriangles * 3u);

    // And it is strictly fewer than the old quad-everywhere count, so this cannot
    // pass by the formula above happening to match what it replaced.
    EXPECT_LT(expectedTriangles, bands * 2u * sectorSpans);
}

// =============================================================================
// Shared default primitives (issue #1191)
// =============================================================================

TEST(MeshPrimitivesShared, DefaultPrimitivesShareOneSourcePerKind)
{
    using Kind = MeshPrimitives::SharedDefault;
    auto a = MeshPrimitives::CreateSharedDefault(Kind::Sphere);
    auto b = MeshPrimitives::CreateSharedDefault(Kind::Sphere);
    auto c = MeshPrimitives::CreateSharedDefault(Kind::Cube);
    ASSERT_TRUE(a && b && c);
    EXPECT_NE(a.Raw(), b.Raw()) << "every caller gets its own Mesh wrapper";

    if (RenderCommand::IsDeviceAvailable())
    {
        EXPECT_EQ(a->GetMeshSource().Raw(), b->GetMeshSource().Raw()) << "same kind: one shared MeshSource";
        EXPECT_NE(a->GetMeshSource().Raw(), c->GetMeshSource().Raw()) << "different kind: different source";

        MeshPrimitives::ReleaseSharedSources();
        auto d = MeshPrimitives::CreateSharedDefault(Kind::Sphere);
        ASSERT_TRUE(d);
        EXPECT_NE(d->GetMeshSource().Raw(), a->GetMeshSource().Raw())
            << "release must drop the shared source so a restarted renderer never sees dead buffers";
    }
    else
    {
        // Headless: nothing is cached, because a source built without a device
        // has no GPU buffers and must not be handed to a later device-backed caller.
        EXPECT_NE(a->GetMeshSource().Raw(), b->GetMeshSource().Raw()) << "headless: no sharing";
    }
}

// =============================================================================
// LOD generation for the shared ANIMATED surface (issue #1227)
//
// All three LOD generators used to refuse a source with a skeleton, morph
// targets or a bone table outright — "not supported until auxiliary streams
// (weights/morphs) are preserved" — which is what kept conventional LOD out of
// the animated surface entirely: every skinned or morphing mesh drew at LOD 0
// forever, however far away it was.
//
// Two things have to hold for that refusal to be safely gone, and they fail in
// opposite directions. A level that loses the bone stream draws a skinned mesh
// with all-zero weights, which the shared producer treats as unskinned, so the
// character snaps to its rest pose at a distance. A level whose morph deltas are
// carried over WITHOUT the remap deforms whichever vertices happen to sit at
// those indices after compaction — a face that pulls apart rather than smiles.
// Neither raises anything.
// =============================================================================

namespace
{
    // A grid with one bone per vertex and one morph target that displaces exactly
    // one vertex. Both streams are made ASYMMETRIC on purpose: a remap bug that
    // shuffles them cannot hide behind uniform data.
    [[nodiscard]] Ref<MeshSource> MakeSkinnedMorphingGrid(u32 gridSize)
    {
        auto mesh = MakeGridMesh(gridSize);
        const i32 vertexCount = mesh->GetVertices().Num();

        auto skeleton = Ref<Skeleton>::Create(1);
        skeleton->m_BoneNames = { "Root" };
        skeleton->m_ParentIndices = { -1 };
        mesh->SetSkeleton(skeleton);

        auto& bones = mesh->GetBoneInfluences();
        bones.SetNum(vertexCount);
        for (i32 i = 0; i < vertexCount; ++i)
        {
            BoneInfluence influence;
            influence.m_BoneIDs[0] = static_cast<u32>(i);
            influence.m_Weights[0] = 1.0f;
            bones[i] = influence;
        }

        auto targets = Ref<MorphTargetSet>::Create();
        MorphTarget bulge("Bulge", static_cast<u32>(vertexCount));
        for (i32 i = 0; i < vertexCount; ++i)
        {
            // Encode the vertex index in the delta, so a remapped delta can be
            // traced back to the vertex it was authored for.
            bulge.Vertices[static_cast<sizet>(i)].DeltaPosition = glm::vec3(0.0f, static_cast<f32>(i), 0.0f);
        }
        targets->AddTarget(bulge);
        mesh->SetMorphTargets(targets);

        return mesh;
    }
} // namespace

TEST(MeshOptimization, GenerateLODAcceptsASkinnedSource)
{
    auto mesh = MakeSkinnedMorphingGrid(16);

    auto lod = MeshOptimization::GenerateLODMesh(*mesh, 0.25f);
    ASSERT_NE(lod, nullptr)
        << "LOD generation still refuses a skinned source — conventional LOD cannot reach "
           "the animated surface at all while it does";
    EXPECT_LT(lod->GetIndices().Num(), mesh->GetIndices().Num());
}

TEST(MeshOptimization, GenerateLODCarriesTheBoneStream)
{
    auto mesh = MakeSkinnedMorphingGrid(16);
    auto lod = MeshOptimization::GenerateLODMesh(*mesh, 0.25f);
    ASSERT_NE(lod, nullptr);

    ASSERT_TRUE(lod->HasSkeleton())
        << "the LOD level has no skeleton, so MeshSource::Build() never creates its bone "
           "influence buffer and the draw binds no bone stream at all";
    EXPECT_EQ(lod->GetBoneInfluences().Num(), lod->GetVertices().Num())
        << "the bone stream is not parallel to the LOD level's vertex array";
    EXPECT_TRUE(lod->HasBoneInfluences())
        << "every bone weight on the LOD level is zero — the shared producer reads that as an "
           "unskinned vertex, so the character snaps to its rest pose at this level";
}

TEST(MeshOptimization, GenerateLODCarriesMorphDeltasInStep)
{
    // GenerateLODMesh keeps the source vertex array verbatim and only shrinks the
    // index buffer, so every delta must still sit on the vertex it was authored
    // for — index for index.
    auto mesh = MakeSkinnedMorphingGrid(16);
    auto lod = MeshOptimization::GenerateLODMesh(*mesh, 0.25f);
    ASSERT_NE(lod, nullptr);

    ASSERT_TRUE(lod->HasMorphTargets());
    const auto& targets = lod->GetMorphTargets();
    ASSERT_EQ(targets->GetTargetCount(), 1u);
    EXPECT_EQ(targets->Targets[0].Name, "Bulge");

    EXPECT_EQ(targets->CheckCompatibility(static_cast<u32>(lod->GetVertices().Num())),
              MorphTargetSet::ECompatibility::Compatible)
        << "the LOD level's morph deltas do not span its vertices, so applying them deforms "
           "the wrong vertices or is refused outright";

    ASSERT_EQ(targets->Targets[0].Vertices.size(), static_cast<sizet>(lod->GetVertices().Num()));
    for (i32 i = 0; i < lod->GetVertices().Num(); ++i)
    {
        EXPECT_FLOAT_EQ(targets->Targets[0].Vertices[static_cast<sizet>(i)].DeltaPosition.y,
                        static_cast<f32>(i))
            << "delta " << i << " moved off the vertex it was authored for";
    }

    // The set that was copied must be the LEVEL'S set, not the source's: the two
    // levels have different vertex arrays once a compacting generator is used, and
    // sharing one set would make the second level deform through the first's deltas.
    EXPECT_NE(targets.Raw(), mesh->GetMorphTargets().Raw());
}

TEST(MeshOptimization, AutoLODChainRemapsBothStreamsTogether)
{
    // BuildAutoLODChain COMPACTS the vertex array (meshopt_optimizeVertexFetch),
    // so this is the path where a carried-but-unremapped stream shows up: the
    // deltas and the bone influences have to follow the same remap the positions
    // did, or each level deforms and skins a shuffled mesh.
    auto mesh = MakeSkinnedMorphingGrid(24);

    MeshOptimization::AutoLODSettings settings;
    settings.MaxLevels = 4;
    const auto chain = MeshOptimization::BuildAutoLODChain(*mesh, settings);
    ASSERT_GT(static_cast<sizet>(chain.Num()), 1u)
        << "the auto-LOD chain produced no simplified level for a skinned + morphing source";

    // From 1: entry 0 IS the source mesh and carries a null Source by contract.
    for (sizet level = 1; level < static_cast<sizet>(chain.Num()); ++level)
    {
        const auto& entry = chain[level];
        ASSERT_NE(entry.Source, nullptr);
        const i32 levelVertices = entry.Source->GetVertices().Num();

        EXPECT_EQ(entry.Source->GetBoneInfluences().Num(), levelVertices)
            << "a compacted level's bone stream is a different length from its vertex array";
        ASSERT_TRUE(entry.Source->HasMorphTargets());
        EXPECT_EQ(entry.Source->GetMorphTargets()->CheckCompatibility(static_cast<u32>(levelVertices)),
                  MorphTargetSet::ECompatibility::Compatible)
            << "a compacted level's morph deltas do not span its vertices";

        // The delta encodes the ORIGINAL vertex index, and the position encodes it
        // too (the grid's y is 0 everywhere, x/z give the vertex away), so a delta
        // that is still on its own vertex has a y equal to an index that really
        // exists in the source. A shuffled stream is not detectable that cheaply,
        // so check the stronger property the remap guarantees: every surviving
        // delta value is one the source authored.
        const auto& deltas = entry.Source->GetMorphTargets()->Targets[0].Vertices;
        for (const auto& delta : deltas)
        {
            EXPECT_GE(delta.DeltaPosition.y, 0.0f);
            EXPECT_LT(delta.DeltaPosition.y, static_cast<f32>(mesh->GetVertices().Num()))
                << "a level carries a morph delta that was never authored — the delta array was "
                   "copied without being remapped onto the compacted vertex array";
        }
    }
}
