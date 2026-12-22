// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "MCP/McpRayTracingStats.h"

#include <set>
#include <string>

namespace
{
    using namespace OloEngine::MCP;
    namespace RT = OloEngine::RayTracing;

    [[nodiscard]] RayTracingStats::Snapshot ReadySnapshot()
    {
        RayTracingStats::Snapshot snapshot;
        snapshot.State.Available = true;
        snapshot.State.Enabled = true;
        snapshot.State.HasData = true;
        snapshot.State.Freshness = StatsSnapshot::FreshnessModel::PreviousFrame;
        snapshot.Capabilities.Supported = true;
        snapshot.Capabilities.Reason = RT::UnsupportedReason::None;
        snapshot.Capabilities.Properties.MinScratchOffsetAlignment = 128;
        snapshot.Capabilities.Properties.MaxInstanceCount = 16777215;
        return snapshot;
    }

    TEST(McpRayTracingStats, AReadySampleCarriesEveryCounterTheIssueAsksFor)
    {
        RayTracingStats::Snapshot snapshot = ReadySnapshot();
        snapshot.Stats.Resident.BlasByClass[static_cast<sizet>(RT::GeometryClass::Static)] = 12u;
        snapshot.Stats.Resident.BlasByClass[static_cast<sizet>(RT::GeometryClass::Masked)] = 3u;
        snapshot.Stats.Resident.UnsupportedInstances = 5u;
        // Distinct from UnsupportedInstances on purpose: the animated count is
        // a SHARE of it, so equal values here would let a report that emitted
        // the blanket number under both keys pass.
        snapshot.Stats.Resident.AnimatedInstancesRefused = 2u;
        snapshot.Stats.Resident.TlasInstances = 15u;
        snapshot.Stats.Resident.AccelerationStructureBytes = 4096u;
        snapshot.Stats.Resident.ScratchBytes = 1024u;
        snapshot.Stats.Resident.CompactionSavedBytes = 512u;
        snapshot.Stats.Frame.BlasBuilds = 2u;
        snapshot.Stats.Frame.BlasRefits = 1u;
        snapshot.Stats.Frame.BlasCompactions = 4u;
        snapshot.Stats.Frame.BlasRetired = 1u;
        snapshot.Stats.Frame.InstancesSkipped = 5u;
        snapshot.Stats.LastTlasReason = RT::TlasBuildReason::TopologyChanged;

        const auto report = RayTracingStats::BuildReport(snapshot);

        EXPECT_EQ(report.at("availability").at("status"), "ready");
        EXPECT_EQ(report.at("freshness").at("model"), "previousFrame");
        // Every acceptance-criterion counter: memory, build time, compaction,
        // refit/rebuild, unsupported geometry.
        EXPECT_EQ(report.at("resident").at("accelerationStructureBytes").get<u64>(), 4096u);
        EXPECT_EQ(report.at("resident").at("scratchBytes").get<u64>(), 1024u);
        EXPECT_EQ(report.at("resident").at("compactionSavedBytes").get<u64>(), 512u);
        EXPECT_EQ(report.at("resident").at("unsupportedInstances").get<u32>(), 5u);
        // The animated share, which is what tells a reader whether characters
        // are missing from the TLAS on purpose (#1229's refusal) or by
        // accident.
        EXPECT_EQ(report.at("resident").at("animatedInstancesRefused").get<u32>(), 2u);
        EXPECT_EQ(report.at("resident").at("blasByClass").at("masked").get<u32>(), 3u);
        // Distinct values per key on purpose: "static" and "masked" carry 12 and
        // 3, so a mapping that crossed the two class slots reads wrong here
        // rather than passing on a coincidence.
        EXPECT_EQ(report.at("resident").at("blasByClass").at("static").get<u32>(), 12u);
        EXPECT_EQ(report.at("resident").at("tlasInstances").get<u32>(), 15u);
        EXPECT_EQ(report.at("frame").at("blasBuilds").get<u32>(), 2u);
        EXPECT_EQ(report.at("frame").at("blasRefits").get<u32>(), 1u);
        EXPECT_EQ(report.at("frame").at("blasCompactions").get<u32>(), 4u);
        EXPECT_EQ(report.at("frame").at("blasRetired").get<u32>(), 1u);
        EXPECT_EQ(report.at("frame").at("instancesSkipped").get<u32>(), 5u);
        EXPECT_EQ(report.at("lastTlasReason"), "TopologyChanged");
    }

