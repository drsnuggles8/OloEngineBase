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
    EXPECT_TRUE(GPUCullRouting::UseTwoPhaseOcclusion(/*hzb=*/true, /*frozen=*/false, /*occlusionKernel=*/true));
    EXPECT_FALSE(GPUCullRouting::UseTwoPhaseOcclusion(true, false, /*occlusionKernel=*/false))
        << "without the kernel that writes phase 2's indirect command, the batch culls single-phase";
}

TEST(GPUCullRoutingContract, TwoPhaseOcclusionStaysOffWhenHiZIsOffOrTheCullingCameraIsFrozen)
{
    EXPECT_FALSE(GPUCullRouting::UseTwoPhaseOcclusion(/*hzb=*/false, false, true));
    EXPECT_FALSE(GPUCullRouting::UseTwoPhaseOcclusion(true, /*frozen=*/true, true))
        << "a frozen culling camera keeps the retained pyramid (#726)";
}

// The decisions are constexpr: the same answers hold at compile time.
static_assert(!GPUCullRouting::UseGPUCull(true, false, 1u << 20, kThreshold));
static_assert(!GPUCullRouting::UseTwoPhaseOcclusion(true, false, false));
