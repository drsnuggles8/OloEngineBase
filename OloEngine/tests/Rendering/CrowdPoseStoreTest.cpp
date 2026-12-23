// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"

#include "CrowdStoreFixtures.h"
#include "OloEngine/Animation/AnimationSystem.h"
#include "OloEngine/Renderer/Crowd/CrowdCull.h"
#include "OloEngine/Renderer/Crowd/CrowdGeometry.h"
#include "OloEngine/Renderer/Crowd/CrowdPoseStore.h"
#include "OloEngine/Renderer/Crowd/CrowdStoreBuffer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <random>
#include <set>
#include <string>

namespace OloEngine::Tests
{
    using namespace CrowdFixtures;

    namespace
    {
        void ExpectNear(const glm::mat4& a, const glm::mat4& b, f32 tolerance, const std::string& what)
        {
            for (i32 column = 0; column < 4; ++column)
                for (i32 row = 0; row < 4; ++row)
                    EXPECT_NEAR(a[column][row], b[column][row], tolerance) << what << " column " << column << " row " << row;
        }

        // One vertex of one frame of a table, read as OloCrowdStoreVertexAt does.
        CrowdPosedVertex ReadTable(const CrowdStoredVertices& table, u32 frame, u32 vertex)
        {
            const InstanceData& header = table.Records[static_cast<i32>(frame * table.Stride)];
            const InstanceData& record = table.Records[static_cast<i32>(frame * table.Stride + 1u + vertex / CrowdStoreLayout::kVerticesPerRecord)];
            const auto column = static_cast<i32>(vertex % CrowdStoreLayout::kVerticesPerRecord / 4u);
            const auto component = static_cast<i32>(vertex % 4u);
            const std::array<u32, 3> words{ std::bit_cast<u32>(record.Transform[column][component]), std::bit_cast<u32>(record.Normal[column][component]),
                                            std::bit_cast<u32>(record.PrevTransform[column][component]) };
            const CrowdPosedVertex unit = UnpackCrowdVertex(words, { glm::vec3(0.0f), glm::vec3(524287.0f), 511.0f }); // steps of one
            return { glm::vec3(header.Color) + unit.Position * glm::vec3(header.LightmapScaleOffset), unit.Normal * header.LightmapScaleOffset.w };
        }
    } // namespace

    // Row 1 of docs/analysis/crowd-clip-store-1748.md: the store holds the
    // engine's own skinning matrices, in the full clip and in the coarse frames.
    TEST(CrowdPoseStore, EveryBoneIsTheSkeletonsFinalMatrixAtItsFrame)
    {
        const auto rig = MakeChain();
        const auto clip = MakeSwing();
        CrowdPoseStore store;
        const i32 index = store.Acquire(*rig, clip);
        ASSERT_NE(index, CrowdPoseStore::kNone);
        const CrowdStoredClip& stored = store[index];
        ASSERT_EQ(stored.FrameCount, 31u); // half a second at sixty a second, both ends
        ASSERT_EQ(stored.BoneCount, 5u);
        ASSERT_EQ(stored.Records.Num(), static_cast<i32>((31u + CrowdCoarseIntervals + 1u) * CrowdStoreLayout::BoneRecords(5u)));

        auto actor = rig->Instantiate();
        AnimationStateComponent state(clip);
        state.m_Loop = false;
        for (const u32 frame : { 0u, 7u, 15u, 29u, 30u })
        {
            state.m_CurrentTime = clip->Duration * static_cast<f32>(frame) / 30.0f;
            Animation::AnimationSystem::Update(state, *actor, 0.0f);
            for (u32 bone = 0; bone < 5u; ++bone)
                ExpectNear(stored.Bone(frame, bone), actor->m_FinalBoneMatrices[bone], 1e-6f, "frame " + std::to_string(frame) + " bone " + std::to_string(bone));
        }
        // The coarse frames follow the full ones: both ends are exact samples.
        for (u32 bone = 0; bone < 5u; ++bone)
        {
            ExpectNear(stored.Bone(31u, bone), stored.Bone(0u, bone), 0.0f, "first coarse frame");
            ExpectNear(stored.Bone(31u + CrowdCoarseIntervals, bone), stored.Bone(30u, bone), 0.0f, "last coarse frame");
            ExpectNear(stored.Bone(31u + 3u, bone), stored.Coarse.Bone(3u, bone), 0.0f, "a coarse frame between");
        }
    }

