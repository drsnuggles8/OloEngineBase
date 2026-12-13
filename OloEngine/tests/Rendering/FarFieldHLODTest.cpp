// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"

#include "OloEngine/Renderer/FarFieldHLOD.h"

#include <gtest/gtest.h>

#include <array>
#include <span>

namespace OloEngine::Tests
{
    TEST(FarFieldHLOD, VertexBlocksKeepTheSourceOfEveryTriangle)
    {
        // Absolute indices, a nonzero first vertex, a shared edge inside
        // the first section and a shorter second section.
        std::array<Vertex, 8> vertices{};
        for (u32 i = 0, count = vertices.size(); i < count; ++i)
            vertices[i].Position.x = static_cast<f32>(i);
        constexpr std::array<u32, 6> wall{ 2, 4, 6, 6, 4, 3 };
        constexpr std::array<u32, 3> roof{ 5, 6, 7 };
        const std::array parts{ FarFieldSection{ vertices, wall }, FarFieldSection{ vertices, roof } };
        constexpr u32 bytes = 2 * 8 * sizeof(Vertex) + 9 * sizeof(u32);
        const auto result = MergeFarFieldSections(parts, bytes);
        ASSERT_EQ(result.VertexShift, 3u); // the five-vertex span rounds up to eight
        ASSERT_EQ(result.Vertices.Num(), 16);
        ASSERT_EQ(result.Indices.Num(), 9);
        i32 corner = 0;
        for (u32 part = 0, count = parts.size(); part < count; ++part)
        {
            for (const u32 original : parts[part].Indices)
            {
                const u32 merged = result.Indices[corner++];
                ASSERT_EQ(merged >> result.VertexShift, part);
                EXPECT_FLOAT_EQ(result.Vertices[static_cast<i32>(merged)].Position.x, static_cast<f32>(original));
            }
        }
        EXPECT_TRUE(MergeFarFieldSections(parts, bytes - 1).Indices.IsEmpty());
    }

    TEST(FarFieldHLOD, InvalidSectionsLeaveTheWholeGroupUnmerged)
    {
        const std::array<Vertex, 3> vertices{};
        constexpr std::array<u32, 3> valid{ 0, 1, 2 };
        constexpr std::array<u32, 3> invalid{ 0, 1, 3 };
        const FarFieldSection part{ vertices, valid };
        std::array parts{ part, FarFieldSection{ vertices, invalid } };
        EXPECT_TRUE(MergeFarFieldSections(parts, 1024).Indices.IsEmpty());
        parts[1].Indices = std::span(valid).first(2);
        EXPECT_TRUE(MergeFarFieldSections(parts, 1024).Indices.IsEmpty());
        parts[1].Indices = {};
        EXPECT_TRUE(MergeFarFieldSections(parts, 1024).Indices.IsEmpty());
        EXPECT_TRUE(MergeFarFieldSections({ &part, 1 }, 1024).Indices.IsEmpty());
    }
} // namespace OloEngine::Tests
