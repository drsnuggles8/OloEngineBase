// OLO_TEST_LAYER: unit
//
// The JSON shape behind olo_perf_pipeline_readiness (#1345). The two backends
// report different objects, and the report must say which: Vulkan's PSO
// counters and readiness for the selected configuration, or OpenGL's
// program-link model with the pipeline block null and the driver's first-draw
// compile named as unmeasurable — never a block of zeros that reads as "no
// misses".

#include "MCP/McpPipelineReadiness.h"

#include <gtest/gtest.h>

using namespace OloEngine;
using OloEngine::MCP::PipelineReadinessReport::ToJson;

TEST(McpPipelineReadiness, VulkanReportsEveryMissKindAndReadinessSeparately)
{
    PipelineReadinessSnapshot snapshot;
    snapshot.Model = PipelineReadinessModel::VulkanPipelineObjects;
    snapshot.PrecacheEnabled = true;
    snapshot.ConfigurationTag = FString("Deferred/msaa1/native/oit1");
    snapshot.Pipelines.PreparedFirstUses = 40;
    snapshot.Pipelines.NeverRequested = 3;
    snapshot.Pipelines.TooLateQueued = 2;
    snapshot.Pipelines.TooLateInFlight = 1;
    snapshot.Pipelines.FailedCreations = 1;
    snapshot.Pipelines.ReadyClaimViolations = 1;
    snapshot.Pipelines.BlockingCreateMs = 81.5;
    snapshot.Pipelines.DriverCacheHits = 30;
    snapshot.Shaders.SourceCompiles = 5;
    snapshot.Shaders.SpirvCacheHits = 120;
    snapshot.TrackedShaders = 3;
    snapshot.ReadyShaders = 2;
    snapshot.UnknownShaders = 0;
    snapshot.UnsupportedSignatures = 1;
    snapshot.PendingShaders.Add({ FString("PBR_GBuffer_Skinned"), 2, 1, 0 });

    const auto json = ToJson(snapshot);
    EXPECT_EQ(json["model"], "vulkan-pipeline-objects");
    const auto& pipelines = json["pipelines"];
    ASSERT_TRUE(pipelines.is_object());
    EXPECT_EQ(pipelines["preparedFirstUses"], 40);
    EXPECT_EQ(pipelines["misses"]["total"], 6);
    EXPECT_EQ(pipelines["misses"]["neverRequested"], 3);
    EXPECT_EQ(pipelines["misses"]["tooLateQueued"], 2);
    EXPECT_EQ(pipelines["misses"]["tooLateInFlight"], 1);
    EXPECT_EQ(pipelines["failedCreations"], 1);
    EXPECT_EQ(pipelines["readyClaimViolations"], 1);
    EXPECT_DOUBLE_EQ(pipelines["blockingCreateMs"].get<f64>(), 81.5);
    EXPECT_EQ(pipelines["driverCache"]["hits"], 30);
    EXPECT_EQ(json["shaders"]["sourceCompiles"], 5) << "Compilation is reported apart from pipeline creation";
    EXPECT_EQ(json["shaders"]["spirvCacheHits"], 120);

    const auto& readiness = json["readiness"];
    EXPECT_EQ(readiness["configuration"], "Deferred/msaa1/native/oit1");
    EXPECT_FALSE(readiness["renderReady"]);
    EXPECT_EQ(readiness["unsupportedSignatures"], 1) << "Entries this device cannot create are reported, not hidden";
    ASSERT_EQ(readiness["pendingShaders"].size(), 1u);
    EXPECT_EQ(readiness["pendingShaders"][0]["shader"], "PBR_GBuffer_Skinned");
    EXPECT_EQ(readiness["pendingShaders"][0]["prepared"], 1);
    EXPECT_TRUE(json["unmeasurable"].empty());
}

