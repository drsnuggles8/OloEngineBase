// OLO_TEST_LAYER: L4
#include "OloEnginePCH.h"
#include "RendererAttachedTest.h"

#include "OloEngine/Renderer/Crowd/CrowdBodyCull.h"
#include "OloEngine/Renderer/Crowd/CrowdPoseStore.h"
#include "OloEngine/Renderer/Crowd/CrowdShadowCaster.h"
#include "OloEngine/Renderer/Crowd/CrowdStoreBuffer.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <algorithm>
#include <array>
#include <functional>
#include <glm/gtc/matrix_transform.hpp>
#include <optional>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kFull = 17;           // frames of a test clip
        constexpr u32 kFrames = kFull + 9u; // and its coarse ones
        constexpr u32 kTags = 0xc0000000u;  // of a pose address
        constexpr glm::vec4 kSphere{ 0.0f, 0.0f, 0.0f, 1.0f };

        InstanceData Placed(u64 id, f32 scale, f32 depth, f32 phase, i32 clip = -1)
        {
            InstanceData row;
            row.StableID = id;
            row.Custom = phase;
            row.Transform = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -depth)), glm::vec3(scale));
            row.PrevTransform = row.Transform;
            row.SetCrowdClipIndex(clip);
            return row;
        }

        // One bone whose translation says which clip, which of its frames and
        // whether that frame is a coarse one, so a pose address read back names
        // its sample. Coarse frames are half a unit off the full ones.
        TArray<InstanceData> MarkedPoses(f32 clip)
        {
            TArray<InstanceData> records;
            for (u32 frame = 0; frame < kFrames; ++frame)
            {
                glm::mat4 pose(1.0f);
                pose[3] = glm::vec4(clip, frame < kFull ? static_cast<f32>(frame) : static_cast<f32>(frame - kFull) + 0.5f, 0.0f, 1.0f);
                PackCrowdBone(records.AddDefaulted_GetRef(), 0u, pose);
            }
            return records;
        }

        // Works as the shaders do: the whole buffer, and addresses relative to a list.
        InstanceData ReadRecord(RHI::ResourceHandle buffer, u32 record)
        {
            InstanceData out;
            RenderCommand::ReadBufferSubData(buffer, static_cast<u64>(record) * sizeof(out), sizeof(out), &out);
            return out;
        }

        class CrowdBodyCullTest : public RendererAttachedTest
        {
          protected:
            bool RunsInVulkanProcess() const override
            {
                return true;
            }

            void BuildScene() override
            {
                EnableRendering(256, 256);
                auto camera = GetScene().CreateEntity("Orthographic crowd camera");
                auto& lens = camera.AddComponent<CameraComponent>();
                lens.Primary = true;
                lens.Camera.SetOrthographic(32.0f, 0.1f, 100.0f);
            }

            void TearDown() override
            {
                StorageBuffer::FailNextTryCreatesForTesting(0u);
                Culler.Reset();
                Store.Clear();
                RendererAttachedTest::TearDown();
            }

            CrowdStoreBuffer Store;
            Ref<CrowdBodyCull> Culler;
            TArray<CrowdBodyClip> Clips;
            std::vector<u32> ClipOfIndex{ 0u };
            // Two parts with index ranges of their own.
            const std::array<std::array<CrowdDrawRange, 3>, 2> Parts{ { { { { 81, 6 }, { 45, 9 }, { 3, 12 } } }, { { { 30, 90 }, { 12, 57 }, { 6, 15 } } } } };

            // The next physical frame's store, for tests that only fill it. `work`
            // runs inside the frame.
            void StoreFrames(u32 frames, const std::function<void()>& work)
            {
                RunFrames(frames);
                RunInFrame([&]
                           { Store.BeginFrame(Renderer3D::GetPhysicalFrameSerial()); work(); });
            }

            // Adds clip number `n` and lets member clip index `n` play it.
            void AddClip()
            {
                const auto n = static_cast<u32>(Clips.Num());
                const auto poses = MarkedPoses(static_cast<f32>(n));
                const auto offset = Store.StorePoses({ poses.GetData(), static_cast<sizet>(poses.Num()) });
                ASSERT_TRUE(offset.has_value());
                CrowdBodyClip clip;
                clip.PoseOffset = *offset;
                clip.FrameCount = kFull;
                clip.Sphere = kSphere;
                Clips.Add(clip);
                ClipOfIndex.push_back(n);
            }

            bool Dispatch(std::span<const InstanceData> members, f32 now, f32 previous, bool reset = false, bool loop = true)
            {
                RunFrames(1); // sets the culling camera and advances the physical frame
                bool ran = false;
                RunInFrame([&]
                           {
                    Store.BeginFrame(Renderer3D::GetPhysicalFrameSerial());
                    if (!Culler)
                        Culler = Ref<CrowdBodyCull>::Create();
                    while (Clips.Num() < 2)
                        ASSERT_NO_FATAL_FAILURE(AddClip());
                    ran = Culler->Dispatch({ .Members = members, .Clips = { Clips.GetData(), static_cast<sizet>(Clips.Num()) }, .ClipOfIndex = ClipOfIndex, .BoneCount = 1u, .Now = now, .Previous = previous, .Loop = loop, .ResetHistory = reset, .VisualSphere = kSphere, .Parts = Parts }, {}, Store); });
                return ran;
            }

            [[nodiscard]] u32 Count(u32 part, u32 tier) const
            {
                std::array<u32, 5> args{};
                RenderCommand::ReadBufferSubData(Culler->Indirect(), CrowdBodyCull::ArgsOffsetBytes(part, tier), sizeof(args), args.data());
                const auto& range = Parts[part][tier];
                EXPECT_EQ((std::array<u32, 4>{ args[0], args[2], args[3], args[4] }), (std::array<u32, 4>{ range.Count, range.FirstIndex, 0u, 0u })) << "part " << part << " tier " << tier;
                return args[1];
            }

            void ExpectCounts(std::array<u32, 3> counts) const
            {
                for (u32 part = 0; part < Parts.size(); ++part)
                    for (u32 tier = 0; tier < 3u; ++tier)
                        EXPECT_EQ(Count(part, tier), counts[tier]) << "part " << part << " tier " << tier;
            }

            // The rows of one tier's list, by member.
            [[nodiscard]] std::vector<InstanceData> List(u32 tier) const
            {
                std::vector<InstanceData> rows;
                for (u32 i = 0; i < Count(0u, tier); ++i)
                    rows.push_back(ReadRecord(Culler->Store(), Culler->ListStart(tier) + i));
                std::ranges::sort(rows, {}, &InstanceData::StableID);
                return rows;
            }

            // What a pose address of a member of `tier`'s list points at: clip and frame.
            [[nodiscard]] glm::vec2 Sample(u32 tier, u32 address) const
            {
                EXPECT_EQ(address & kTags, CrowdStoreLayout::kStoreAddress) << "not an address of bones in the store";
                return glm::vec2(UnpackCrowdBone(ReadRecord(Culler->Store(), Culler->ListStart(tier) + (address & ~kTags) - 1u), 0u)[3]);
            }

            static void ExpectSample(const glm::vec2& sample, f32 clip, f32 frame, const char* what)
            {
                EXPECT_FLOAT_EQ(sample.x, clip) << what;
                EXPECT_FLOAT_EQ(sample.y, frame) << what;
            }
        };
    } // namespace

    // Four guests, two clips, two body parts, one dispatch: every part gets the
    // same counts, and every guest the pose of its own clip at its tier's rate.
    TEST_F(CrowdBodyCullTest, OneDispatchServesEveryClipAndPart)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::array<InstanceData, 5> members{
            Placed(10, 3.0f, 45.0f, 0.0f), Placed(20, 1.0f, 5.0f, 0.0f, 1), Placed(30, 0.5f, 45.0f, 0.5f, 1),
            Placed(40, 3.0f, 30.0f, 0.0f, 1), Placed(50, 3.0f, -8.0f, 0.0f) // behind the camera
        };
        constexpr f32 clock = 0.21875f; // full frame 3.5, coarse frame 1.75
        ASSERT_TRUE(Dispatch(members, clock, clock, true));
        ExpectCounts({ 2u, 1u, 1u });
        const auto nearList = List(0), midList = List(1), farList = List(2);
        ASSERT_EQ(nearList.size(), 2u);
        ASSERT_EQ(midList.size(), 1u);
        ASSERT_EQ(farList.size(), 1u);
        EXPECT_EQ(nearList[0].StableID, 10u);
        EXPECT_EQ(nearList[1].StableID, 40u);
        ExpectSample(Sample(0, nearList[0].CrowdPose.x), 0.0f, 3.0f, "the owner's clip, near");
        ExpectSample(Sample(0, nearList[1].CrowdPose.x), 1.0f, 3.0f, "the other clip, near");
        ExpectSample(Sample(1, midList[0].CrowdPose.x), 1.0f, 1.5f, "coarse frame 1");
        ExpectSample(Sample(2, farList[0].CrowdPose.x), 1.0f, 5.5f, "coarse frame 5, half a cycle on");
        for (const auto* list : { &nearList, &midList, &farList })
            for (const InstanceData& row : *list)
            {
                EXPECT_EQ(row.CrowdPose.y, row.CrowdPose.x) << "a first frame has no bone motion";
                EXPECT_EQ(row.CrowdPose.z & 0xffffu, list == &nearList ? 32768u : 49151u);
                EXPECT_EQ(row.CrowdPose.z >> 16u, row.CrowdPose.z & 0xffffu);
                EXPECT_EQ(row.CrowdPose.w, 1u);
            }

        // A draw reads its list as instances[0] of the range it binds.
        const auto draws = Culler->Draws(1u);
        for (u32 tier = 0; tier < 3u; ++tier)
        {
            EXPECT_EQ(draws.Tiers[tier].InstanceOffsetBytes, static_cast<u64>(Culler->ListStart(tier)) * sizeof(InstanceData));
            EXPECT_EQ(draws.Tiers[tier].InstanceOffsetBytes % RendererAPI::kStorageRangeAlignment, 0u);
            EXPECT_EQ(draws.Tiers[tier].InstanceOffsetBytes + draws.Tiers[tier].InstanceRangeBytes, static_cast<u64>(Store.Records()) * sizeof(InstanceData));
            EXPECT_EQ(draws.Tiers[tier].IndirectOffsetBytes, CrowdBodyCull::ArgsOffsetBytes(1u, tier));
        }

        // The held end of a clip that does not loop.
        ASSERT_TRUE(Dispatch(members, 1.0f, 1.0f, true, false));
        const auto held = List(0);
        ASSERT_EQ(held.size(), 2u);
        ExpectSample(Sample(0, held[1].CrowdPose.x), 1.0f, 16.0f, "the last frame");
        EXPECT_EQ(held[1].CrowdPose.z, 0u);
    }

    // The batch per clip lost a guest's bone motion whenever it started another
    // clip. Here the previous pose is the one it was drawn with: old clip, old
    // tier, old phase.
    TEST_F(CrowdBodyCullTest, AMemberKeepsItsPreviousPoseAcrossAClipAndATierChange)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        constexpr f32 first = 0.21875f;
        std::array<InstanceData, 2> members{ Placed(10, 3.0f, 45.0f, 0.0f), Placed(20, 0.5f, 45.0f, 0.5f, 1) };
        ASSERT_TRUE(Dispatch(members, first, first, true));
        ExpectCounts({ 1u, 0u, 1u });

        members[0].SetCrowdClipIndex(1);
        members[0].Custom = 0.125f;
        members[1] = Placed(20, 3.0f, 45.0f, 0.0f, 0); // far to near, and to clip 0
        ASSERT_TRUE(Dispatch(members, 0.25f, first));
        ExpectCounts({ 2u, 0u, 0u });
        const auto rows = List(0);
        ASSERT_EQ(rows.size(), 2u);
        ExpectSample(Sample(0, rows[0].CrowdPose.x), 1.0f, 6.0f, "clip 1 at 0.375");
        ExpectSample(Sample(0, rows[0].CrowdPose.y), 0.0f, 3.0f, "clip 0 at the old clock and phase");
        EXPECT_EQ(rows[0].CrowdPose.z >> 16u, 32768u);
        ExpectSample(Sample(0, rows[1].CrowdPose.x), 0.0f, 4.0f, "clip 0 at 0.25");
        ExpectSample(Sample(0, rows[1].CrowdPose.y), 1.0f, 5.5f, "clip 1, as the far tier sampled it");
        EXPECT_EQ(rows[1].CrowdPose.z >> 16u, 49151u);

        // Standing still from then on: the two poses are one.
        ASSERT_TRUE(Dispatch(members, 0.25f, 0.25f));
        for (const InstanceData& row : List(0))
        {
            EXPECT_EQ(row.CrowdPose.y, row.CrowdPose.x);
            EXPECT_EQ(row.CrowdPose.z >> 16u, row.CrowdPose.z & 0xffffu);
        }
    }

    // Guests come and go, so rows move. The history follows the ID.
    TEST_F(CrowdBodyCullTest, HistoryFollowsTheMemberWhenRowsMoveAndTheBodyGrows)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        constexpr f32 first = 0.21875f;
        auto a = Placed(101, 2.25f, 10.0f, 0.125f, 1);
        const auto b = Placed(202, 0.5f, 15.0f, 0.0f), c = Placed(303, 0.5f, 20.0f, 0.0f), d = Placed(404, 0.5f, 25.0f, 0.0f);
        ASSERT_TRUE(Dispatch(std::array{ a, b, c }, first, first));
        ExpectCounts({ 1u, 0u, 2u });

        // Into the hysteresis band (30.4 px), from row 0 to row 2, with one guest more.
        auto moved = Placed(101, 1.9f, 10.0f, 0.25f, 1);
        moved.PrevTransform = a.Transform;
        moved.Transform[3].x = 3.0f;
        auto newcomer = d;
        newcomer.PrevTransform[3].x = 9.0f; // no history of its own: must not move
        ASSERT_TRUE(Dispatch(std::array{ c, newcomer, moved, b }, 0.25f, first));
        ExpectCounts({ 1u, 0u, 3u });
        const auto grown = List(0);
        ASSERT_EQ(grown.size(), 1u);
        ASSERT_EQ(grown[0].StableID, 101u);
        ExpectSample(Sample(0, grown[0].CrowdPose.y), 1.0f, 5.0f, "(first + its old offset) * 16 = 5.5");
        EXPECT_EQ(grown[0].CrowdPose.z >> 16u, 32768u);
        EXPECT_FLOAT_EQ(grown[0].PrevTransform[3].x, 0.0f);
        EXPECT_FLOAT_EQ(grown[0].Transform[3].x, 3.0f);
        const auto farList = List(2);
        ASSERT_EQ(farList.size(), 3u);
        EXPECT_EQ(farList[2].StableID, 404u);
        EXPECT_FLOAT_EQ(farList[2].PrevTransform[3].x, farList[2].Transform[3].x);

        // A missed physical frame invalidates even matching IDs.
        RunFrames(1);
        ASSERT_TRUE(Dispatch(std::array{ c, newcomer, moved, b }, 0.5f, 0.25f));
        ExpectCounts({ 0u, 1u, 3u });
        const auto gap = List(1);
        ASSERT_EQ(gap.size(), 1u);
        EXPECT_EQ(gap[0].CrowdPose.y, gap[0].CrowdPose.x);
    }

    // Tables of posed vertices: an address with its own tag, for the coarse
    // tiers only, and the bones again when the table is gone.
    TEST_F(CrowdBodyCullTest, CoarseTiersReadTheirTableUntilItIsEvicted)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        constexpr u32 stride = 3u;
        const auto table = [](u32 mark)
        {
            TArray<InstanceData> records;
            records.SetNum(static_cast<i32>(9u * stride));
            for (u32 frame = 0; frame < 9u; ++frame)
                records[static_cast<i32>(frame * stride)].CrowdPose = { stride, mark, frame, 0u };
            return records;
        };
        std::array<InstanceData, 2> members{ Placed(10, 1.0f, 5.0f, 0.0f), Placed(20, 0.5f, 45.0f, 0.0f) };
        std::array<u64, 2> names{};
        const auto place = [&](u32 level)
        {
            const auto records = table(70u + level);
            names[level] = Store.StoreTable({ records.GetData(), static_cast<sizet>(records.Num()) }, stride);
            Clips[0].Tables[level] = Store.UseTable(names[level]);
        };
        ASSERT_TRUE(Dispatch(members, 0.25f, 0.25f, true)); // makes the clips
        StoreFrames(3, [&]                                  // tables wait until the lists and poses stopped growing
                    { place(0); place(1); });
        ASSERT_NE(Clips[0].Tables[0].Stride, 0u);
        ASSERT_NE(Clips[0].Tables[1].Stride, 0u);

        ASSERT_TRUE(Dispatch(members, 0.25f, 0.25f, true));
        ASSERT_TRUE(Dispatch(members, 0.25f, 0.25f)); // the previous pose is one that was drawn
        ExpectCounts({ 0u, 1u, 1u });
        for (const u32 tier : { 1u, 2u })
        {
            const auto rows = List(tier);
            ASSERT_EQ(rows.size(), 1u);
            for (const u32 address : { rows[0].CrowdPose.x, rows[0].CrowdPose.y })
            {
                ASSERT_EQ(address & kTags, kTags);
                EXPECT_EQ(ReadRecord(Culler->Store(), Culler->ListStart(tier) + (address & ~kTags) - 1u).CrowdPose, glm::uvec4(stride, 69u + tier, 2u, 0u)) << "tier " << tier;
            }
        }

        // Near from far: today's pose from the bones, and yesterday's too, at
        // the rate the far tier had it.
        members[1] = Placed(20, 3.0f, 45.0f, 0.0f);
        ASSERT_TRUE(Dispatch(members, 0.25f, 0.25f));
        const auto nearList = List(0);
        ASSERT_EQ(nearList.size(), 1u);
        ExpectSample(Sample(0, nearList[0].CrowdPose.x), 0.0f, 4.0f, "full frame");
        ExpectSample(Sample(0, nearList[0].CrowdPose.y), 0.0f, 2.5f, "coarse frame");

        // Sixty frames undrawn, and another table needs the room.
        Store.SetTableLimitForTesting(2u * 9u * stride);
        RunInFrame([&]
                   { Store.BeginFrame(Renderer3D::GetPhysicalFrameSerial());
                     (void)Store.UseTable(names[1]);
                     EXPECT_EQ(Store.FindTableRoom(8192u * 2u), CrowdStoreBuffer::Room::Full); });
        members[1] = Placed(20, 0.5f, 45.0f, 0.0f);
        const u64 future = Renderer3D::GetPhysicalFrameSerial() + CrowdStoreBuffer::kTableIdleFrames;
        CrowdStoreBuffer::Room room = CrowdStoreBuffer::Room::Now;
        RunInFrame([&]
                   {
            Store.BeginFrame(future);
            const auto keep = Store.UseTable(names[1]);
            EXPECT_NE(keep.Stride, 0u);
            // Fill what is free, so that only the idle table can make room.
            while (Store.FindTableRoom(9u * stride) == CrowdStoreBuffer::Room::Now)
            {
                const auto filler = table(1u);
                ASSERT_NE(Store.StoreTable({ filler.GetData(), static_cast<sizet>(filler.Num()) }, stride), 0u);
            }
            room = Store.FindTableRoom(9u * stride); });
        EXPECT_NE(room, CrowdStoreBuffer::Room::Now);
        EXPECT_EQ(Store.GetStats().Evictions, 1u);
        EXPECT_EQ(Store.UseTable(names[0]).Stride, 0u) << "the table nobody drew stayed";
        EXPECT_NE(Store.UseTable(names[1]).Stride, 0u) << "a table in use was pushed out";
        Clips[0].Tables[0] = Store.UseTable(names[0]);
        ASSERT_TRUE(Dispatch(members, 0.25f, 0.25f, true));
        const auto midList = List(1);
        ASSERT_EQ(midList.size(), 1u);
        ExpectSample(Sample(1, midList[0].CrowdPose.x), 0.0f, 2.5f, "coarse bones");
    }

    // A guest starts a clip that has no table while its last one had. The velocity
    // then needs the vertices of the one and the bones of the other, and each
    // address says which (CrowdStoreShaderTest reads such pairs).
    TEST_F(CrowdBodyCullTest, AClipWithoutATableKeepsThePreviousClipsVertices)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        constexpr u32 stride = 3u;
        std::array<InstanceData, 1> members{ Placed(10, 1.0f, 5.0f, 0.0f, 0) };
        ASSERT_TRUE(Dispatch(members, 0.25f, 0.25f, true)); // makes the clips
        StoreFrames(3, [&]
                    {
            TArray<InstanceData> records;
            records.SetNum(static_cast<i32>(9u * stride));
            for (u32 frame = 0; frame < 9u; ++frame)
                records[static_cast<i32>(frame * stride)].CrowdPose = { stride, 77u, frame, 0u };
            Clips[0].Tables[0] = Store.UseTable(Store.StoreTable({ records.GetData(), static_cast<sizet>(records.Num()) }, stride)); });
        ASSERT_NE(Clips[0].Tables[0].Stride, 0u);
        ASSERT_TRUE(Dispatch(members, 0.25f, 0.25f, true));
        for (const i32 clip : { 1, 0 }) // to the clip without a table, and back
        {
            SCOPED_TRACE(clip);
            members[0].SetCrowdClipIndex(clip);
            ASSERT_TRUE(Dispatch(members, 0.25f, 0.25f));
            const auto rows = List(1);
            ASSERT_EQ(rows.size(), 1u);
            const u32 vertices = clip == 1 ? rows[0].CrowdPose.y : rows[0].CrowdPose.x;
            const u32 bones = clip == 1 ? rows[0].CrowdPose.x : rows[0].CrowdPose.y;
            ASSERT_EQ(vertices & kTags, kTags);
            EXPECT_EQ(ReadRecord(Culler->Store(), Culler->ListStart(1) + (vertices & ~kTags) - 1u).CrowdPose, glm::uvec4(stride, 77u, 2u, 0u));
            ExpectSample(Sample(1, bones), 1.0f, 2.5f, "clip 1 from the bones");
        }
    }

    // A buffer the device has no memory for must cost what needed it, and nothing
    // the store already holds: the clips keep their places in it.
    TEST_F(CrowdBodyCullTest, AGrowthWithoutMemoryLeavesTheStoreAsItWas)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::array<InstanceData, 1> one{ Placed(10, 3.0f, 45.0f, 0.0f, 1) };
        ASSERT_TRUE(Dispatch(one, 0.25f, 0.25f, true));
        const auto handle = Store.Handle();
        const u32 records = Store.Records();
        TArray<InstanceData> big;
        big.SetNum(static_cast<i32>(records)); // more than any free range
        StoreFrames(1, [&]
                    {
            StorageBuffer::FailNextTryCreatesForTesting(1u);
            EXPECT_FALSE(Store.StorePoses({ big.GetData(), static_cast<sizet>(big.Num()) }).has_value());
            // No second try at once: a device without memory is not asked each frame.
            EXPECT_FALSE(Store.StorePoses({ big.GetData(), static_cast<sizet>(big.Num()) }).has_value()); });
        EXPECT_EQ(Store.Handle(), handle);
        EXPECT_EQ(Store.Records(), records);
        ASSERT_TRUE(Dispatch(one, 0.25f, 0.25f, true));
        auto rows = List(0);
        ASSERT_EQ(rows.size(), 1u);
        ExpectSample(Sample(0, rows[0].CrowdPose.x), 1.0f, 4.0f, "the pose stored before");

        // The cull's own buffers: this frame has no batch, the next one has.
        std::vector<InstanceData> many(100u, one[0]);
        for (u64 id = 0; id < many.size(); ++id)
            many[id].StableID = 1000u + id;
        StorageBuffer::FailNextTryCreatesForTesting(1u);
        EXPECT_FALSE(Dispatch(many, 0.25f, 0.25f));
        ASSERT_TRUE(Dispatch(many, 0.25f, 0.25f));
        ExpectCounts({ 100u, 0u, 0u });

        // Later the same growth is tried again, and the poses move with it.
        RunInFrame([&]
                   {
            Store.BeginFrame(Renderer3D::GetPhysicalFrameSerial() + CrowdStoreBuffer::kRetryFrames);
            EXPECT_TRUE(Store.StorePoses({ big.GetData(), static_cast<sizet>(big.Num()) }).has_value()); });
        EXPECT_NE(Store.Handle(), handle);
        ASSERT_TRUE(Dispatch(one, 0.25f, 0.25f, true));
        rows = List(0);
        ASSERT_EQ(rows.size(), 1u);
        ExpectSample(Sample(0, rows[0].CrowdPose.x), 1.0f, 4.0f, "the pose after the move");
    }

    // The limit holds in every frame, with the buffers a growth has just replaced:
    // a scene opens with all of its bodies and clips in one frame.
    TEST_F(CrowdBodyCullTest, AGrowingStoreStaysWithinItsLimit)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        constexpr u64 record = sizeof(InstanceData);
        constexpr u64 limit = 61'680u * record; // 16 MiB
        constexpr u32 tables = 12u, tableRecords = 9u * 200u;
        Store.SetResidentLimitForTesting(limit);
        TArray<InstanceData> poses, table;
        poses.SetNum(5000);
        PackCrowdBone(poses[4999], 0u, glm::translate(glm::mat4(1.0f), glm::vec3(7.0f, 8.0f, 9.0f)));
        table.SetNum(static_cast<i32>(tableRecords));
        std::optional<u32> kept;
        std::array<u64, tables> names{};
        const auto ask = [&]
        {
            u32 stored = 0;
            for (u64& name : names)
                if (Store.UseTable(name).Stride == 0u && Store.FindTableRoom(tableRecords) == CrowdStoreBuffer::Room::Now)
                {
                    name = Store.StoreTable({ table.GetData(), static_cast<sizet>(table.Num()) }, 200u);
                    ++stored;
                }
            return stored;
        };
        const auto check = [&](const char* when)
        { EXPECT_LE(Store.GetStats().PeakResidentBytes, limit) << when; };

        StoreFrames(1, [&]
                    {
            ASSERT_TRUE(Store.AllocateLists(64u).has_value());
            ASSERT_TRUE(Store.StorePoses({ poses.GetData(), 4000u }).has_value());
            kept = Store.StorePoses({ poses.GetData(), 5000u });
            ASSERT_TRUE(kept.has_value());
            EXPECT_EQ(ask(), 0u) << "a table now would be copied by the next growth"; });
        const auto afterDraws = Store.Handle();
        StoreFrames(1, [&]
                    { EXPECT_EQ(ask(), 0u); });
        EXPECT_EQ(Store.Handle(), afterDraws);
        StoreFrames(1, [&]
                    { EXPECT_EQ(ask(), tables) << "one growth, for all that was asked"; });
        check("the tables came");
        EXPECT_NE(Store.Handle(), afterDraws);
        EXPECT_EQ(Store.GetStats().Tables, tables);

        // More lists than fit beside the tables: these go, and the poses stay.
        const u64 generation = Store.TableGeneration();
        StoreFrames(CrowdStoreBuffer::kReplacedFrames + 1u, [&]
                    { ASSERT_TRUE(Store.AllocateLists(16'000u).has_value()); });
        check("the lists grew");
        EXPECT_NE(Store.TableGeneration(), generation);
        EXPECT_EQ(Store.UseTable(names[0]).Stride, 0u);
        const glm::mat4 pose = UnpackCrowdBone(ReadRecord(Store.Handle(), Store.PoseBase() + *kept + 4999u), 0u);
        EXPECT_FLOAT_EQ(pose[3].x, 7.0f);
        EXPECT_FLOAT_EQ(pose[3].z, 9.0f);

        // They come back when the replaced buffer is gone.
        u32 back = 0;
        for (u32 frame = 0; frame < 2u * CrowdStoreBuffer::kReplacedFrames; ++frame)
            StoreFrames(1, [&]
                        { back += ask(); });
        EXPECT_GT(back, 0u);
        check("the tables came back");
    }

    // A second body of the frame can need a larger buffer. The first body's
    // draws keep the old one, and the poses move to the new one.
    TEST_F(CrowdBodyCullTest, AGrowingStoreLeavesTheFramesEarlierDrawsAlone)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::array<InstanceData, 1> one{ Placed(10, 3.0f, 45.0f, 0.0f, 1) };
        ASSERT_TRUE(Dispatch(one, 0.25f, 0.25f, true));
        std::vector<InstanceData> many;
        for (u64 id = 0; id < 1500u; ++id) // three lists are more than the store starts with
            many.push_back(Placed(1000u + id, 3.0f, 45.0f, 0.0f, 1));
        auto second = Ref<CrowdBodyCull>::Create();
        bool ran = false;
        RHI::ResourceHandle firstStore;
        u32 firstList = 0;
        RunFrames(1);
        RunInFrame([&]
                   {
            const std::span<const CrowdBodyClip> clips{ Clips.GetData(), static_cast<sizet>(Clips.Num()) };
            ran = Culler->Dispatch({ .Members = one, .Clips = clips, .ClipOfIndex = ClipOfIndex, .BoneCount = 1u, .Now = 0.25f, .Previous = 0.25f, .VisualSphere = kSphere, .Parts = Parts }, {}, Store);
            firstStore = Culler->Store();
            firstList = Culler->ListStart(0);
            ran = ran && second->Dispatch({ .Members = many, .Clips = clips, .ClipOfIndex = ClipOfIndex, .BoneCount = 1u, .Now = 0.25f, .Previous = 0.25f, .VisualSphere = kSphere, .Parts = Parts }, {}, Store); });
        ASSERT_TRUE(ran);
        ASSERT_NE(firstStore, second->Store()) << "the store did not have to grow, so this test shows nothing";
        const auto expectPose = [](RHI::ResourceHandle store, u32 list, u64 id)
        {
            const auto row = ReadRecord(store, list);
            EXPECT_EQ(row.StableID, id);
            const auto pose = UnpackCrowdBone(ReadRecord(store, list + (row.CrowdPose.x & ~kTags) - 1u), 0u);
            EXPECT_FLOAT_EQ(pose[3].x, 1.0f);
            EXPECT_FLOAT_EQ(pose[3].y, 4.0f);
        };
        expectPose(firstStore, firstList, 10u);
        const auto last = ReadRecord(second->Store(), second->ListStart(0));
        expectPose(second->Store(), second->ListStart(0), last.StableID);
        EXPECT_GE(last.StableID, 1000u);
        std::array<u32, 5> args{};
        RenderCommand::ReadBufferSubData(second->Indirect(), CrowdBodyCull::ArgsOffsetBytes(1u, 0u), sizeof(args), args.data());
        EXPECT_EQ(args[1], 1500u);
    }

    // As CrowdCullTest.ShadowViewsCullEachMemberAtItsCameraTier, for a whole
    // body: one pair of lists per view for all parts, and each guest in the
    // sphere and the pose of its own clip.
    TEST_F(CrowdBodyCullTest, ShadowViewsCastABodyFromOneListPerView)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::array<InstanceData, 4> members{
            Placed(10, 3.0f, 45.0f, 0.0f), Placed(20, 1.0f, 5.0f, 0.0f, 1),
            Placed(30, 0.5f, 45.0f, 0.5f, 1), Placed(40, 3.0f, -8.0f, 0.0f) // behind the camera, seen by a light
        };
        constexpr f32 clock = 0.21875f; // coarse frame 1.75; the far member's 5.75
        ASSERT_TRUE(Dispatch(members, clock, clock, true));

        Ref<Mesh> midMesh = MeshPrimitives::CreateCube();
        Ref<Mesh> farMesh = MeshPrimitives::CreateCube();
        ASSERT_TRUE(midMesh && farMesh);
        CrowdShadowCaster caster;
        CrowdShadowCaster::Members source;
        source.Records = Culler->Members();
        source.Tiers = Culler->History();
        source.Count = static_cast<u32>(members.size());
        source.BoneCount = 1u;
        source.Clock = clock;
        source.Store = Culler->Store();
        source.Clips = Culler->ClipTable();
        source.ClipLookup = Culler->ClipLookup();
        TArray<CrowdShadowCaster::Part> parts;
        parts.Add({ nullptr, { midMesh, farMesh }, false });
        parts.Add({ nullptr, { midMesh, farMesh }, true });
        caster.Set(source, std::move(parts));
        // Everything, then only the second guest's slab (z in [-10, 0]).
        const std::array<glm::mat4, 2> views{ glm::ortho(-100.0f, 100.0f, -100.0f, 100.0f, -100.0f, 100.0f),
                                              glm::ortho(-100.0f, 100.0f, -100.0f, 100.0f, 0.0f, 10.0f) };
        bool ran = false;
        RunInFrame([&]
                   { ran = caster.Cull(views, glm::vec3(0.0f)); });
        ASSERT_TRUE(ran);

        const std::array<std::array<u32, 2>, CrowdShadowCaster::kMaxViews> counts{ { { 3u, 1u }, { 1u, 0u }, { 0u, 0u }, { 0u, 0u } } };
        for (u32 part = 0; part < 2u; ++part)
            for (u32 slot = 0; slot < CrowdShadowCaster::kMaxViews; ++slot)
                for (u32 level = 0; level < CrowdShadowCaster::kLevels; ++level)
                {
                    std::array<u32, 5> args{};
                    RenderCommand::ReadBufferSubData(caster.Args(), CrowdShadowCaster::ArgsOffsetBytes(part, slot, level), sizeof(args), args.data());
                    const auto& mesh = level == 0u ? midMesh : farMesh;
                    EXPECT_EQ(args, (std::array<u32, 5>{ mesh->GetIndexCount(), counts[slot][level], mesh->GetBaseIndex(), 0u, 0u })) << "part " << part << " slot " << slot << " level " << level;
                }
        const auto expectRows = [&](u32 slot, u32 level, const std::vector<std::array<f32, 3>>& expected)
        {
            std::vector<glm::uvec4> rows;
            const glm::uvec2 first = CrowdShadowCaster::FirstRow(0u, slot, level, caster.RowsPerList());
            for (u32 i = 0; i < static_cast<u32>(expected.size()); ++i)
            {
                glm::uvec4 row{};
                RenderCommand::ReadBufferSubData(caster.Rows(), (first.y != 0u ? first.x - i : first.x + i) * sizeof(row), sizeof(row), &row);
                rows.push_back(row);
            }
            std::ranges::sort(rows, {}, [](const glm::uvec4& row)
                              { return row.x; });
            for (sizet i = 0; i < expected.size(); ++i)
            {
                EXPECT_EQ(rows[i].x, static_cast<u32>(expected[i][0]));
                EXPECT_EQ(rows[i].y & kTags, CrowdStoreLayout::kStoreAddress);
                EXPECT_EQ(rows[i].z, 49151u); // round(0.75 * 65535)
                EXPECT_EQ(rows[i].w, 1u);
                // The shadow draws bind the whole buffer.
                const auto pose = UnpackCrowdBone(ReadRecord(source.Store, (rows[i].y & ~kTags) - 1u), 0u);
                EXPECT_FLOAT_EQ(pose[3].x, expected[i][1]) << "clip of row " << rows[i].x;
                EXPECT_FLOAT_EQ(pose[3].y, expected[i][2]) << "frame of row " << rows[i].x;
            }
        };
        expectRows(0u, 0u, { { 0.0f, 0.0f, 1.5f }, { 1.0f, 1.0f, 1.5f }, { 3.0f, 0.0f, 1.5f } });
        expectRows(0u, 1u, { { 2.0f, 1.0f, 5.5f } });
        expectRows(1u, 0u, { { 1.0f, 1.0f, 1.5f } });
    }
} // namespace OloEngine::Tests
