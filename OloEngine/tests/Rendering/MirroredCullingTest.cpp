#include "OloEnginePCH.h"
#include <gtest/gtest.h>

// OLO_TEST_LAYER: plumbing

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Renderer/Instancing/LinkedInstancePackets.h"
#include "OloEngine/Renderer/Renderer3DDrawHelpers.h"
#include "OloEngine/Renderer/TransformHandedness.h"

#include <glm/gtc/matrix_transform.hpp>

#include <vector>

// Which side a draw culls when its transform mirrors the mesh (issue #2234). The
// pixels are TwoSidedMaterialEvidence.AMirroredSingleSidedSheetReadsLikeItsPlainTwin;
// this needs no GPU.

using namespace OloEngine; // NOLINT(google-build-using-namespace)

namespace
{
    [[nodiscard]] glm::mat4 Scaled(const glm::vec3& scale)
    {
        const glm::mat4 turned = glm::rotate(glm::mat4(1.0f), 0.7f, glm::normalize(glm::vec3(1.0f, 2.0f, 3.0f)));
        return glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, -3.0f, 2.0f)) * glm::scale(turned, scale);
    }
} // namespace

TEST(MirroredCulling, AnOddNumberOfNegativeScalesMirrors)
{
    EXPECT_FALSE(MirrorsWinding(Scaled({ 1.0f, 1.0f, 1.0f })));
    EXPECT_TRUE(MirrorsWinding(Scaled({ -1.0f, 1.0f, 1.0f })));
    EXPECT_TRUE(MirrorsWinding(Scaled({ 2.0f, 0.5f, -3.0f })));
    EXPECT_FALSE(MirrorsWinding(Scaled({ -1.0f, 1.0f, -1.0f }))) << "two mirrors are a half turn";
    EXPECT_TRUE(MirrorsWinding(Scaled({ -1.0f, -1.0f, -1.0f })));
}

TEST(MirroredCulling, TheInsideOfASingleSidedMeshIsCulled)
{
    Material material;
    material.SetFlag(MaterialFlag::TwoSided, false);
    const PODRenderState plain = CreatePODRenderStateForMaterial(material, false);
    PODRenderState mirrored = CreatePODRenderStateForMaterial(material, true);
    EXPECT_TRUE(plain.cullingEnabled);
    EXPECT_EQ(plain.cullFace, RHI::CullMode::Back);
    EXPECT_TRUE(mirrored.cullingEnabled);
    EXPECT_EQ(mirrored.cullFace, RHI::CullMode::Front);

    mirrored.cullFace = plain.cullFace;
    EXPECT_TRUE(mirrored == plain) << "a mirror changes the culled side and nothing else";
}

TEST(MirroredCulling, ATwoSidedMaterialHasOneState)
{
    Material material;
    material.SetFlag(MaterialFlag::TwoSided, true);
    EXPECT_TRUE(CreatePODRenderStateForMaterial(material, false) == CreatePODRenderStateForMaterial(material, true));
}

TEST(MirroredCulling, AMixedBatchIsDrawnInTwoPartsWithTheirOwnLinks)
{
    TArray<InstanceData> members;
    TArray<u32> links;
    for (i32 i = 0; i < 5; ++i)
    {
        InstanceData member;
        member.Transform = Scaled({ i == 1 || i == 4 ? -1.0f : 1.0f, 1.0f, 1.0f });
        member.EntityID = i;
        members.Add(member);
        links.Add(100u + static_cast<u32>(i));
    }

    std::vector<std::vector<i32>> parts;
    const auto submit = [&](std::span<const InstanceData> batch, std::span<const u32> refs)
    {
        ASSERT_EQ(batch.size(), refs.size());
        auto& part = parts.emplace_back();
        for (sizet i = 0; i < batch.size(); ++i)
        {
            part.push_back(batch[i].EntityID);
            EXPECT_EQ(refs[i], 100u + static_cast<u32>(batch[i].EntityID));
        }
    };
    ASSERT_TRUE(SplitMixedHandedness({ members.GetData(), 5 }, { links.GetData(), 5 }, submit));
    ASSERT_EQ(parts.size(), 2u);
    EXPECT_EQ(parts[0], (std::vector<i32>{ 0, 2, 3 }));
    EXPECT_EQ(parts[1], (std::vector<i32>{ 1, 4 }));

    // One handedness, plain or mirrored, stays the one draw it was.
    parts.clear();
    EXPECT_FALSE(SplitMixedHandedness({ members.GetData(), 1 }, { links.GetData(), 1 }, submit));
    EXPECT_FALSE(SplitMixedHandedness({ members.GetData() + 1, 1 }, { links.GetData() + 1, 1 }, submit));
    EXPECT_FALSE(SplitMixedHandedness({ members.GetData() + 2, 2 }, { links.GetData() + 2, 2 }, submit));
    EXPECT_TRUE(parts.empty());
}
