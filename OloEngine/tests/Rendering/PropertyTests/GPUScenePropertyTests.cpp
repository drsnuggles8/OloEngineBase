// OLO_TEST_LAYER: L1

#include "OloEnginePCH.h"

#include <gtest/gtest.h>
#include <array>
#include <initializer_list>
#include <optional>
#include <utility>

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/GPUScene/GPUScene.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneDrawLink.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "../ScopedRendererApi.h"

namespace OloEngine::Tests
{
    TEST(GPUScene, CrowdRasterFollowsMemberAcrossClipTierAndIndividualReplay)
    {
        GPUSceneCrowdRange range;
        constexpr u64 asset = u64{ 1 } << 63u;
        std::array<InstanceData, 3> input{};
        input[0].StableID = input[2].StableID = 11;
        input[1].StableID = 11 + (u64{ 1 } << 32u);
        input[0].Transform[3].x = 10.0f;
        input[1].Transform[3].x = -8.0f;
        input[2].Transform[3].x = 6.0f;
        input[1].EntityID = 17;
        const auto first = range.Commit(10, input, 2, asset, 42);
        ASSERT_EQ(first.size(), 3u);
        EXPECT_EQ(first[2].StableID, asset | 11u);
        EXPECT_EQ(first[0].EntityID, 42);
        EXPECT_EQ(first[1].EntityID, 17);
        EXPECT_FLOAT_EQ(first[2].PrevTransform[3].x, 6.0f);
        EXPECT_EQ(first[2].CrowdPose.y, 0u);

        std::swap(input[0], input[1]);
        input[0].Transform[3].x += 5.0f;
        input[1].Transform[3].x += 2.0f;
        input[0].SetCrowdClipIndex(4);
        const auto moved = range.Commit(11, input, 2, asset, 42);
        EXPECT_EQ(moved[0].GetCrowdClipIndex(), 4);
        EXPECT_EQ(moved[0].CrowdPose.y, 1u);
        EXPECT_FLOAT_EQ(moved[0].PrevTransform[3].x, -8.0f);
        EXPECT_FLOAT_EQ(moved[1].PrevTransform[3].x, 10.0f);
        EXPECT_FLOAT_EQ(moved[2].PrevTransform[3].x, 6.0f);
        input[0].Transform[3].x = 900.0f;
        const auto otherView = range.Commit(11, input, 2, asset, 42);
        EXPECT_FLOAT_EQ(otherView[0].Transform[3].x, -3.0f);
        EXPECT_FLOAT_EQ(otherView[0].PrevTransform[3].x, -8.0f);

        // A missing ray surface must not discard the placement. Replay
        // supplies deliberately wrong packet transforms and a moving origin.
        GPUSceneDrawLink link{};
        const glm::vec3 origin(1024.0f, 0.0f, 0.0f);
        link.ResolveCrowdRaster(42, otherView[0], origin);
        EXPECT_EQ(link.m_InstanceKey.m_InstanceId, input[0].StableID);
        EXPECT_EQ(link.m_InstanceKey.m_EntityId, 42u);
        InstanceData replay;
        EXPECT_EQ(ApplyInstanceMotion(replay, input[0].Transform, input[0].Transform, origin, true, &link),
                  InstanceMotionSource::Linked);
        EXPECT_FLOAT_EQ(replay.Transform[3].x, -1027.0f);
        EXPECT_FLOAT_EQ(replay.PrevTransform[3].x, -1032.0f);
        EXPECT_EQ(replay.GPUSceneRef.w, GPUSceneDrawRefUnlinked);

        const auto sameOrder = range.Commit(12, input, 2, asset, 42);
        EXPECT_FLOAT_EQ(sameOrder[0].PrevTransform[3].x, -3.0f);
        const auto gap = range.Commit(14, input, 2, asset, 42);
        EXPECT_FLOAT_EQ(gap[0].PrevTransform[3].x, 900.0f);
        EXPECT_EQ(gap[0].CrowdPose.y, 0u);
    }