    TEST(McpRayTracingStats, AnUnsupportedDeviceStillReportsTheReason)
    {
        // The single most useful thing this tool can say is WHY ray tracing is
        // unavailable, and that is exactly the case where the counters are
        // absent — so the capability block must survive a non-ready status.
        RayTracingStats::Snapshot snapshot;
        snapshot.State.Available = true;
        snapshot.State.Enabled = false;
        snapshot.State.HasData = false;
        snapshot.Capabilities.Supported = false;
        snapshot.Capabilities.Reason = RT::UnsupportedReason::ExtensionMissing;

        const auto report = RayTracingStats::BuildReport(snapshot);

        EXPECT_EQ(report.at("availability").at("status"), "disabled");
        EXPECT_FALSE(report.at("capability").at("supported").get<bool>());
        EXPECT_FALSE(report.at("capability").at("reason").get<std::string>().empty());
        EXPECT_NE(report.at("capability").at("reason").get<std::string>(), "supported");
        // No half-reported device properties behind an unsupported capability.
        EXPECT_FALSE(report.at("capability").contains("properties"));
        EXPECT_FALSE(report.contains("resident"));
        EXPECT_FALSE(report.contains("frame"));
    }

    // #2167: both have no TLAS. The consumers say whether that is by design.
    TEST(McpRayTracingStats, NoTlasBecauseNothingTracesNamesNoConsumer)
    {
        RayTracingStats::Snapshot snapshot = ReadySnapshot();
        snapshot.State.HasData = false;
        auto report = RayTracingStats::BuildReport(snapshot);
        EXPECT_EQ(report.at("availability").at("status"), "noData");
        EXPECT_TRUE(report.at("consumers").is_array());
        EXPECT_TRUE(report.at("consumers").empty());

        snapshot.Demand.Add(RT::Consumer::RayTracedShadows);
        snapshot.Demand.Add(RT::Consumer::Probe);
        snapshot.WasComplete = false;
        report = RayTracingStats::BuildReport(snapshot);
        EXPECT_EQ(report.at("consumers"), nlohmann::json::array({ "RayTracedShadows", "Probe" }));
        EXPECT_FALSE(report.at("wasComplete").get<bool>()) << "a held-back first TLAS reads like an empty scene";
    }

    TEST(McpRayTracingStats, AnEmptySceneIsNoDataNotAnAllZeroReadySample)
    {
        // An unsupported GPU and a scene with no traceable geometry produce
        // the same zeros. The status is the only thing that tells them apart,
        // and conflating them is how a stats channel starts lying.
        RayTracingStats::Snapshot snapshot = ReadySnapshot();
        snapshot.State.HasData = false;

        const auto report = RayTracingStats::BuildReport(snapshot);

        EXPECT_EQ(report.at("availability").at("status"), "noData");
        EXPECT_TRUE(report.at("capability").at("supported").get<bool>())
            << "noData must still say ray tracing IS available";
        EXPECT_FALSE(report.contains("resident"));
    }

    // ---------------------------------------------------------------------
    // The canonical scene beside the structures built from it (issue #1065).
    //
    // The bug this block exists for: Courtyard reported 49 TLAS instances,
    // 0 unsupported instances and 0 unsupported BLAS — a payload that reads as
    // "everything traced fine" — while Sponza's ~25 model submeshes were never
    // offered to the canonical scene at all. Counters that record what the RT
    // scene REJECTED cannot see records that never arrived; only the GPU Scene
    // side can.
    // ---------------------------------------------------------------------

