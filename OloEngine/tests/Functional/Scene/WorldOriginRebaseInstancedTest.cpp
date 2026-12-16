#include "OloEnginePCH.h"

// OLO_TEST_LAYER: Functional
// =============================================================================
// WorldOriginRebaseInstancedTest — Functional Test.
//
// Cross-subsystem seam under test:
//   Scene::RebaseOrigin / MaybeRebaseOrigin (floating-origin, issue #429 /
//   #2039) × InstancedMeshComponent × shared InstancePlacementAsset ×
//   _MergedCache fingerprint.
//
// Contract (issue #2039, option 1 — draw-time offset):
//   1. Scene::RebaseOrigin(shift) shifts inline InstancedMeshComponent::Instances
//      in place (both Transform and PrevTransform), so inline batches draw at
//      the same relative position after the rebase with no shift-sized velocity.
//   2. Asset-backed instances (PlacementAssetHandle) stay unshifted in their
//      shared InstancePlacementAsset — a second scene referencing the same
//      asset sees uncorrupted world-space data at its own origin.
//   3. Scene::ResolveInstancedBatch (the merge/cache path the draw loop uses)
//      applies the scene's accumulated origin offset (-GetWorldOrigin()) to
//      asset-backed instances and includes the origin offset in _MergedCache's
//      fingerprint so a stale merge never survives a rebase.
//   4. Mixed batches (inline + asset-backed on one component) shift each source
//      exactly once — never leaving one behind and never double-shifting inline.
//   5. Multiple sequential auto-rebases driven through Scene::OnUpdateRuntime
//      keep both draw positions and PrevTransform continuous across every hop.
// =============================================================================

#include "Functional/FunctionalTest.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/InstancePlacementAsset.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/LightmapAsset.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/SceneLightmap.h"
#include "OloEngine/Scene/SceneLightmapGather.h"
#include "OloEngine/Scene/WorldOriginSettings.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <vector>

using namespace OloEngine;
using namespace OloEngine::Functional;

namespace
{
    [[nodiscard]] InstanceData MakeInstanceAt(const glm::vec3& pos, const glm::vec3& prevPos, u64 stableId = 0)
    {
        InstanceData inst;
        inst.Transform = glm::translate(glm::mat4(1.0f), pos);
        inst.Normal = glm::transpose(glm::inverse(inst.Transform));
        inst.PrevTransform = glm::translate(glm::mat4(1.0f), prevPos);
        inst.StableID = stableId;
        return inst;
    }

    [[nodiscard]] InstanceData MakeStaticInstanceAt(const glm::vec3& pos, u64 stableId = 0)
    {
        return MakeInstanceAt(pos, pos, stableId);
    }

    void ExpectVec3Near(const glm::vec3& actual, const glm::vec3& expected, f32 tol, const char* label)
    {
        EXPECT_NEAR(actual.x, expected.x, tol) << label << " .x";
        EXPECT_NEAR(actual.y, expected.y, tol) << label << " .y";
        EXPECT_NEAR(actual.z, expected.z, tol) << label << " .z";
        EXPECT_TRUE(std::isfinite(actual.x) && std::isfinite(actual.y) && std::isfinite(actual.z)) << label;
    }
} // namespace