    TEST(GPUScene, CrowdLinksValidateOwnerRowIdentityAndWorldLifetime)
    {
        GPUScene scene;
        std::array<InstanceData, 2> input{};
        input[0].StableID = 9;
        input[1].StableID = 19;
        input[0].Transform[3].x = 40.0f;
        const auto commit = [&](u64 serial)
        { return scene.CommitCrowdRaster(11, serial, input, 2, 0, 7, false); };
        scene.BeginExtraction(1, {});
        const auto first = commit(10);
        const auto row = first[0].GPUSceneRef.x;
        ASSERT_EQ(row, 1u);
        EXPECT_EQ(first[0].GPUSceneRef.y, GPUSceneDrawRefUnlinked);
        (void)scene.EndExtraction();
        EXPECT_EQ(scene.FindCrowdRaster(11, 9, row), &first[0]);
        EXPECT_FALSE(scene.FindCrowdRaster(11, 19, row));
        EXPECT_FALSE(scene.FindCrowdRaster(12, 9, row));
        EXPECT_FALSE(scene.FindCrowdRaster(11, 9, 0));
        EXPECT_FALSE(scene.FindCrowdRaster(11, 9, 3));
        scene.ShiftOrigin({ -20.0f, 0.0f, 0.0f });
        scene.BeginExtraction(1, {});
        EXPECT_FALSE(scene.FindCrowdRaster(11, 9, row));
        input[0].Transform[3].x = 23.0f;
        std::swap(input[0], input[1]);
        const auto second = commit(11);
        EXPECT_FLOAT_EQ(second[1].PrevTransform[3].x, 20.0f);
        EXPECT_FALSE(scene.FindCrowdRaster(11, 9, row));
        EXPECT_EQ(scene.FindCrowdRaster(11, 9, second[1].GPUSceneRef.x), &second[1]);
        (void)scene.EndExtraction();
        scene.ForgetMotionHistory();
        scene.BeginExtraction(1, {});
        input[1].Transform[3].x = 25.0f;
        EXPECT_FLOAT_EQ(commit(12)[1].PrevTransform[3].x, 25.0f);
        (void)scene.EndExtraction();
        scene.BeginExtraction(2, {});
        input[1].Transform[3].x = 30.0f;
        EXPECT_FLOAT_EQ(commit(13)[1].PrevTransform[3].x, 30.0f);
        scene.Reset();
        EXPECT_FALSE(scene.FindCrowdRaster(11, 9, 2));
        // Entity ids restart in every world and no frame need separate two
        // (#2108): the next world's crowd takes the same owner and member ids
        // in the very next frame and must not inherit the old one's poses.
        scene.BeginExtraction(2, {});
        input[1].Transform[3].x = 70.0f;
        const auto nextWorld = commit(14);
        EXPECT_FLOAT_EQ(nextWorld[1].PrevTransform[3].x, 70.0f);
        EXPECT_EQ(nextWorld[1].CrowdPose.y, 0u);
        (void)scene.EndExtraction();
    }

    TEST(GPUScene, CrowdRangeMergesScalarAndBulkAndCoalescesAcrossWords)
    {
        GPUScene scene;
        const GPUSceneGeometryKey proxy{ 1, 2, 0 };
        const std::array<std::optional<GPUSceneGeometryKey>, 1> palette{ proxy };
        std::array<InstanceData, 130> members{};
        std::array<u32, 130> indices{};
        for (u32 row = 0; row < members.size(); ++row)
            members[row].StableID = members.size() - row;
        const GPUSceneInstanceKey key{ 7, proxy, 65 };
        GPUSceneInstanceInput last{};
        last.m_WorldTransform[3].x = 17.0f;
        scene.BeginExtraction(1, {});
        scene.ExtractInstance(key, last);
        scene.ExtractRigidInstances(7, {}, 5, members, indices, palette);
        const auto first = scene.EndExtraction();
        ASSERT_EQ(first.m_Stats.m_Instances.m_Live, 130u);
        EXPECT_EQ(first.m_Stats.m_CrowdRayRecords, 130u);
        ASSERT_EQ(first.m_InstanceDirtyRanges.Num(), 1);
        EXPECT_EQ(first.m_InstanceDirtyRanges[0], (GPUSceneDirtyRange{ 0, 130 }));
        const auto handle = scene.FindInstance(key);
        ASSERT_TRUE(handle.IsValid());
        EXPECT_EQ(handle.m_Index, 64u);
        EXPECT_FLOAT_EQ(scene.GetInstanceRecord(handle)->CurrentTransform.Row0.w, 0.0f);
        scene.BeginExtraction(1, {});
        scene.ExtractRigidInstances(7, {}, 5, members, indices, palette);
        scene.ExtractInstance(key, last);
        EXPECT_EQ(scene.FindInstance(key), handle);
        const auto second = scene.EndExtraction();
        ASSERT_EQ(second.m_InstanceDirtyRanges.Num(), 1);
        EXPECT_EQ(second.m_InstanceDirtyRanges[0], (GPUSceneDirtyRange{ 64, 1 }));
        EXPECT_EQ(scene.FindInstance(key), handle);
        EXPECT_FLOAT_EQ(scene.GetInstanceRecord(handle)->CurrentTransform.Row0.w, 17.0f);
        scene.BeginExtraction(1, {});
        scene.ExtractInstance(key, last);
        scene.Reset();
        EXPECT_FALSE(scene.IsInstanceHandleLive(handle));
        // The count is the frame's, not a total: no bulk rows, no crowd records.
        scene.BeginExtraction(1, {});
        scene.ExtractInstance(key, last);
        EXPECT_EQ(scene.EndExtraction().m_Stats.m_CrowdRayRecords, 0u);
    }

