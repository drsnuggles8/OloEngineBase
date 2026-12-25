// OLO_TEST_LAYER: L1
// =============================================================================
// TerrainGPUQuadtreeTest.cpp
//
// Pins the GPU terrain LOD quadtree (issue #714) against the CPU quadtree it
// replaces, and against the property the whole feature exists to preserve:
// **adjacent patches must not crack**.
//
// Three things are transcribed from GLSL into C++ here — the level descent
// (`TerrainNodeSelect.comp`), the split-map walk (`TerrainLODMap.comp`) and the
// seam packing (`TerrainSeamMap.comp`) — plus the vertex stage's edge snapping
// from `include/TerrainQuadtreeCommon.glsl`. Each transcription is line-for-line
// with its shader; a divergence on either side is the bug this file catches.
//
// Why a transcription rather than a GPU test: the failure mode is a *silent
// visual* one. A seam that only breaks at a specific neighbour-level delta will
// not show up in an average-pixel comparison, and would need a camera parked at
// exactly the wrong boundary to appear in a screenshot. Enumerating every
// boundary in a selected set and checking the two edges' vertices coincide
// exactly is the only form of this check that is complete. The screenshots in
// `TerrainGPUQuadtreeVisualEvidenceTest` cover the other half — that what the
// math proves is actually what reaches the screen.
//
// Classification: L1 (pure CPU, no GL context).
// =============================================================================

#include "OloEnginePCH.h"
#include <span>
#include "OloEngine/Containers/Array.h"

#include <gtest/gtest.h>