class WorldOriginRebaseInstancedTest : public FunctionalTest
{
  protected:
    void BuildScene() override
    {
        EnableAssetManager({});

        // Shared placement asset authored far from origin (50 km scale).
        std::vector<InstanceData> placements;
        placements.push_back(MakeStaticInstanceAt(kFarCenter + glm::vec3(10.0f, 1.0f, -5.0f), 101));
        placements.push_back(MakeStaticInstanceAt(kFarCenter + glm::vec3(22.0f, 2.0f, 8.0f), 102));
        m_PlacementAsset = Ref<InstancePlacementAsset>::Create(std::move(placements));
        m_PlacementHandle = AssetManager::AddMemoryOnlyAsset<InstancePlacementAsset>(m_PlacementAsset);
        ASSERT_NE(static_cast<u64>(m_PlacementHandle), 0u);

        // 1. Inline-only batch.
        m_InlineBatch = GetScene().CreateEntity("InlineBatch");
        auto& inlineImc = m_InlineBatch.AddComponent<InstancedMeshComponent>();
        inlineImc.Instances.Add(MakeStaticInstanceAt(kFarCenter + glm::vec3(-12.0f, 0.5f, 3.0f), 1));
        inlineImc.Instances.Add(MakeStaticInstanceAt(kFarCenter + glm::vec3(-6.0f, 1.5f, -4.0f), 2));

        // 2. Asset-backed batch.
        m_AssetBatch = GetScene().CreateEntity("AssetBatch");
        auto& assetImc = m_AssetBatch.AddComponent<InstancedMeshComponent>();
        assetImc.PlacementAssetHandle = m_PlacementHandle;

        // 3. Mixed batch (both inline and asset-backed on one component).
        m_MixedBatch = GetScene().CreateEntity("MixedBatch");
        auto& mixedImc = m_MixedBatch.AddComponent<InstancedMeshComponent>();
        mixedImc.Instances.Add(MakeStaticInstanceAt(kFarCenter + glm::vec3(0.0f, 3.0f, 15.0f), 7));
        mixedImc.PlacementAssetHandle = m_PlacementHandle;

        // Primary camera looking at kFarCenter so runtime auto-rebase can fire.
        m_Camera = GetScene().CreateEntity("Camera");
        m_Camera.GetComponent<TransformComponent>().Translation = kFarCenter + glm::vec3(0.0f, 5.0f, 20.0f);
        auto& cam = m_Camera.AddComponent<CameraComponent>();
        cam.Primary = true;
    }

    static constexpr glm::vec3 kFarCenter{ 50000.0f, 0.0f, -40000.0f };

    Ref<InstancePlacementAsset> m_PlacementAsset;
    AssetHandle m_PlacementHandle = 0;
    Entity m_InlineBatch;
    Entity m_AssetBatch;
    Entity m_MixedBatch;
    Entity m_Camera;
};