    TEST(GPUScene, InterleavedCrowdRangesMatchScalarRecordsAcrossReorderAndProxyChanges)
    {
        GPUScene bulk, scalar;
        const GPUSceneMaterialKey material{ .m_Owner = 7 };
        const std::array<std::optional<GPUSceneGeometryKey>, 2> proxies{
            GPUSceneGeometryKey{ 1, 2, 0 }, GPUSceneGeometryKey{ 3, 4, 0 }
        };
        std::array<InstanceData, 6> members{};
        for (u32 i = 0; i < members.size(); ++i)
        {
            members[i].StableID = 10 + i;
            members[i].Transform[3].x = static_cast<f32>(i);
            members[i].Color = { 0.1f * static_cast<f32>(i), -0.5f, 0.25f, 1.0f };
        }
        const auto check = [&](const std::array<u32, 6>& indices)
        {
            for (auto* scene : { &bulk, &scalar })
            {
                scene->BeginExtraction(1, glm::vec3(3.0f));
                scene->ExtractMaterial(material, {});
                for (const auto& proxy : proxies)
                    scene->ExtractGeometry(*proxy, {});
            }
            bulk.ExtractRigidInstances(7, material, 5, members, indices, proxies);
            for (sizet row = 0; row < members.size(); ++row)
            {
                const auto& member = members[row];
                scalar.ExtractInstance({ 7, *proxies[indices[row]], member.StableID },
                                       { .m_WorldTransform = member.Transform,
                                         .m_Material = material,
                                         .m_VisibilityMask = 5,
                                         .m_Tint = InstanceTint(member.Color) });
            }
            const auto update = bulk.EndExtraction();
            const auto reference = scalar.EndExtraction();
            EXPECT_EQ(update.m_Stats.m_Instances.m_Live, 6u);
            EXPECT_EQ(update.m_Stats.m_UnsupportedTotal, 0u);
            ASSERT_EQ(update.m_InstanceDirtyRanges.Num(), reference.m_InstanceDirtyRanges.Num());
            for (i32 i = 0; i < update.m_InstanceDirtyRanges.Num(); ++i)
                EXPECT_EQ(update.m_InstanceDirtyRanges[i], reference.m_InstanceDirtyRanges[i]);
            for (sizet row = 0; row < members.size(); ++row)
            {
                const GPUSceneInstanceKey key{ 7, *proxies[indices[row]], members[row].StableID };
                const auto handle = bulk.FindInstance(key);
                ASSERT_EQ(handle, scalar.FindInstance(key));
                ASSERT_NE(bulk.GetInstanceRecord(handle), nullptr);
                ASSERT_NE(scalar.GetInstanceRecord(handle), nullptr);
                EXPECT_TRUE(Math::BitwiseEqual(*bulk.GetInstanceRecord(handle), *scalar.GetInstanceRecord(handle)));
            }
        };
        check({ 0, 1, 0, 1, 0, 1 });
        const auto first = bulk.FindInstance({ 7, *proxies[0], 10 });
        const auto retired = bulk.FindInstance({ 7, *proxies[1], 11 });
        std::swap(members[0], members[4]);
        members[4].Transform[3].x = 9.0f;
        check({ 0, 0, 0, 1, 0, 1 });
        ASSERT_TRUE(bulk.IsInstanceHandleLive(first));
        EXPECT_FLOAT_EQ(bulk.GetInstanceRecord(first)->PreviousTransform.Row0.w, -3.0f);
        EXPECT_FLOAT_EQ(bulk.GetInstanceRecord(first)->CurrentTransform.Row0.w, 6.0f);
        EXPECT_FALSE(bulk.IsInstanceHandleLive(retired));
        check({ 0, 0, 0, 1, 0, 1 });
        check({ 0, 1, 0, 1, 0, 1 });
        const auto returned = bulk.FindInstance({ 7, *proxies[1], 11 });
        EXPECT_EQ(returned.m_Index, retired.m_Index);
        EXPECT_NE(returned.m_Generation, retired.m_Generation);
        EXPECT_FALSE(bulk.IsInstanceHandleLive(retired));
    }

    TEST(GPUScene, RigidRangeHintsDoNotLimitTheGeometryPalette)
    {
        GPUScene scene;
        std::array<std::optional<GPUSceneGeometryKey>, 65> geometry{};
        geometry.back() = GPUSceneGeometryKey{ 1, 2, 0 };
        std::array<InstanceData, 2> members{};
        members[0].StableID = members[1].StableID = 17;
        members[1].Transform[3].x = 42.0f;
        const std::array<u32, 2> indices{ 64, 64 };
        scene.BeginExtraction(1, {});
        scene.ExtractRigidInstances(7, {}, 5, members, indices, geometry);
        const auto update = scene.EndExtraction();
        EXPECT_EQ(update.m_Stats.m_UnsupportedTotal, 0u);
        EXPECT_EQ(update.m_Stats.m_Instances.m_Live, 1u);
        const auto* record = scene.GetInstanceRecord(scene.FindInstance({ 7, *geometry.back(), 17 }));
        ASSERT_NE(record, nullptr);
        EXPECT_FLOAT_EQ(record->CurrentTransform.Row0.w, 42.0f);
    }

