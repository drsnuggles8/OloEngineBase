#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Memory/AlignmentTemplates.h"
#include "OloEngine/Renderer/AtlasAllocator.h"

#include <algorithm>
#include <bit>
#include <unordered_map>

namespace OloEngine
{
    // Shared impostor VRAM budget pool (issue #718). Reserves one power-of-two
    // AtlasAllocator node per mip level so combined Albedo+NormalDepth RGBA8
    // mip chains stay strictly within the 8192x8192 pair (512 MiB) ceiling,
    // rolling back atomically if any mip allocation fails.
    class ImpostorBudgetPool
    {
      public:
        static constexpr u32 kDefaultAtlasSize = 8192;
        static constexpr u32 kDefaultMinTile = 32;

        explicit ImpostorBudgetPool(u32 atlasSize = kDefaultAtlasSize, u32 minTile = kDefaultMinTile)
            : m_Allocator(atlasSize, minTile)
        {
        }

        [[nodiscard]] static u32 ComputeTileSafeMipLevels(u32 framesPerAxis, u32 tileRes)
        {
            if (!std::has_single_bit(framesPerAxis) || !std::has_single_bit(tileRes) || tileRes < 32u)
                return 1u;
            return static_cast<u32>(std::countr_zero(tileRes)) - 2u;
        }

        static void ComputeNormalizedBakeLayout(u32 framesPerAxis, u32 atlasResolution,
                                                u32& outFramesPerAxis, u32& outTileRes,
                                                u32& outAtlasSize, u32& outMipLevels)
        {
            outFramesPerAxis = std::clamp(framesPerAxis, 2u, 32u);
            const u32 requestedRes = std::clamp(atlasResolution, outFramesPerAxis * 16u, 4096u);
            outTileRes = std::max(requestedRes / outFramesPerAxis, 16u);
            outAtlasSize = outTileRes * outFramesPerAxis;
            outMipLevels = ComputeTileSafeMipLevels(outFramesPerAxis, outTileRes);
        }

        static void FillBudgetTileSizes(u32 atlasSize, u32 mipLevels, u32 minTile, u32 maxAtlas, TArray<u32>& outSizes)
        {
            outSizes.Reset();
            outSizes.Reserve(static_cast<i32>(mipLevels));
            for (u32 mip = 0; mip < mipLevels; ++mip)
            {
                const u32 dim = std::max(1u, atlasSize >> mip);
                const u32 tileSize = std::min(RoundUpToPowerOfTwo(std::max(dim, minTile)), maxAtlas);
                outSizes.Add(tileSize);
            }
        }

        // Reserves all mip-level nodes for an atlas of (atlasSize, mipLevels).
        // Returns the primary (mip 0) node on success, or AtlasAllocator::kInvalidNode
        // after releasing any partial allocations on failure or exception.
        [[nodiscard]] u32 Reserve(u32 atlasSize, u32 mipLevels)
        {
            TArray<u32> budgetSizes;
            FillBudgetTileSizes(atlasSize, mipLevels, m_Allocator.MinTileSize(), m_Allocator.AtlasSize(), budgetSizes);
            if (budgetSizes.IsEmpty())
                return AtlasAllocator::kInvalidNode;
            TArray<u32> allocatedNodes;
            allocatedNodes.Reserve(budgetSizes.Num());

            struct RollbackGuard
            {
                AtlasAllocator& Allocator;
                TArray<u32>& Nodes;
                bool Committed = false;
                ~RollbackGuard()
                {
                    if (!Committed)
                    {
                        for (const u32 node : Nodes)
                            Allocator.Free(node);
                    }
                }
            } rollback{ m_Allocator, allocatedNodes };

            for (const u32 tileSize : budgetSizes)
            {
                const u32 node = m_Allocator.Allocate(tileSize);
                if (node == AtlasAllocator::kInvalidNode)
                    return AtlasAllocator::kInvalidNode;
                allocatedNodes.Add(node);
            }
            const u32 primaryNode = allocatedNodes[0];
            if (allocatedNodes.Num() > 1)
            {
                TArray<u32> extraNodes;
                extraNodes.Reserve(allocatedNodes.Num() - 1);
                for (i32 i = 1; i < allocatedNodes.Num(); ++i)
                    extraNodes.Add(allocatedNodes[i]);
                m_MipNodes.emplace(primaryNode, std::move(extraNodes));
            }
            rollback.Committed = true;
            return primaryNode;
        }

        void Free(u32 primaryNode)
        {
            if (primaryNode == AtlasAllocator::kInvalidNode)
                return;
            if (const auto it = m_MipNodes.find(primaryNode); it != m_MipNodes.end())
            {
                for (const u32 mipNode : it->second)
                    m_Allocator.Free(mipNode);
                m_MipNodes.erase(it);
            }
            m_Allocator.Free(primaryNode);
        }

        [[nodiscard]] f32 Occupancy() const
        {
            return m_Allocator.Occupancy();
        }

        [[nodiscard]] u32 LiveAllocationCount() const
        {
            return m_Allocator.LiveAllocationCount();
        }

        [[nodiscard]] bool HasMipNodes() const
        {
            return !m_MipNodes.empty();
        }

      private:
        AtlasAllocator m_Allocator;
        std::unordered_map<u32, TArray<u32>> m_MipNodes;
    };

    namespace ImpostorBakerTestHooks
    {
        // Causes the next `count` mip-regeneration attempts inside ImpostorBaker::Bake()
        // to fail so tests can exercise partial-atlas rejection and VRAM budget rollback
        // inside a normal OpenGL/Vulkan frame bracket.
        void SetFailNextMipGeneration(u32 count);
        [[nodiscard]] u32 GetPendingFailNextMipGeneration();
    } // namespace ImpostorBakerTestHooks
} // namespace OloEngine