TEST_F(WorldOriginRebaseInstancedTest, InlineAssetAndMixedBatchesStayRelativeToCameraWithoutMutatingSharedAsset)
{
    auto& inlineImc = m_InlineBatch.GetComponent<InstancedMeshComponent>();
    auto& assetImc = m_AssetBatch.GetComponent<InstancedMeshComponent>();
    auto& mixedImc = m_MixedBatch.GetComponent<InstancedMeshComponent>();

    // Snapshot authored asset coordinates before any rebase.
    const glm::vec3 authoredAsset0 = glm::vec3(m_PlacementAsset->GetInstances()[0].Transform[3]);
    const glm::vec3 authoredAsset1 = glm::vec3(m_PlacementAsset->GetInstances()[1].Transform[3]);

    // Warm _MergedCache BEFORE the rebase so a missing origin term in the
    // fingerprint would leave stale pre-rebase transforms in cache.Data.
    const auto inlineBeforeSpan = GetScene().ResolveInstancedBatch(inlineImc);
    const auto assetBeforeSpan = GetScene().ResolveInstancedBatch(assetImc);
    const auto mixedBeforeSpan = GetScene().ResolveInstancedBatch(mixedImc);
    ASSERT_EQ(inlineBeforeSpan.size(), 2u);
    ASSERT_EQ(assetBeforeSpan.size(), 2u);
    ASSERT_EQ(mixedBeforeSpan.size(), 3u);

    const glm::vec3 camBefore = m_Camera.GetComponent<TransformComponent>().Translation;
    const std::vector<glm::vec3> inlineRelBefore{
        glm::vec3(inlineBeforeSpan[0].Transform[3]) - camBefore,
        glm::vec3(inlineBeforeSpan[1].Transform[3]) - camBefore,
    };
    const std::vector<glm::vec3> assetRelBefore{
        glm::vec3(assetBeforeSpan[0].Transform[3]) - camBefore,
        glm::vec3(assetBeforeSpan[1].Transform[3]) - camBefore,
    };
    const std::vector<glm::vec3> mixedRelBefore{
        glm::vec3(mixedBeforeSpan[0].Transform[3]) - camBefore,
        glm::vec3(mixedBeforeSpan[1].Transform[3]) - camBefore,
        glm::vec3(mixedBeforeSpan[2].Transform[3]) - camBefore,
    };

    // Rebase the world back near the origin.
    const glm::vec3 shift = -kFarCenter;
    GetScene().RebaseOrigin(shift);

    const glm::vec3 camAfter = m_Camera.GetComponent<TransformComponent>().Translation;
    ExpectVec3Near(camAfter, camBefore + shift, 1e-2f, "camera after rebase");

    // Resolve again — every batch must draw at the EXACT same camera-relative
    // offset as before the rebase, and PrevTransform must sit in the new frame
    // (no velocity the size of `shift`).
    const auto inlineAfter = GetScene().ResolveInstancedBatch(inlineImc);
    const auto assetAfter = GetScene().ResolveInstancedBatch(assetImc);
    const auto mixedAfter = GetScene().ResolveInstancedBatch(mixedImc);
    ASSERT_EQ(inlineAfter.size(), 2u);
    ASSERT_EQ(assetAfter.size(), 2u);
    ASSERT_EQ(mixedAfter.size(), 3u);

    for (sizet i = 0; i < inlineAfter.size(); ++i)
    {
        const glm::vec3 pos = glm::vec3(inlineAfter[i].Transform[3]);
        const glm::vec3 prev = glm::vec3(inlineAfter[i].PrevTransform[3]);
        ExpectVec3Near(pos - camAfter, inlineRelBefore[i], 1e-2f, "inline relative position");
        ExpectVec3Near(prev, pos, 1e-2f, "inline PrevTransform in new frame");
    }

    for (sizet i = 0; i < assetAfter.size(); ++i)
    {
        const glm::vec3 pos = glm::vec3(assetAfter[i].Transform[3]);
        const glm::vec3 prev = glm::vec3(assetAfter[i].PrevTransform[3]);
        ExpectVec3Near(pos - camAfter, assetRelBefore[i], 1e-2f, "asset relative position");
        ExpectVec3Near(prev, pos, 1e-2f, "asset PrevTransform in new frame");
    }

    for (sizet i = 0; i < mixedAfter.size(); ++i)
    {
        const glm::vec3 pos = glm::vec3(mixedAfter[i].Transform[3]);
        const glm::vec3 prev = glm::vec3(mixedAfter[i].PrevTransform[3]);
        ExpectVec3Near(pos - camAfter, mixedRelBefore[i], 1e-2f, "mixed relative position");
        ExpectVec3Near(prev, pos, 1e-2f, "mixed PrevTransform in new frame");
    }

    // The shared InstancePlacementAsset is NEVER shifted: its world-space
    // transforms stay untouched for every other scene that references it.
    ExpectVec3Near(glm::vec3(m_PlacementAsset->GetInstances()[0].Transform[3]), authoredAsset0, 1e-3f,
                   "shared placement asset[0] untouched");
    ExpectVec3Near(glm::vec3(m_PlacementAsset->GetInstances()[1].Transform[3]), authoredAsset1, 1e-3f,
                   "shared placement asset[1] untouched");
}

TEST_F(WorldOriginRebaseInstancedTest, SharedPlacementAssetRemainsIndependentAcrossTwoScenes)
{
    Ref<Scene> otherScene = Ref<Scene>::Create();
    Entity otherEntity = otherScene->CreateEntity("OtherAssetBatch");
    auto& otherImc = otherEntity.AddComponent<InstancedMeshComponent>();
    otherImc.PlacementAssetHandle = m_PlacementHandle;

    auto& assetImc = m_AssetBatch.GetComponent<InstancedMeshComponent>();
    const glm::vec3 authored0 = glm::vec3(m_PlacementAsset->GetInstances()[0].Transform[3]);

    // Warm both scenes' caches before rebasing either.
    ASSERT_EQ(GetScene().ResolveInstancedBatch(assetImc).size(), 2u);
    ASSERT_EQ(otherScene->ResolveInstancedBatch(otherImc).size(), 2u);

    // Rebase only the primary scene; the second scene stays at origin (0,0,0).
    const glm::vec3 shiftA{ -16384.0f, 0.0f, 8192.0f };
    GetScene().RebaseOrigin(shiftA);

    const auto primaryResolved = GetScene().ResolveInstancedBatch(assetImc);
    const auto otherResolved = otherScene->ResolveInstancedBatch(otherImc);
    ASSERT_EQ(primaryResolved.size(), 2u);
    ASSERT_EQ(otherResolved.size(), 2u);

    ExpectVec3Near(glm::vec3(primaryResolved[0].Transform[3]), authored0 + shiftA, 1e-2f, "scene A shifted");
    ExpectVec3Near(glm::vec3(otherResolved[0].Transform[3]), authored0, 1e-2f, "scene B unshifted");

    // Rebase the second scene by a different shift; both resolve independently.
    const glm::vec3 shiftB{ -4096.0f, 0.0f, -2048.0f };
    otherScene->RebaseOrigin(shiftB);

    const auto primaryResolved2 = GetScene().ResolveInstancedBatch(assetImc);
    const auto otherResolved2 = otherScene->ResolveInstancedBatch(otherImc);
    ExpectVec3Near(glm::vec3(primaryResolved2[0].Transform[3]), authored0 + shiftA, 1e-2f, "scene A unchanged");
    ExpectVec3Near(glm::vec3(otherResolved2[0].Transform[3]), authored0 + shiftB, 1e-2f, "scene B shifted");
    ExpectVec3Near(glm::vec3(m_PlacementAsset->GetInstances()[0].Transform[3]), authored0, 1e-3f,
                   "shared asset still authored");
}

