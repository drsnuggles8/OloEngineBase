// OLO_TEST_LAYER: L2
// The GPU reads a plant out of the tree table exactly as the CPU does (issue #2092). The shader
// unit goes through resolvePlantMotion, the function every foliage vertex stage calls.
#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "../FoliageTreeTableTestSupport.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Debug/StagedBufferReadback.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneFoliage.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Terrain/Foliage/FoliageResidentTable.h"

#include <glm/gtc/matrix_transform.hpp>

#include <vector>

namespace OloEngine::Tests
{
    class FoliageTreeTableShaderTest : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            // The fixture dispatches the shader unit directly.
        }

        struct Decoded
        {
            glm::vec4 PositionScale;
            glm::vec4 PreviousPositionScale;
            glm::vec4 RotationHeight;
            glm::vec4 TintPhase;
            glm::vec4 SeedFlags;
            glm::vec4 BoxMin;
            glm::vec4 BoxMax;
        };
    };

    TEST_F(FoliageTreeTableShaderTest, TheShadersReadThePlantsTheTableHolds)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        TreeTableForest forest;
        forest.Layers.Add(TreeTableLayer("Spruce", 0.02f));
        forest.Layers.Add(TreeTableLayer("Larch", 0.007f));
        const auto before = forest.Build();
        // A sculpt and a denser second layer: the spruces moved, the larches are new.
        forest.Lift = 2.5f;
        forest.Layers[1].Density = 0.011f;
        auto after = forest.Build(before->Canonical);
        ASSERT_TRUE(after && after->Table);
        const auto& table = *after->Table;
        ASSERT_GT(table.GetHeader().MovedCount, 1000u);
        ASSERT_LT(table.GetHeader().MovedCount, table.GetHeader().RowCount);

        TArray<u32> refs;
        refs.Add(0u); // the count
        table.AppendRefs(0, refs);
        table.AppendRefs(1, refs);
        const auto plants = static_cast<u32>(refs.Num()) - 1u;
        // Two refs the table does not have: a slot past its chunk, and a chunk past the table.
        const auto& chunks = table.GetChunks();
        i32 open = 0;
        while (open < chunks.Num() && chunks[open].Count() == FoliageTreeTable::kChunkPlants)
            ++open;
        ASSERT_LT(open, chunks.Num()) << "every chunk is full";
        refs.Add(FoliageTreeTable::MakeRef(static_cast<u32>(open), chunks[open].Count()));
        refs.Add(FoliageTreeTable::MakeRef(static_cast<u32>(chunks.Num()), 0u));
        refs[0] = plants + 2u;

        for (const bool newPublication : { true, false })
        {
            SCOPED_TRACE(newPublication ? "first frame of the publication" : "a later frame");
            const glm::mat4 current = glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 0.0f, 0.0f));
            const glm::mat4 previous = glm::translate(glm::mat4(1.0f), glm::vec3(3.0f, 0.0f, 0.0f));
            const GPUScenePlantParent parent{ current, previous, glm::mat4(1.0f), { 0u, 0u, newPublication ? 1u : 0u, 0u } };
            Ref<StorageBuffer> results;
            RunInFrame([&]()
                       {
                FFoliageResidentTable onGpu;
                ASSERT_TRUE(onGpu.CreateWhole(after->Table));
                auto parentBuffer = StorageBuffer::Create(sizeof(parent), 16u);
                parentBuffer->SetData(&parent, sizeof(parent));
                auto refBuffer = StorageBuffer::Create(static_cast<u32>(refs.Num()) * 4u, 17u);
                refBuffer->SetData(refs.GetData(), static_cast<u32>(refs.Num()) * 4u);
                results = StorageBuffer::Create((plants + 2u) * static_cast<u32>(sizeof(Decoded)), 15u, StorageBufferUsage::DynamicCopy);
                auto shader = ComputeShader::Create("assets/shaders/tests/ShaderUnit_FoliageTreeTable.comp");
                ASSERT_TRUE(shader && shader->IsValid());
                parentBuffer->Bind();
                refBuffer->Bind();
                results->Bind();
                RenderCommand::BindStorageBuffer(19u, onGpu.GetHandle());
                shader->Bind();
                RenderCommand::DispatchCompute((plants + 2u + 63u) / 64u, 1, 1);
                RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::BufferUpdate); });
            ASSERT_FALSE(HasFatalFailure());
            std::vector<Decoded> decoded(plants + 2u);
            StagedBufferReadback staging;
            staging.Stage(results->GetRHIHandle(), 0, decoded.size() * sizeof(Decoded), MemoryBarrierFlags::ShaderStorage);
            ASSERT_TRUE(staging.Read(decoded.data(), decoded.size() * sizeof(Decoded)));

            u32 moved = 0;
            u32 fresh = 0;
            for (u32 i = 0; i < plants; ++i)
            {
                SCOPED_TRACE(i);
                const u32 ref = refs[static_cast<i32>(i + 1u)];
                const auto& chunk = table.GetChunks()[static_cast<i32>(ref >> 6u)];
                const u32 slot = ref & 63u;
                const auto want = table.Decode(ref);
                const Decoded& got = decoded[i];
                ASSERT_FLOAT_EQ(got.SeedFlags.y, 1.0f);
                // The two decode with the same operations; a driver may fuse a multiply-add.
                ASSERT_LT(glm::length(glm::vec3(got.PositionScale) - want.Position), 2.0e-4f);
                ASSERT_NEAR(got.PositionScale.w, want.Scale, 1.0e-6f);
                ASSERT_NEAR(got.RotationHeight.x, want.Rotation, 1.0e-5f);
                ASSERT_NEAR(got.RotationHeight.y, want.Height, 1.0e-5f);
                ASSERT_LT(glm::length(glm::vec3(got.TintPhase) - want.Tint), 1.0e-6f);
                ASSERT_NEAR(got.TintPhase.w, want.WindPhase, 1.0e-5f);
                ASSERT_FLOAT_EQ(got.SeedFlags.x, want.Seed) << "the cull and the draws would thin different plants";
                const auto box = table.GetChunkBounds(ref >> 6u);
                ASSERT_LT(glm::length(glm::vec3(got.BoxMin) - box.Min), 1.0e-3f);
                ASSERT_LT(glm::length(glm::vec3(got.BoxMax) - box.Max), 1.0e-3f);

                const u32 bit = 1u << (slot & 31u);
                const bool survived = (chunk.Survived[slot >> 5u] & bit) != 0u;
                const bool hasMoved = (chunk.Moved[slot >> 5u] & bit) != 0u;
                glm::vec3 from = want.Position;
                if (newPublication && hasMoved)
                {
                    from.y -= 2.5f;
                    ++moved;
                }
                ASSERT_LT(glm::length(glm::vec3(got.PreviousPositionScale) - from), 5.0e-3f);
                fresh += survived ? 0u : 1u;
                ASSERT_FLOAT_EQ(got.SeedFlags.z, newPublication && !survived ? 5.0f : 3.0f)
                    << "a plant that did not exist last frame starts at rest";
            }
            EXPECT_EQ(moved, newPublication ? table.GetHeader().MovedCount : 0u);
            EXPECT_GT(fresh, 500u);
            EXPECT_FLOAT_EQ(decoded[plants].SeedFlags.y, 0.0f) << "a slot past its chunk resolved";
            EXPECT_FLOAT_EQ(decoded[plants + 1u].SeedFlags.y, 0.0f) << "a chunk past the table resolved";
        }
    }

    TEST_F(FoliageTreeTableShaderTest, TheShadersReadTheGroundUnderATuft)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        TArray<FoliagePlacement::Placement> plants;
        for (u32 z = 0; z < 40u; ++z)
        {
            for (u32 x = 0; x < 40u; ++x)
            {
                FoliagePlacement::Placement plant;
                plant.m_CellX = 4000u + x;
                plant.m_CellZ = 3000u + z;
                const f32 draw = FoliagePlacement::HashCellUnit(x, z, 5u);
                plant.m_Row.PositionScale = glm::vec4((static_cast<f32>(plant.m_CellX) + draw) * 0.5f, 20.0f + draw, (static_cast<f32>(plant.m_CellZ) + 0.5f) * 0.5f, 1.0f);
                plant.m_Row.RotationHeight = glm::vec4(draw, 0.5f, 1.0f, draw);
                plant.m_Row.ColorAlpha = glm::vec4(0.2f, 0.6f, 0.2f, 0.0f);
                plants.Add(plant);
            }
        }
        auto table = Ref<FFoliageTreeTable>::Create();
        TArray<u32> plantRefs;
        table->AddCover(
            plants, 0.5f, 3u, TreeTableForest::Profile(), [](glm::vec2 at)
            { return glm::normalize(glm::vec3(0.7f * std::sin(at.x * 0.3f), 1.0f, 0.5f * std::cos(at.y * 0.3f))); },
            plantRefs);
        ASSERT_TRUE(table->Finish());
        const auto count = static_cast<u32>(plantRefs.Num());
        TArray<u32> refs;
        refs.Add(count);
        refs.Append(plantRefs);

        Ref<StorageBuffer> results;
        const GPUScenePlantParent parent{ glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), {} };
        RunInFrame([&]()
                   {
            FFoliageResidentTable onGpu;
            ASSERT_TRUE(onGpu.CreateWhole(table));
            auto parentBuffer = StorageBuffer::Create(sizeof(parent), 16u);
            parentBuffer->SetData(&parent, sizeof(parent));
            auto refBuffer = StorageBuffer::Create(static_cast<u32>(refs.Num()) * 4u, 17u);
            refBuffer->SetData(refs.GetData(), static_cast<u32>(refs.Num()) * 4u);
            results = StorageBuffer::Create(count * static_cast<u32>(sizeof(Decoded)), 15u, StorageBufferUsage::DynamicCopy);
            auto shader = ComputeShader::Create("assets/shaders/tests/ShaderUnit_FoliageTreeTable.comp");
            ASSERT_TRUE(shader && shader->IsValid());
            parentBuffer->Bind();
            refBuffer->Bind();
            results->Bind();
            RenderCommand::BindStorageBuffer(19u, onGpu.GetHandle());
            shader->Bind();
            RenderCommand::DispatchCompute((count + 63u) / 64u, 1, 1);
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::BufferUpdate); });
        ASSERT_FALSE(HasFatalFailure());
        std::vector<Decoded> decoded(count);
        StagedBufferReadback staging;
        staging.Stage(results->GetRHIHandle(), 0, decoded.size() * sizeof(Decoded), MemoryBarrierFlags::ShaderStorage);
        ASSERT_TRUE(staging.Read(decoded.data(), decoded.size() * sizeof(Decoded)));
        f32 steepest = 0.0f;
        for (u32 i = 0; i < count; ++i)
        {
            const auto want = table->Decode(plantRefs[static_cast<i32>(i)]);
            ASSERT_LT(glm::length(glm::vec3(decoded[i].PositionScale) - want.Position), 5.0e-4f);
            ASSERT_NEAR(decoded[i].BoxMin.w, want.GroundNormal.x, 1.0e-5f);
            ASSERT_NEAR(decoded[i].BoxMax.w, want.GroundNormal.z, 1.0e-5f);
            steepest = std::max(steepest, std::abs(want.GroundNormal.x));
        }
        EXPECT_GT(steepest, 0.4f) << "flat ground proves nothing";
    }
} // namespace OloEngine::Tests