// #1669 / #1651: a pass that drew without declaring is NAMED (pass, shader,
// targets), and a skipped mesh is a number per entity, never a silent gap.
TEST(McpPipelineReadiness, VulkanNamesUndeclaredDrawsAndCountsSkippedMeshes)
{
    PipelineReadinessSnapshot snapshot;
    snapshot.Model = PipelineReadinessModel::VulkanPipelineObjects;
    snapshot.DeclaredDraws = 140;
    snapshot.DeclaredLaneTargets = 9;
    snapshot.ContentShaders = 4;
    snapshot.Pipelines.DeclaredRequests = 131;
    snapshot.DeclaredPending = 6;
    snapshot.Pipelines.UndeclaredDraws = 2;
    snapshot.UndeclaredDraws.Add({ FString("FXAAPass"), FString("PostProcess_FXAA"), FString("colour [37] depth 0 x1 patch 0") });
    snapshot.Skips.SkipWhileCompiling = true;
    snapshot.Skips.MeshFramesSkipped = 7;
    snapshot.Skips.MeshesSkipped = 3;
    snapshot.Skips.MeshesWaitingNow = 1;
    snapshot.Skips.MaxFramesSkipped = 4;
    snapshot.Skips.LongestWaits.Add({ 12, 4u });

    const auto json = ToJson(snapshot);
    const auto& declarations = json["declarations"];
    ASSERT_TRUE(declarations.is_object());
    EXPECT_EQ(declarations["declaredDraws"], 140);
    EXPECT_EQ(declarations["declaredLaneTargets"], 9);
    EXPECT_EQ(declarations["contentShaders"], 4);
    EXPECT_EQ(declarations["declaredRequests"], 131);
    EXPECT_EQ(declarations["declaredPending"], 6);
    EXPECT_EQ(declarations["undeclaredDraws"], 2) << "The counter counts every one; the list is capped";
    ASSERT_EQ(declarations["undeclared"].size(), 1u);
    EXPECT_EQ(declarations["undeclared"][0]["pass"], "FXAAPass");
    EXPECT_EQ(declarations["undeclared"][0]["shader"], "PostProcess_FXAA");
    EXPECT_EQ(declarations["undeclared"][0]["targets"], "colour [37] depth 0 x1 patch 0");

    const auto& skips = json["skips"];
    EXPECT_EQ(skips["policy"], "skip-component");
    EXPECT_EQ(skips["meshFramesSkipped"], 7);
    EXPECT_EQ(skips["meshesSkipped"], 3);
    EXPECT_EQ(skips["meshesWaitingNow"], 1);
    EXPECT_EQ(skips["maxFramesSkipped"], 4);
    ASSERT_EQ(skips["longestWaits"].size(), 1u);
    EXPECT_EQ(skips["longestWaits"][0]["entity"], 12);
    EXPECT_EQ(skips["longestWaits"][0]["framesSkipped"], 4);
}

TEST(McpPipelineReadiness, OpenGLSaysItHasNoPipelineObjectsInsteadOfReportingZeros)
{
    PipelineReadinessSnapshot snapshot;
    snapshot.Model = PipelineReadinessModel::OpenGLProgramLink;
    snapshot.Shaders.ProgramLinks = 12;
    snapshot.Shaders.ProgramBinaryHits = 100;
    snapshot.Shaders.LinksForcedAtUse = 2;

    const auto json = ToJson(snapshot);
    EXPECT_EQ(json["model"], "opengl-program-link");
    EXPECT_TRUE(json["pipelines"].is_null());
    EXPECT_TRUE(json["declarations"].is_null()) << "No pipeline objects, so nothing to declare for";
    EXPECT_EQ(json["skips"]["policy"], "create-synchronously") << "The policy is reported on every backend";
    EXPECT_EQ(json["skips"]["meshFramesSkipped"], 0);
    EXPECT_TRUE(json["readiness"].is_null());
    EXPECT_FALSE(json["note"].get<std::string>().empty());
    ASSERT_EQ(json["unmeasurable"].size(), 1u);
    EXPECT_EQ(json["unmeasurable"][0], "firstDrawDriverCompile");
    EXPECT_EQ(json["shaders"]["programLinks"], 12);
    EXPECT_EQ(json["shaders"]["programBinaryHits"], 100);
    EXPECT_EQ(json["shaders"]["linksForcedAtUse"], 2) << "The GL form of a late request is counted";
}