    TEST(GPUScene, CrowdRejectsMissingProxiesAndResetDiscardsUncommittedRows)
    {
        GPUScene scene;
        const GPUSceneGeometryKey key{ 1, 2, 0 };
        const std::array<std::optional<GPUSceneGeometryKey>, 2> proxies{ key, std::nullopt };
        std::array<InstanceData, 4> members{};
        members[0].StableID = 9;
        const std::array<u32, 3> indices{ 0, 1, 99 };
        scene.BeginExtraction(1, {});
        scene.ExtractRigidInstances(3, {}, 7, members, indices, proxies);
        EXPECT_FALSE(scene.FindInstance({ 3, key, 9 }).IsValid());
        const auto update = scene.EndExtraction();
        EXPECT_EQ(update.m_Stats.m_UnsupportedCounts[static_cast<sizet>(GPUSceneUnsupportedCategory::NotExtractable)], 3u);
        EXPECT_EQ(update.m_Stats.m_Instances.m_Live, 1u);
        const auto first = scene.FindInstance({ 3, key, 9 });
        ASSERT_TRUE(first.IsValid());
        scene.BeginExtraction(1, {});
        scene.ExtractRigidInstances(4, {}, 7, members, indices, proxies);
        scene.Reset();
        EXPECT_FALSE(scene.IsInstanceHandleLive(first));
        EXPECT_FALSE(scene.FindInstance({ 4, key, 9 }).IsValid());
        EXPECT_EQ(scene.GetLastFrameUpdate().m_Stats.m_Instances.m_RetiredSlots, 1u);
    }

    TEST(GPUScene, AllocationPoliciesGrowGeometricallyAndNeverWrapGeneration)
    {
        EXPECT_EQ(GPUSceneAllocationPolicy::GrowCapacity(0, 1), 1u);
        EXPECT_EQ(GPUSceneAllocationPolicy::GrowCapacity(64, 65), 128u);
        EXPECT_EQ(GPUSceneAllocationPolicy::GrowCapacity(128, 65), 128u);

        constexpr u32 maxGeneration = std::numeric_limits<u32>::max();
        EXPECT_EQ(GPUSceneAllocationPolicy::NextGeneration(maxGeneration - 1u), maxGeneration);
        EXPECT_EQ(GPUSceneAllocationPolicy::NextGeneration(maxGeneration), 0u)
            << "generation rollover must retire the slot, never resurrect a stale handle";
        EXPECT_EQ(GPUSceneAllocationPolicy::RetirementReadyFrame(10), 12u);
        EXPECT_EQ(GPUSceneAllocationPolicy::RetirementReadyFrame(maxGeneration),
                  static_cast<u64>(maxGeneration) + GPUSceneAllocationPolicy::RetirementFrameCount);
    }

    TEST(GPUScene, VulkanInstanceBoundsKeepInteriorHolesButExcludeDeadTails)
    {
        const ScopedVulkanApiSelection vulkan;
        GPUScene scene;
        const auto key = [](u64 id)
        { return GPUSceneInstanceKey{ .m_EntityId = id }; };
        const auto extract = [&](std::initializer_list<u64> ids)
        {
            scene.BeginExtraction(1, {});
            for (const u64 id : ids)
                scene.ExtractInstance(key(id), {});
            (void)scene.EndExtraction();
        };
        extract({ 1, 2, 3, 4 });
        const auto survivor = scene.FindInstance(key(3));
        const auto removed = scene.FindInstance(key(4));
        ASSERT_EQ(survivor.m_Index, 2u);
        extract({ 3 });
        EXPECT_EQ(scene.GetInstanceSlotCount(), 3u);
        EXPECT_TRUE(scene.IsInstanceHandleLive(survivor));
        EXPECT_FALSE(scene.IsInstanceHandleLive(removed));
        EXPECT_EQ(scene.GetLiveInstanceRecordBySlot(1), nullptr);
        EXPECT_EQ(scene.GetLastFrameUpdate().m_Stats.m_Instances.m_RetiredSlots, 3u);
        EXPECT_EQ(scene.GetLastFrameUpdate().m_Stats.m_Instances.m_UnpublishedTailSlots, 1u);
        extract({});
        EXPECT_EQ(scene.GetInstanceSlotCount(), 0u);
        extract({ 5 });
        EXPECT_EQ(scene.GetInstanceSlotCount(), 1u);
        EXPECT_FALSE(scene.IsInstanceHandleLive(survivor));
        extract({ 5, 6, 7, 8 });
        EXPECT_EQ(scene.GetInstanceSlotCount(), 4u);
        EXPECT_EQ(scene.FindInstance(key(8)).m_Index, removed.m_Index);
        EXPECT_FALSE(scene.IsInstanceHandleLive(removed));
        scene.Reset();
        EXPECT_EQ(scene.GetInstanceSlotCount(), 0u);
    }