TEST_F(WorldOriginRebaseInstancedTest, MovingInlineInstancePreservesVelocityWithoutShiftSpike)
{
    auto& inlineImc = m_InlineBatch.GetComponent<InstancedMeshComponent>();
    const glm::vec3 prevPos = kFarCenter + glm::vec3(1.0f, 2.0f, 3.0f);
    const glm::vec3 velocity{ 0.5f, -0.25f, 1.25f };
    const glm::vec3 currPos = prevPos + velocity;
    inlineImc.Instances[0] = MakeInstanceAt(currPos, prevPos, 1);

    const glm::vec3 shift{ -32768.0f, 0.0f, 16384.0f };
    GetScene().RebaseOrigin(shift);

    const auto resolved = GetScene().ResolveInstancedBatch(inlineImc);
    ASSERT_EQ(resolved.size(), 2u);

    const glm::vec3 newCurr = glm::vec3(resolved[0].Transform[3]);
    const glm::vec3 newPrev = glm::vec3(resolved[0].PrevTransform[3]);
    ExpectVec3Near(newCurr, currPos + shift, 1e-2f, "moving inline Transform");
    ExpectVec3Near(newPrev, prevPos + shift, 1e-2f, "moving inline PrevTransform");
    ExpectVec3Near(newCurr - newPrev, velocity, 1e-2f, "moving inline frame delta preserved");
}

TEST_F(WorldOriginRebaseInstancedTest, RuntimeAutoRebaseAndSequentialHopsKeepBatchesContinuous)
{
    WorldOriginSettings settings;
    settings.Enabled = true;
    settings.RebaseThreshold = 2048.0f;
    settings.SnapGridSize = 1024.0f;
    GetScene().SetWorldOriginSettings(settings);

    auto& inlineImc = m_InlineBatch.GetComponent<InstancedMeshComponent>();
    auto& assetImc = m_AssetBatch.GetComponent<InstancedMeshComponent>();

    // Warm caches before the runtime tick triggers MaybeRebaseOrigin.
    const glm::vec3 inlineAuthored0 = glm::vec3(GetScene().ResolveInstancedBatch(inlineImc)[0].Transform[3]);
    const glm::vec3 assetAuthored0 = glm::vec3(GetScene().ResolveInstancedBatch(assetImc)[0].Transform[3]);

    // First runtime frame: camera is at ~64 km, past threshold -> auto-rebase fires.
    RunFrames(1);
    ASSERT_GT(glm::dot(GetScene().GetWorldOrigin(), GetScene().GetWorldOrigin()), 0.0f)
        << "expected Scene::OnUpdateRuntime -> MaybeRebaseOrigin to fire";

    auto checkBothBatches = [&](const char* stage)
    {
        const auto inSpan = GetScene().ResolveInstancedBatch(inlineImc);
        const auto asSpan = GetScene().ResolveInstancedBatch(assetImc);
        ASSERT_EQ(inSpan.size(), 2u) << stage;
        ASSERT_EQ(asSpan.size(), 2u) << stage;

        const glm::vec3 inPos = glm::vec3(inSpan[0].Transform[3]);
        const glm::vec3 inPrev = glm::vec3(inSpan[0].PrevTransform[3]);
        const glm::vec3 asPos = glm::vec3(asSpan[0].Transform[3]);
        const glm::vec3 asPrev = glm::vec3(asSpan[0].PrevTransform[3]);

        ExpectVec3Near(GetScene().RebasedToAbsolute(inPos), inlineAuthored0, 1e-1f, stage);
        ExpectVec3Near(GetScene().RebasedToAbsolute(asPos), assetAuthored0, 1e-1f, stage);
        ExpectVec3Near(inPrev, inPos, 1e-2f, stage);
        ExpectVec3Near(asPrev, asPos, 1e-2f, stage);
    };

    checkBothBatches("after runtime auto-rebase");

    // Walk through 3 more sequential rebases, keeping _MergedCache warm across each.
    for (i32 hop = 0; hop < 3; ++hop)
    {
        GetScene().RebaseOrigin(glm::vec3{ -2048.0f, 0.0f, 1024.0f });
        checkBothBatches("after sequential hop");
    }
}

