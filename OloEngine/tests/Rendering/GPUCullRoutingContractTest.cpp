// OLO_TEST_LAYER: unit
//
// #1906 — the instanced GPU cull's two routing decisions, with a compute
// kernel missing (a build that ships without the files, or a failed compile):
//
//   1. Without the frustum kernel, no batch takes the GPU cull; the CPU sphere
//      loop culls it instead of a kernel that cannot run being bound.
//   2. Without the occlusion kernel, no batch takes the two-phase Hi-Z route
//      (Forward's or Deferred's): phase 2's indirect command is written by that
//      kernel alone, so the route would replay a draw nothing set up.
//
// Renderer3D::SubmitInstanced and SubmitGPUCulledInstanced decide through
// these functions (GPUCullRouting in GPUFrustumCuller.h). The live half is
// the missing-kernel runs on both backends described in PR #1906.

#include "OloEnginePCH.h"

#include "OloEngine/Renderer/Instancing/GPUFrustumCuller.h"

#include <array>
#include <gtest/gtest.h>

using namespace OloEngine;

namespace
{
    constexpr u32 kThreshold = 1024;
} // namespace

// ---------------------------------------------------------------------------
// 1. The GPU cull needs the frustum kernel
// ---------------------------------------------------------------------------

TEST(GPUCullRoutingContract, ABatchOverTheThresholdTakesTheGPUCullOnlyWithTheFrustumKernel)
{
    EXPECT_TRUE(GPUCullRouting::UseGPUCull(/*cullEnabled=*/true, /*frustumKernelUsable=*/true, 4096, kThreshold));
    EXPECT_FALSE(GPUCullRouting::UseGPUCull(true, /*frustumKernelUsable=*/false, 4096, kThreshold))
        << "a missing frustum kernel sends the batch to the CPU cull";
}

TEST(GPUCullRoutingContract, ASmallBatchOrCullingOffNeverTakesTheGPUCull)
{
    EXPECT_FALSE(GPUCullRouting::UseGPUCull(true, true, kThreshold - 1u, kThreshold));
    EXPECT_TRUE(GPUCullRouting::UseGPUCull(true, true, kThreshold, kThreshold)) << "the threshold is inclusive";
    EXPECT_FALSE(GPUCullRouting::UseGPUCull(/*cullEnabled=*/false, true, 4096, kThreshold));
}

// ---------------------------------------------------------------------------
// 2. Two-phase occlusion needs the occlusion kernel
// ---------------------------------------------------------------------------

TEST(GPUCullRoutingContract, TwoPhaseOcclusionRunsOnlyWithTheOcclusionKernel)
{
    EXPECT_TRUE(GPUCullRouting::UseTwoPhaseOcclusion(/*hzb=*/true, /*frozen=*/false, /*occlusionKernel=*/true, /*depthTested=*/true));
    EXPECT_FALSE(GPUCullRouting::UseTwoPhaseOcclusion(true, false, /*occlusionKernel=*/false, true))
        << "without the kernel that writes phase 2's indirect command, the batch culls single-phase";
}

TEST(GPUCullRoutingContract, TwoPhaseOcclusionStaysOffWhenHiZIsOffOrTheCullingCameraIsFrozen)
{
    EXPECT_FALSE(GPUCullRouting::UseTwoPhaseOcclusion(/*hzb=*/false, false, true, true));
    EXPECT_FALSE(GPUCullRouting::UseTwoPhaseOcclusion(true, /*frozen=*/true, true, true))
        << "a frozen culling camera keeps the retained pyramid (#726)";
}

TEST(GPUCullRoutingContract, OcclusionNeverCullsAMaterialThatIgnoresDepth)
{
    EXPECT_FALSE(GPUCullRouting::UseTwoPhaseOcclusion(true, false, true, /*depthTested=*/false))
        << "a draw without a depth test shows through whatever hides its bounds";
}

// The decisions are constexpr: the same answers hold at compile time.
static_assert(!GPUCullRouting::UseGPUCull(true, false, 1u << 20, kThreshold));
static_assert(!GPUCullRouting::UseTwoPhaseOcclusion(true, false, false, true));

TEST(GPUCullRoutingContract, MixedBatchRebasesOnlyWorldSpaceInstances)
{
    std::array<InstanceData, 3> input{};
    input[0].GPUSceneRef = { 12u, 3u, 42u, 5u };
    input[1].GPUSceneRef = { 0u, 0u, 42u, 5u };
    input[2].GPUSceneRef = { 0u, 7u, 0u, 0u };
    for (auto& instance : input)
    {
        instance.Transform[3] = { 83.0f, 27.0f, 15.0f, 1.0f };
        instance.PrevTransform[3] = { 81.0f, 22.0f, 14.0f, 1.0f };
    }
    const auto original = input;
    GPUFrustumCuller::PrepareCullInput(input, { 80.0f, 20.0f, 10.0f });
    for (sizet i = 0; i < input.size(); ++i)
    {
        EXPECT_TRUE(glm::all(glm::equal(input[i].GPUSceneRef, original[i].GPUSceneRef)));
        const auto shift = i == 1 ? glm::vec4(80.0f, 20.0f, 10.0f, 0.0f) : glm::vec4(0.0f);
        for (i32 axis = 0; axis < 4; ++axis)
        {
            EXPECT_FLOAT_EQ(input[i].Transform[3][axis], original[i].Transform[3][axis] - shift[axis]);
            EXPECT_FLOAT_EQ(input[i].PrevTransform[3][axis], original[i].PrevTransform[3][axis] - shift[axis]);
        }
    }
}