    TEST(GPUScene, InstanceHandlesStayStableAndRejectReusedSlotsAfterFrameSafeRetirement)
    {
        GPUScene scene;
        const GPUSceneGeometryKey geometryKey{ .m_VertexBuffer = 11, .m_IndexBuffer = 12, .m_SubmeshIndex = 0 };
        const GPUSceneGeometryInput geometry{ .m_VertexBuffer = RHI::ResourceHandle{ 1, 1 },
                                              .m_IndexBuffer = RHI::ResourceHandle{ 2, 1 },
                                              .m_IndexCount = 36,
                                              .m_VertexCount = 24 };
        const GPUSceneInstanceKey key4{ .m_EntityId = 4, .m_Geometry = geometryKey };
        const GPUSceneInstanceKey key5{ .m_EntityId = 5, .m_Geometry = geometryKey };
        const GPUSceneInstanceKey key10{ .m_EntityId = 10, .m_Geometry = geometryKey };
        const GPUSceneInstanceKey key20{ .m_EntityId = 20, .m_Geometry = geometryKey };

        scene.BeginExtraction(1, glm::vec3(0.0f));
        scene.ExtractGeometry(geometryKey, geometry);
        scene.ExtractInstance(key20, GPUSceneInstanceInput{});
        scene.ExtractInstance(key10, GPUSceneInstanceInput{});
        (void)scene.EndExtraction();

        const GPUSceneHandle first = scene.FindInstance(key10);
        const GPUSceneHandle second = scene.FindInstance(key20);
        ASSERT_TRUE(first.IsValid());
        ASSERT_TRUE(second.IsValid());
        EXPECT_EQ(first.m_Index, 0u) << "new slots must be allocated in stable-key order";
        EXPECT_EQ(second.m_Index, 1u);

        scene.BeginExtraction(1, glm::vec3(0.0f));
        scene.ExtractGeometry(geometryKey, geometry);
        scene.ExtractInstance(key20, GPUSceneInstanceInput{});
        scene.ExtractInstance(key10, GPUSceneInstanceInput{});
        (void)scene.EndExtraction();
        EXPECT_EQ(scene.FindInstance(key10), first);
        EXPECT_EQ(scene.FindInstance(key20), second);

        scene.BeginExtraction(1, glm::vec3(0.0f));
        scene.ExtractGeometry(geometryKey, geometry);
        scene.ExtractInstance(key20, GPUSceneInstanceInput{});
        (void)scene.EndExtraction();
        EXPECT_FALSE(scene.IsInstanceHandleLive(first));

        scene.BeginExtraction(1, glm::vec3(0.0f));
        scene.ExtractGeometry(geometryKey, geometry);
        scene.ExtractInstance(key5, GPUSceneInstanceInput{});
        scene.ExtractInstance(key20, GPUSceneInstanceInput{});
        (void)scene.EndExtraction();

        const GPUSceneHandle beforeRetirementCompletes = scene.FindInstance(key5);
        EXPECT_NE(beforeRetirementCompletes.m_Index, first.m_Index);
        EXPECT_EQ(scene.GetLastFrameUpdate().m_Stats.m_Instances.m_RetiredSlots, 1u);
        EXPECT_FALSE(scene.IsInstanceHandleLive(first));

        scene.BeginExtraction(1, glm::vec3(0.0f));
        scene.ExtractGeometry(geometryKey, geometry);
        scene.ExtractInstance(key4, GPUSceneInstanceInput{});
        scene.ExtractInstance(key5, GPUSceneInstanceInput{});
        scene.ExtractInstance(key20, GPUSceneInstanceInput{});
        (void)scene.EndExtraction();

        const GPUSceneHandle reused = scene.FindInstance(key4);
        EXPECT_EQ(reused.m_Index, first.m_Index);
        EXPECT_NE(reused.m_Generation, first.m_Generation);
        EXPECT_FALSE(scene.IsInstanceHandleLive(first));
        EXPECT_TRUE(scene.IsInstanceHandleLive(reused));
    }

    TEST(GPUScene, OneEntityCanOwnStableInstancesOfDistinctGeometry)
    {
        GPUScene scene;
        const GPUSceneGeometryKey geometryA{ .m_VertexBuffer = 11, .m_IndexBuffer = 12 };
        const GPUSceneGeometryKey geometryB{ .m_VertexBuffer = 21, .m_IndexBuffer = 22 };
        const GPUSceneGeometryInput inputA{ .m_VertexBuffer = RHI::ResourceHandle{ 1, 1 },
                                            .m_IndexBuffer = RHI::ResourceHandle{ 2, 1 },
                                            .m_IndexCount = 3 };
        const GPUSceneGeometryInput inputB{ .m_VertexBuffer = RHI::ResourceHandle{ 3, 1 },
                                            .m_IndexBuffer = RHI::ResourceHandle{ 4, 1 },
                                            .m_IndexCount = 6 };
        const GPUSceneInstanceKey instanceA{ .m_EntityId = 10, .m_Geometry = geometryA };
        const GPUSceneInstanceKey instanceB{ .m_EntityId = 10, .m_Geometry = geometryB };

        auto extract = [&](bool reverse)
        {
            scene.BeginExtraction(1, glm::vec3(0.0f));
            scene.ExtractGeometry(geometryA, inputA);
            scene.ExtractGeometry(geometryB, inputB);
            if (reverse)
            {
                scene.ExtractInstance(instanceB, GPUSceneInstanceInput{});
                scene.ExtractInstance(instanceA, GPUSceneInstanceInput{});
            }
            else
            {
                scene.ExtractInstance(instanceA, GPUSceneInstanceInput{});
                scene.ExtractInstance(instanceB, GPUSceneInstanceInput{});
            }
            (void)scene.EndExtraction();
        };

        extract(false);
        const GPUSceneHandle handleA = scene.FindInstance(instanceA);
        const GPUSceneHandle handleB = scene.FindInstance(instanceB);
        ASSERT_TRUE(handleA.IsValid());
        ASSERT_TRUE(handleB.IsValid());
        EXPECT_NE(handleA, handleB);

        extract(true);
        EXPECT_EQ(scene.FindInstance(instanceA), handleA);
        EXPECT_EQ(scene.FindInstance(instanceB), handleB);
    }