    // A body brings its own copies of the rig and the clips. The store keeps one
    // clip for all of them, and not for one that poses differently.
    TEST(CrowdPoseStore, BodiesWithTheSameRigAndClipShareOneEntry)
    {
        CrowdPoseStore store;
        const i32 first = store.Acquire(*MakeChain(), MakeSwing());
        ASSERT_NE(first, CrowdPoseStore::kNone);
        EXPECT_EQ(store.Acquire(*MakeChain(), MakeSwing()), first);
        EXPECT_EQ(store.Num(), 1u);
        const i32 longer = store.Acquire(*MakeChain(), MakeSwing(0.75f));
        const i32 wider = store.Acquire(*MakeChain(), MakeSwing(0.5f, 0.801f)); // the same frames, a hair further
        const i32 taller = store.Acquire(*MakeChain(0.41f), MakeSwing());       // another bind pose
        EXPECT_EQ((std::set<i32>{ first, longer, wider, taller }.size()), 4u);
        EXPECT_EQ(store.Num(), 4u);

        // The last reference empties the entry and names its place on the GPU.
        store[first].Offset = 96u;
        EXPECT_FALSE(store.Release(first).has_value());
        const auto range = store.Release(first);
        ASSERT_TRUE(range.has_value());
        EXPECT_EQ(range->First, 96u);
        EXPECT_EQ(range->Count, (31u + CrowdCoarseIntervals + 1u) * 2u);
        EXPECT_EQ(store.Num(), 3u);
        EXPECT_FALSE(store.Release(first).has_value()) << "released more often than acquired";
        EXPECT_EQ(store.Acquire(*MakeChain(), MakeSwing()), first) << "the empty entry is used again";
        EXPECT_FALSE(store[first].Offset.has_value());
    }

    TEST(CrowdPoseStore, RejectsAClipItCannotHold)
    {
        CrowdPoseStore store;
        auto endless = MakeSwing();
        endless->Duration = std::numeric_limits<f32>::max();
        EXPECT_EQ(store.Acquire(*MakeChain(), endless), CrowdPoseStore::kNone);
        // A projective bind pose: the fourth row is not zero, zero, zero, one.
        auto projective = MakeChain();
        projective->m_InverseBindPoses[2][0][3] = 0.5f;
        EXPECT_EQ(store.Acquire(*projective, MakeSwing()), CrowdPoseStore::kNone);
        EXPECT_EQ(store.Num(), 0u);
    }

    // The words travel through float lanes. Any of them that were a denormal or
    // a NaN could be flushed or changed on the way.
    TEST(CrowdPoseStore, PackedVerticesAreNormalFloatsAndKeepAMillimetreAndADegree)
    {
        std::mt19937 random(1928);
        std::uniform_real_distribution<f32> unit(-1.0f, 1.0f);
        const CrowdVertexBound bound{ { -1.5f, -0.2f, -1.1f }, { 3.0f, 2.6f, 2.2f }, 3.0f };
        f32 worstPosition = 0.0f, worstNormal = 0.0f, worstAngle = 0.0f;
        const auto check = [&](const CrowdPosedVertex& vertex)
        {
            const auto words = PackCrowdVertex(vertex, bound);
            for (const u32 word : words)
                ASSERT_TRUE(std::isnormal(std::bit_cast<f32>(word))) << std::hex << word;
            const auto back = UnpackCrowdVertex(words, bound);
            worstPosition = std::max(worstPosition, glm::distance(back.Position, vertex.Position));
            worstNormal = std::max(worstNormal, glm::distance(back.Normal, vertex.Normal));
            if (glm::length(vertex.Normal) >= bound.NormalReach)
                worstAngle = std::max(worstAngle, DegreesBetween(back.Normal, vertex.Normal));
        };
        for (u32 i = 0; i < 20000u; ++i)
        {
            const glm::vec3 fraction = 0.5f + 0.5f * glm::vec3(unit(random), unit(random), unit(random));
            const glm::vec3 normal(unit(random), unit(random), unit(random));
            ASSERT_NO_FATAL_FAILURE(check({ bound.Min + fraction * bound.Extent, normal * bound.NormalReach }));
        }
        for (const f32 corner : { 0.0f, 1.0f })
            for (const f32 z : { -3.0f, 0.0f, 3.0f })
            {
                ASSERT_NO_FATAL_FAILURE(check({ bound.Min + corner * bound.Extent, { 0.0f, 0.0f, z } }));
                // Zero and both ends are exact.
                EXPECT_NEAR(UnpackCrowdVertex(PackCrowdVertex({ bound.Min, { 0.0f, z, -z } }, bound), bound).Normal.y, z, 1.0e-6f);
            }
        EXPECT_LT(worstPosition, 0.00001f) << "19 bits an axis are 6 micrometres of three metres";
        EXPECT_LT(worstNormal, 0.0051f) << "half a step of 3/511 on each of three axes";
        EXPECT_LT(worstAngle, 0.1f) << "degrees, for a normal of full length";
    }

