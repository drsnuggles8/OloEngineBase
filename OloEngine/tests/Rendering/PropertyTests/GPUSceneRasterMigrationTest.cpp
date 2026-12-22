// OLO_TEST_LAYER: L1
// =============================================================================
// GPUSceneRasterMigrationTest.cpp
//
// The CPU contract behind the raster migration (issue #994): what a draw link
// promises the dispatcher, and what happens to it across a scene reload or a
// backend switch.
//
// The pixel side of this change is verified separately, by multi-angle evidence
// and a live editor run — a wrong transform lane still renders *something*
// plausible, which is exactly why the math is pinned here where a mistake is
// loud rather than merely visible.
//
// Classification: L1 (pure CPU registry + decode math, no GL context).
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/GPUScene/GPUScene.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneDrawLink.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Instancing/LinkedInstancePackets.h"
#include "OloEngine/Renderer/Shadow/ShadowCasterTransform.h"

#include <glm/gtc/matrix_transform.hpp>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u64 kOwner = 0x9940u;

        [[nodiscard]] GPUSceneGeometryKey GeometryKey(u32 submeshIndex)
        {
            return GPUSceneGeometryKey{ .m_VertexBuffer = 101, .m_IndexBuffer = 202, .m_SubmeshIndex = submeshIndex };
        }

        [[nodiscard]] GPUSceneGeometryInput GeometryInput()
        {
            return GPUSceneGeometryInput{ .m_VertexBuffer = RHI::ResourceHandle{ 1, 1 },
                                          .m_IndexBuffer = RHI::ResourceHandle{ 2, 1 },
                                          .m_IndexCount = 36,
                                          .m_VertexCount = 24 };
        }

        [[nodiscard]] GPUSceneInstanceKey InstanceKey(u64 entityId, u32 submeshIndex)
        {
            return GPUSceneInstanceKey{ .m_EntityId = entityId, .m_Geometry = GeometryKey(submeshIndex) };
        }

        // What the renderer does per frame for one entity's submeshes: stage the
        // geometry, stage an instance per submesh at `transform`, commit.
        void ExtractFrame(GPUScene& scene, const glm::vec3& renderOrigin, u64 entityId, u32 submeshCount,
                          const glm::mat4& transform, u64 ownerToken = kOwner)
        {
            scene.BeginExtraction(ownerToken, renderOrigin);
            for (u32 submesh = 0; submesh < submeshCount; ++submesh)
            {
                scene.ExtractGeometry(GeometryKey(submesh), GeometryInput());
                scene.ExtractInstance(InstanceKey(entityId, submesh), GPUSceneInstanceInput{ .m_WorldTransform = transform });
            }
            (void)scene.EndExtraction();
        }

        [[nodiscard]] const GPUSceneInstance* Record(const GPUScene& scene, const GPUSceneInstanceKey& key)
        {
            return scene.GetInstanceRecord(scene.FindInstance(key));
        }

        // Bit-exact, component by component. `!=` would be wrong twice over: it is
        // the float comparison CLAUDE.md forbids, and it reads -0.0f as equal to
        // 0.0f — so a transform lane whose sign flipped would pass a test whose
        // whole point is that decode reproduces the encode BITWISE.
        // Math::BitwiseEqual is the canonical bit-exact predicate (Math.h); it is
        // applied per component rather than to the whole mat4 because the
        // failure message names the lane that moved.
        [[nodiscard]] ::testing::AssertionResult MatricesEqual(const glm::mat4& actual, const glm::mat4& expected)
        {
            for (int column = 0; column < 4; ++column)
            {
                for (int row = 0; row < 4; ++row)
                {
                    if (!Math::BitwiseEqual(actual[column][row], expected[column][row]))
                    {
                        return ::testing::AssertionFailure()
                               << "matrices differ at [" << column << "][" << row << "]: " << actual[column][row]
                               << " vs " << expected[column][row];
                    }
                }
            }
            return ::testing::AssertionSuccess();
        }
    } // namespace

    // The dispatcher uploads the record's transform AS IS, without shifting it
    // again — the record was encoded with this frame's render origin. If decode
    // and MakeModelRelative ever disagree, every migrated mesh moves, so the
    // comparison is bitwise rather than approximate.
    TEST(GPUSceneRasterMigration, DecodedTransformIsExactlyTheRenderRelativeMatrix)
    {
        const glm::vec3 renderOrigin(1024.0f, -64.0f, 4096.0f);
        const glm::mat4 world = glm::translate(glm::mat4(1.0f), glm::vec3(1100.5f, 3.25f, 4000.75f)) *
                                glm::rotate(glm::mat4(1.0f), 0.7f, glm::normalize(glm::vec3(0.3f, 1.0f, -0.2f))) *
                                glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 0.5f, 1.25f));

        GPUScene scene;
        ExtractFrame(scene, renderOrigin, 7, 1, world);

        const GPUSceneInstance* record = Record(scene, InstanceKey(7, 0));
        ASSERT_NE(record, nullptr);
        EXPECT_TRUE(MatricesEqual(DecodeGPUSceneTransform(record->CurrentTransform),
                                  MakeModelRelative(world, renderOrigin)))
            << "the decoded record must be the same render-relative matrix the legacy path uploads; a mismatch "
               "either transposes the mesh or offsets it by the render origin twice";
    }

    // Motion vectors and the future RT consumer must read ONE previous-frame
    // truth. The per-entity cache this migration replaces could not provide it:
    // keyed on entity id and written on every DrawMesh call, a multi-submesh
    // mesh overwrote its own history between submeshes, so submeshes 1..N-1
    // reported zero velocity while submesh 0 reported the real motion. The
    // record is keyed per (entity, geometry, submesh) and does not.
    TEST(GPUSceneRasterMigration, EverySubmeshKeepsItsOwnPreviousTransform)
    {
        const glm::vec3 renderOrigin(0.0f);
        const glm::mat4 first = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f));
        const glm::mat4 second = glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 0.0f, 0.0f));

        GPUScene scene;
        constexpr u32 submeshCount = 3;
        ExtractFrame(scene, renderOrigin, 7, submeshCount, first);
        EXPECT_EQ(scene.GetLastFrameUpdate().m_Stats.m_InstancesWithHistory, 0u);

        // First sight: no history, so the instance starts static and velocity
        // reads zero. A newly spawned mesh must not streak.
        for (u32 submesh = 0; submesh < submeshCount; ++submesh)
        {
            const GPUSceneInstance* record = Record(scene, InstanceKey(7, submesh));
            ASSERT_NE(record, nullptr) << "submesh " << submesh;
            EXPECT_TRUE(MatricesEqual(DecodeGPUSceneTransform(record->PreviousTransform), first)) << "submesh " << submesh;
        }

        ExtractFrame(scene, renderOrigin, 7, submeshCount, second);
        EXPECT_EQ(scene.GetLastFrameUpdate().m_Stats.m_InstancesWithHistory, submeshCount);
        for (u32 submesh = 0; submesh < submeshCount; ++submesh)
        {
            const GPUSceneInstance* record = Record(scene, InstanceKey(7, submesh));
            ASSERT_NE(record, nullptr) << "submesh " << submesh;
            EXPECT_TRUE(MatricesEqual(DecodeGPUSceneTransform(record->CurrentTransform), second)) << "submesh " << submesh;
            EXPECT_TRUE(MatricesEqual(DecodeGPUSceneTransform(record->PreviousTransform), first))
                << "submesh " << submesh
                << " lost its own previous transform — this is the exact defect the per-entity cache had";
        }
    }

    TEST(GPUSceneRasterMigration, ShadowDepthUsesCommittedCurrentPoseAndShiftsOnlyUnlinkedCasters)
    {
        const glm::vec3 origin(100, 8, -200);
        const auto pose = [](f32 x)
        { return glm::translate(glm::mat4(1), glm::vec3(x, 0, 0)); };
        // Deliberately different from both committed poses. Losing the link
        // must change the result, even if a real draw normally agrees.
        const glm::mat4 world = glm::translate(pose(9), origin);
        GPUSceneDrawLink link{};
        link.m_Resolved = true;
        link.m_CurrentTransform = pose(45);
        link.m_PreviousTransform = pose(40);
        EXPECT_TRUE(MatricesEqual(ShadowModelRelative(world, origin, &link), pose(45)));

        link.m_Resolved = false;
        EXPECT_TRUE(MatricesEqual(ShadowModelRelative(world, origin, &link), pose(9)));
        EXPECT_TRUE(MatricesEqual(ShadowModelRelative(world, origin, nullptr), pose(9)));
    }

    TEST(GPUSceneRasterMigration, CullInputsKeepLinkedMotionAndRejectBrokenHistory)
    {
        const glm::vec3 origin(100, 8, -200);
        const auto pose = [](f32 x)
        { return glm::translate(glm::mat4(1), glm::vec3(x, 0, 0)); };
        GPUSceneDrawLink link{};
        link.m_Resolved = true;
        link.m_Instance = { 7, 3 };
        link.m_Material = { 4, 2 };
        link.m_CurrentTransform = pose(45);
        link.m_PreviousTransform = pose(40);
        InstanceData authored;
        authored.StableID = 32;
        authored.EntityID = 10;
        authored.Color = glm::vec4(0.5f);
        authored.Custom = 2.0f;
        authored.LightmapScaleOffset = glm::vec4(0.25f);
        authored.Transform = pose(45);
        authored.Transform[3] += glm::vec4(origin, 0);

        struct WorldInput
        {
        };
        struct RelativeInput
        {
            static void PrepareCullInput() {}
        };
        auto world = authored;
        ResolveCullMember<WorldInput>(world, &link, origin);
        EXPECT_TRUE(MatricesEqual(MakeModelRelative(world.Transform, origin), pose(45)));
        EXPECT_TRUE(MatricesEqual(MakeModelRelative(world.PrevTransform, origin), pose(40)));
        auto relative = authored;
        ResolveCullMember<RelativeInput>(relative, &link, origin);
        EXPECT_TRUE(MatricesEqual(relative.Transform, pose(45)));
        EXPECT_TRUE(MatricesEqual(relative.PrevTransform, pose(40)));
        for (const auto* survivor : { &world, &relative })
        {
            EXPECT_TRUE(Math::BitwiseEqual(survivor->GPUSceneRef, link.Ref()));
            EXPECT_EQ(survivor->StableID, authored.StableID);
            EXPECT_EQ(survivor->EntityID, authored.EntityID);
            EXPECT_FLOAT_EQ(survivor->Custom, authored.Custom);
            EXPECT_TRUE(Math::BitwiseEqual(survivor->Color, authored.Color));
            EXPECT_TRUE(Math::BitwiseEqual(survivor->LightmapScaleOffset, authored.LightmapScaleOffset));
        }

        // Negative control. A stale record cannot supply the five-unit motion.
        link.m_Resolved = false;
        auto broken = authored;
        broken.GPUSceneRef = relative.GPUSceneRef;
        ResolveCullMember<RelativeInput>(broken, &link, origin);
        EXPECT_FALSE(MatricesEqual(MakeModelRelative(broken.PrevTransform, origin), pose(40)));
        EXPECT_TRUE(MatricesEqual(broken.PrevTransform, authored.Transform));
        EXPECT_TRUE(MatricesEqual(broken.Transform, authored.Transform));
        EXPECT_TRUE(Math::BitwiseEqual(broken.GPUSceneRef, glm::uvec4(0)));
    }

    TEST(GPUSceneRasterMigration, ReorderingAndCullingDoNotTransferHistoryBetweenMembers)
    {
        GPUScene scene;
        auto first = InstanceKey(7, 0);
        first.m_InstanceId = 12;
        auto second = first;
        second.m_InstanceId = 42;
        const auto pose = [](f32 x)
        { return glm::translate(glm::mat4(1), glm::vec3(x, 0, 0)); };
        const auto stage = [&](const GPUSceneInstanceKey& key, f32 x)
        { scene.ExtractInstance(key, GPUSceneInstanceInput{ .m_WorldTransform = pose(x) }); };
        scene.BeginExtraction(kOwner, glm::vec3(0));
        scene.ExtractGeometry(GeometryKey(0), GeometryInput());
        stage(first, 102);
        stage(second, 140);
        (void)scene.EndExtraction();

        // Extraction covers even culled members. Replay addresses only the
        // surviving member, now at slot zero, in the new render origin.
        scene.BeginExtraction(kOwner, glm::vec3(100, 0, 0));
        scene.ExtractGeometry(GeometryKey(0), GeometryInput());
        stage(second, 145);
        stage(first, 103);
        (void)scene.EndExtraction();
        const auto* record = Record(scene, second);
        ASSERT_NE(record, nullptr);
        EXPECT_TRUE(MatricesEqual(DecodeGPUSceneTransform(record->CurrentTransform), pose(45)));
        EXPECT_TRUE(MatricesEqual(DecodeGPUSceneTransform(record->PreviousTransform), pose(40)));
    }

    // The link the shader receives is (slot, generation) twice over, and the
    // generation is what makes it safe. An unresolved link must be
    // indistinguishable from "no link", because generation zero is the invalid
    // generation on both sides of the mirror.
    TEST(GPUSceneRasterMigration, UnresolvedLinkIsIndistinguishableFromNoLink)
    {
        GPUSceneDrawLink link;
        EXPECT_FALSE(link.m_Resolved);
        EXPECT_EQ(link.Ref(), glm::uvec4(0u));
        EXPECT_EQ(link.Ref().y, GPUSceneDrawRefUnlinked);
        EXPECT_EQ(link.Ref().w, GPUSceneDrawRefUnlinked);

        // And the same value a default InstanceData carries, so a draw that was
        // never linked reads as unlinked rather than as slot 0 generation 0.
        const InstanceData instance{};
        EXPECT_EQ(instance.GPUSceneRef, link.Ref());
    }

    TEST(GPUSceneRasterMigration, ResolvedLinkCarriesBothSlotAndGeneration)
    {
        GPUScene scene;
        const GPUSceneMaterialKey materialKey{ .m_Owner = 3, .m_Slot = 0, .m_Source = std::to_underlying(GPUSceneMaterialSource::Imported) };
        scene.BeginExtraction(kOwner, glm::vec3(0.0f));
        scene.ExtractGeometry(GeometryKey(0), GeometryInput());
        scene.ExtractMaterial(materialKey, GPUSceneMaterialInput{});
        scene.ExtractInstance(InstanceKey(7, 0), GPUSceneInstanceInput{ .m_Material = materialKey });
        (void)scene.EndExtraction();

        const GPUSceneHandle instance = scene.FindInstance(InstanceKey(7, 0));
        const GPUSceneInstance* record = scene.GetInstanceRecord(instance);
        ASSERT_NE(record, nullptr);

        GPUSceneDrawLink link;
        link.m_Resolved = true;
        link.m_Instance = instance;
        link.m_Material = GPUSceneHandle{ .m_Index = record->MaterialIndex, .m_Generation = record->MaterialGeneration };

        const glm::uvec4 ref = link.Ref();
        EXPECT_EQ(ref.x, instance.m_Index);
        EXPECT_EQ(ref.y, instance.m_Generation);
        EXPECT_NE(ref.y, 0u) << "a live instance must never present the invalid generation";
        EXPECT_EQ(ref.z, scene.FindMaterial(materialKey).m_Index);
        EXPECT_EQ(ref.w, scene.FindMaterial(materialKey).m_Generation);
        EXPECT_NE(ref.w, 0u);

        // What the shader does with the link: the record it lands on must agree
        // with the generation it was handed, or it falls back.
        const GPUSceneMaterial* material = scene.GetMaterialRecord(scene.FindMaterial(materialKey));
        ASSERT_NE(material, nullptr);
        EXPECT_EQ(material->Generation, ref.w);
        EXPECT_TRUE((material->Flags & GPUSceneMaterialFlagActive) != 0u);
    }

    TEST(GPUSceneRasterMigration, VirtualPartsAndCurveRootsHaveIndependentHistory)
    {
        const auto first = GPUSceneRasterGeometry::VirtualTriangles(101, 0, 202);
        const auto second = GPUSceneRasterGeometry::VirtualTriangles(101, 1, 202);
        const auto coat = GPUSceneRasterGeometry::Curves(101, 77, 12, 72, false);
        EXPECT_NE(first.m_Key, GeometryKey(0)); // identical numeric IDs, different domain
        EXPECT_NE(first.m_Key, second.m_Key);
        EXPECT_NE(coat.m_Key, GPUSceneRasterGeometry::Curves(101, 77, 12, 73, false).m_Key);
        EXPECT_NE(coat.m_Key, GPUSceneRasterGeometry::Curves(101, 77, 12, 72, true).m_Key);
        EXPECT_NE(coat.m_Key, GPUSceneRasterGeometry::Curves(101, 78, 12, 72, false).m_Key);

        GPUScene scene;
        const auto stage = [&](const GPUSceneRasterGeometry& geometry, f32 x)
        {
            scene.ExtractGeometry(geometry.m_Key, geometry.m_Input);
            scene.ExtractInstance({ 7, geometry.m_Key }, GPUSceneInstanceInput{
                                                             .m_WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(x, 0, 0)) });
        };
        scene.BeginExtraction(kOwner, glm::vec3(0));
        stage(first, 990);
        stage(second, 991);
        stage(coat, 992);
        (void)scene.EndExtraction();
        scene.BeginExtraction(kOwner, glm::vec3(1000, 0, 0));
        stage(coat, 1002);
        stage(second, 1001);
        stage(first, 1000);
        (void)scene.EndExtraction();

        const auto* part = scene.GetGeometryRecord(scene.FindGeometry(second.m_Key));
        const auto* curves = scene.GetGeometryRecord(scene.FindGeometry(coat.m_Key));
        ASSERT_NE(part, nullptr);
        ASSERT_NE(curves, nullptr);
        EXPECT_NE(part->Flags & GPUSceneGeometryFlagVirtualTriangles, 0u);
        EXPECT_EQ(part->IndexCount, 606u);
        EXPECT_NE(curves->Flags & GPUSceneGeometryFlagCurves, 0u);
        EXPECT_EQ(curves->IndexCount, 12u);
        EXPECT_EQ(curves->VertexCount, 72u);
        EXPECT_EQ(curves->VertexFormat, std::to_underlying(GPUSceneVertexFormat::LinearCurve));

        const auto checkPose = [&](const GPUSceneRasterGeometry& geometry, f32 offset)
        {
            const auto* record = Record(scene, { 7, geometry.m_Key });
            ASSERT_NE(record, nullptr);
            GPUSceneDrawLink link;
            link.m_InstanceKey = { 7, geometry.m_Key };
            link.m_Resolved = true;
            link.m_CurrentTransform = DecodeGPUSceneTransform(record->CurrentTransform);
            link.m_PreviousTransform = DecodeGPUSceneTransform(record->PreviousTransform);
            GPUSceneRasterPose pose;
            ASSERT_TRUE(ReadGPUSceneRasterPose(&link, geometry.m_Key.m_Kind, glm::vec3(5, 0, 0), pose));
            EXPECT_FLOAT_EQ(pose.Current[3].x, offset + 5.0f);
            EXPECT_FLOAT_EQ(pose.Previous[3].x, offset - 5.0f);
            EXPECT_FALSE(ReadGPUSceneRasterPose(&link, GPUSceneGeometryKind::IndexedMesh, glm::vec3(0), pose));
            // Negative control. A dead link still has the last decoded
            // matrices in it, but neither lane may be consumed.
            link.m_Resolved = false;
            EXPECT_FALSE(ReadGPUSceneRasterPose(&link, geometry.m_Key.m_Kind, glm::vec3(0), pose));
            EXPECT_FALSE(ReadGPUSceneRasterPose(nullptr, geometry.m_Key.m_Kind, glm::vec3(0), pose));
        };
        checkPose(first, 0);
        checkPose(second, 1);
        checkPose(coat, 2);
    }

    // Lifecycle. A scene reload tombstones every record; a link taken before it
    // must not resolve afterwards, and must not resolve to a RECYCLED slot
    // either — that is the difference between "stale binding" and "wrong mesh".
    TEST(GPUSceneRasterMigration, SceneReloadLeavesNoResolvableLink)
    {
        GPUScene scene;
        ExtractFrame(scene, glm::vec3(0.0f), 7, 1, glm::mat4(1.0f));

        const GPUSceneHandle before = scene.FindInstance(InstanceKey(7, 0));
        ASSERT_TRUE(before.IsValid());
        ASSERT_NE(scene.GetInstanceRecord(before), nullptr);

        scene.Reset();
        EXPECT_FALSE(scene.FindInstance(InstanceKey(7, 0)).IsValid())
            << "a link taken before a reload must not resolve afterwards";
        EXPECT_FALSE(scene.IsInstanceHandleLive(before));
        EXPECT_EQ(scene.GetInstanceRecord(before), nullptr);

        // Re-extraction after the reload gives the same key a DIFFERENT handle:
        // the retired slot cannot be recycled for RetirementFrameCount frames,
        // so the replacement appends elsewhere. Either half of the handle may
        // move — what matters is that the pre-reload handle is not the one the
        // key now owns, and is still dead.
        ExtractFrame(scene, glm::vec3(0.0f), 7, 1, glm::mat4(1.0f));
        const GPUSceneHandle after = scene.FindInstance(InstanceKey(7, 0));
        ASSERT_TRUE(after.IsValid());
        EXPECT_NE(after, before);
        EXPECT_FALSE(scene.IsInstanceHandleLive(before));
    }

    // A backend switch changes the owner token, which resets every kind at once
    // for the same reason a reload does: every RHI handle and heap offset in
    // the records belongs to the old device.
    TEST(GPUSceneRasterMigration, BackendSwitchInvalidatesLinksTakenOnTheOldDevice)
    {
        GPUScene scene;
        ExtractFrame(scene, glm::vec3(0.0f), 7, 2, glm::mat4(1.0f), 0xAAAAu);
        const GPUSceneHandle before = scene.FindInstance(InstanceKey(7, 0));
        ASSERT_TRUE(before.IsValid());

        ExtractFrame(scene, glm::vec3(0.0f), 7, 2, glm::mat4(1.0f), 0xBBBBu);
        EXPECT_FALSE(scene.IsInstanceHandleLive(before))
            << "a handle from the previous device must not become live again just because the same key came back";

        const GPUSceneHandle after = scene.FindInstance(InstanceKey(7, 0));
        ASSERT_TRUE(after.IsValid());
        EXPECT_NE(after, before);

        // And the freshly extracted instance starts static: the history from
        // the old device is not carried across the switch, so nothing streaks
        // on the first frame of the new backend.
        const GPUSceneInstance* record = scene.GetInstanceRecord(after);
        ASSERT_NE(record, nullptr);
        EXPECT_TRUE(MatricesEqual(DecodeGPUSceneTransform(record->PreviousTransform),
                                  DecodeGPUSceneTransform(record->CurrentTransform)));
    }
} // namespace OloEngine::Tests