    TEST(GPUScene, UnsupportedSubmissionsAreCountedByReason)
    {
        GPUScene scene;
        scene.BeginExtraction(1, glm::vec3(0.0f));
        scene.ReportUnsupported(GPUSceneUnsupportedCategory::Virtualized, 2);
        scene.ReportUnsupported(GPUSceneUnsupportedCategory::SoftwareRaster, 2);
        scene.ReportUnsupported(GPUSceneUnsupportedCategory::Skinned, 3);
        scene.ReportUnsupported(GPUSceneUnsupportedCategory::LegacyModel, 1);
        scene.ReportUnsupported(GPUSceneUnsupportedCategory::Tiles, 4);
        scene.ReportUnsupported(GPUSceneUnsupportedCategory::Cloth, 1);
        scene.ReportUnsupported(GPUSceneUnsupportedCategory::NotExtractable, 6);

        const GPUSceneFrameUpdate update = scene.EndExtraction();
        EXPECT_EQ(update.m_Stats.m_UnsupportedTotal, 19u);
        EXPECT_EQ(update.m_Stats.m_UnsupportedCounts[static_cast<sizet>(
                      GPUSceneUnsupportedCategory::Virtualized)],
                  2u);
        EXPECT_EQ(update.m_Stats.m_UnsupportedCounts[static_cast<sizet>(
                      GPUSceneUnsupportedCategory::SoftwareRaster)],
                  2u);
        EXPECT_EQ(update.m_Stats.m_UnsupportedCounts[static_cast<sizet>(
                      GPUSceneUnsupportedCategory::Skinned)],
                  3u);
        EXPECT_EQ(update.m_Stats.m_UnsupportedCounts[static_cast<sizet>(
                      GPUSceneUnsupportedCategory::Tiles)],
                  4u);
        EXPECT_STREQ(GetGPUSceneUnsupportedCategoryName(GPUSceneUnsupportedCategory::SoftwareRaster),
                     "Software raster");
        EXPECT_EQ(update.m_Stats.m_UnsupportedCounts[static_cast<sizet>(
                      GPUSceneUnsupportedCategory::NotExtractable)],
                  6u);
        EXPECT_STREQ(GetGPUSceneUnsupportedCategoryName(GPUSceneUnsupportedCategory::LegacyModel),
                     "Legacy model");
        // Geometry that was OFFERED and rejected, as opposed to geometry a path
        // knew in advance it could not represent (issue #1065).
        EXPECT_STREQ(GetGPUSceneUnsupportedCategoryName(GPUSceneUnsupportedCategory::NotExtractable),
                     "Not extractable");
    }

    TEST(GPUScene, OwnerChangeInvalidatesTemporalIdentityEvenForTheSameKeys)
    {
        GPUScene scene;
        const GPUSceneGeometryKey geometryKey{ .m_VertexBuffer = 11, .m_IndexBuffer = 12 };
        const GPUSceneGeometryInput geometry{
            .m_VertexBuffer = RHI::ResourceHandle{ 1, 1 },
            .m_IndexBuffer = RHI::ResourceHandle{ 2, 1 },
            .m_IndexCount = 3,
            .m_VertexCount = 3,
        };
        const GPUSceneInstanceKey instanceKey{ .m_EntityId = 10, .m_Geometry = geometryKey };

        scene.BeginExtraction(0, glm::vec3(0.0f));
        scene.ExtractGeometry(geometryKey, geometry);
        scene.ExtractInstance(instanceKey, GPUSceneInstanceInput{});
        (void)scene.EndExtraction();
        const GPUSceneHandle firstOwner = scene.FindInstance(instanceKey);

        scene.BeginExtraction(200, glm::vec3(0.0f));
        scene.ExtractGeometry(geometryKey, geometry);
        scene.ExtractInstance(instanceKey, GPUSceneInstanceInput{});
        const GPUSceneFrameUpdate replacement = scene.EndExtraction();
        const GPUSceneHandle secondOwner = scene.FindInstance(instanceKey);

        EXPECT_NE(secondOwner.m_Index, firstOwner.m_Index)
            << "an owner reset must not recycle a slot still visible to a buffered frame";
        EXPECT_NE(secondOwner, firstOwner);
        EXPECT_FALSE(scene.IsInstanceHandleLive(firstOwner));
        EXPECT_TRUE(scene.IsInstanceHandleLive(secondOwner));
        ASSERT_EQ(replacement.m_InstanceDirtyRanges.Num(), 1u);
        EXPECT_EQ(replacement.m_InstanceDirtyRanges[0], (GPUSceneDirtyRange{ 0, 2 }));
    }