    TEST(McpRayTracingStats, TheGpuSceneBlockSeparatesNothingArrivedFromNothingRejected)
    {
        RayTracingStats::Snapshot snapshot = ReadySnapshot();
        snapshot.Stats.Resident.TlasInstances = 49u;
        snapshot.Stats.Resident.UnsupportedInstances = 0u;
        snapshot.GPUSceneAvailable = true;
        snapshot.GPUScene.m_Instances.m_Live = 49u;
        snapshot.GPUScene.m_UnsupportedTotal = 425u;
        snapshot.GPUScene
            .m_UnsupportedCounts[static_cast<sizet>(OloEngine::GPUSceneUnsupportedCategory::LegacyModel)] = 425u;

        const auto report = RayTracingStats::BuildReport(snapshot);

        // The RT half alone is the misleading picture the issue describes...
        EXPECT_EQ(report.at("resident").at("unsupportedInstances").get<u32>(), 0u);
        // ...and this is the number that makes it readable.
        EXPECT_TRUE(report.at("gpuScene").at("available").get<bool>());
        EXPECT_EQ(report.at("gpuScene").at("instances").get<u32>(), 49u);
        EXPECT_EQ(report.at("gpuScene").at("notStagedTotal").get<u32>(), 425u);
        EXPECT_EQ(report.at("gpuScene").at("notStagedByCategory").at("legacyModel").get<u32>(), 425u);
        EXPECT_EQ(report.at("gpuScene").at("notStagedByCategory").at("notExtractable").get<u32>(), 0u);
    }

    TEST(McpRayTracingStats, EveryDiagnosticsCategoryGetsItsOwnKey)
    {
        // A category the report cannot name is a category whose count is
        // invisible, which is the failure mode this whole block exists to
        // close. Every enumerator must produce a distinct, non-"unknown" key.
        std::set<std::string> keys;
        for (sizet i = 0; i < OloEngine::GPUSceneUnsupportedCategoryCount; ++i)
        {
            const std::string key =
                RayTracingStats::UnsupportedCategoryKey(static_cast<OloEngine::GPUSceneUnsupportedCategory>(i));
            EXPECT_NE(key, "unknown") << "category " << i << " has no JSON key";
            EXPECT_TRUE(keys.insert(key).second) << "duplicate key '" << key << "'";
        }
        EXPECT_EQ(keys.size(), OloEngine::GPUSceneUnsupportedCategoryCount);
    }

    TEST(McpRayTracingStats, TheGpuSceneBlockSurvivesANonReadyRayTracingStatus)
    {
        // The case that matters most: no TLAS was built. "Ray tracing had
        // nothing to build from" and "nothing was ever offered" are different
        // bugs with the same RT payload, so the GPU Scene counters must be
        // present even though `resident` is not.
        RayTracingStats::Snapshot snapshot = ReadySnapshot();
        snapshot.State.HasData = false;
        snapshot.GPUSceneAvailable = true;
        snapshot.GPUScene.m_UnsupportedTotal = 12u;
        snapshot.GPUScene
            .m_UnsupportedCounts[static_cast<sizet>(OloEngine::GPUSceneUnsupportedCategory::NotExtractable)] = 12u;

        const auto report = RayTracingStats::BuildReport(snapshot);

        EXPECT_EQ(report.at("availability").at("status"), "noData");
        EXPECT_FALSE(report.contains("resident"));
        EXPECT_EQ(report.at("gpuScene").at("notStagedTotal").get<u32>(), 12u);
        EXPECT_EQ(report.at("gpuScene").at("notStagedByCategory").at("notExtractable").get<u32>(), 12u);
    }

    TEST(McpRayTracingStats, AMissingRendererReportsAnUnavailableGpuSceneRatherThanZeros)
    {
        // Renderer down: the block says so instead of reporting zero live
        // instances, which would read as "the scene is empty".
        RayTracingStats::Snapshot snapshot;
        snapshot.State.Available = false;

        const auto report = RayTracingStats::BuildReport(snapshot);

        EXPECT_FALSE(report.at("gpuScene").at("available").get<bool>());
        EXPECT_FALSE(report.at("gpuScene").contains("instances"));
        EXPECT_FALSE(report.at("gpuScene").contains("notStagedTotal"));
    }

    TEST(McpRayTracingStats, AMissingRendererIsUnavailable)
    {
        RayTracingStats::Snapshot snapshot;
        snapshot.State.Available = false;

        const auto report = RayTracingStats::BuildReport(snapshot);

        EXPECT_EQ(report.at("availability").at("status"), "unavailable");
        EXPECT_FALSE(report.contains("resident"));
        EXPECT_FALSE(report.contains("frame"));
    }
} // namespace
