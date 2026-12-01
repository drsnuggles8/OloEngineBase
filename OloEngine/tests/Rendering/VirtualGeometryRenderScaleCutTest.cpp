// OLO_TEST_LAYER: L1
// =============================================================================
// VirtualGeometryRenderScaleCutTest — a pixel threshold under a dynamic render
// scale selects the cut of its equivalent native threshold (#1822).
//
// The cluster cull compares each group's projected error with a threshold in
// pixels of the viewport it draws (VirtualClusterCull.comp divides by
// ViewportHeight; VirtualGeometryPass passes the RENDERED height). The CPU
// reference, VirtualMesh::SelectClustersProjected, takes the same threshold in
// screen-height units. The contract under a render scale: t px on a viewport
// rendered at height h selects exactly the cluster SET that t * H / h px selects
// at the native height H, for odd heights and non-binary scales too. And the
// height has to matter: the cut a pass would make with the storage height in
// place of the rendered one (t px at H) differs, or this test proves nothing.
// =============================================================================

#include "OloEnginePCH.h"

#include "OloEngine/Renderer/VirtualGeometry/VirtualMesh.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshBuilder.h"
#include "VirtualMeshFixtures.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        [[nodiscard]] std::vector<u32> Sorted(const TArray<u32>& clusters)
        {
            std::vector<u32> out(clusters.begin(), clusters.end());
            std::ranges::sort(out);
            return out;
        }

        // RenderGraph::GetRenderHeight: the storage height floored at the scale.
        [[nodiscard]] u32 RenderedHeight(u32 storageHeight, f32 scale)
        {
            return static_cast<u32>(std::floor(static_cast<f32>(storageHeight) * scale));
        }
    } // namespace

    TEST(VirtualGeometryRenderScaleCut, AScaledThresholdSelectsTheEquivalentNativeCut)
    {
        auto meshSource = VirtualMeshFixtures::MakeIcosphereMesh(5);
        auto vm = VirtualMeshBuilder::Build(*meshSource);
        ASSERT_TRUE(vm.IsValid());

        // The cull parity test's camera: the unit sphere fully in view from 4 units away.
        constexpr f32 kZNear = 0.1f;
        const glm::vec3 cameraPosition{ 0.0f, 0.5f, 4.0f };
        const f32 projectionScale = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, kZNear, 100.0f)[1][1];

        constexpr u32 kNativeHeight = 1080;
        const f32 scales[] = { 0.5f, 0.67f, 0.75f };
        const f32 thresholdsPixels[] = { 0.5f, 1.0f, 2.0f, 4.0f, 8.0f };

        u32 cutsWhereTheHeightMatters = 0;
        for (f32 const scale : scales)
        {
            u32 const renderedHeight = RenderedHeight(kNativeHeight, scale);
            ASSERT_GT(renderedHeight, 0u);
            for (f32 const thresholdPixels : thresholdsPixels)
            {
                // What the pass selects: t px of the rendered viewport.
                const std::vector<u32> scaled = Sorted(vm.SelectClustersProjected(
                    cameraPosition, kZNear, projectionScale, thresholdPixels / static_cast<f32>(renderedHeight)));
                // The native cut at the equivalent threshold, t * H / h px of H.
                f32 const equivalentPixels =
                    thresholdPixels * static_cast<f32>(kNativeHeight) / static_cast<f32>(renderedHeight);
                const std::vector<u32> native = Sorted(vm.SelectClustersProjected(
                    cameraPosition, kZNear, projectionScale, equivalentPixels / static_cast<f32>(kNativeHeight)));
                ASSERT_FALSE(scaled.empty()) << "scale " << scale << ", " << thresholdPixels << " px";
                EXPECT_EQ(scaled, native) << "scale " << scale << " (" << renderedHeight << " px high), "
                                          << thresholdPixels << " px: the scaled cut is not the native cut at "
                                          << equivalentPixels << " px";

                // The cut with the storage height in place of the rendered one.
                const std::vector<u32> storageHeightCut = Sorted(vm.SelectClustersProjected(
                    cameraPosition, kZNear, projectionScale, thresholdPixels / static_cast<f32>(kNativeHeight)));
                cutsWhereTheHeightMatters += (storageHeightCut != scaled) ? 1u : 0u;
            }
        }
        EXPECT_GT(cutsWhereTheHeightMatters, 0u)
            << "the rendered and the storage height select the same clusters at every scale and threshold, so this "
               "fixture cannot tell a pass that sizes its threshold by the wrong height; re-point the camera or the "
               "thresholds";
    }
} // namespace OloEngine::Tests