    TEST(GPUScene, RecordsMatchStd430AndOwnCameraRelativeTransformHistory)
    {
        // 160 since issue #1691 appended the tint (144 since #1228 appended the
        // deformation lanes); the record's own static_assert block in
        // GPUSceneTypes.h is the primary pin and this is the test-side copy of
        // it.
        static_assert(sizeof(GPUSceneInstance) == 160);
        static_assert(offsetof(GPUSceneInstance, Tint) == 144);
        static_assert(offsetof(GPUSceneInstance, CurrentTransform) == 0);
        static_assert(offsetof(GPUSceneInstance, PreviousTransform) == 48);
        static_assert(offsetof(GPUSceneInstance, GeometryIndex) == 96);
        static_assert(offsetof(GPUSceneInstance, VisibilityMask) == 112);
        static_assert(offsetof(GPUSceneInstance, DeformationRevision) == 128);
        static_assert(sizeof(GPUSceneGeometry) == 64);
        static_assert(offsetof(GPUSceneGeometry, VertexAddress) == 16);
        static_assert(offsetof(GPUSceneGeometry, VertexFormat) == 32);
        static_assert(offsetof(GPUSceneGeometry, BaseVertex) == 48);

        GPUScene scene;
        const GPUSceneGeometryKey geometryKey{ .m_VertexBuffer = 11, .m_IndexBuffer = 12 };
        const GPUSceneGeometryInput geometry{ .m_VertexBuffer = RHI::ResourceHandle{ 1, 2 },
                                              .m_IndexBuffer = RHI::ResourceHandle{ 3, 4 },
                                              .m_VertexAddress = 0x1000,
                                              .m_IndexAddress = 0x2000,
                                              .m_VertexFormat = 7,
                                              .m_IndexFormat = 32,
                                              .m_FirstIndex = 6,
                                              .m_IndexCount = 36,
                                              .m_BaseVertex = -2,
                                              .m_VertexCount = 24 };
        const GPUSceneInstanceKey instanceKey{ .m_EntityId = 10, .m_Geometry = geometryKey };

        auto extract = [&](f32 worldX, f32 originX) -> GPUSceneFrameUpdate
        {
            GPUSceneInstanceInput instance;
            instance.m_WorldTransform[3].x = worldX;
            scene.BeginExtraction(1, glm::vec3(originX, 0.0f, 0.0f));
            scene.ExtractGeometry(geometryKey, geometry);
            scene.ExtractInstance(instanceKey, instance);
            return scene.EndExtraction();
        };

        const auto firstUpdate = extract(1010.0f, 1000.0f);
        ASSERT_EQ(firstUpdate.m_InstanceDirtyRanges.Num(), 1u);
        EXPECT_EQ(firstUpdate.m_InstanceDirtyRanges[0], (GPUSceneDirtyRange{ 0, 1 }));

        const GPUSceneHandle handle = scene.FindInstance(instanceKey);
        const GPUSceneInstance* first = scene.GetInstanceRecord(handle);
        ASSERT_NE(first, nullptr);
        EXPECT_FLOAT_EQ(first->CurrentTransform.Row0.w, 10.0f);
        EXPECT_FLOAT_EQ(first->PreviousTransform.Row0.w, 10.0f);
        EXPECT_EQ(first->GeometryIndex, 0u);
        EXPECT_EQ(first->GeometryGeneration, 1u);
        EXPECT_EQ(first->StableIndex, handle.m_Index);
        EXPECT_EQ(first->Generation, handle.m_Generation);

        extract(1020.0f, 1000.0f);
        const GPUSceneInstance* moved = scene.GetInstanceRecord(handle);
        ASSERT_NE(moved, nullptr);
        EXPECT_FLOAT_EQ(moved->CurrentTransform.Row0.w, 20.0f);
        EXPECT_FLOAT_EQ(moved->PreviousTransform.Row0.w, 10.0f);

        extract(1020.0f, 1010.0f);
        const GPUSceneInstance* rebased = scene.GetInstanceRecord(handle);
        ASSERT_NE(rebased, nullptr);
        EXPECT_FLOAT_EQ(rebased->CurrentTransform.Row0.w, 10.0f);
        EXPECT_FLOAT_EQ(rebased->PreviousTransform.Row0.w, 10.0f)
            << "both temporal transforms must use this frame's render origin";

        const auto unchangedUpdate = extract(1020.0f, 1010.0f);
        EXPECT_TRUE(unchangedUpdate.m_InstanceDirtyRanges.IsEmpty());
        EXPECT_TRUE(unchangedUpdate.m_GeometryDirtyRanges.IsEmpty());

        const GPUSceneGeometry* geometryRecord = scene.GetGeometryRecord(scene.FindGeometry(geometryKey));
        ASSERT_NE(geometryRecord, nullptr);
        EXPECT_EQ(geometryRecord->VertexBufferIndex, 1u);
        EXPECT_EQ(geometryRecord->VertexBufferGeneration, 2u);
        EXPECT_EQ(geometryRecord->IndexBufferIndex, 3u);
        EXPECT_EQ(geometryRecord->IndexBufferGeneration, 4u);
        EXPECT_EQ(geometryRecord->VertexAddress, 0x1000u);
        EXPECT_EQ(geometryRecord->IndexAddress, 0x2000u);
        EXPECT_EQ(geometryRecord->FirstIndex, 6u);
        EXPECT_EQ(geometryRecord->IndexCount, 36u);
        EXPECT_EQ(geometryRecord->BaseVertex, -2);
        EXPECT_EQ(geometryRecord->Generation, scene.FindGeometry(geometryKey).m_Generation);
    }

