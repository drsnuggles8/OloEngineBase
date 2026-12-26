#include "OloEnginePCH.h"
#include "FoliageGeneration.h"
#include "OloEngine/Terrain/Foliage/FoliageKinds.h"

#include <algorithm>
#include <chrono>
#include <limits>

namespace OloEngine
{
    u64 FFoliageGenerationPayload::GetCpuBytes() const
    {
        u64 bytes = sizeof(*this) + Layers.GetAllocatedSize() + (Table ? Table->GetCpuBytes() : 0u);
        if (Canonical)
            bytes += Canonical->Registry.GetCanonicalArrayBytes();
        return bytes;
    }

    Ref<FFoliageGenerationPayload> PrepareFoliageGeneration(Ref<FFoliageGenerationInput> input)
    {
        if (!input)
            return {};
        if (input->Cancelled.load(std::memory_order_relaxed))
        {
            input->IdentityCopied.store(true, std::memory_order_release);
            return {};
        }
        if (input->Specs.Num() != input->Layers.Num() || (!input->ForestRows.IsEmpty() && input->ForestRows.Num() != input->Layers.Num()))
        {
            input->IdentityCopied.store(true, std::memory_order_release);
            return {};
        }
        auto result = Ref<FFoliageGenerationPayload>::Create();
        result->Canonical = Ref<FFoliageCanonicalState>::Create();
        auto& registry = result->Canonical->Registry;
        auto stageStart = std::chrono::steady_clock::now();
        const auto finish = [&stageStart](f64& milliseconds)
        {
            const auto now = std::chrono::steady_clock::now();
            milliseconds += std::chrono::duration<f64, std::milli>(now - stageStart).count();
            stageStart = now;
        };
        if (input->Previous)
            registry.SeedRebuildIdentity(input->Previous->Registry);
        input->IdentityCopied.store(true, std::memory_order_release);
        registry.BeginGeneration(input->Layers);
        finish(result->RegistryMs);
        result->Layers.SetNum(input->Layers.Num());
        TArray<TArray<FoliagePlacement::Placement>> placements;
        if (input->ForestRows.IsEmpty() &&
            !FoliageKinds::GenerateLayers(input->Layers, input->Heights, input->Resolution, input->Masks, input->WorldSizeX,
                                          input->WorldSizeZ, input->HeightScale, placements, &input->Cancelled, &result->Edge))
            return {};
        if (!input->ForestRows.IsEmpty())
            result->Edge = input->ForestRowsEdge;
        finish(result->PlacementMs);
        // Rows are in chunk order and records in the generator's, so a plant keeps the id it always
        // got; m_BufferIndex joins the two.
        TArray<TArray<FoliageTreeTable::FChunkSpan>> chunks;
        TArray<i32> firstRecord;
        chunks.SetNum(input->Layers.Num());
        firstRecord.Init(0, input->Layers.Num());
        TArray<u32> rowOf;
        const auto plantsOf = [&](i32 index) -> const TArray<FoliagePlacement::Placement>&
        { return input->ForestRows.IsEmpty() ? placements[index] : input->ForestRows[index]; };
        const auto isDrawn = [&input](i32 index)
        { return input->Layers[index].Enabled && input->Layers[index].Density > 0.0f; };
        for (i32 index = 0; index < input->Layers.Num(); ++index)
        {
            if (input->Cancelled.load(std::memory_order_relaxed))
                return {};
            if (!isDrawn(index))
                continue;
            const auto& layer = input->Layers[index];
            const auto& spec = input->Specs[index];
            auto& output = result->Layers[index];
            const auto& plants = plantsOf(index);
            FoliageTreeTable::OrderIntoChunks(plants, rowOf, chunks[index]);
            firstRecord[index] = registry.GetRecords().Num();
            registry.BeginLayer(static_cast<u32>(index), layer, FoliageKinds::PlacementSeed(input->Layers, index),
                                FoliagePlacement::SpacingForDensity(layer.Density), input->WorldSizeX, input->WorldSizeZ,
                                spec.Representation, spec.VariantUnavailable, spec.BoundsProfile);
            for (i32 plant = 0; plant < plants.Num(); ++plant)
            {
                if ((plant & 4095) == 0 && input->Cancelled.load(std::memory_order_relaxed))
                    return {};
                registry.AddInstance(plants[plant].m_CellX, plants[plant].m_CellZ, plants[plant].m_Row, rowOf[plant]);
            }
            registry.EndLayer();
            output.InstanceCount = static_cast<u32>(plants.Num());
            finish(result->RegistryMs);
            glm::vec3 lo(std::numeric_limits<f32>::max()), hi(std::numeric_limits<f32>::lowest());
            for (const auto& plant : plants)
            {
                const glm::vec3 root(plant.m_Row.PositionScale);
                const auto box = FoliageInstanceBounds(root, plant.m_Row.PositionScale.w, plant.m_Row.RotationHeight.y, spec.BoundsProfile);
                lo = glm::min(lo, box.Min);
                hi = glm::max(hi, box.Max);
                const auto reach = glm::max(box.Max - root, root - box.Min);
                output.PlantReach = std::max({ output.PlantReach, reach.x, reach.y, reach.z });
            }
            output.Bounds = plants.IsEmpty() ? BoundingBox(glm::vec3(0), glm::vec3(0)) : BoundingBox(lo, hi);
            finish(result->BoundsMs);
        }
        if (input->Cancelled.load(std::memory_order_relaxed))
            return {};
        registry.EndGeneration();
        finish(result->RegistryMs);

        auto table = Ref<FFoliageTreeTable>::Create();
        for (i32 index = 0; index < input->Layers.Num(); ++index)
        {
            if (input->Cancelled.load(std::memory_order_relaxed))
                return {};
            if (!isDrawn(index))
            {
                table->AddEmptyLayer();
                continue;
            }
            const auto& plants = plantsOf(index);
            table->AddLayer({ registry.GetRecords().GetData() + firstRecord[index], static_cast<sizet>(plants.Num()) }, plants,
                            chunks[index], FoliagePlacement::SpacingForDensity(input->Layers[index].Density),
                            FoliageKinds::PlacementSeed(input->Layers, index), input->Specs[index].BoundsProfile);
        }
        // A table that cannot be addressed was reported; without one the layers draw nothing.
        if (table->Finish())
            result->Table = std::move(table);
        finish(result->CullPreparationMs);
        return input->Cancelled.load(std::memory_order_relaxed) ? Ref<FFoliageGenerationPayload>{} : result;
    }
} // namespace OloEngine