TEST_F(WorldOriginRebaseInstancedTest, MixedBatchInvalidatesMergedCacheWhenSmallShiftRoundsWorldOrigin)
{
    // At m_WorldOrigin.x == 2^24 (16777216.0f), subtracting 0.5f rounds back
    // to 16777216.0f in binary32 (round-to-nearest-even), so the origin value
    // in _MergedCache's fingerprint is bitwise unchanged even though the inline
    // placement near 0 shifted from 0.0f to 0.5f. RebaseOrigin must explicitly
    // invalidate _MergedCache when shifting inline instances.
    constexpr f32 kRoundingOrigin = 16777216.0f;
    GetScene().RebaseOrigin(glm::vec3{ -kRoundingOrigin, 0.0f, 0.0f });
    ASSERT_NEAR(GetScene().GetWorldOrigin().x, kRoundingOrigin, 0.0f);

    auto& mixedImc = m_MixedBatch.GetComponent<InstancedMeshComponent>();
    mixedImc.Instances[0] = MakeStaticInstanceAt(glm::vec3{ 0.0f, 0.0f, 0.0f }, 7);
    mixedImc.InvalidateMergedCache();

    // Warm _MergedCache at m_WorldOrigin.x == 16777216.0f.
    const auto before = GetScene().ResolveInstancedBatch(mixedImc);
    ASSERT_EQ(before.size(), 3u);
    ASSERT_NEAR(before[0].Transform[3].x, 0.0f, 1e-6f);

    // Small shift moves inline[0] to 0.5f while m_WorldOrigin.x rounds back.
    GetScene().RebaseOrigin(glm::vec3{ 0.5f, 0.0f, 0.0f });
    ASSERT_NEAR(GetScene().GetWorldOrigin().x, kRoundingOrigin, 0.0f)
        << "precondition failed: expected binary32 rounding to keep m_WorldOrigin.x unchanged";

    const auto after = GetScene().ResolveInstancedBatch(mixedImc);
    ASSERT_EQ(after.size(), 3u);
    EXPECT_NEAR(after[0].Transform[3].x, 0.5f, 1e-5f)
        << "stale _MergedCache served pre-rebase inline Transform after origin rounded";
    EXPECT_NEAR(after[0].PrevTransform[3].x, 0.5f, 1e-5f)
        << "stale _MergedCache served pre-rebase inline PrevTransform after origin rounded";
}