    TEST(GPUScene, DirtyRangesArePartialAndResetInvalidatesBothRegistries)
    {
        GPUScene scene;
        const GPUSceneGeometryKey geometryKey{ .m_VertexBuffer = 11, .m_IndexBuffer = 12 };
        const GPUSceneGeometryInput geometry{ .m_VertexBuffer = RHI::ResourceHandle{ 1, 1 },
                                              .m_IndexBuffer = RHI::ResourceHandle{ 2, 1 },
                                              .m_IndexCount = 3,
                                              .m_VertexCount = 3 };

        auto extract = [&](f32 middleX) -> GPUSceneFrameUpdate
        {
            scene.BeginExtraction(1, glm::vec3(0.0f));
            scene.ExtractGeometry(geometryKey, geometry);
            for (u64 entityId : { 10u, 20u, 30u })
            {
                GPUSceneInstanceInput instance;
                instance.m_WorldTransform[3].x = entityId == 20 ? middleX : 0.0f;
                scene.ExtractInstance(
                    GPUSceneInstanceKey{ .m_EntityId = entityId, .m_Geometry = geometryKey }, instance);
            }
            return scene.EndExtraction();
        };

        const auto initial = extract(0.0f);
        ASSERT_EQ(initial.m_InstanceDirtyRanges.Num(), 1u);
        EXPECT_EQ(initial.m_InstanceDirtyRanges[0], (GPUSceneDirtyRange{ 0, 3 }));
        ASSERT_EQ(initial.m_GeometryDirtyRanges.Num(), 1u);
        EXPECT_EQ(initial.m_GeometryDirtyRanges[0], (GPUSceneDirtyRange{ 0, 1 }));

        const auto stable = extract(0.0f);
        EXPECT_TRUE(stable.m_InstanceDirtyRanges.IsEmpty());
        EXPECT_TRUE(stable.m_GeometryDirtyRanges.IsEmpty());

        const auto partial = extract(5.0f);
        ASSERT_EQ(partial.m_InstanceDirtyRanges.Num(), 1u);
        EXPECT_EQ(partial.m_InstanceDirtyRanges[0], (GPUSceneDirtyRange{ 1, 1 }));

        const GPUSceneInstanceKey firstInstanceKey{ .m_EntityId = 10, .m_Geometry = geometryKey };
        const GPUSceneHandle staleInstance = scene.FindInstance(firstInstanceKey);
        const GPUSceneHandle staleGeometry = scene.FindGeometry(geometryKey);
        scene.Reset();
        EXPECT_FALSE(scene.IsInstanceHandleLive(staleInstance));
        EXPECT_FALSE(scene.IsGeometryHandleLive(staleGeometry));
        ASSERT_EQ(scene.GetLastFrameUpdate().m_InstanceDirtyRanges.Num(), 1u);
        EXPECT_EQ(scene.GetLastFrameUpdate().m_InstanceDirtyRanges[0], (GPUSceneDirtyRange{ 0, 3 }));
        ASSERT_EQ(scene.GetLastFrameUpdate().m_GeometryDirtyRanges.Num(), 1u);
        EXPECT_EQ(scene.GetLastFrameUpdate().m_GeometryDirtyRanges[0], (GPUSceneDirtyRange{ 0, 1 }));

        const auto afterReset = extract(0.0f);
        const GPUSceneHandle reusedInstance = scene.FindInstance(firstInstanceKey);
        const GPUSceneHandle reusedGeometry = scene.FindGeometry(geometryKey);
        EXPECT_NE(reusedInstance.m_Index, staleInstance.m_Index);
        EXPECT_NE(reusedGeometry.m_Index, staleGeometry.m_Index);
        EXPECT_EQ(afterReset.m_Stats.m_Instances.m_RetiredSlots, 3u);
        EXPECT_EQ(afterReset.m_Stats.m_Geometries.m_RetiredSlots, 1u);
        ASSERT_EQ(afterReset.m_InstanceDirtyRanges.Num(), 1u);
        EXPECT_EQ(afterReset.m_InstanceDirtyRanges[0], (GPUSceneDirtyRange{ 0, 6 }));
        ASSERT_EQ(afterReset.m_GeometryDirtyRanges.Num(), 1u);
        EXPECT_EQ(afterReset.m_GeometryDirtyRanges[0], (GPUSceneDirtyRange{ 0, 2 }));
    }
} // namespace OloEngine::Tests