    // Two samples of a normal have to keep their lengths, or their interpolation
    // points elsewhere than that of the bones, and the shading of a guest jumps
    // when its table is pushed out.
    TEST(CrowdPoseStore, AnInterpolatedNormalPointsWhereTheBonesPointIt)
    {
        const auto body = MakeFoldedBody();
        const CrowdClip fold = MakeFold();
        const auto table = BakeCrowdStoredVertices(*body, fold);
        ASSERT_FALSE(table.Records.IsEmpty());
        const auto first = ReadTable(table, 0u, 1u), last = ReadTable(table, 1u, 1u);
        EXPECT_NEAR(glm::length(first.Normal), 1.0f, 0.002f);
        EXPECT_NEAR(glm::length(last.Normal), 0.5f, 0.002f);
        for (const f32 t : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f })
        {
            const auto bones = SkinFromBones(*body, 1u, fold, 0u, t);
            const glm::vec3 normal = first.Normal + (last.Normal - first.Normal) * t;
            EXPECT_LT(DegreesBetween(normal, bones.Normal), 1.0f) << "t " << t;
            EXPECT_LT(glm::distance(first.Position + (last.Position - first.Position) * t, bones.Position), 0.001f) << "t " << t;
        }
        // The case is one that directions alone get wrong by 18 degrees.
        const auto half = SkinFromBones(*body, 1u, fold, 0u, 0.5f);
        EXPECT_GT(DegreesBetween(glm::normalize(first.Normal) + glm::normalize(last.Normal), half.Normal), 15.0f);
    }

    // The table against the bones at every interval of a real clip, between the
    // samples too: that is what a guest shows when its table goes.
    TEST(CrowdPoseStore, AVertexTableInterpolatesLikeTheBones)
    {
        const auto body = MakeTwoPartBody();
        CrowdPoseStore store;
        const i32 index = store.Acquire(*MakeChain(), MakeSwing(0.5f, 1.4f));
        ASSERT_NE(index, CrowdPoseStore::kNone);
        const CrowdClip& coarse = store[index].Coarse;
        const auto table = BakeCrowdStoredVertices(*body, coarse);
        ASSERT_FALSE(table.Records.IsEmpty());
        f32 worstAngle = 0.0f, worstPosition = 0.0f;
        for (u32 frame = 0; frame + 1u < coarse.FrameCount; ++frame)
            for (u32 v = 0; v < 40u; ++v)
                for (const f32 t : { 0.3f, 0.5f, 0.8f })
                {
                    const auto bones = SkinFromBones(*body, v, coarse, frame, t);
                    const auto a = ReadTable(table, frame, v), b = ReadTable(table, frame + 1u, v);
                    worstPosition = std::max(worstPosition, glm::distance(a.Position + (b.Position - a.Position) * t, bones.Position));
                    worstAngle = std::max(worstAngle, DegreesBetween(a.Normal + (b.Normal - a.Normal) * t, bones.Normal));
                }
        EXPECT_LT(worstPosition, 0.001f);
        EXPECT_LT(worstAngle, 1.0f);
    }

    // A member's phase picks one of a clip's eighteen ray proxies. One missing
    // pose used to go unnoticed when the first was there.
    TEST(CrowdPoseStore, RayProxiesOfAClipAreAllThereOrNone)
    {
        const auto body = MakeTwoPartBody();
        CrowdPoseStore store;
        const i32 index = store.Acquire(*MakeChain(), MakeSwing());
        ASSERT_NE(index, CrowdPoseStore::kNone);
        CrowdClip coarse = store[index].Coarse;
        const auto proxies = BakeCrowdProxies(body, body, coarse);
        ASSERT_EQ(proxies.Num(), static_cast<i32>(CrowdProxyCount));
        for (const auto& proxy : proxies)
            EXPECT_TRUE(proxy);
        coarse.Atlas[static_cast<i32>(5u * coarse.RecordsPerFrame())].Transform[3].x = std::numeric_limits<f32>::infinity();
        EXPECT_TRUE(BakeCrowdProxy(body, coarse, 0u)) << "the first pose is fine, which is the point";
        EXPECT_FALSE(BakeCrowdProxy(body, coarse, 5u));
        EXPECT_TRUE(BakeCrowdProxies(body, body, coarse).IsEmpty());
    }

    // Row 2: the table against the skinning it replaces, for every vertex and
    // frame, indexed by the draw's absolute vertex across submeshes.
    TEST(CrowdPoseStore, AVertexTableHoldsTheSkinnedVerticesOfEverySubmesh)
    {
        auto body = MakeTwoPartBody();
        CrowdPoseStore store;
        const i32 index = store.Acquire(*MakeChain(), MakeSwing());
        ASSERT_NE(index, CrowdPoseStore::kNone);
        const CrowdClip& coarse = store[index].Coarse;
        const auto table = BakeCrowdStoredVertices(*body, coarse);
        ASSERT_EQ(table.Stride, 1u + 3u); // forty vertices, sixteen a record
        ASSERT_EQ(table.Records.Num(), static_cast<i32>(coarse.FrameCount * table.Stride));
        for (u32 frame = 0; frame < coarse.FrameCount; ++frame)
        {
            EXPECT_EQ(table.Records[static_cast<i32>(frame * table.Stride)].CrowdPose.x, table.Stride);
            for (u32 v = 0; v < 40u; ++v)
            {
                const auto& vertex = body->GetVertices()[static_cast<i32>(v)];
                const auto& influence = body->GetBoneInfluences()[static_cast<i32>(v)];
                glm::mat4 skin(0.0f);
                for (u32 lane = 0; lane < 2u; ++lane)
                    skin += coarse.Bone(frame, influence.m_BoneIDs[lane]) * influence.m_Weights[lane];
                const auto stored = ReadTable(table, frame, v);
                EXPECT_LT(glm::distance(stored.Position, glm::vec3(skin * glm::vec4(vertex.Position, 1.0f))), 0.001f) << "frame " << frame << " vertex " << v;
                EXPECT_LT(DegreesBetween(stored.Normal, glm::mat3(skin) * vertex.Normal), 1.0f) << "frame " << frame << " vertex " << v;
            }
        }
        // Weights that do not sum to one put a w other than one into the
        // position, which the table has no room for.
        body->GetBoneInfluences()[7].m_Weights[0] = 0.5f;
        EXPECT_TRUE(BakeCrowdStoredVertices(*body, coarse).Records.IsEmpty());
    }

    TEST(CrowdPoseStore, CompactMidGeometryDrawsTheSameTrianglesWithFewerVertices)
    {
        // A flat grid per part, which the simplifier reduces.
        constexpr u32 cells = 12;
        TArray<Vertex> vertices;
        TArray<BoneInfluence> weights;
        TArray<u32> indices;
        TArray<Submesh> parts;
        for (u32 p = 0; p < 2u; ++p)
        {
            Submesh part;
            part.m_BaseVertex = static_cast<u32>(vertices.Num());
            part.m_BaseIndex = static_cast<u32>(indices.Num());
            for (u32 y = 0; y <= cells; ++y)
                for (u32 x = 0; x <= cells; ++x)
                {
                    vertices.Emplace(glm::vec3(x + p * 20u, y, 0), glm::vec3(0, 0, 1), glm::vec2(x, y) / static_cast<f32>(cells));
                    BoneInfluence weight;
                    weight.SetBoneData(0, p, 1.0f);
                    weights.Add(weight);
                    if (x < cells && y < cells)
                    {
                        const u32 i = part.m_BaseVertex + y * (cells + 1u) + x;
                        for (const u32 corner : { i, i + 1u, i + cells + 1u, i + cells + 1u, i + 1u, i + cells + 2u })
                            indices.Add(corner);
                    }
                }
            part.m_VertexCount = static_cast<u32>(vertices.Num()) - part.m_BaseVertex;
            part.m_IndexCount = static_cast<u32>(indices.Num()) - part.m_BaseIndex;
            parts.Add(part);
        }
        auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
        source->GetBoneInfluences() = MoveTemp(weights);
        source->SetSubmeshes(parts);

        const auto whole = MakeCrowdMidGeometry(source);
        const auto compact = MakeCrowdMidGeometry(source, true);
        ASSERT_NE(whole, source);
        ASSERT_NE(compact, source);
        EXPECT_EQ(whole->GetVertices().Num(), source->GetVertices().Num());
        ASSERT_EQ(compact->GetIndices().Num(), whole->GetIndices().Num());
        ASSERT_EQ(compact->GetBoneInfluences().Num(), compact->GetVertices().Num());
        std::set<u32> named;
        for (i32 i = 0; i < compact->GetIndices().Num(); ++i)
        {
            const u32 index = compact->GetIndices()[i];
            named.insert(index);
            const auto& a = compact->GetVertices()[static_cast<i32>(index)];
            const auto& b = whole->GetVertices()[static_cast<i32>(whole->GetIndices()[i])];
            EXPECT_LT(glm::distance(a.Position, b.Position), 1e-6f) << "index " << i;
            EXPECT_LT(glm::distance(a.TexCoord, b.TexCoord), 1e-6f) << "index " << i;
            EXPECT_EQ(compact->GetBoneInfluences()[static_cast<i32>(index)].m_BoneIDs[0], a.Position.x >= 20.0f ? 1u : 0u);
        }
        EXPECT_EQ(static_cast<i32>(named.size()), compact->GetVertices().Num()) << "a vertex no triangle names";
        EXPECT_LT(compact->GetVertices().Num() * 2, source->GetVertices().Num());
        for (const Submesh& part : compact->GetSubmeshes())
            for (u32 i = 0; i < part.m_IndexCount; ++i)
            {
                const u32 index = compact->GetIndices()[static_cast<i32>(part.m_BaseIndex + i)];
                EXPECT_TRUE(index >= part.m_BaseVertex && index < part.m_BaseVertex + part.m_VertexCount);
            }
    }

    // The ranges behind the store's poses and tables.
    TEST(CrowdPoseStore, RecordRangesReuseWhatIsFreedAndMergeNeighbours)
    {
        CrowdRecordRanges ranges;
        EXPECT_FALSE(ranges.Allocate(1).has_value());
        ranges.Grow(100);
        const auto a = ranges.Allocate(40), b = ranges.Allocate(30), c = ranges.Allocate(30);
        ASSERT_TRUE(a && b && c);
        EXPECT_EQ((std::array<u32, 3>{ *a, *b, *c }), (std::array<u32, 3>{ 0u, 40u, 70u }));
        EXPECT_FALSE(ranges.Fits(1));
        EXPECT_EQ(ranges.End(), 100u);

        ranges.Free(*a, 40);
        ranges.Free(*c, 30);
        EXPECT_EQ(ranges.Used(), 30u);
        EXPECT_EQ(ranges.End(), 70u);
        EXPECT_FALSE(ranges.Fits(41)) << "two free ranges with one in use between them";
        ranges.Free(*b, 30); // joins both neighbours
        EXPECT_TRUE(ranges.Fits(100));
        EXPECT_EQ(ranges.End(), 0u);

        ASSERT_TRUE(ranges.Allocate(90));
        ranges.Grow(150); // the new end joins the free tail
        EXPECT_TRUE(ranges.Fits(60));
        const auto tail = ranges.Allocate(60);
        ASSERT_TRUE(tail);
        EXPECT_EQ(*tail, 90u);
        ranges.Grow(200); // and starts a range of its own behind one in use
        EXPECT_TRUE(ranges.Fits(50));
        EXPECT_FALSE(ranges.Fits(51));
    }
} // namespace OloEngine::Tests