TEST_F(WorldOriginRebaseInstancedTest, ClearingLightmapStaticThenRebasingStillClearsStampedRegions)
{
    Ref<Mesh> cube = MeshPrimitives::CreateCube();
    ASSERT_TRUE(cube && cube->GetMeshSource());

    auto& inlineImc = m_InlineBatch.GetComponent<InstancedMeshComponent>();
    inlineImc.MeshSource = cube->GetMeshSource();
    inlineImc.LightmapStatic = true;

    for (const LightmapReceiver& r : GatherLightmapReceivers(GetScene()))
    {
        ASSERT_TRUE(PrepareReceiverForBake(r));
    }

    SceneLightmapSettings lmSettings = GetScene().GetLightmapSettings();
    const LightmapBakeSignature sig = SceneLightmapRuntime::ComputeBakeSignature(GetScene(), lmSettings);
    ASSERT_NE(sig.Key, 0u);

    TArray<f32> texels;
    texels.SetNumZeroed(4 * 4 * 4);
    TArray<LightmapEntityEntry> entries;
    for (u64 id : { u64{ 1 }, u64{ 2 } })
    {
        LightmapEntityEntry entry;
        entry.EntityUUID = static_cast<u64>(m_InlineBatch.GetUUID());
        entry.SubKey = id;
        entry.Page = 0;
        entry.ScaleOffset = glm::vec4(0.5f, 0.5f, 0.0f, 0.0f);
        entries.Add(entry);
    }
    Ref<LightmapAsset> asset = Ref<LightmapAsset>::Create(
        4u, 4u, 1u, sig.Key, std::move(texels), std::move(entries),
        TArray<LightmapBakePosition>(sig.Positions));
    const AssetHandle lightmapHandle = AssetManager::AddMemoryOnlyAsset<LightmapAsset>(asset);
    ASSERT_NE(static_cast<u64>(lightmapHandle), 0u);
    lmSettings.LightmapAsset = lightmapHandle;
    GetScene().SetLightmapSettings(lmSettings);

    auto runtime = GetScene().GetLightmapRuntime();
    ASSERT_TRUE(runtime);
    runtime->Invalidate();
    runtime->Resolve(GetScene());
    ASSERT_FALSE(runtime->IsStale());
    ASSERT_EQ(runtime->GetAtlasSize(), 4u);

    // 1. Warm the inline-only batch and stamp baked regions (as a GPU render
    //    frame with an active lightmap atlas does). In headless mode IsValid()
    //    is false because there is no GPU atlas texture, so stamp the lanes and
    //    matching resolve generation directly after warming _MergedCache.
    {
        sizet inlineCount = 0;
        const auto resolved = GetScene().ResolveInstancedBatch(inlineImc, nullptr, &inlineCount);
        ASSERT_EQ(resolved.size(), 2u);
        for (InstanceData& inst : inlineImc.Instances)
        {
            inst.LightmapScaleOffset = glm::vec4(0.5f, 0.5f, 0.0f, 0.0f);
        }
        inlineImc._MergedCache.LightmapResolveGeneration = runtime->GetResolveGeneration();
        ASSERT_GT(inlineImc._MergedCache.LightmapResolveGeneration, 0u);
    }

    // 2. Clear LightmapStatic and rebase BEFORE the next reconcile: the rebase
    //    invalidates _MergedCache, which must NOT fool reconciliation into
    //    treating stale stamped regions as already cleared.
    inlineImc.LightmapStatic = false;
    GetScene().RebaseOrigin(glm::vec3{ -2048.0f, 0.0f, 0.0f });
    {
        sizet inlineCount = 0;
        const auto resolved = GetScene().ResolveInstancedBatch(inlineImc, nullptr, &inlineCount);
        ASSERT_EQ(resolved.size(), 2u);
        GetScene().ReconcileInstancedLightmapRegions(static_cast<entt::entity>(m_InlineBatch), inlineImc,
                                                     inlineCount, resolved.size());
        for (const InstanceData& inst : resolved)
        {
            EXPECT_FLOAT_EQ(inst.LightmapScaleOffset.x, 0.0f)
                << "clearing LightmapStatic before a rebase left stale baked regions in inline Instances";
            EXPECT_FLOAT_EQ(inst.LightmapScaleOffset.y, 0.0f);
        }
        EXPECT_FALSE(inlineImc._MergedCache.LightmapRegionsDirty);
    }

    // 3. Mixed batch rebuild copying previously stamped inline instances while
    //    LightmapStatic is false must also clear the copied regions in cache.Data.
    for (InstanceData& inst : inlineImc.Instances)
    {
        inst.LightmapScaleOffset = glm::vec4(0.5f, 0.5f, 0.0f, 0.0f);
    }
    inlineImc.LightmapStatic = false;
    inlineImc.PlacementAssetHandle = m_PlacementHandle;
    {
        sizet inlineCount = 0;
        const auto resolved = GetScene().ResolveInstancedBatch(inlineImc, nullptr, &inlineCount);
        ASSERT_EQ(resolved.size(), 4u);
        GetScene().ReconcileInstancedLightmapRegions(static_cast<entt::entity>(m_InlineBatch), inlineImc,
                                                     inlineCount, resolved.size());
        for (const InstanceData& inst : resolved)
        {
            EXPECT_FLOAT_EQ(inst.LightmapScaleOffset.x, 0.0f)
                << "rebuilding a mixed batch from stamped inline instances left stale baked regions in cache.Data";
            EXPECT_FLOAT_EQ(inst.LightmapScaleOffset.y, 0.0f);
        }
    }
}
