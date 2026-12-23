// OLO_TEST_LAYER: L2
#include "OloEnginePCH.h"
#include "RendererAttachedTest.h"

#include "../CrowdStoreFixtures.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Crowd/CrowdCull.h"
#include "OloEngine/Renderer/Crowd/CrowdGeometry.h"
#include "OloEngine/Renderer/Crowd/CrowdPoseStore.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    using namespace CrowdFixtures;

    namespace
    {
        // Twins of the structs in tests/ShaderUnit_CrowdPoseStore.comp.
        struct Case
        {
            glm::uvec4 Pose{ 0u };
            glm::uvec4 Vertex{ 0u };
            glm::vec4 RestPosition{ 0.0f };
            glm::vec4 RestNormal{ 0.0f };
            glm::ivec4 BoneIDs{ 0 };
            glm::vec4 BoneWeights{ 0.0f };
        };
        static_assert(sizeof(Case) == 96);
        struct Result
        {
            glm::vec4 Position{ 0.0f };
            glm::vec4 Normal{ 0.0f };
            glm::vec4 PrevPosition{ 0.0f };
        };
        static_assert(sizeof(Result) == 48);

        // One clip in the store, as bones and as a body's posed vertices.
        struct StoredClip
        {
            CrowdClip Clip;
            u32 Bones = 0;
            u32 Table = 0;
            u32 Stride = 0;
        };

        // One sample of a clip: `t` of the way from `Frame` to the next, read
        // from the bones or from the table.
        struct Sample
        {
            const StoredClip& Source;
            u32 Frame = 0;
            u32 Weight = 0; // of 65535
            bool Vertices = false;

            [[nodiscard]] u32 Address() const
            {
                if (Vertices)
                    return (Source.Table + Frame * Source.Stride + 1u) | CrowdStoreLayout::kStoreAddress | CrowdStoreLayout::kVertexAddress;
                return (Source.Bones + Frame * CrowdStoreLayout::BoneRecords(Source.Clip.BoneCount) + 1u) | CrowdStoreLayout::kStoreAddress;
            }
            [[nodiscard]] SkinnedVertex Expected(const MeshSource& body, u32 vertex) const
            {
                return SkinFromBones(body, vertex, Source.Clip, Frame, static_cast<f32>(Weight) / 65535.0f);
            }
        };

        class CrowdStoreShaderTest : public RendererAttachedTest
        {
          protected:
            bool RunsInVulkanProcess() const override
            {
                return true;
            }

            void BuildScene() override
            {
                EnableRendering(64, 64);
                auto camera = GetScene().CreateEntity("Camera");
                camera.AddComponent<CameraComponent>().Primary = true;
            }

            // The records in front stand for a member list. A decoder that
            // counts from the wrong place reads numbers that fit no body.
            TArray<InstanceData> Records;
            void SetUp() override
            {
                RendererAttachedTest::SetUp();
                InstanceData elsewhere;
                elsewhere.Transform = elsewhere.Normal = elsewhere.PrevTransform = glm::mat4(1.0e6f);
                Records.Init(elsewhere, 3);
            }

            StoredClip Store(const MeshSource& body, const CrowdClip& clip)
            {
                StoredClip stored{ .Clip = clip };
                stored.Bones = static_cast<u32>(Records.Num());
                const u32 stride = CrowdStoreLayout::BoneRecords(clip.BoneCount);
                Records.SetNum(Records.Num() + static_cast<i32>(clip.FrameCount * stride));
                for (u32 frame = 0; frame < clip.FrameCount; ++frame)
                    for (u32 bone = 0; bone < clip.BoneCount; ++bone)
                        PackCrowdBone(Records[static_cast<i32>(stored.Bones + frame * stride + bone / CrowdStoreLayout::kBonesPerRecord)],
                                      bone % CrowdStoreLayout::kBonesPerRecord, clip.Bone(frame, bone));
                const auto table = BakeCrowdStoredVertices(body, clip);
                EXPECT_FALSE(table.Records.IsEmpty());
                stored.Table = static_cast<u32>(Records.Num());
                stored.Stride = table.Stride;
                Records.Append(table.Records.GetData(), table.Records.Num());
                return stored;
            }

            [[nodiscard]] static Case MakeCase(const MeshSource& body, u32 vertex, const Sample& now, const Sample& before)
            {
                const auto& rest = body.GetVertices()[static_cast<i32>(vertex)];
                const auto& influence = body.GetBoneInfluences()[static_cast<i32>(vertex)];
                Case out;
                out.Pose = { now.Address(), before.Address(), now.Weight | (before.Weight << 16u), now.Source.Clip.BoneCount };
                out.Vertex.x = vertex;
                out.RestPosition = glm::vec4(rest.Position, 0.0f);
                out.RestNormal = glm::vec4(rest.Normal, 0.0f);
                for (i32 lane = 0; lane < 4; ++lane)
                {
                    out.BoneIDs[lane] = static_cast<i32>(influence.m_BoneIDs[lane]);
                    out.BoneWeights[lane] = influence.m_Weights[lane];
                }
                return out;
            }

            void Decode(const std::vector<Case>& cases, std::vector<Result>& results)
            {
                results.assign(cases.size(), {});
                Ref<StorageBuffer> store, in, out;
                bool ran = false;
                RunFrames(1);
                RunInFrame([&]
                           {
                    const auto shader = ComputeShader::Create("assets/shaders/tests/ShaderUnit_CrowdPoseStore.comp");
                    ASSERT_TRUE(shader && shader->IsValid());
                    const auto make = [](const void* data, u64 bytes)
                    {
                        // GPU-written or read by address, as the crowd's own buffers.
                        auto buffer = StorageBuffer::Create(static_cast<u32>(bytes), StorageBuffer::kNoBinding, StorageBufferUsage::DynamicCopy);
                        EXPECT_TRUE(RenderCommand::TryUploadBufferSubData(buffer->GetRHIHandle(), 0u, bytes, data));
                        return buffer;
                    };
                    store = make(Records.GetData(), static_cast<u64>(Records.Num()) * sizeof(InstanceData));
                    in = make(cases.data(), cases.size() * sizeof(Case));
                    out = make(results.data(), results.size() * sizeof(Result));
                    RenderCommand::BindStorageBuffer(ShaderBindingLayout::SSBO_INSTANCE_DATA, store->GetRHIHandle());
                    RenderCommand::BindStorageBuffer(25u, in->GetRHIHandle());
                    RenderCommand::BindStorageBuffer(26u, out->GetRHIHandle());
                    shader->Bind();
                    RenderCommand::DispatchCompute(static_cast<u32>(cases.size()), 1u, 1u);
                    RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::BufferUpdate);
                    ran = true; });
                ASSERT_TRUE(ran);
                RenderCommand::ReadBufferSubData(out->GetRHIHandle(), 0u, results.size() * sizeof(Result), results.data());
            }
        };
    } // namespace

    // Every pairing of the two layouts, over two clips: a guest that starts a
    // clip can have the vertices of one and only the bones of the other. Read as
    // the wrong layout, packed words are matrices of any size.
    TEST_F(CrowdStoreShaderTest, BothPosesDecodeFromEitherLayout)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto body = MakeTwoPartBody();
        CrowdPoseStore poses;
        const i32 first = poses.Acquire(*MakeChain(), MakeSwing(0.5f, 1.2f));
        const i32 second = poses.Acquire(*MakeChain(), MakeSwing(0.75f, 0.5f));
        ASSERT_NE(first, CrowdPoseStore::kNone);
        ASSERT_NE(second, CrowdPoseStore::kNone);
        const StoredClip a = Store(*body, poses[first].Coarse), b = Store(*body, poses[second].Coarse);

        std::vector<Case> cases;
        std::vector<SkinnedVertex> now, before;
        for (const bool nowVertices : { false, true })
            for (const bool beforeVertices : { false, true })
                for (const auto& [frame, weight] : { std::pair{ 2u, 0x9999u }, std::pair{ CrowdCoarseIntervals, 0u } }) // between two samples, and the held end
                    for (u32 vertex = 0; vertex < 40u; ++vertex)
                    {
                        const Sample current{ a, frame, weight, nowVertices };
                        const Sample previous{ b, 5u, 0x3000u, beforeVertices };
                        cases.push_back(MakeCase(*body, vertex, current, previous));
                        now.push_back(current.Expected(*body, vertex));
                        before.push_back(previous.Expected(*body, vertex));
                    }
        std::vector<Result> results;
        ASSERT_NO_FATAL_FAILURE(Decode(cases, results));
        f32 largestMove = 0.0f;
        for (sizet i = 0; i < cases.size(); ++i)
        {
            SCOPED_TRACE(::testing::Message() << "vertex " << cases[i].Vertex.x << (cases[i].Pose.x & CrowdStoreLayout::kVertexAddress ? " now vertices" : " now bones")
                                              << (cases[i].Pose.y & CrowdStoreLayout::kVertexAddress ? ", before vertices" : ", before bones"));
            EXPECT_LT(glm::distance(glm::vec3(results[i].Position), now[i].Position), 0.0001f);
            EXPECT_LT(glm::distance(glm::vec3(results[i].PrevPosition), before[i].Position), 0.0001f);
            EXPECT_NEAR(results[i].Position.w, 1.0f, 1.0e-5f);
            EXPECT_NEAR(results[i].PrevPosition.w, 1.0f, 1.0e-5f);
            EXPECT_LT(DegreesBetween(glm::vec3(results[i].Normal), now[i].Normal), 1.0f);
            EXPECT_LT(glm::distance(glm::vec3(results[i].Normal), now[i].Normal), 0.01f);
            largestMove = std::max(largestMove, glm::distance(now[i].Position, before[i].Position));
        }
        EXPECT_GT(largestMove, 0.1f) << "the two poses are the same, so a swapped address would pass";
    }

    // The normal between two samples whose lengths differ: see
    // CrowdPoseStore.AnInterpolatedNormalPointsWhereTheBonesPointIt.
    TEST_F(CrowdStoreShaderTest, ANormalBetweenTwoSamplesKeepsTheBonesDirection)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto body = MakeFoldedBody();
        const StoredClip fold = Store(*body, MakeFold());
        std::vector<Case> cases;
        std::vector<SkinnedVertex> expected;
        for (const u32 weight : { 0u, 0x4000u, 0x8000u, 0xc000u })
            for (const bool vertices : { false, true })
            {
                const Sample sample{ fold, 0u, weight, vertices };
                cases.push_back(MakeCase(*body, 1u, sample, sample));
                expected.push_back(sample.Expected(*body, 1u));
            }
        std::vector<Result> results;
        ASSERT_NO_FATAL_FAILURE(Decode(cases, results));
        for (sizet i = 0; i < cases.size(); ++i)
            EXPECT_LT(DegreesBetween(glm::vec3(results[i].Normal), expected[i].Normal), 1.0f) << "weight " << (cases[i].Pose.z & 0xffffu) << (i % 2u != 0u ? " vertices" : " bones");
    }
} // namespace OloEngine::Tests