#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Terrain/TerrainGPUQuadtree.h"
#include "OloEngine/Terrain/TerrainHeightSampling.h"
#include "OloEngine/Terrain/TerrainLodMetric.h"
#include "OloEngine/Terrain/TerrainQuadtree.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kK = TerrainGPUQuadtree::kPatchGridResolution;
        constexpr u32 kMaxSeamDelta = TerrainGPUQuadtree::kMaxSeamDelta;

        struct GpuNodeCoord
        {
            u32 Level = 0;
            u32 X = 0;
            u32 Y = 0;

            auto operator<=>(const GpuNodeCoord&) const = default;
        };

        // --------------------------------------------------------------------
        // Transcription of include/TerrainQuadtreeCommon.glsl
        // --------------------------------------------------------------------
        u32 NodeIndex_GLSLEquivalent(u32 level, u32 nx, u32 ny)
        {
            const u32 levelOffset = ((1u << (2u * level)) - 1u) / 3u;
            return levelOffset + (ny << level) + nx;
        }

        i32 SnapEdgeIndex_GLSLEquivalent(i32 index, u32 delta)
        {
            return (index >> static_cast<i32>(delta)) << static_cast<i32>(delta);
        }

        // --------------------------------------------------------------------
        // Transcription of TerrainNodeSelect.comp, run level by level exactly as
        // the CPU dispatch loop drives it.
        // --------------------------------------------------------------------
        struct DescentResult
        {
            std::vector<GpuNodeCoord> Visible;
            std::vector<u8> SplitMap; // one entry per node, level-major
        };

        DescentResult RunDescent_GLSLEquivalent(const TArray<glm::vec2>& nodeMinMaxY,
                                                u32 maxDepth,
                                                f32 worldSizeX, f32 worldSizeZ,
                                                const std::array<glm::vec4, 6>& planes,
                                                const glm::vec3& cameraPos,
                                                f32 projScale,
                                                f32 targetTriangleSize, bool continuous = false)
        {
            DescentResult result;
            result.SplitMap.assign(TerrainGPUQuadtree::TotalNodeCount(maxDepth), 0);

            std::vector<GpuNodeCoord> pending{ GpuNodeCoord{ 0, 0, 0 } };
            for (u32 level = 0; level <= maxDepth && !pending.empty(); ++level)
            {
                std::vector<GpuNodeCoord> next;
                for (const GpuNodeCoord& node : pending)
                {
                    const f32 span = 1.0f / static_cast<f32>(1u << node.Level);
                    const f32 minX = static_cast<f32>(node.X) * span * worldSizeX;
                    const f32 maxX = static_cast<f32>(node.X + 1u) * span * worldSizeX;
                    const f32 minZ = static_cast<f32>(node.Y) * span * worldSizeZ;
                    const f32 maxZ = static_cast<f32>(node.Y + 1u) * span * worldSizeZ;

                    const glm::vec2 heightRange = nodeMinMaxY[NodeIndex_GLSLEquivalent(node.Level, node.X, node.Y)];
                    const glm::vec3 boundsMin{ minX, heightRange.x, minZ };
                    const glm::vec3 boundsMax{ maxX, heightRange.y, maxZ };

                    bool culled = false;
                    for (const glm::vec4& plane : planes)
                    {
                        glm::vec3 p = boundsMin;
                        if (plane.x >= 0.0f)
                            p.x = boundsMax.x;
                        if (plane.y >= 0.0f)
                            p.y = boundsMax.y;
                        if (plane.z >= 0.0f)
                            p.z = boundsMax.z;
                        if (glm::dot(glm::vec3(plane), p) + plane.w < 0.0f)
                        {
                            culled = true;
                            break;
                        }
                    }
                    if (culled)
                        continue;

                    if (node.Level < maxDepth)
                    {
                        // One QUAD of the node in pixels: projScale carries
                        // the division by the node's quads per edge.
                        const f32 nodeWorldSize = std::max(maxX - minX, maxZ - minZ);
                        const glm::vec3 nodeCenter = (boundsMin + boundsMax) * 0.5f;
                        const glm::vec3 nearest = glm::clamp(cameraPos, glm::vec3(minX, nodeMinMaxY[0].x, minZ),
                                                             glm::vec3(maxX, nodeMinMaxY[0].y, maxZ));
                        const f32 distance = std::max(glm::length(cameraPos - (continuous ? nearest : nodeCenter)), 0.001f);
                        const f32 screenError = (nodeWorldSize * projScale) / distance;
                        if (screenError >= targetTriangleSize)
                        {
                            result.SplitMap[NodeIndex_GLSLEquivalent(node.Level, node.X, node.Y)] = 1;
                            const u32 childLevel = node.Level + 1u;
                            next.push_back({ childLevel, node.X * 2u, node.Y * 2u });
                            next.push_back({ childLevel, node.X * 2u + 1u, node.Y * 2u });
                            next.push_back({ childLevel, node.X * 2u, node.Y * 2u + 1u });
                            next.push_back({ childLevel, node.X * 2u + 1u, node.Y * 2u + 1u });
                            continue;
                        }
                    }
                    result.Visible.push_back(node);
                }
                pending = std::move(next);
            }
            return result;
        }

        // --------------------------------------------------------------------
        // Transcription of TerrainLODMap.comp
        // --------------------------------------------------------------------
        std::vector<u32> BuildLODMap_GLSLEquivalent(const std::vector<u8>& splitMap, u32 maxDepth)
        {
            const u32 resolution = 1u << maxDepth;
            std::vector<u32> lodMap(static_cast<sizet>(resolution) * resolution, maxDepth);
            for (u32 ty = 0; ty < resolution; ++ty)
            {
                for (u32 tx = 0; tx < resolution; ++tx)
                {
                    u32 selected = maxDepth;
                    for (u32 level = 0; level < maxDepth; ++level)
                    {
                        const u32 shift = maxDepth - level;
                        if (splitMap[NodeIndex_GLSLEquivalent(level, tx >> shift, ty >> shift)] == 0)
                        {
                            selected = level;
                            break;
                        }
                    }
                    lodMap[static_cast<sizet>(ty) * resolution + tx] = selected;
                }
            }
            return lodMap;
        }

        // --------------------------------------------------------------------
        // Transcription of TerrainSeamMap.comp
        // --------------------------------------------------------------------
        struct SeamDeltas
        {
            u32 PlusX = 0;
            u32 MinusX = 0;
            u32 PlusZ = 0;
            u32 MinusZ = 0;
        };

        u32 SeamDeltaAt_GLSLEquivalent(u32 myLevel, glm::ivec2 texel, u32 resolution,
                                       const std::vector<u32>& lodMap)
        {
            if (texel.x < 0 || texel.y < 0 || texel.x >= static_cast<i32>(resolution) ||
                texel.y >= static_cast<i32>(resolution))
            {
                return 0;
            }
            const u32 neighbourLevel = lodMap[static_cast<sizet>(texel.y) * resolution + static_cast<sizet>(texel.x)];
            const u32 delta = (myLevel > neighbourLevel) ? (myLevel - neighbourLevel) : 0u;
            return std::min(delta, kMaxSeamDelta);
        }

        SeamDeltas ComputeSeams_GLSLEquivalent(const GpuNodeCoord& node, u32 maxDepth,
                                               const std::vector<u32>& lodMap)
        {
            const u32 resolution = 1u << maxDepth;
            const u32 step = 1u << (maxDepth - node.Level);
            const glm::ivec2 origin{ static_cast<i32>(node.X * step), static_cast<i32>(node.Y * step) };
            const i32 mid = static_cast<i32>(step >> 1u);

            SeamDeltas seams;
            seams.PlusX = SeamDeltaAt_GLSLEquivalent(node.Level, origin + glm::ivec2(static_cast<i32>(step), mid), resolution, lodMap);
            seams.MinusX = SeamDeltaAt_GLSLEquivalent(node.Level, origin + glm::ivec2(-1, mid), resolution, lodMap);
            seams.PlusZ = SeamDeltaAt_GLSLEquivalent(node.Level, origin + glm::ivec2(mid, static_cast<i32>(step)), resolution, lodMap);
            seams.MinusZ = SeamDeltaAt_GLSLEquivalent(node.Level, origin + glm::ivec2(mid, -1), resolution, lodMap);
            return seams;
        }

        // --------------------------------------------------------------------
        // Transcription of the GPU-driven branch of the terrain vertex stages.
        // Returns the normalized terrain-space UV a patch vertex lands on.
        // --------------------------------------------------------------------
        glm::dvec2 PatchVertexUV_GLSLEquivalent(const GpuNodeCoord& node, const SeamDeltas& seams,
                                                i32 gx, i32 gz)
        {
            glm::ivec2 gi{ gx, gz };
            if (gi.x == 0)
                gi.y = SnapEdgeIndex_GLSLEquivalent(gi.y, seams.MinusX);
            else if (gi.x == static_cast<i32>(kK))
                gi.y = SnapEdgeIndex_GLSLEquivalent(gi.y, seams.PlusX);
            if (gi.y == 0)
                gi.x = SnapEdgeIndex_GLSLEquivalent(gi.x, seams.MinusZ);
            else if (gi.y == static_cast<i32>(kK))
                gi.x = SnapEdgeIndex_GLSLEquivalent(gi.x, seams.PlusZ);

            // Done in double here purely so the SET COMPARISON below is exact.
            // The shader works in float; the positions it produces are dyadic
            // rationals (integer / 2^n), which float represents without error at
            // these magnitudes, so the two agree bit for bit.
            const f64 span = 1.0 / static_cast<f64>(1u << node.Level);
            const f64 u = (static_cast<f64>(node.X) + static_cast<f64>(gi.x) / static_cast<f64>(kK)) * span;
            const f64 v = (static_cast<f64>(node.Y) + static_cast<f64>(gi.y) / static_cast<f64>(kK)) * span;
            return { u, v };
        }

        std::array<glm::vec4, 6> ExtractPlanes(const Frustum& frustum)
        {
            using enum Frustum::Planes;
            constexpr std::array<Frustum::Planes, 6> kOrder{ Near, Far, Left, Right, Top, Bottom };
            std::array<glm::vec4, 6> planes{};
            for (sizet i = 0; i < kOrder.size(); ++i)
            {
                const Plane& p = frustum.GetPlane(kOrder[i]);
                planes[i] = glm::vec4(p.Normal, p.Distance);
            }
            return planes;
        }

        // Deterministic non-flat heightfield, built as a plain array. Nothing
        // here touches TerrainData, and that is the point: populating a
        // TerrainData uploads a GPU heightmap texture, so an L1 test that used
        // one would fault on a null GL entry point whenever it happened to run
        // without a suite that brings a context up first. The crack, seam and
        // LOD-map proofs below are pure arithmetic and must not depend on that.
        TArray<f32> MakeHeightField(u32 resolution)
        {
            TArray<f32> heights(static_cast<sizet>(resolution) * resolution);
            for (u32 z = 0; z < resolution; ++z)
            {
                for (u32 x = 0; x < resolution; ++x)
                {
                    const f32 u = static_cast<f32>(x) / static_cast<f32>(resolution);
                    const f32 v = static_cast<f32>(z) / static_cast<f32>(resolution);
                    // Ridged sum of a few octaves — non-flat in both axes, so a
                    // node's AABB genuinely differs from its neighbours' and a
                    // pyramid mistake cannot hide behind uniform heights.
                    const f32 h = 0.5f + 0.30f * std::sin(u * 11.0f) * std::cos(v * 7.0f) +
                                  0.12f * std::sin(u * 29.0f + v * 17.0f) +
                                  0.05f * std::cos(u * 53.0f - v * 41.0f);
                    heights[static_cast<sizet>(z) * resolution + x] = std::clamp(h, 0.0f, 1.0f);
                }
            }
            return heights;
        }

        constexpr u32 kTestResolution = 256;
        constexpr f32 kWorldSizeX = 512.0f;
        constexpr f32 kWorldSizeZ = 512.0f;
        constexpr f32 kHeightScale = 60.0f;
        constexpr u32 kTestDepth = 5;
        constexpr f32 kViewportHeight = 1080.0f;

        TArray<glm::vec2> MakeTestPyramid(u32 maxDepth = kTestDepth)
        {
            const TArray<f32> heights = MakeHeightField(kTestResolution);
            return TerrainQuadtree::BuildHeightPyramid(std::span(heights.GetData(), static_cast<sizet>(heights.Num())), kTestResolution, kHeightScale, maxDepth);
        }

        // Split thresholds swept alongside the camera poses, in pixels per
        // QUAD of a node (TerrainLodMetric.h). The spread matters more than the
        // values: a sweep in which every node splits to a leaf, or none does,
        // never produces two ADJACENT VISIBLE nodes at different levels, and the
        // crack proof would pass vacuously. The posesWithSplit guard in the
        // parity test fails if these stop producing mixed trees.
        constexpr std::array<f32, 4> kTargetTriangleSizes{ 0.125f, 2.0f, 8.0f, 32.0f };

        // The camera poses the parity / crack sweeps run over. Deliberately
        // includes a ground-level pose looking across the terrain (the case that
        // produces the widest spread of LOD levels in one frame, and therefore
        // the most boundaries) and a top-down one (the case the issue's
        // acceptance criteria name).
        std::vector<std::pair<glm::vec3, glm::mat4>> MakeCameraPoses(f32 worldSizeX, f32 worldSizeZ)
        {
            std::vector<std::pair<glm::vec3, glm::mat4>> poses;
            const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 5000.0f);
            const glm::vec3 center{ worldSizeX * 0.5f, 0.0f, worldSizeZ * 0.5f };

            // Ground level, sweeping the yaw — a grazing view across the whole
            // terrain, which is where LOD levels fan out the most.
            for (i32 step = 0; step < 8; ++step)
            {
                const f32 yaw = glm::radians(static_cast<f32>(step) * 45.0f);
                const glm::vec3 eye{ worldSizeX * 0.5f + std::cos(yaw) * 20.0f, 30.0f,
                                     worldSizeZ * 0.5f + std::sin(yaw) * 20.0f };
                const glm::vec3 target = eye + glm::vec3(std::cos(yaw + 1.0f), -0.1f, std::sin(yaw + 1.0f)) * 100.0f;
                poses.emplace_back(eye, proj * glm::lookAt(eye, target, glm::vec3(0, 1, 0)));
            }

            // Directly above, at three heights.
            for (f32 height : { 150.0f, 400.0f, 1200.0f })
            {
                const glm::vec3 eye{ center.x, height, center.z };
                poses.emplace_back(eye, proj * glm::lookAt(eye, center, glm::vec3(0, 0, 1)));
            }

            // Oblique, from outside the terrain looking in.
            for (i32 step = 0; step < 4; ++step)
            {
                const f32 yaw = glm::radians(static_cast<f32>(step) * 90.0f + 30.0f);
                const glm::vec3 eye{ center.x + std::cos(yaw) * worldSizeX, 250.0f,
                                     center.z + std::sin(yaw) * worldSizeZ };
                poses.emplace_back(eye, proj * glm::lookAt(eye, center, glm::vec3(0, 1, 0)));
            }
            return poses;
        }
    } // namespace

    // =========================================================================
    // Node addressing
    // =========================================================================

    TEST(TerrainGPUQuadtree, LevelMajorNodeIndexingIsDenseAndCollisionFree)
    {
        constexpr u32 kDepth = 6;
        const u32 total = TerrainGPUQuadtree::TotalNodeCount(kDepth);
        EXPECT_EQ(total, (((1u << (2u * (kDepth + 1u))) - 1u) / 3u));

        std::vector<u32> hits(total, 0);
        for (u32 level = 0; level <= kDepth; ++level)
        {
            const u32 span = 1u << level;
            EXPECT_EQ(TerrainGPUQuadtree::LevelOffset(level), NodeIndex_GLSLEquivalent(level, 0, 0))
                << "C++ LevelOffset and the GLSL level offset disagree at level " << level;
            for (u32 y = 0; y < span; ++y)
            {
                for (u32 x = 0; x < span; ++x)
                {
                    const u32 index = NodeIndex_GLSLEquivalent(level, x, y);
                    ASSERT_LT(index, total) << "node (" << level << "," << x << "," << y << ") indexes past the pyramid";
                    ++hits[index];
                }
            }
        }
        EXPECT_EQ(std::ranges::count(hits, 1u), static_cast<std::ptrdiff_t>(total))
            << "every pyramid slot must be claimed by exactly one node";
    }

    TEST(TerrainGPUQuadtree, PackedNodeCoordRoundTrips)
    {
        for (u32 level = 0; level <= TerrainGPUQuadtree::kMaxDepth; ++level)
        {
            const u32 span = 1u << level;
            for (u32 y : { 0u, span / 2u, span - 1u })
            {
                for (u32 x : { 0u, span / 2u, span - 1u })
                {
                    const u32 packed = TerrainGPUQuadtree::PackNode(level, x, y);
                    EXPECT_EQ(packed >> 28u, level);
                    EXPECT_EQ(packed & 0x3FFFu, x);
                    EXPECT_EQ((packed >> 14u) & 0x3FFFu, y);
                }
            }
        }
    }

    // The select kernel reserves four child slots with one atomicAdd before it
    // can know they fit, and writes kNodeSkipSentinel into any it took but
    // could not use — TerrainCullArgs clamps PendingCount to capacity, so an
    // unwritten slot is read next level as stale data. That only works while no
    // real node can encode to the sentinel. A depth bump is exactly the change
    // that would break it silently, turning a real node into "skip me".
    TEST(TerrainGPUQuadtree, SkipSentinelCannotCollideWithAnyRealNode)
    {
        for (u32 level = 0; level <= TerrainGPUQuadtree::kMaxDepth; ++level)
        {
            const u32 span = 1u << level;
            for (u32 y : { 0u, span / 2u, span - 1u })
            {
                for (u32 x : { 0u, span / 2u, span - 1u })
                {
                    EXPECT_NE(TerrainGPUQuadtree::PackNode(level, x, y),
                              TerrainGPUQuadtree::kNodeSkipSentinel)
                        << "level " << level << " node (" << x << ", " << y
                        << ") encodes to the skip sentinel";
                }
            }
        }
        // The structural reason, not just the sampled one: the sentinel's level
        // field is above every level the tree can hold.
        EXPECT_GT(TerrainGPUQuadtree::kNodeSkipSentinel >> 28u, TerrainGPUQuadtree::kMaxDepth);
    }

    // =========================================================================
    // The height pyramid both paths read
    // =========================================================================

    TEST(TerrainGPUQuadtree, HeightPyramidBoundsEveryChildsRange)
    {
        const TArray<glm::vec2> pyramid = MakeTestPyramid();
        ASSERT_EQ(pyramid.Num(), TerrainGPUQuadtree::TotalNodeCount(kTestDepth));

        f32 widestRange = 0.0f;
        f32 narrowestRange = std::numeric_limits<f32>::max();
        for (u32 level = 0; level < kTestDepth; ++level)
        {
            const u32 span = 1u << level;
            for (u32 y = 0; y < span; ++y)
            {
                for (u32 x = 0; x < span; ++x)
                {
                    const glm::vec2 parent = pyramid[NodeIndex_GLSLEquivalent(level, x, y)];
                    widestRange = std::max(widestRange, parent.y - parent.x);
                    narrowestRange = std::min(narrowestRange, parent.y - parent.x);
                    for (u32 cy = 0; cy < 2; ++cy)
                    {
                        for (u32 cx = 0; cx < 2; ++cx)
                        {
                            const glm::vec2 child = pyramid[NodeIndex_GLSLEquivalent(level + 1, x * 2 + cx, y * 2 + cy)];
                            EXPECT_LE(parent.x, child.x) << "parent min must not exceed a child's min";
                            EXPECT_GE(parent.y, child.y) << "parent max must not fall below a child's max";
                        }
                    }
                }
            }
        }

        // A flat field would satisfy the containment above trivially.
        EXPECT_GT(widestRange, narrowestRange)
            << "the test heightfield is flat — the containment check would hold vacuously";
    }

    // =========================================================================
    // Parity with the CPU descent this replaces
    // =========================================================================

    TEST(TerrainGPUQuadtree, GpuDescentSelectsTheSameNodesAsTheCpuQuadtree)
    {
        const TArray<glm::vec2> pyramid = MakeTestPyramid();

        u32 posesWithSplit = 0;
        u32 comparisons = 0;
        for (const bool continuous : { false, true })
        {
            for (const auto& [eye, viewProjection] : MakeCameraPoses(kWorldSizeX, kWorldSizeZ))
            {
                for (const f32 target : kTargetTriangleSizes)
                {
                    TerrainQuadtree cpuTree;
                    cpuTree.BuildFromPyramid(pyramid, kWorldSizeX, kWorldSizeZ, kTestDepth);
                    cpuTree.GetConfig().TargetTriangleSize = target;
                    cpuTree.GetConfig().ContinuousLod = continuous;
                    ASSERT_EQ(cpuTree.GetMaxDepth(), kTestDepth);

                    const Frustum frustum(viewProjection);
                    cpuTree.SelectLOD(frustum, eye, viewProjection, kViewportHeight);

                    std::set<GpuNodeCoord> cpuSelected;
                    for (const TerrainQuadNode* node : cpuTree.GetSelectedNodes())
                    {
                        if (continuous)
                        {
                            const auto lod = cpuTree.GetChunkLODData(*node);
                            for (i32 i = 0; i < 4; ++i)
                                EXPECT_FLOAT_EQ(lod.TessFactors[i], 1.0f);
                            EXPECT_FLOAT_EQ(lod.TessFactors2.y, 0.0f);
                        }
                        const u32 span = 1u << node->Depth;
                        cpuSelected.insert({ node->Depth,
                                             static_cast<u32>(std::lround(node->MinX * static_cast<f32>(span))),
                                             static_cast<u32>(std::lround(node->MinZ * static_cast<f32>(span))) });
                    }

                    const f32 projScale = TerrainLodMetric::QuadProjectionScale(viewProjection, kViewportHeight);
                    const DescentResult gpu = RunDescent_GLSLEquivalent(
                        pyramid, kTestDepth, kWorldSizeX, kWorldSizeZ,
                        ExtractPlanes(frustum), eye, projScale, target, continuous);

                    const std::set<GpuNodeCoord> gpuSelected(gpu.Visible.begin(), gpu.Visible.end());
                    ASSERT_EQ(gpuSelected, cpuSelected)
                        << "GPU descent and TerrainQuadtree::SelectNode disagree at target=" << target
                        << " camera " << eye.x << "," << eye.y << "," << eye.z;
                    ++comparisons;

                    if (std::ranges::any_of(gpu.Visible, [](const GpuNodeCoord& n)
                                            { return n.Level != kTestDepth; }))
                        ++posesWithSplit;
                }
            }
        }
        EXPECT_GT(comparisons, 0u);
        // Guard against a vacuous pass: if every case selected only leaves, the
        // comparison would be satisfied by any descent that always recurses.
        EXPECT_GT(posesWithSplit, 0u) << "no case produced a partially-split tree — the sweep proves nothing";
    }

    // =========================================================================
    // Seam resolution
    // =========================================================================

    TEST(TerrainGPUQuadtree, LodMapReportsTheLevelOfTheFirstUnsplitAncestor)
    {
        const TArray<glm::vec2> pyramid = MakeTestPyramid();
        const auto poses = MakeCameraPoses(kWorldSizeX, kWorldSizeZ);
        const auto& [eye, viewProjection] = poses.front();
        const Frustum frustum(viewProjection);

        const DescentResult gpu = RunDescent_GLSLEquivalent(
            pyramid, kTestDepth, kWorldSizeX, kWorldSizeZ, ExtractPlanes(frustum), eye,
            TerrainLodMetric::QuadProjectionScale(viewProjection, kViewportHeight), 2.0f);
        const std::vector<u32> lodMap = BuildLODMap_GLSLEquivalent(gpu.SplitMap, kTestDepth);

        // Every VISIBLE node's own footprint must report that node's level — the
        // property the seam kernel relies on when it samples just past an edge.
        const u32 resolution = 1u << kTestDepth;
        for (const GpuNodeCoord& node : gpu.Visible)
        {
            const u32 step = 1u << (kTestDepth - node.Level);
            for (u32 dy = 0; dy < step; ++dy)
            {
                for (u32 dx = 0; dx < step; ++dx)
                {
                    const u32 tx = node.X * step + dx;
                    const u32 ty = node.Y * step + dy;
                    ASSERT_EQ(lodMap[static_cast<sizet>(ty) * resolution + tx], node.Level)
                        << "LOD map texel (" << tx << "," << ty << ") should report level " << node.Level;
                }
            }
        }
    }

    TEST(TerrainGPUQuadtree, SeamDeltasStayWithinWhatAPatchEdgeCanExpress)
    {
        const TArray<glm::vec2> pyramid = MakeTestPyramid();

        u32 nonZeroDeltas = 0;
        for (const auto& [eye, viewProjection] : MakeCameraPoses(kWorldSizeX, kWorldSizeZ))
        {
            for (const f32 target : kTargetTriangleSizes)
            {
                const Frustum frustum(viewProjection);
                const DescentResult gpu = RunDescent_GLSLEquivalent(
                    pyramid, kTestDepth, kWorldSizeX, kWorldSizeZ, ExtractPlanes(frustum), eye,
                    TerrainLodMetric::QuadProjectionScale(viewProjection, kViewportHeight), target);
                const std::vector<u32> lodMap = BuildLODMap_GLSLEquivalent(gpu.SplitMap, kTestDepth);

                for (const GpuNodeCoord& node : gpu.Visible)
                {
                    const SeamDeltas s = ComputeSeams_GLSLEquivalent(node, kTestDepth, lodMap);
                    for (const u32 delta : { s.PlusX, s.MinusX, s.PlusZ, s.MinusZ })
                    {
                        ASSERT_LE(delta, kMaxSeamDelta) << "a seam delta must never exceed log2(patch grid)";
                        if (delta > 0)
                            ++nonZeroDeltas;
                    }
                }
            }
        }
        EXPECT_GT(nonZeroDeltas, 0u) << "no seam delta was ever non-zero — the packing was never exercised";
    }

    // =========================================================================
    // The crack-freedom contract
    // =========================================================================

    TEST(TerrainGPUQuadtree, AdjacentPatchEdgesShareExactlyTheSameVertexPositions)
    {
        const TArray<glm::vec2> pyramid = MakeTestPyramid();

        // Both axes. The seam kernel packs +X/-X and +Z/-Z through separate
        // code paths, and the vertex stage snaps them in two separate branches,
        // so a sweep over one axis leaves the other's arithmetic unproven.
        struct Axis
        {
            const char* Name;
            bool AlongX; // true: walk the +X boundary; false: the +Z boundary
        };
        constexpr std::array<Axis, 2> kAxes{ { { "+X", true }, { "+Z", false } } };

        for (const Axis& axis : kAxes)
        {
            u32 boundariesChecked = 0;
            u32 mismatchedLevelBoundaries = 0;

            for (const auto& [eye, viewProjection] : MakeCameraPoses(kWorldSizeX, kWorldSizeZ))
            {
                for (const f32 target : kTargetTriangleSizes)
                {
                    const Frustum frustum(viewProjection);
                    const DescentResult gpu = RunDescent_GLSLEquivalent(
                        pyramid, kTestDepth, kWorldSizeX, kWorldSizeZ, ExtractPlanes(frustum), eye,
                        TerrainLodMetric::QuadProjectionScale(viewProjection, kViewportHeight), target);
                    const std::vector<u32> lodMap = BuildLODMap_GLSLEquivalent(gpu.SplitMap, kTestDepth);

                    std::map<GpuNodeCoord, SeamDeltas> seams;
                    std::map<std::pair<u32, u32>, GpuNodeCoord> owner;
                    for (const GpuNodeCoord& node : gpu.Visible)
                    {
                        seams[node] = ComputeSeams_GLSLEquivalent(node, kTestDepth, lodMap);
                        const u32 step = 1u << (kTestDepth - node.Level);
                        for (u32 dy = 0; dy < step; ++dy)
                            for (u32 dx = 0; dx < step; ++dx)
                                owner[{ node.X * step + dx, node.Y * step + dy }] = node;
                    }

                    const u32 resolution = 1u << kTestDepth;
                    for (const GpuNodeCoord& node : gpu.Visible)
                    {
                        const u32 step = 1u << (kTestDepth - node.Level);

                        // Walk every finest texel along the edge so a coarse node
                        // bordering several finer ones is covered once per neighbour.
                        std::set<GpuNodeCoord> neighbours;
                        for (u32 d = 0; d < step; ++d)
                        {
                            const u32 tx = axis.AlongX ? node.X * step + step : node.X * step + d;
                            const u32 ty = axis.AlongX ? node.Y * step + d : node.Y * step + step;
                            if (tx >= resolution || ty >= resolution)
                                continue;
                            if (auto it = owner.find({ tx, ty }); it != owner.end())
                                neighbours.insert(it->second);
                        }

                        for (const GpuNodeCoord& neighbour : neighbours)
                        {
                            ++boundariesChecked;
                            if (neighbour.Level != node.Level)
                                ++mismatchedLevelBoundaries;

                            // My far edge, and the neighbour's near edge facing it.
                            // The coordinate that VARIES along the edge is the one
                            // compared; the other is the shared boundary itself.
                            const auto edgeValues = [&](const GpuNodeCoord& n, bool farSide)
                            {
                                std::set<f64> out;
                                for (u32 g = 0; g <= kK; ++g)
                                {
                                    const i32 fixed = farSide ? static_cast<i32>(kK) : 0;
                                    const glm::dvec2 uv =
                                        axis.AlongX
                                            ? PatchVertexUV_GLSLEquivalent(n, seams[n], fixed, static_cast<i32>(g))
                                            : PatchVertexUV_GLSLEquivalent(n, seams[n], static_cast<i32>(g), fixed);
                                    out.insert(axis.AlongX ? uv.y : uv.x);
                                }
                                return out;
                            };

                            const std::set<f64> mine = edgeValues(node, true);
                            const std::set<f64> theirs = edgeValues(neighbour, false);

                            // The shared span is the overlap of the two extents
                            // along the edge's varying axis.
                            const f64 mySpan = 1.0 / static_cast<f64>(1u << node.Level);
                            const f64 theirSpan = 1.0 / static_cast<f64>(1u << neighbour.Level);
                            const u32 myIdx = axis.AlongX ? node.Y : node.X;
                            const u32 theirIdx = axis.AlongX ? neighbour.Y : neighbour.X;
                            const f64 lo = std::max(static_cast<f64>(myIdx) * mySpan, static_cast<f64>(theirIdx) * theirSpan);
                            const f64 hi = std::min(static_cast<f64>(myIdx + 1) * mySpan, static_cast<f64>(theirIdx + 1) * theirSpan);

                            std::set<f64> mineInSpan;
                            std::ranges::copy_if(mine, std::inserter(mineInSpan, mineInSpan.end()),
                                                 [&](f64 v)
                                                 { return v >= lo - 1e-12 && v <= hi + 1e-12; });
                            std::set<f64> theirsInSpan;
                            std::ranges::copy_if(theirs, std::inserter(theirsInSpan, theirsInSpan.end()),
                                                 [&](f64 v)
                                                 { return v >= lo - 1e-12 && v <= hi + 1e-12; });

                            // Exact equality, not a tolerance: both sides are integer
                            // multiples of the same dyadic step, so any difference at
                            // all is a real crack, not a rounding artefact.
                            ASSERT_EQ(mineInSpan, theirsInSpan)
                                << axis.Name << " edge of node (L" << node.Level << "," << node.X << "," << node.Y
                                << ") does not match the facing edge of node (L" << neighbour.Level << ","
                                << neighbour.X << "," << neighbour.Y << ") at target=" << target << " — this is a crack";
                        }
                    }
                }
            }

            EXPECT_GT(boundariesChecked, 0u) << "no " << axis.Name << " boundaries were examined";
            // The load-bearing guard: if every boundary joined two nodes at the
            // SAME level the snapping was never exercised and the equality above
            // is trivially true. This fired for real on the first run, when every
            // pose used the shipped 8 px target and the descent always reached
            // leaves.
            EXPECT_GT(mismatchedLevelBoundaries, 0u)
                << "every " << axis.Name << " boundary joined two nodes at the same level — "
                << "the seam snapping was never exercised";
        }
    }

    // Games put feet on DrawnTerrainCellHeight, so it has to be the surface of the mesh's own triangles.
    TEST(TerrainGPUQuadtree, TheDrawnCellHeightLiesOnThePatchMeshsTriangles)
    {
        const TArray<u32> indices = TerrainGPUQuadtree::PatchIndices();
        ASSERT_EQ(indices.Num(), static_cast<i32>(kK * kK * 6));
        // Heights with a twist in every cell, of both signs.
        const auto height = [](glm::uvec2 at)
        { return static_cast<f32>((at.x * 7 + at.y * 13 + at.x * at.y * 5) % 11); };
        const auto vertex = [](u32 index)
        { return glm::uvec2(index % (kK + 1), index / (kK + 1)); };
        f32 twist = 0.0f;
        for (i32 i = 0; i < indices.Num(); i += 3)
        {
            const std::array<glm::uvec2, 3> corners{ vertex(indices[i]), vertex(indices[i + 1]), vertex(indices[i + 2]) };
            const glm::uvec2 cell = glm::min(corners[0], glm::min(corners[1], corners[2]));
            const f32 h00 = height(cell), h10 = height(cell + glm::uvec2(1, 0)), h01 = height(cell + glm::uvec2(0, 1)), h11 = height(cell + 1u);
            twist = std::max(twist, std::abs(h10 + h01 - h00 - h11) * 0.25f);
            for (const glm::vec3 weight : { glm::vec3(1, 0, 0), glm::vec3(0, 1, 0), glm::vec3(0, 0, 1), glm::vec3(0.5f, 0.5f, 0.0f), glm::vec3(0.0f, 0.5f, 0.5f),
                                            glm::vec3(0.5f, 0.0f, 0.5f), glm::vec3(0.5f, 0.25f, 0.25f), glm::vec3(0.125f, 0.25f, 0.625f) })
            {
                glm::vec2 at(0.0f);
                f32 drawn = 0.0f;
                for (glm::length_t corner = 0; corner < 3; ++corner)
                {
                    at += weight[corner] * glm::vec2(corners[static_cast<sizet>(corner)] - cell);
                    drawn += weight[corner] * height(corners[static_cast<sizet>(corner)]);
                }
                ASSERT_NEAR(DrawnTerrainCellHeight(h00, h10, h01, h11, at.x, at.y), drawn, 1e-4f)
                    << "cell " << cell.x << ", " << cell.y << " at " << at.x << ", " << at.y;
            }
        }
        EXPECT_GT(twist, 1.0f) << "control: in a flat cell every way to split it is right";
    }

    TEST(TerrainGPUQuadtree, EdgeSnappingLeavesCornersAndTheUnsnappedInteriorAlone)
    {
        // Corners sit at grid index 0 and K, both multiples of every 2^delta up
        // to K, so no delta may move them — that is what keeps a patch's four
        // corners welded to its neighbours' regardless of the seam pattern.
        for (u32 delta = 0; delta <= kMaxSeamDelta; ++delta)
        {
            EXPECT_EQ(SnapEdgeIndex_GLSLEquivalent(0, delta), 0);
            EXPECT_EQ(SnapEdgeIndex_GLSLEquivalent(static_cast<i32>(kK), delta), static_cast<i32>(kK));
        }

        // A zero delta is the identity everywhere, so an interior patch pays
        // nothing for the mechanism.
        for (i32 g = 0; g <= static_cast<i32>(kK); ++g)
            EXPECT_EQ(SnapEdgeIndex_GLSLEquivalent(g, 0), g);

        // A delta of d keeps exactly K/2^d + 1 distinct positions on the edge —
        // the same count the neighbour d levels coarser has over that span.
        for (u32 delta = 1; delta <= kMaxSeamDelta; ++delta)
        {
            std::set<i32> distinct;
            for (i32 g = 0; g <= static_cast<i32>(kK); ++g)
                distinct.insert(SnapEdgeIndex_GLSLEquivalent(g, delta));
            EXPECT_EQ(distinct.size(), static_cast<sizet>(kK >> delta) + 1u)
                << "delta " << delta << " should leave K/2^delta + 1 distinct edge vertices";
        }
    }
} // namespace OloEngine::Tests
